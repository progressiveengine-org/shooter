// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/map_editor_and_gunsmith.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kMaxOrbitPitchRad = 1.05;
constexpr double kGridSnapXZ = 0.25;
constexpr double kGridSnapY = 0.05;

// Total number of ScenarioPropKind values (ExplosiveBarrel .. WildlifePredatorDen).
constexpr std::uint8_t kScenarioPropKindCount = 24u;
// Highest accepted numeric `kind` value in persisted scenario JSON.
constexpr int kScenarioPropKindMaxIndex = 23;

[[nodiscard]] bool containsAttachment(const std::vector<AttachmentKind>& attachments,
                                      AttachmentKind kind) {
  return std::find(attachments.begin(), attachments.end(), kind) != attachments.end();
}

void removeAllAttachments(std::vector<AttachmentKind>& attachments, AttachmentKind kind) {
  attachments.erase(std::remove(attachments.begin(), attachments.end(), kind),
                    attachments.end());
}

void addAttachmentUnique(std::vector<AttachmentKind>& attachments, AttachmentKind kind) {
  if (!containsAttachment(attachments, kind)) {
    attachments.push_back(kind);
  }
}

[[nodiscard]] const char* scenarioPropKindKey(ScenarioPropKind kind) noexcept {
  switch (kind) {
    case ScenarioPropKind::ExplosiveBarrel:
      return "explosive_barrel";
    case ScenarioPropKind::VaultFence:
      return "vault_fence";
    case ScenarioPropKind::SupplyCrate:
      return "supply_crate";
    case ScenarioPropKind::GroundWeapon:
      return "ground_weapon";
    case ScenarioPropKind::HazardPocket:
      return "hazard_pocket";
    case ScenarioPropKind::BotSpawn:
      return "bot_spawn";
    case ScenarioPropKind::SafeZoneAnchor:
      return "safe_zone_anchor";
    case ScenarioPropKind::InteractiveDoor:
      return "interactive_door";
    case ScenarioPropKind::SecurityCamera:
      return "security_camera";
    case ScenarioPropKind::AutoTurret:
      return "auto_turret";
    case ScenarioPropKind::AirdropPad:
      return "airdrop_pad";
    case ScenarioPropKind::TacticalWindow:
      return "tactical_window";
    case ScenarioPropKind::Ladder:
      return "ladder";
    case ScenarioPropKind::Zipline:
      return "zipline";
    case ScenarioPropKind::MobLair:
      return "mob_lair";
    case ScenarioPropKind::MobPhantom:
      return "mob_phantom";
    case ScenarioPropKind::MobKineticPsy:
      return "mob_kinetic_psy";
    case ScenarioPropKind::MobHeavyBoss:
      return "mob_heavy_boss";
    case ScenarioPropKind::BiomeAnchor:
      return "biome_anchor";
    case ScenarioPropKind::EmpTransformer:
      return "emp_transformer";
    case ScenarioPropKind::ArcanePortal:
      return "arcane_portal";
    case ScenarioPropKind::RiftBossLair:
      return "rift_boss_lair";
    case ScenarioPropKind::WildlifePreyZone:
      return "wildlife_prey_zone";
    case ScenarioPropKind::WildlifePredatorDen:
      return "wildlife_predator_den";
  }
  return "explosive_barrel";
}

[[nodiscard]] bool parseScenarioPropKind(const std::string& text,
                                         ScenarioPropKind& out) noexcept {
  if (text == "explosive_barrel") {
    out = ScenarioPropKind::ExplosiveBarrel;
    return true;
  }
  if (text == "vault_fence") {
    out = ScenarioPropKind::VaultFence;
    return true;
  }
  if (text == "supply_crate") {
    out = ScenarioPropKind::SupplyCrate;
    return true;
  }
  if (text == "ground_weapon") {
    out = ScenarioPropKind::GroundWeapon;
    return true;
  }
  if (text == "hazard_pocket") {
    out = ScenarioPropKind::HazardPocket;
    return true;
  }
  if (text == "bot_spawn") {
    out = ScenarioPropKind::BotSpawn;
    return true;
  }
  if (text == "safe_zone_anchor") {
    out = ScenarioPropKind::SafeZoneAnchor;
    return true;
  }
  if (text == "interactive_door") {
    out = ScenarioPropKind::InteractiveDoor;
    return true;
  }
  if (text == "security_camera") {
    out = ScenarioPropKind::SecurityCamera;
    return true;
  }
  if (text == "auto_turret") {
    out = ScenarioPropKind::AutoTurret;
    return true;
  }
  if (text == "airdrop_pad") {
    out = ScenarioPropKind::AirdropPad;
    return true;
  }
  if (text == "tactical_window") {
    out = ScenarioPropKind::TacticalWindow;
    return true;
  }
  if (text == "ladder") {
    out = ScenarioPropKind::Ladder;
    return true;
  }
  if (text == "zipline") {
    out = ScenarioPropKind::Zipline;
    return true;
  }
  if (text == "mob_lair") {
    out = ScenarioPropKind::MobLair;
    return true;
  }
  if (text == "mob_phantom") {
    out = ScenarioPropKind::MobPhantom;
    return true;
  }
  if (text == "mob_kinetic_psy") {
    out = ScenarioPropKind::MobKineticPsy;
    return true;
  }
  if (text == "mob_heavy_boss") {
    out = ScenarioPropKind::MobHeavyBoss;
    return true;
  }
  if (text == "biome_anchor") {
    out = ScenarioPropKind::BiomeAnchor;
    return true;
  }
  if (text == "emp_transformer") {
    out = ScenarioPropKind::EmpTransformer;
    return true;
  }
  if (text == "arcane_portal") {
    out = ScenarioPropKind::ArcanePortal;
    return true;
  }
  if (text == "rift_boss_lair") {
    out = ScenarioPropKind::RiftBossLair;
    return true;
  }
  if (text == "wildlife_prey_zone") {
    out = ScenarioPropKind::WildlifePreyZone;
    return true;
  }
  if (text == "wildlife_predator_den") {
    out = ScenarioPropKind::WildlifePredatorDen;
    return true;
  }
  return false;
}

[[nodiscard]] double snapToGrid(double value, double step) noexcept {
  if (!std::isfinite(value)) {
    return 0.0;
  }
  const double snapped = std::round(value / step) * step;
  return snapped == 0.0 ? 0.0 : snapped;
}

[[nodiscard]] double wrapYaw(double yaw_rad) noexcept {
  if (!std::isfinite(yaw_rad)) {
    return 0.0;
  }
  const double wrapped = std::remainder(yaw_rad, kTwoPi);
  return wrapped == 0.0 ? 0.0 : wrapped;
}

[[nodiscard]] std::string formatDouble(double value) {
  if (!std::isfinite(value) || value == 0.0) {
    return "0";
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.15g", value);
  char* end_ptr = nullptr;
  const double parsed = std::strtod(buf, &end_ptr);
  if (end_ptr != nullptr && *end_ptr == '\0' && parsed == value) {
    return std::string(buf);
  }
  std::snprintf(buf, sizeof(buf), "%.17g", value);
  return std::string(buf);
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
  std::vector<std::pair<std::string, JsonValue>> obj_val;
};

class JsonParser {
 public:
  explicit JsonParser(const std::string& src) : src_(src) {}

  [[nodiscard]] bool parse(JsonValue& out, std::string& err) {
    // Tolerate a UTF-8 byte-order mark emitted by clipboard / localStorage tools.
    if (src_.size() >= 3u && static_cast<unsigned char>(src_[0]) == 0xEFu &&
        static_cast<unsigned char>(src_[1]) == 0xBBu &&
        static_cast<unsigned char>(src_[2]) == 0xBFu) {
      pos_ = 3u;
    }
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
      bool replaced = false;
      for (auto& entry : out.obj_val) {
        if (entry.first == key) {
          entry.second = std::move(val);
          replaced = true;
          break;
        }
      }
      if (!replaced) {
        out.obj_val.emplace_back(std::move(key), std::move(val));
      }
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
  for (const auto& entry : obj.obj_val) {
    if (entry.first == key) {
      return &entry.second;
    }
  }
  return nullptr;
}

/**
 * Reads a scenario prop kind: either a symbolic key (for example `auto_turret`) or
 * an integer enum value in the closed range `0..23` (brush payloads).
 */
[[nodiscard]] bool readScenarioPropKindField(const JsonValue& obj,
                                             ScenarioPropKind& out,
                                             const std::string& ctx,
                                             std::string& why) {
  const JsonValue* v = findField(obj, "kind");
  if (v == nullptr) {
    why = ctx + ": missing required field 'kind'";
    return false;
  }
  if (v->type == JsonValue::Type::String) {
    if (parseScenarioPropKind(v->str_val, out)) {
      return true;
    }
    why = ctx + ": unknown scenario prop kind '" + v->str_val + "'";
    return false;
  }
  if (v->type == JsonValue::Type::Number && std::isfinite(v->num_val)) {
    const double d = v->num_val;
    if (std::floor(d) == d && d >= 0.0 &&
        d <= static_cast<double>(kScenarioPropKindMaxIndex)) {
      out = static_cast<ScenarioPropKind>(static_cast<std::uint8_t>(d));
      return true;
    }
    why = ctx + ": numeric field 'kind' is out of range [0, " +
          std::to_string(kScenarioPropKindMaxIndex) + "]";
    return false;
  }
  why = ctx + ": field 'kind' must be a prop name string or an integer in [0, " +
        std::to_string(kScenarioPropKindMaxIndex) + "]";
  return false;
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

}  // namespace

void GunsmithInspectState::dragRotate(double dx_rad, double dy_rad) noexcept {
  if (!std::isfinite(dx_rad) || !std::isfinite(dy_rad)) {
    return;
  }
  const double next_yaw = std::remainder(orbit_yaw_rad + dx_rad, kTwoPi);
  orbit_yaw_rad = next_yaw == 0.0 ? 0.0 : next_yaw;
  orbit_pitch_rad =
      std::clamp(orbit_pitch_rad + dy_rad, -kMaxOrbitPitchRad, kMaxOrbitPitchRad);
}

GunsmithStatBars evaluateGunsmithStats(
    const weapons::WeaponSpec& base_spec,
    const std::vector<AttachmentKind>& attachments) noexcept {
  WeaponLoadoutModifiers mods{};
  const weapons::WeaponSpec spec = applyAttachments(base_spec, attachments, &mods);

  GunsmithStatBars bars{};

  const double pellets = std::max(1.0, static_cast<double>(spec.pellet_count));
  const double total_damage = std::max(0.0, spec.base_damage) * pellets;
  bars.damage_norm = std::clamp(total_damage / 145.0, 0.08, 1.0);

  bars.rpm_norm = std::clamp(std::max(0.0, spec.rpm) / 950.0, 0.05, 1.0);

  bool has_scope = false;
  bool has_reddot = false;
  bool has_laser = false;
  bool has_grip = false;
  for (const AttachmentKind att : attachments) {
    switch (att) {
      case AttachmentKind::Scope4x:
        has_scope = true;
        break;
      case AttachmentKind::RedDotOptic:
        has_reddot = true;
        break;
      case AttachmentKind::LaserSight:
        has_laser = true;
        break;
      case AttachmentKind::VerticalGrip:
        has_grip = true;
        break;
      case AttachmentKind::Suppressor:
      case AttachmentKind::ExtendedMag:
      case AttachmentKind::None:
      default:
        break;
    }
  }

  double accuracy = 1.0 - (spec.spread_ads_base_rad / 0.020);
  if (has_scope) {
    accuracy += 0.06;
  }
  if (has_reddot) {
    accuracy += 0.03;
  }
  if (has_laser) {
    accuracy += 0.02;
  }
  bars.accuracy_norm = std::clamp(accuracy, 0.10, 1.0);

  double control = 1.0 - (spec.recoil_pitch_rad / 0.045);
  if (has_grip) {
    control += 0.05;
  }
  bars.control_norm = std::clamp(control, 0.10, 1.0);

  bars.stealth_norm = mods.suppressed ? 0.92 : 0.22;
  bars.mag_capacity = spec.mag_capacity;

  return bars;
}

std::string cycleGunsmithHardpoint(int hardpoint_slot,
                                   std::vector<AttachmentKind>& attachments) {
  switch (hardpoint_slot) {
    case 0:  // MUZZLE
      if (containsAttachment(attachments, AttachmentKind::Suppressor)) {
        removeAllAttachments(attachments, AttachmentKind::Suppressor);
        return "MUZZLE: STOCK";
      }
      addAttachmentUnique(attachments, AttachmentKind::Suppressor);
      return "MUZZLE: SUPPRESSOR ON";

    case 1: {  // OPTIC
      const bool had_reddot = containsAttachment(attachments, AttachmentKind::RedDotOptic);
      const bool had_scope = containsAttachment(attachments, AttachmentKind::Scope4x);
      removeAllAttachments(attachments, AttachmentKind::RedDotOptic);
      removeAllAttachments(attachments, AttachmentKind::Scope4x);
      if (had_reddot) {
        addAttachmentUnique(attachments, AttachmentKind::Scope4x);
        return "OPTIC: 4X SCOPE";
      }
      if (had_scope) {
        return "OPTIC: IRON SIGHTS";
      }
      addAttachmentUnique(attachments, AttachmentKind::RedDotOptic);
      return "OPTIC: RED DOT";
    }

    case 2:  // UNDERBARREL
      if (containsAttachment(attachments, AttachmentKind::VerticalGrip)) {
        removeAllAttachments(attachments, AttachmentKind::VerticalGrip);
        return "UNDERBARREL: STOCK";
      }
      addAttachmentUnique(attachments, AttachmentKind::VerticalGrip);
      return "UNDERBARREL: VERTICAL GRIP ON";

    case 3:  // MAGAZINE
      if (containsAttachment(attachments, AttachmentKind::ExtendedMag)) {
        removeAllAttachments(attachments, AttachmentKind::ExtendedMag);
        return "MAGAZINE: STANDARD MAG";
      }
      addAttachmentUnique(attachments, AttachmentKind::ExtendedMag);
      return "MAGAZINE: EXTENDED MAG ON";

    case 4:  // RAIL LASER
      if (containsAttachment(attachments, AttachmentKind::LaserSight)) {
        removeAllAttachments(attachments, AttachmentKind::LaserSight);
        return "RAIL: LASER SIGHT OFF";
      }
      addAttachmentUnique(attachments, AttachmentKind::LaserSight);
      return "RAIL: LASER SIGHT ON";

    default:
      return "INVALID SLOT";
  }
}

const char* scenarioPropKindName(ScenarioPropKind kind) noexcept {
  switch (kind) {
    case ScenarioPropKind::ExplosiveBarrel:
      return "EXPLOSIVE BARREL";
    case ScenarioPropKind::VaultFence:
      return "VAULT FENCE";
    case ScenarioPropKind::SupplyCrate:
      return "SUPPLY CRATE";
    case ScenarioPropKind::GroundWeapon:
      return "GROUND WEAPON";
    case ScenarioPropKind::HazardPocket:
      return "HAZARD POCKET";
    case ScenarioPropKind::BotSpawn:
      return "BOT SPAWN";
    case ScenarioPropKind::SafeZoneAnchor:
      return "SAFE ZONE";
    case ScenarioPropKind::InteractiveDoor:
      return "SECURITY DOOR";
    case ScenarioPropKind::SecurityCamera:
      return "SECURITY CAMERA";
    case ScenarioPropKind::AutoTurret:
      return "AUTO TURRET";
    case ScenarioPropKind::AirdropPad:
      return "AIRDROP PAD";
    case ScenarioPropKind::TacticalWindow:
      return "WINDOW COVER";
    case ScenarioPropKind::Ladder:
      return "LADDER";
    case ScenarioPropKind::Zipline:
      return "ZIPLINE";
    case ScenarioPropKind::MobLair:
      return "MOB LAIR";
    case ScenarioPropKind::MobPhantom:
      return "MOB PHANTOM";
    case ScenarioPropKind::MobKineticPsy:
      return "MOB KINETIC/PSY";
    case ScenarioPropKind::MobHeavyBoss:
      return "MOB BEHEMOTH";
    case ScenarioPropKind::BiomeAnchor:
      return "BIOME ANCHOR";
    case ScenarioPropKind::EmpTransformer:
      return "EMP TRANSFORMER";
    case ScenarioPropKind::ArcanePortal:
      return "ARCANE PORTAL";
    case ScenarioPropKind::RiftBossLair:
      return "RIFT BOSS LAIR";
    case ScenarioPropKind::WildlifePreyZone:
      return "WILDLIFE PREY ZONE";
    case ScenarioPropKind::WildlifePredatorDen:
      return "PREDATOR DEN";
  }
  return "UNKNOWN PROP";
}

void ScenarioMapEditor::clear() {
  objects_.clear();
  next_id_ = 1;
}

void ScenarioMapEditor::cycleBrush() noexcept {
  const std::uint8_t next = static_cast<std::uint8_t>(
      (static_cast<std::uint8_t>(active_brush_) + 1u) % kScenarioPropKindCount);
  active_brush_ = static_cast<ScenarioPropKind>(next);
}

PlacedScenarioObject ScenarioMapEditor::placeAt(ScenarioPropKind kind,
                                                const Vec3& world_pos,
                                                double yaw_rad,
                                                std::uint16_t subtype,
                                                std::string label) {
  PlacedScenarioObject obj{};
  obj.object_id = next_id_;
  if (next_id_ < std::numeric_limits<std::uint32_t>::max()) {
    ++next_id_;
  }
  obj.kind = kind;
  obj.position = {
      snapToGrid(world_pos.x, kGridSnapXZ),
      snapToGrid(world_pos.y, kGridSnapY),
      snapToGrid(world_pos.z, kGridSnapXZ),
  };
  obj.yaw_rad = wrapYaw(yaw_rad);
  obj.subtype = subtype;
  obj.label = std::move(label);
  objects_.push_back(obj);
  return obj;
}

bool ScenarioMapEditor::undoLast(PlacedScenarioObject* out_removed) {
  if (objects_.empty()) {
    return false;
  }
  if (out_removed != nullptr) {
    *out_removed = objects_.back();
  }
  objects_.pop_back();
  return true;
}

std::string ScenarioMapEditor::toJson(const std::string& map_name) const {
  std::ostringstream os;
  os << "{\n";
  os << "  \"version\": 1,\n";
  os << "  \"map_name\": " << escapeJsonString(map_name) << ",\n";
  os << "  \"objects\": [";
  if (!objects_.empty()) {
    os << "\n";
  }
  for (std::size_t i = 0; i < objects_.size(); ++i) {
    const PlacedScenarioObject& obj = objects_[i];
    os << "    {\n";
    os << "      \"id\": " << obj.object_id << ",\n";
    os << "      \"kind\": " << escapeJsonString(scenarioPropKindKey(obj.kind)) << ",\n";
    os << "      \"x\": " << formatDouble(obj.position.x) << ",\n";
    os << "      \"y\": " << formatDouble(obj.position.y) << ",\n";
    os << "      \"z\": " << formatDouble(obj.position.z) << ",\n";
    os << "      \"yaw\": " << formatDouble(obj.yaw_rad) << ",\n";
    os << "      \"subtype\": " << obj.subtype << ",\n";
    os << "      \"label\": " << escapeJsonString(obj.label) << "\n";
    os << "    }";
    if (i + 1u < objects_.size()) {
      os << ",";
    }
    os << "\n";
  }
  if (!objects_.empty()) {
    os << "  ";
  }
  os << "]\n";
  os << "}\n";
  return os.str();
}

std::string ScenarioMapEditor::exportCompactJson(const std::string& map_name) const {
  // Single-line deterministic payload: no embedded newlines, so it survives
  // clipboard copies, `localStorage.setItem`, URL hash sharing and chat embeds.
  std::ostringstream os;
  os << "{\"version\":1";
  os << ",\"map_name\":" << escapeJsonString(map_name);
  os << ",\"objects\":[";
  for (std::size_t i = 0; i < objects_.size(); ++i) {
    const PlacedScenarioObject& obj = objects_[i];
    if (i != 0u) {
      os << ",";
    }
    os << "{\"id\":" << obj.object_id;
    os << ",\"kind\":" << escapeJsonString(scenarioPropKindKey(obj.kind));
    os << ",\"x\":" << formatDouble(obj.position.x);
    os << ",\"y\":" << formatDouble(obj.position.y);
    os << ",\"z\":" << formatDouble(obj.position.z);
    os << ",\"yaw\":" << formatDouble(obj.yaw_rad);
    os << ",\"subtype\":" << obj.subtype;
    os << ",\"label\":" << escapeJsonString(obj.label);
    os << "}";
  }
  os << "]}";
  return os.str();
}

bool ScenarioMapEditor::importScenarioJson(const std::string& json_text,
                                          std::size_t* out_loaded_count,
                                          std::string* why) {
  if (out_loaded_count != nullptr) {
    *out_loaded_count = 0u;
  }
  std::string local_why;
  if (!fromJson(json_text, &local_why)) {
    if (why != nullptr) {
      *why = local_why.empty() ? std::string("invalid scenario JSON") : local_why;
    }
    return false;
  }
  if (out_loaded_count != nullptr) {
    *out_loaded_count = objects_.size();
  }
  if (why != nullptr) {
    why->clear();
  }
  return true;
}

bool ScenarioMapEditor::fromJson(const std::string& json_text, std::string* why) {
  std::string local_why;
  JsonValue root{};
  JsonParser parser(json_text);
  if (!parser.parse(root, local_why)) {
    if (why != nullptr) {
      *why = local_why;
    }
    return false;
  }
  if (root.type != JsonValue::Type::Object) {
    if (why != nullptr) {
      *why = "root JSON value must be an object";
    }
    return false;
  }

  long long version = 1;
  if (!readIntField(root, "version", 0, 1000000, version, false, "root", local_why)) {
    if (why != nullptr) {
      *why = local_why;
    }
    return false;
  }
  if (version != 1) {
    if (why != nullptr) {
      *why = "unsupported scenario version: expected 1";
    }
    return false;
  }

  std::string map_name;
  if (!readStringField(root, "map_name", map_name, false, "root", local_why)) {
    if (why != nullptr) {
      *why = local_why;
    }
    return false;
  }

  const JsonValue* objects_val = findField(root, "objects");
  if (objects_val == nullptr) {
    if (why != nullptr) {
      *why = "root: missing required field 'objects'";
    }
    return false;
  }
  if (objects_val->type != JsonValue::Type::Array) {
    if (why != nullptr) {
      *why = "root: field 'objects' must be an array";
    }
    return false;
  }

  std::vector<PlacedScenarioObject> parsed;
  parsed.reserve(objects_val->arr_val.size());
  std::uint32_t max_id = 0;

  for (std::size_t i = 0; i < objects_val->arr_val.size(); ++i) {
    const JsonValue& item = objects_val->arr_val[i];
    const std::string ctx = "objects[" + std::to_string(i) + "]";
    if (item.type != JsonValue::Type::Object) {
      if (why != nullptr) {
        *why = ctx + ": must be an object";
      }
      return false;
    }

    long long id_val = 0;
    double x_val = 0.0;
    double y_val = 0.0;
    double z_val = 0.0;
    double yaw_val = 0.0;
    long long subtype_val = 0;
    std::string label_text;

    if (!readIntField(item, "id", 1, static_cast<long long>(std::numeric_limits<std::uint32_t>::max()),
                      id_val, true, ctx, local_why) ||
        !readDoubleField(item, "x", x_val, true, ctx, local_why) ||
        !readDoubleField(item, "y", y_val, true, ctx, local_why) ||
        !readDoubleField(item, "z", z_val, true, ctx, local_why) ||
        !readDoubleField(item, "yaw", yaw_val, false, ctx, local_why) ||
        !readIntField(item, "subtype", 0, static_cast<long long>(std::numeric_limits<std::uint16_t>::max()),
                      subtype_val, false, ctx, local_why) ||
        !readStringField(item, "label", label_text, false, ctx, local_why)) {
      if (why != nullptr) {
        *why = local_why;
      }
      return false;
    }

    ScenarioPropKind kind = ScenarioPropKind::ExplosiveBarrel;
    if (!readScenarioPropKindField(item, kind, ctx, local_why)) {
      if (why != nullptr) {
        *why = local_why;
      }
      return false;
    }

    PlacedScenarioObject obj{};
    obj.object_id = static_cast<std::uint32_t>(id_val);
    obj.kind = kind;
    obj.position = {x_val, y_val, z_val};
    obj.yaw_rad = yaw_val;
    obj.subtype = static_cast<std::uint16_t>(subtype_val);
    obj.label = std::move(label_text);

    if (obj.object_id > max_id) {
      max_id = obj.object_id;
    }
    parsed.push_back(std::move(obj));
  }

  objects_ = std::move(parsed);
  if (max_id == 0) {
    next_id_ = 1;
  } else if (max_id < std::numeric_limits<std::uint32_t>::max()) {
    next_id_ = max_id + 1u;
  } else {
    next_id_ = std::numeric_limits<std::uint32_t>::max();
  }
  return true;
}

}  // namespace shooter::gameplay
