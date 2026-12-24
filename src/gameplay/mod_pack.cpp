// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/mod_pack.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace shooter::gameplay {
namespace {

constexpr std::uint64_t kFnvOffsetBasis = 0xCBF29CE484222325ULL;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ULL;

[[nodiscard]] std::string_view internWeaponName(const std::string& name) {
  if (name == "carbine_556") {
    return weapons::presetCarbine556().name;
  }
  if (name == "pistol_9mm") {
    return weapons::presetPistol9mm().name;
  }
  if (name == "dmr_762") {
    return weapons::presetDmr762().name;
  }
  static std::mutex mu;
  static std::deque<std::string> storage;
  static std::unordered_map<std::string, std::string_view> index;
  std::lock_guard<std::mutex> lock(mu);
  auto it = index.find(name);
  if (it != index.end()) {
    return it->second;
  }
  storage.push_back(name);
  const std::string_view sv{storage.back()};
  index.emplace(storage.back(), sv);
  return sv;
}

[[nodiscard]] const char* lootKindToString(LootItemKind kind) noexcept {
  switch (kind) {
    case LootItemKind::AmmoBox:
      return "ammo_box";
    case LootItemKind::ArmorPlate:
      return "armor_plate";
    case LootItemKind::Medkit:
      return "medkit";
    case LootItemKind::Attachment:
      return "attachment";
    case LootItemKind::ValuableIntel:
      return "valuable_intel";
  }
  return "ammo_box";
}

[[nodiscard]] bool parseLootKind(const std::string& text, LootItemKind& out) noexcept {
  if (text == "ammo_box") {
    out = LootItemKind::AmmoBox;
    return true;
  }
  if (text == "armor_plate") {
    out = LootItemKind::ArmorPlate;
    return true;
  }
  if (text == "medkit") {
    out = LootItemKind::Medkit;
    return true;
  }
  if (text == "attachment") {
    out = LootItemKind::Attachment;
    return true;
  }
  if (text == "valuable_intel") {
    out = LootItemKind::ValuableIntel;
    return true;
  }
  return false;
}

[[nodiscard]] std::string formatDouble(double v) {
  if (!std::isfinite(v) || v == 0.0) {
    return "0";
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.12g", v);
  return std::string(buf);
}

[[nodiscard]] std::string formatHex64(std::uint64_t v) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out = "0x0000000000000000";
  for (int i = 0; i < 16; ++i) {
    const int shift = (15 - i) * 4;
    out[2 + i] = kHex[(v >> shift) & 0xFu];
  }
  return out;
}

[[nodiscard]] std::string escapeJsonString(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 2u);
  out.push_back('"');
  for (const unsigned char c : s) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20u) {
          static constexpr char kHex[] = "0123456789abcdef";
          out += "\\u00";
          out.push_back(kHex[(c >> 4) & 0xFu]);
          out.push_back(kHex[c & 0xFu]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

struct JsonValue {
  enum class Type : std::uint8_t {
    Null,
    Bool,
    Number,
    String,
    Array,
    Object,
  };

  Type type = Type::Null;
  bool bool_val = false;
  double num_val = 0.0;
  std::string str_val;
  std::vector<JsonValue> arr_val;
  std::unordered_map<std::string, JsonValue> obj_val;
};

class JsonParser {
 public:
  explicit JsonParser(const std::string& src) : src_(src) {}

  [[nodiscard]] bool parse(JsonValue& out, std::string& err) {
    skipWs();
    if (!parseValue(out, 0)) {
      err = err_.empty() ? "invalid JSON" : err_;
      return false;
    }
    skipWs();
    if (pos_ != src_.size()) {
      err = "unexpected trailing characters at offset " + std::to_string(pos_);
      return false;
    }
    return true;
  }

 private:
  static constexpr int kMaxDepth = 64;

  const std::string& src_;
  std::size_t pos_ = 0;
  std::string err_;

  void skipWs() noexcept {
    while (pos_ < src_.size()) {
      const char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  [[nodiscard]] bool fail(const std::string& msg) {
    if (err_.empty()) {
      err_ = msg + " at offset " + std::to_string(pos_);
    }
    return false;
  }

  [[nodiscard]] bool parseValue(JsonValue& out, int depth) {
    if (depth > kMaxDepth) {
      return fail("JSON nesting depth exceeded");
    }
    skipWs();
    if (pos_ >= src_.size()) {
      return fail("unexpected end of JSON input");
    }
    const char c = src_[pos_];
    if (c == '{') {
      return parseObject(out, depth);
    }
    if (c == '[') {
      return parseArray(out, depth);
    }
    if (c == '"') {
      out.type = JsonValue::Type::String;
      return parseString(out.str_val);
    }
    if (c == 't' || c == 'f') {
      return parseBool(out);
    }
    if (c == 'n') {
      return parseNull(out);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      return parseNumber(out);
    }
    return fail("unexpected character in JSON");
  }

  [[nodiscard]] bool parseNull(JsonValue& out) {
    if (src_.compare(pos_, 4u, "null") != 0) {
      return fail("invalid literal (expected null)");
    }
    pos_ += 4u;
    out.type = JsonValue::Type::Null;
    return true;
  }

  [[nodiscard]] bool parseBool(JsonValue& out) {
    if (src_.compare(pos_, 4u, "true") == 0) {
      pos_ += 4u;
      out.type = JsonValue::Type::Bool;
      out.bool_val = true;
      return true;
    }
    if (src_.compare(pos_, 5u, "false") == 0) {
      pos_ += 5u;
      out.type = JsonValue::Type::Bool;
      out.bool_val = false;
      return true;
    }
    return fail("invalid boolean literal");
  }

  [[nodiscard]] bool parseNumber(JsonValue& out) {
    const std::size_t start = pos_;
    if (pos_ < src_.size() && src_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= src_.size()) {
      return fail("incomplete number");
    }
    if (src_[pos_] == '0') {
      ++pos_;
    } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
        ++pos_;
      }
    } else {
      return fail("invalid number token");
    }
    if (pos_ < src_.size() && src_[pos_] == '.') {
      ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
        return fail("invalid fractional part in number");
      }
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
        ++pos_;
      }
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) {
        ++pos_;
      }
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
        return fail("invalid exponent in number");
      }
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
        ++pos_;
      }
    }
    const std::string token = src_.substr(start, pos_ - start);
    char* end_ptr = nullptr;
    const double val = std::strtod(token.c_str(), &end_ptr);
    if (end_ptr == nullptr || *end_ptr != '\0' || !std::isfinite(val)) {
      return fail("number out of range");
    }
    out.type = JsonValue::Type::Number;
    out.num_val = val;
    return true;
  }

  [[nodiscard]] static bool appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
      return false;
    }
    return true;
  }

  [[nodiscard]] bool parseHex4(std::uint32_t& out) {
    if (pos_ + 4u > src_.size()) {
      return fail("incomplete unicode escape");
    }
    std::uint32_t val = 0u;
    for (int i = 0; i < 4; ++i) {
      const char c = src_[pos_++];
      val <<= 4;
      if (c >= '0' && c <= '9') {
        val |= static_cast<std::uint32_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        val |= static_cast<std::uint32_t>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        val |= static_cast<std::uint32_t>(c - 'A' + 10);
      } else {
        return fail("invalid hex digit in unicode escape");
      }
    }
    out = val;
    return true;
  }

  [[nodiscard]] bool parseString(std::string& out) {
    if (pos_ >= src_.size() || src_[pos_] != '"') {
      return fail("expected opening quote");
    }
    ++pos_;
    out.clear();
    while (pos_ < src_.size()) {
      const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
      if (c == '"') {
        return true;
      }
      if (c < 0x20u) {
        return fail("unescaped control character in string");
      }
      if (c != '\\') {
        out.push_back(static_cast<char>(c));
        continue;
      }
      if (pos_ >= src_.size()) {
        return fail("unterminated escape sequence");
      }
      const char esc = src_[pos_++];
      switch (esc) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          std::uint32_t cp = 0u;
          if (!parseHex4(cp)) {
            return false;
          }
          if (cp >= 0xD800u && cp <= 0xDBFFu) {
            if (pos_ + 2u > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1u] != 'u') {
              return fail("missing low surrogate in unicode escape");
            }
            pos_ += 2u;
            std::uint32_t low = 0u;
            if (!parseHex4(low)) {
              return false;
            }
            if (low < 0xDC00u || low > 0xDFFFu) {
              return fail("invalid low surrogate in unicode escape");
            }
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
          } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            return fail("unexpected low surrogate in unicode escape");
          }
          if (!appendUtf8(out, cp)) {
            return fail("invalid unicode code point");
          }
          break;
        }
        default:
          return fail("unknown escape sequence");
      }
    }
    return fail("unterminated string");
  }

  [[nodiscard]] bool parseArray(JsonValue& out, int depth) {
    ++pos_;  // '['
    out.type = JsonValue::Type::Array;
    out.arr_val.clear();
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (true) {
      JsonValue elem{};
      if (!parseValue(elem, depth + 1)) {
        return false;
      }
      out.arr_val.push_back(std::move(elem));
      skipWs();
      if (pos_ >= src_.size()) {
        return fail("unterminated array");
      }
      if (src_[pos_] == ']') {
        ++pos_;
        return true;
      }
      if (src_[pos_] != ',') {
        return fail("expected ',' or ']' in array");
      }
      ++pos_;
    }
  }

  [[nodiscard]] bool parseObject(JsonValue& out, int depth) {
    ++pos_;  // '{'
    out.type = JsonValue::Type::Object;
    out.obj_val.clear();
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (true) {
      skipWs();
      if (pos_ >= src_.size() || src_[pos_] != '"') {
        return fail("expected string key in object");
      }
      std::string key;
      if (!parseString(key)) {
        return false;
      }
      skipWs();
      if (pos_ >= src_.size() || src_[pos_] != ':') {
        return fail("expected ':' after object key");
      }
      ++pos_;
      JsonValue val{};
      if (!parseValue(val, depth + 1)) {
        return false;
      }
      out.obj_val[std::move(key)] = std::move(val);
      skipWs();
      if (pos_ >= src_.size()) {
        return fail("unterminated object");
      }
      if (src_[pos_] == '}') {
        ++pos_;
        return true;
      }
      if (src_[pos_] != ',') {
        return fail("expected ',' or '}' in object");
      }
      ++pos_;
    }
  }
};

[[nodiscard]] const JsonValue* findField(const JsonValue& obj, const char* key) {
  if (obj.type != JsonValue::Type::Object) {
    return nullptr;
  }
  auto it = obj.obj_val.find(key);
  if (it == obj.obj_val.end()) {
    return nullptr;
  }
  return &it->second;
}

[[nodiscard]] bool readStringField(const JsonValue& obj,
                                   const char* key,
                                   std::string& out,
                                   bool required,
                                   const std::string& ctx,
                                   std::string& why) {
  const JsonValue* v = findField(obj, key);
  if (v == nullptr) {
    if (required) {
      why = ctx + ": missing required field '" + key + "'";
      return false;
    }
    return true;
  }
  if (v->type != JsonValue::Type::String) {
    why = ctx + ": field '" + key + "' must be a string";
    return false;
  }
  out = v->str_val;
  return true;
}

[[nodiscard]] bool readDoubleField(const JsonValue& obj,
                                   const char* key,
                                   double& out,
                                   bool required,
                                   const std::string& ctx,
                                   std::string& why) {
  const JsonValue* v = findField(obj, key);
  if (v == nullptr) {
    if (required) {
      why = ctx + ": missing required field '" + key + "'";
      return false;
    }
    return true;
  }
  if (v->type != JsonValue::Type::Number || !std::isfinite(v->num_val)) {
    why = ctx + ": field '" + key + "' must be a finite number";
    return false;
  }
  out = v->num_val;
  return true;
}

[[nodiscard]] bool readIntField(const JsonValue& obj,
                                const char* key,
                                long long min_val,
                                long long max_val,
                                long long& out,
                                bool required,
                                const std::string& ctx,
                                std::string& why) {
  const JsonValue* v = findField(obj, key);
  if (v == nullptr) {
    if (required) {
      why = ctx + ": missing required field '" + key + "'";
      return false;
    }
    return true;
  }
  if (v->type != JsonValue::Type::Number || !std::isfinite(v->num_val)) {
    why = ctx + ": field '" + key + "' must be an integer";
    return false;
  }
  const double d = v->num_val;
  if (std::floor(d) != d || d < static_cast<double>(min_val) ||
      d > static_cast<double>(max_val)) {
    why = ctx + ": field '" + key + "' is out of range";
    return false;
  }
  out = static_cast<long long>(d);
  return true;
}

[[nodiscard]] bool readBoolField(const JsonValue& obj,
                                 const char* key,
                                 bool& out,
                                 bool required,
                                 const std::string& ctx,
                                 std::string& why) {
  const JsonValue* v = findField(obj, key);
  if (v == nullptr) {
    if (required) {
      why = ctx + ": missing required field '" + key + "'";
      return false;
    }
    return true;
  }
  if (v->type != JsonValue::Type::Bool) {
    why = ctx + ": field '" + key + "' must be a boolean";
    return false;
  }
  out = v->bool_val;
  return true;
}

[[nodiscard]] std::string serializePackJson(const ModPack& pack, bool include_manifest_hash) {
  std::ostringstream os;
  os << "{\n";
  os << "  \"pack_id\": " << escapeJsonString(pack.pack_id) << ",\n";
  os << "  \"version\": " << escapeJsonString(pack.version) << ",\n";
  os << "  \"rules\": {\n";
  os << "    \"domination_score_limit\": " << formatDouble(pack.rules.domination_score_limit) << ",\n";
  os << "    \"extraction_hold_seconds\": " << formatDouble(pack.rules.extraction_hold_seconds) << ",\n";
  os << "    \"default_aoi_radius_m\": " << formatDouble(pack.rules.default_aoi_radius_m) << ",\n";
  os << "    \"max_carry_weight_kg\": " << formatDouble(pack.rules.max_carry_weight_kg) << "\n";
  os << "  },\n";
  os << "  \"weapons\": [\n";
  for (std::size_t i = 0; i < pack.weapons.size(); ++i) {
    const weapons::WeaponSpec& w = pack.weapons[i];
    os << "    {\n";
    os << "      \"weapon_id\": " << w.weapon_id << ",\n";
    os << "      \"name\": " << escapeJsonString(std::string(w.name)) << ",\n";
    os << "      \"caliber_id\": " << w.caliber_id << ",\n";
    os << "      \"muzzle_velocity_mps\": " << formatDouble(w.muzzle_velocity_mps) << ",\n";
    os << "      \"projectile_mass_kg\": " << formatDouble(w.projectile_mass_kg) << ",\n";
    os << "      \"drag_coeff\": " << formatDouble(w.drag_coeff) << ",\n";
    os << "      \"base_damage\": " << formatDouble(w.base_damage) << ",\n";
    os << "      \"rpm\": " << formatDouble(w.rpm) << ",\n";
    os << "      \"mag_capacity\": " << w.mag_capacity << ",\n";
    os << "      \"supports_chamber_round\": " << (w.supports_chamber_round ? "true" : "false") << ",\n";
    os << "      \"fire_modes_mask\": " << static_cast<unsigned>(w.fire_modes_mask) << ",\n";
    os << "      \"burst_count\": " << static_cast<unsigned>(w.burst_count) << ",\n";
    os << "      \"equip_time_s\": " << formatDouble(w.equip_time_s) << ",\n";
    os << "      \"reload_tactical_s\": " << formatDouble(w.reload_tactical_s) << ",\n";
    os << "      \"reload_empty_s\": " << formatDouble(w.reload_empty_s) << ",\n";
    os << "      \"ads_in_time_s\": " << formatDouble(w.ads_in_time_s) << ",\n";
    os << "      \"ads_out_time_s\": " << formatDouble(w.ads_out_time_s) << ",\n";
    os << "      \"ads_fov_scale\": " << formatDouble(w.ads_fov_scale) << ",\n";
    os << "      \"recoil_pitch_rad\": " << formatDouble(w.recoil_pitch_rad) << ",\n";
    os << "      \"recoil_yaw_std_rad\": " << formatDouble(w.recoil_yaw_std_rad) << ",\n";
    os << "      \"recoil_recovery_rate\": " << formatDouble(w.recoil_recovery_rate) << ",\n";
    os << "      \"spread_hip_base_rad\": " << formatDouble(w.spread_hip_base_rad) << ",\n";
    os << "      \"spread_ads_base_rad\": " << formatDouble(w.spread_ads_base_rad) << ",\n";
    os << "      \"spread_move_penalty_rad\": " << formatDouble(w.spread_move_penalty_rad) << ",\n";
    os << "      \"spread_air_penalty_rad\": " << formatDouble(w.spread_air_penalty_rad) << ",\n";
    os << "      \"spread_crouch_factor\": " << formatDouble(w.spread_crouch_factor) << ",\n";
    os << "      \"spread_per_shot_rad\": " << formatDouble(w.spread_per_shot_rad) << ",\n";
    os << "      \"spread_max_bloom_rad\": " << formatDouble(w.spread_max_bloom_rad) << ",\n";
    os << "      \"spread_decay_rate\": " << formatDouble(w.spread_decay_rate) << "\n";
    os << "    }";
    if (i + 1u < pack.weapons.size()) {
      os << ",";
    }
    os << "\n";
  }
  os << "  ],\n";
  os << "  \"loot_table\": [\n";
  for (std::size_t i = 0; i < pack.loot_table.size(); ++i) {
    const ModPackLootEntry& e = pack.loot_table[i];
    os << "    {\n";
    os << "      \"kind\": " << escapeJsonString(lootKindToString(e.kind)) << ",\n";
    os << "      \"subtype\": " << e.subtype << ",\n";
    os << "      \"quantity\": " << e.quantity << ",\n";
    os << "      \"value_credits\": " << e.value_credits << ",\n";
    os << "      \"weight_kg\": " << formatDouble(e.weight_kg) << ",\n";
    os << "      \"label\": " << escapeJsonString(e.label) << "\n";
    os << "    }";
    if (i + 1u < pack.loot_table.size()) {
      os << ",";
    }
    os << "\n";
  }
  os << "  ]";
  if (include_manifest_hash) {
    os << ",\n  \"manifest_hash\": \"" << formatHex64(pack.manifest_hash) << "\"\n";
  } else {
    os << "\n";
  }
  os << "}\n";
  return os.str();
}

[[nodiscard]] bool parseRules(const JsonValue& root, ModPackRules& rules, std::string& why) {
  const JsonValue* r = findField(root, "rules");
  if (r == nullptr) {
    return true;
  }
  if (r->type != JsonValue::Type::Object) {
    why = "rules must be an object";
    return false;
  }
  const std::string ctx = "rules";
  if (!readDoubleField(*r, "domination_score_limit", rules.domination_score_limit, false, ctx, why) ||
      !readDoubleField(*r, "extraction_hold_seconds", rules.extraction_hold_seconds, false, ctx, why) ||
      !readDoubleField(*r, "default_aoi_radius_m", rules.default_aoi_radius_m, false, ctx, why) ||
      !readDoubleField(*r, "max_carry_weight_kg", rules.max_carry_weight_kg, false, ctx, why)) {
    return false;
  }
  if (!(rules.domination_score_limit > 0.0)) {
    why = "rules.domination_score_limit must be > 0";
    return false;
  }
  if (!(rules.extraction_hold_seconds > 0.0)) {
    why = "rules.extraction_hold_seconds must be > 0";
    return false;
  }
  if (!(rules.default_aoi_radius_m > 0.0)) {
    why = "rules.default_aoi_radius_m must be > 0";
    return false;
  }
  if (!(rules.max_carry_weight_kg > 0.0)) {
    why = "rules.max_carry_weight_kg must be > 0";
    return false;
  }
  return true;
}

[[nodiscard]] bool parseWeapon(const JsonValue& wobj,
                               std::size_t index,
                               weapons::WeaponSpec& spec,
                               std::string& why) {
  if (wobj.type != JsonValue::Type::Object) {
    why = "weapons[" + std::to_string(index) + "] must be an object";
    return false;
  }
  const std::string ctx = "weapons[" + std::to_string(index) + "]";
  long long weapon_id = 0;
  long long caliber_id = 0;
  long long mag_capacity = 0;
  long long fire_modes_mask = 0;
  long long burst_count = 0;
  std::string name;

  if (!readIntField(wobj, "weapon_id", 1, 65535, weapon_id, true, ctx, why) ||
      !readStringField(wobj, "name", name, true, ctx, why) ||
      !readIntField(wobj, "caliber_id", 0, 65535, caliber_id, true, ctx, why) ||
      !readDoubleField(wobj, "muzzle_velocity_mps", spec.muzzle_velocity_mps, true, ctx, why) ||
      !readDoubleField(wobj, "projectile_mass_kg", spec.projectile_mass_kg, true, ctx, why) ||
      !readDoubleField(wobj, "drag_coeff", spec.drag_coeff, true, ctx, why) ||
      !readDoubleField(wobj, "base_damage", spec.base_damage, true, ctx, why) ||
      !readDoubleField(wobj, "rpm", spec.rpm, true, ctx, why) ||
      !readIntField(wobj, "mag_capacity", 1, 65535, mag_capacity, true, ctx, why) ||
      !readBoolField(wobj, "supports_chamber_round", spec.supports_chamber_round, true, ctx, why) ||
      !readIntField(wobj, "fire_modes_mask", 1, 7, fire_modes_mask, true, ctx, why) ||
      !readIntField(wobj, "burst_count", 1, 255, burst_count, true, ctx, why) ||
      !readDoubleField(wobj, "equip_time_s", spec.equip_time_s, true, ctx, why) ||
      !readDoubleField(wobj, "reload_tactical_s", spec.reload_tactical_s, true, ctx, why) ||
      !readDoubleField(wobj, "reload_empty_s", spec.reload_empty_s, true, ctx, why) ||
      !readDoubleField(wobj, "ads_in_time_s", spec.ads_in_time_s, true, ctx, why) ||
      !readDoubleField(wobj, "ads_out_time_s", spec.ads_out_time_s, true, ctx, why) ||
      !readDoubleField(wobj, "ads_fov_scale", spec.ads_fov_scale, true, ctx, why) ||
      !readDoubleField(wobj, "recoil_pitch_rad", spec.recoil_pitch_rad, true, ctx, why) ||
      !readDoubleField(wobj, "recoil_yaw_std_rad", spec.recoil_yaw_std_rad, true, ctx, why) ||
      !readDoubleField(wobj, "recoil_recovery_rate", spec.recoil_recovery_rate, true, ctx, why) ||
      !readDoubleField(wobj, "spread_hip_base_rad", spec.spread_hip_base_rad, true, ctx, why) ||
      !readDoubleField(wobj, "spread_ads_base_rad", spec.spread_ads_base_rad, true, ctx, why) ||
      !readDoubleField(wobj, "spread_move_penalty_rad", spec.spread_move_penalty_rad, true, ctx, why) ||
      !readDoubleField(wobj, "spread_air_penalty_rad", spec.spread_air_penalty_rad, true, ctx, why) ||
      !readDoubleField(wobj, "spread_crouch_factor", spec.spread_crouch_factor, true, ctx, why) ||
      !readDoubleField(wobj, "spread_per_shot_rad", spec.spread_per_shot_rad, true, ctx, why) ||
      !readDoubleField(wobj, "spread_max_bloom_rad", spec.spread_max_bloom_rad, true, ctx, why) ||
      !readDoubleField(wobj, "spread_decay_rate", spec.spread_decay_rate, true, ctx, why)) {
    return false;
  }

  if (name.empty()) {
    why = ctx + ": name must not be empty";
    return false;
  }
  if (!(spec.muzzle_velocity_mps > 0.0)) {
    why = ctx + ": muzzle_velocity_mps must be > 0";
    return false;
  }
  if (!(spec.projectile_mass_kg > 0.0)) {
    why = ctx + ": projectile_mass_kg must be > 0";
    return false;
  }
  if (spec.drag_coeff < 0.0) {
    why = ctx + ": drag_coeff must be >= 0";
    return false;
  }
  if (!(spec.base_damage > 0.0)) {
    why = ctx + ": base_damage must be > 0";
    return false;
  }
  if (!(spec.rpm > 0.0)) {
    why = ctx + ": rpm must be > 0";
    return false;
  }
  if (spec.equip_time_s < 0.0 || !(spec.reload_tactical_s > 0.0) ||
      !(spec.reload_empty_s > 0.0) || !(spec.ads_in_time_s > 0.0) ||
      !(spec.ads_out_time_s > 0.0)) {
    why = ctx + ": timing parameters out of range";
    return false;
  }
  if (!(spec.ads_fov_scale > 0.0) || spec.ads_fov_scale > 1.0) {
    why = ctx + ": ads_fov_scale must be in (0, 1]";
    return false;
  }
  if (spec.recoil_recovery_rate < 0.0 || spec.recoil_pitch_rad < 0.0 ||
      spec.recoil_yaw_std_rad < 0.0 || spec.spread_hip_base_rad < 0.0 ||
      spec.spread_ads_base_rad < 0.0 || spec.spread_move_penalty_rad < 0.0 ||
      spec.spread_air_penalty_rad < 0.0 || spec.spread_crouch_factor < 0.0 ||
      spec.spread_per_shot_rad < 0.0 || spec.spread_max_bloom_rad < 0.0 ||
      spec.spread_decay_rate < 0.0) {
    why = ctx + ": recoil/spread parameters must be >= 0";
    return false;
  }

  spec.weapon_id = static_cast<std::uint16_t>(weapon_id);
  spec.name = internWeaponName(name);
  spec.caliber_id = static_cast<std::uint16_t>(caliber_id);
  spec.mag_capacity = static_cast<std::uint16_t>(mag_capacity);
  spec.fire_modes_mask = static_cast<std::uint8_t>(fire_modes_mask);
  spec.burst_count = static_cast<std::uint8_t>(burst_count);
  return true;
}

[[nodiscard]] bool parseLootEntry(const JsonValue& eobj,
                                  std::size_t index,
                                  ModPackLootEntry& entry,
                                  std::string& why) {
  if (eobj.type != JsonValue::Type::Object) {
    why = "loot_table[" + std::to_string(index) + "] must be an object";
    return false;
  }
  const std::string ctx = "loot_table[" + std::to_string(index) + "]";
  std::string kind_str;
  long long subtype = 0;
  long long quantity = 0;
  long long value_credits = 0;

  if (!readStringField(eobj, "kind", kind_str, true, ctx, why) ||
      !readIntField(eobj, "subtype", 0, 65535, subtype, true, ctx, why) ||
      !readIntField(eobj, "quantity", 1, 65535, quantity, true, ctx, why) ||
      !readIntField(eobj, "value_credits", 0, 2000000000LL, value_credits, true, ctx, why) ||
      !readDoubleField(eobj, "weight_kg", entry.weight_kg, true, ctx, why) ||
      !readStringField(eobj, "label", entry.label, true, ctx, why)) {
    return false;
  }
  if (!parseLootKind(kind_str, entry.kind)) {
    why = ctx + ": unknown loot kind '" + kind_str + "'";
    return false;
  }
  if (entry.weight_kg < 0.0) {
    why = ctx + ": weight_kg must be >= 0";
    return false;
  }
  entry.subtype = static_cast<std::uint16_t>(subtype);
  entry.quantity = static_cast<std::uint16_t>(quantity);
  entry.value_credits = static_cast<std::uint32_t>(value_credits);
  return true;
}

}  // namespace

ModPack ModPackLoader::makeDefaultPack() {
  ModPack pack{};
  pack.pack_id = "core_default";
  pack.version = "1.0.0";
  pack.rules = ModPackRules{
      .domination_score_limit = 100.0,
      .extraction_hold_seconds = 5.0,
      .default_aoi_radius_m = 120.0,
      .max_carry_weight_kg = 35.0,
  };

  // Match built-in core weapon presets exactly (Carbine, Pistol, DMR).
  weapons::WeaponSpec carbine = weapons::presetCarbine556();
  carbine.name = internWeaponName(std::string(carbine.name));
  weapons::WeaponSpec pistol = weapons::presetPistol9mm();
  pistol.name = internWeaponName(std::string(pistol.name));
  weapons::WeaponSpec dmr = weapons::presetDmr762();
  dmr.name = internWeaponName(std::string(dmr.name));

  pack.weapons = {carbine, pistol, dmr};

  pack.loot_table = {
      ModPackLootEntry{
          .kind = LootItemKind::AmmoBox,
          .subtype = 1,
          .quantity = 60,
          .value_credits = 100,
          .weight_kg = 1.2,
          .label = "5.56 Ammo",
      },
      ModPackLootEntry{
          .kind = LootItemKind::ArmorPlate,
          .subtype = 0,
          .quantity = 1,
          .value_credits = 150,
          .weight_kg = 2.5,
          .label = "Armor Plate",
      },
      ModPackLootEntry{
          .kind = LootItemKind::Medkit,
          .subtype = 0,
          .quantity = 1,
          .value_credits = 200,
          .weight_kg = 1.5,
          .label = "Medkit",
      },
      ModPackLootEntry{
          .kind = LootItemKind::Attachment,
          .subtype = static_cast<std::uint16_t>(AttachmentKind::Suppressor),
          .quantity = 1,
          .value_credits = 350,
          .weight_kg = 0.4,
          .label = "Suppressor",
      },
      ModPackLootEntry{
          .kind = LootItemKind::Attachment,
          .subtype = static_cast<std::uint16_t>(AttachmentKind::Scope4x),
          .quantity = 1,
          .value_credits = 450,
          .weight_kg = 0.6,
          .label = "Scope 4x",
      },
      ModPackLootEntry{
          .kind = LootItemKind::ValuableIntel,
          .subtype = 0,
          .quantity = 1,
          .value_credits = 800,
          .weight_kg = 0.3,
          .label = "Encrypted Drive",
      },
  };

  pack.manifest_hash = computeManifestHash(pack);
  return pack;
}

std::uint64_t ModPackLoader::computeManifestHash(const ModPack& pack) {
  const std::string canonical = serializePackJson(pack, false);
  std::uint64_t hash = kFnvOffsetBasis;
  for (const unsigned char byte : canonical) {
    hash ^= static_cast<std::uint64_t>(byte);
    hash *= kFnvPrime;
  }
  return hash;
}

std::string ModPackLoader::toJson(const ModPack& pack) {
  return serializePackJson(pack, true);
}

bool ModPackLoader::fromJson(const std::string& json_text,
                             ModPack& out_pack,
                             std::string* why) {
  const auto setWhy = [&](const std::string& msg) {
    if (why != nullptr) {
      *why = msg;
    }
  };

  JsonValue root{};
  std::string parse_err;
  JsonParser parser(json_text);
  if (!parser.parse(root, parse_err)) {
    setWhy(parse_err);
    return false;
  }
  if (root.type != JsonValue::Type::Object) {
    setWhy("mod pack root must be a JSON object");
    return false;
  }

  ModPack parsed{};
  std::string err;
  if (!readStringField(root, "pack_id", parsed.pack_id, false, "root", err) ||
      !readStringField(root, "version", parsed.version, false, "root", err)) {
    setWhy(err);
    return false;
  }
  if (parsed.pack_id.empty()) {
    setWhy("pack_id must not be empty");
    return false;
  }
  if (parsed.version.empty()) {
    setWhy("version must not be empty");
    return false;
  }

  if (!parseRules(root, parsed.rules, err)) {
    setWhy(err);
    return false;
  }

  if (const JsonValue* weapons_val = findField(root, "weapons")) {
    if (weapons_val->type != JsonValue::Type::Array) {
      setWhy("weapons must be an array");
      return false;
    }
    parsed.weapons.reserve(weapons_val->arr_val.size());
    for (std::size_t i = 0; i < weapons_val->arr_val.size(); ++i) {
      weapons::WeaponSpec spec{};
      if (!parseWeapon(weapons_val->arr_val[i], i, spec, err)) {
        setWhy(err);
        return false;
      }
      parsed.weapons.push_back(spec);
    }
  }

  if (const JsonValue* loot_val = findField(root, "loot_table")) {
    if (loot_val->type != JsonValue::Type::Array) {
      setWhy("loot_table must be an array");
      return false;
    }
    parsed.loot_table.reserve(loot_val->arr_val.size());
    for (std::size_t i = 0; i < loot_val->arr_val.size(); ++i) {
      ModPackLootEntry entry{};
      if (!parseLootEntry(loot_val->arr_val[i], i, entry, err)) {
        setWhy(err);
        return false;
      }
      parsed.loot_table.push_back(std::move(entry));
    }
  }

  // Always recompute manifest_hash so tampering or stale hashes are caught.
  parsed.manifest_hash = computeManifestHash(parsed);
  out_pack = std::move(parsed);
  return true;
}

bool ModPackLoader::loadFromFile(const std::string& path,
                                 ModPack& out_pack,
                                 std::string* why) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (why != nullptr) {
      *why = "unable to open mod pack file: " + path;
    }
    return false;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  if (in.bad()) {
    if (why != nullptr) {
      *why = "error reading mod pack file: " + path;
    }
    return false;
  }
  return fromJson(buffer.str(), out_pack, why);
}

bool ModPackLoader::saveToFile(const std::string& path,
                               const ModPack& pack,
                               std::string* why) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    if (why != nullptr) {
      *why = "unable to open file for writing: " + path;
    }
    return false;
  }
  out << toJson(pack);
  if (!out.good()) {
    if (why != nullptr) {
      *why = "error writing mod pack file: " + path;
    }
    return false;
  }
  return true;
}

}  // namespace shooter::gameplay
