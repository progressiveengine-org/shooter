// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/hideout_craft_market.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {
namespace {

// --- Progression curve -----------------------------------------------------
constexpr std::uint32_t kLevelBaseXp = 250u;
constexpr std::uint32_t kLevelXpStep = 180u;
constexpr std::uint32_t kUpgradeXpReward = 120u;
constexpr std::uint32_t kCraftXpReward = 45u;

// --- Hideout upgrade cost ladder (index == current module level) ----------
struct ModuleCostRow {
  std::uint32_t credits;
  std::uint32_t scrap;
  std::uint32_t elec;
};

constexpr ModuleCostRow kModuleCosts[3] = {
    {250u, 3u, 1u},  // level 0 -> 1
    {500u, 5u, 2u},  // level 1 -> 2
    {900u, 8u, 4u},  // level 2 -> 3
};

// --- Salvage conversion ----------------------------------------------------
constexpr std::uint32_t kSalvageCreditsPerScrap = 75u;
constexpr std::uint32_t kSalvageElecThreshold = 160u;
constexpr std::uint32_t kSalvageCreditsPerElec = 180u;
constexpr std::uint32_t kGeneratorSalvagePercentPerLevel = 25u;

// --- Dynamic Flea Market demand wave --------------------------------------
constexpr double kMarketDemandCenter = 1.10;
constexpr double kMarketPrimaryAmplitude = 0.30;
constexpr double kMarketSecondaryAmplitude = 0.10;
constexpr double kMarketPrimaryOmega = 0.40;
constexpr double kMarketSecondaryOmega = 0.13;
constexpr double kMarketPhaseStep = 1.05;
constexpr double kMarketDemandMin = 0.70;
constexpr double kMarketDemandMax = 1.55;
constexpr double kMarketBuyDemandNudge = 0.08;

// --- Part resale rates -----------------------------------------------------
constexpr std::uint32_t kScrapResalePrice = 35u;
constexpr std::uint32_t kElecResalePrice = 85u;

// --- Profile JSON ----------------------------------------------------------
constexpr std::uint32_t kProfileJsonVersion = 1u;
constexpr std::size_t kHideoutLevelCount = 5u;
constexpr long long kMaxProfileLevel = 1000000;
constexpr double kMaxProfileMetric = 1000000.0;

std::uint32_t clampToU32(std::uint64_t value) noexcept {
  const std::uint64_t limit = std::numeric_limits<std::uint32_t>::max();
  return static_cast<std::uint32_t>(value > limit ? limit : value);
}

std::uint32_t addCreditsClamped(std::uint32_t current, std::uint32_t delta) noexcept {
  return clampToU32(static_cast<std::uint64_t>(current) + static_cast<std::uint64_t>(delta));
}

HideoutModuleState* findModule(std::array<HideoutModuleState, kHideoutLevelCount>& mods,
                               HideoutModuleKind kind) noexcept {
  for (HideoutModuleState& mod : mods) {
    if (mod.kind == kind) {
      return &mod;
    }
  }
  return nullptr;
}

const HideoutModuleState* findModule(const std::array<HideoutModuleState, kHideoutLevelCount>& mods,
                                     HideoutModuleKind kind) noexcept {
  for (const HideoutModuleState& mod : mods) {
    if (mod.kind == kind) {
      return &mod;
    }
  }
  return nullptr;
}

std::uint8_t moduleLevel(const std::array<HideoutModuleState, kHideoutLevelCount>& mods,
                         HideoutModuleKind kind) noexcept {
  const HideoutModuleState* mod = findModule(mods, kind);
  return mod == nullptr ? std::uint8_t{0} : mod->level;
}

std::string moduleBonusSummary(HideoutModuleKind kind, std::uint8_t level) {
  char buf[96];
  switch (kind) {
    case HideoutModuleKind::Workbench:
      switch (level) {
        case 1u:
          return "-12% REPAIR COST";
        case 2u:
          return "-12% REPAIR / TIER-2 CRAFTING";
        case 3u:
          return "-35% REPAIR / TIER-2 CRAFTING";
        default:
          return "OFFLINE - NO REPAIR DISCOUNT";
      }
    case HideoutModuleKind::MedStation:
      std::snprintf(buf, sizeof(buf), "+%u%% HEAL SPEED",
                    static_cast<unsigned>(15u * static_cast<unsigned>(level)));
      return level == 0u ? std::string("OFFLINE - NO HEAL BONUS") : std::string(buf);
    case HideoutModuleKind::Generator:
      std::snprintf(buf, sizeof(buf), "POWERS WORKBENCH / +%u%% SALVAGE",
                    static_cast<unsigned>(kGeneratorSalvagePercentPerLevel * level));
      return level == 0u ? std::string("NO POWER - SALVAGE YIELD NORMAL") : std::string(buf);
    case HideoutModuleKind::StashVault:
      std::snprintf(buf, sizeof(buf), "+%u STASH SLOTS", static_cast<unsigned>(4u * level));
      return std::string(buf);
    case HideoutModuleKind::ShootingRange:
      std::snprintf(buf, sizeof(buf), "-%u%% WEAPON RECOIL",
                    static_cast<unsigned>(5u * level));
      return level == 0u ? std::string("OFFLINE - NO RECOIL BONUS") : std::string(buf);
  }
  return std::string("UNKNOWN MODULE");
}

std::vector<CraftRecipe> makeRecipes() {
  std::vector<CraftRecipe> out;
  out.reserve(12u);

  CraftRecipe recipe{};
  recipe.recipe_id = 1u;
  recipe.output_kind = CraftOutputKind::AmmoAp;
  recipe.label = "CRAFT AP AMMO x30";
  recipe.icon_key = "ammo_box";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 0u;
  recipe.credits_fee = 30u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 30u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 2u;
  recipe.output_kind = CraftOutputKind::AmmoTracer;
  recipe.label = "CRAFT TRACER AMMO x30";
  recipe.icon_key = "ammo_box";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 35u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 30u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 3u;
  recipe.output_kind = CraftOutputKind::GasMaskFilter;
  recipe.label = "CRAFT GAS MASK FILTER";
  recipe.icon_key = "old_gas_mask";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 40u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 4u;
  recipe.output_kind = CraftOutputKind::Medkit;
  recipe.label = "CRAFT FIELD MEDKIT";
  recipe.icon_key = "medical_box";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 0u;
  recipe.credits_fee = 45u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 5u;
  recipe.output_kind = CraftOutputKind::TripwireMine;
  recipe.label = "CRAFT TRIPWIRE MINE";
  recipe.icon_key = "barrel_explosive";
  recipe.scrap_cost = 3u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 60u;
  recipe.min_workbench_level = 1u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 6u;
  recipe.output_kind = CraftOutputKind::RemoteC4;
  recipe.label = "CRAFT REMOTE C4 CHARGE";
  recipe.icon_key = "grenade_launcher_40mm";
  recipe.scrap_cost = 4u;
  recipe.electronics_cost = 2u;
  recipe.credits_fee = 95u;
  recipe.min_workbench_level = 1u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 7u;
  recipe.output_kind = CraftOutputKind::PsyBlocker;
  recipe.label = "PSY-BLOCKER INJECTOR";
  recipe.icon_key = "medkit";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 45u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 8u;
  recipe.output_kind = CraftOutputKind::AntiShock;
  recipe.label = "ANTI-SHOCK GROUNDING PATCH";
  recipe.icon_key = "armor_plate";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 45u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 9u;
  recipe.output_kind = CraftOutputKind::EliteApRounds;
  recipe.label = "ELITE AP-TUNGSTEN PACK (x30)";
  recipe.icon_key = "ammo_box";
  recipe.scrap_cost = 3u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 60u;
  recipe.min_workbench_level = 1u;
  recipe.output_qty = 30u;
  out.push_back(recipe);

  // Step 18: three field-crafting recipes that turn a forest hunt into
  // consumables, so the hunting loop pays for itself from the first raid. All
  // three sit at Tier 0 / Tier 1 with tiny part costs on purpose.
  recipe = CraftRecipe{};
  recipe.recipe_id = 10u;
  recipe.output_kind = CraftOutputKind::HuntingRation;
  recipe.label = "CRAFT VENISON FIELD RATION";
  recipe.icon_key = "medical_box";
  recipe.scrap_cost = 1u;
  recipe.electronics_cost = 0u;
  recipe.credits_fee = 20u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 11u;
  recipe.output_kind = CraftOutputKind::GhillieWrap;
  recipe.label = "CRAFT GHILLIE STEALTH WRAP";
  recipe.icon_key = "suppressor";
  recipe.scrap_cost = 2u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 45u;
  recipe.min_workbench_level = 1u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  recipe = CraftRecipe{};
  recipe.recipe_id = 12u;
  recipe.output_kind = CraftOutputKind::VenomAntidote;
  recipe.label = "CRAFT VENOM ANTIDOTE";
  recipe.icon_key = "medkit";
  recipe.scrap_cost = 1u;
  recipe.electronics_cost = 1u;
  recipe.credits_fee = 30u;
  recipe.min_workbench_level = 0u;
  recipe.output_qty = 1u;
  out.push_back(recipe);

  return out;
}

std::vector<MarketListing> makeMarket() {
  std::vector<MarketListing> out;
  out.reserve(8u);

  MarketListing listing{};
  listing.listing_id = 1u;
  listing.item_name = "AP AMMO x30";
  listing.icon_key = "ammo_box";
  listing.seller_clan = "[TRADER]";
  listing.base_price = 180u;
  listing.current_price = 180u;
  listing.demand_index = 1.0;
  listing.stock = 6u;
  listing.kind = CraftOutputKind::AmmoAp;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 2u;
  listing.item_name = "GAS MASK FILTER";
  listing.icon_key = "old_gas_mask";
  listing.seller_clan = "[WARDEN]";
  listing.base_price = 240u;
  listing.current_price = 240u;
  listing.demand_index = 1.0;
  listing.stock = 4u;
  listing.kind = CraftOutputKind::GasMaskFilter;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 3u;
  listing.item_name = "FIELD MEDKIT";
  listing.icon_key = "medical_box";
  listing.seller_clan = "[WARDEN]";
  listing.base_price = 320u;
  listing.current_price = 320u;
  listing.demand_index = 1.0;
  listing.stock = 3u;
  listing.kind = CraftOutputKind::Medkit;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 4u;
  listing.item_name = "TRIPWIRE MINE";
  listing.icon_key = "barrel_explosive";
  listing.seller_clan = "[SIGNAL]";
  listing.base_price = 410u;
  listing.current_price = 410u;
  listing.demand_index = 1.0;
  listing.stock = 2u;
  listing.kind = CraftOutputKind::TripwireMine;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 5u;
  listing.item_name = "REMOTE C4 CHARGE";
  listing.icon_key = "grenade_launcher_40mm";
  listing.seller_clan = "[SIGNAL]";
  listing.base_price = 560u;
  listing.current_price = 560u;
  listing.demand_index = 1.0;
  listing.stock = 2u;
  listing.kind = CraftOutputKind::RemoteC4;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 6u;
  listing.item_name = "TRACER AMMO x30";
  listing.icon_key = "ammo_box";
  listing.seller_clan = "[TRADER]";
  listing.base_price = 165u;
  listing.current_price = 165u;
  listing.demand_index = 1.0;
  listing.stock = 6u;
  listing.kind = CraftOutputKind::AmmoTracer;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 7u;
  listing.item_name = "PSY-BLOCKER INJECTOR";
  listing.icon_key = "medkit";
  listing.seller_clan = "[WARDEN]";
  listing.base_price = 380u;
  listing.current_price = 380u;
  listing.demand_index = 1.0;
  listing.stock = 3u;
  listing.kind = CraftOutputKind::PsyBlocker;
  out.push_back(listing);

  listing = MarketListing{};
  listing.listing_id = 8u;
  listing.item_name = "ANTI-SHOCK GROUNDING PATCH";
  listing.icon_key = "armor_plate";
  listing.seller_clan = "[WARDEN]";
  listing.base_price = 360u;
  listing.current_price = 360u;
  listing.demand_index = 1.0;
  listing.stock = 3u;
  listing.kind = CraftOutputKind::AntiShock;
  out.push_back(listing);

  return out;
}

void writeLog(std::string* out_log, std::string text) {
  if (out_log != nullptr) {
    *out_log = std::move(text);
  }
}

// ---------------------------------------------------------------------------
// Compact JSON helpers (single line, deterministic, strictly validated).
// ---------------------------------------------------------------------------

[[nodiscard]] std::string formatJsonDouble(double value) {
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

[[nodiscard]] std::string escapeJsonString(const std::string& text) {
  std::string out;
  out.reserve(text.size() + 2u);
  out.push_back('"');
  for (const unsigned char c : text) {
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
          out.push_back(kHex[(c >> 4u) & 0x0Fu]);
          out.push_back(kHex[c & 0x0Fu]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

struct JsonField {
  enum class Kind : std::uint8_t { Number, String, IntegerArray };

  Kind kind = Kind::Number;
  std::string text;  // decoded string value or raw numeric token
  std::array<long long, kHideoutLevelCount> ints{};
  std::size_t int_count = 0;
};

void skipJsonSpace(const std::string& text, std::size_t& pos) noexcept {
  while (pos < text.size()) {
    const char c = text[pos];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      ++pos;
      continue;
    }
    break;
  }
}

bool parseJsonString(const std::string& text, std::size_t& pos, std::string& out) {
  if (pos >= text.size() || text[pos] != '"') {
    return false;
  }
  ++pos;
  out.clear();
  while (pos < text.size()) {
    const char c = text[pos];
    ++pos;
    if (c == '"') {
      return true;
    }
    if (static_cast<unsigned char>(c) < 0x20u) {
      return false;
    }
    if (c != '\\') {
      out.push_back(c);
      continue;
    }
    if (pos >= text.size()) {
      return false;
    }
    const char esc = text[pos];
    ++pos;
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
        if (pos + 4u > text.size()) {
          return false;
        }
        unsigned code = 0u;
        for (std::size_t k = 0; k < 4u; ++k) {
          const char h = text[pos + k];
          unsigned digit = 0u;
          if (h >= '0' && h <= '9') {
            digit = static_cast<unsigned>(h - '0');
          } else if (h >= 'a' && h <= 'f') {
            digit = static_cast<unsigned>(h - 'a') + 10u;
          } else if (h >= 'A' && h <= 'F') {
            digit = static_cast<unsigned>(h - 'A') + 10u;
          } else {
            return false;
          }
          code = code * 16u + digit;
        }
        pos += 4u;
        if (code < 0x80u) {
          out.push_back(static_cast<char>(code));
        } else if (code < 0x800u) {
          out.push_back(static_cast<char>(0xC0u | (code >> 6u)));
          out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        } else {
          out.push_back(static_cast<char>(0xE0u | (code >> 12u)));
          out.push_back(static_cast<char>(0x80u | ((code >> 6u) & 0x3Fu)));
          out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
        }
        break;
      }
      default:
        return false;
    }
  }
  return false;
}

bool parseJsonNumberToken(const std::string& text, std::size_t& pos, std::string& out) {
  const std::size_t start = pos;
  if (pos < text.size() && (text[pos] == '-' || text[pos] == '+')) {
    ++pos;
  }
  bool seen_digit = false;
  while (pos < text.size()) {
    const char c = text[pos];
    const bool is_digit = c >= '0' && c <= '9';
    if (is_digit) {
      seen_digit = true;
      ++pos;
      continue;
    }
    if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
      ++pos;
      continue;
    }
    break;
  }
  if (!seen_digit || pos == start) {
    return false;
  }
  out = text.substr(start, pos - start);
  return true;
}

bool parseStrictLongLong(const std::string& token, long long& out) noexcept {
  if (token.empty()) {
    return false;
  }
  char* end_ptr = nullptr;
  const long long value = std::strtoll(token.c_str(), &end_ptr, 10);
  if (end_ptr == nullptr || *end_ptr != '\0') {
    return false;
  }
  out = value;
  return true;
}

bool parseStrictDouble(const std::string& token, double& out) noexcept {
  if (token.empty()) {
    return false;
  }
  char* end_ptr = nullptr;
  const double value = std::strtod(token.c_str(), &end_ptr);
  if (end_ptr == nullptr || *end_ptr != '\0' || !std::isfinite(value)) {
    return false;
  }
  out = value;
  return true;
}

bool parseFlatJsonObject(const std::string& text,
                         std::vector<std::pair<std::string, JsonField>>& out) {
  std::size_t pos = 0u;
  skipJsonSpace(text, pos);
  if (pos >= text.size() || text[pos] != '{') {
    return false;
  }
  ++pos;
  skipJsonSpace(text, pos);
  if (pos < text.size() && text[pos] == '}') {
    ++pos;
    skipJsonSpace(text, pos);
    return pos == text.size();
  }
  while (true) {
    skipJsonSpace(text, pos);
    std::string key;
    if (!parseJsonString(text, pos, key)) {
      return false;
    }
    skipJsonSpace(text, pos);
    if (pos >= text.size() || text[pos] != ':') {
      return false;
    }
    ++pos;
    skipJsonSpace(text, pos);

    JsonField field{};
    if (pos < text.size() && text[pos] == '"') {
      field.kind = JsonField::Kind::String;
      if (!parseJsonString(text, pos, field.text)) {
        return false;
      }
    } else if (pos < text.size() && text[pos] == '[') {
      field.kind = JsonField::Kind::IntegerArray;
      ++pos;
      skipJsonSpace(text, pos);
      if (pos >= text.size()) {
        return false;
      }
      if (text[pos] == ']') {
        ++pos;
      } else {
        while (true) {
          skipJsonSpace(text, pos);
          std::string token;
          if (!parseJsonNumberToken(text, pos, token)) {
            return false;
          }
          long long value = 0;
          if (!parseStrictLongLong(token, value)) {
            return false;
          }
          if (field.int_count >= field.ints.size()) {
            return false;
          }
          field.ints[field.int_count] = value;
          ++field.int_count;
          skipJsonSpace(text, pos);
          if (pos >= text.size()) {
            return false;
          }
          if (text[pos] == ',') {
            ++pos;
            continue;
          }
          if (text[pos] == ']') {
            ++pos;
            break;
          }
          return false;
        }
      }
    } else {
      field.kind = JsonField::Kind::Number;
      if (!parseJsonNumberToken(text, pos, field.text)) {
        return false;
      }
    }

    out.emplace_back(std::move(key), std::move(field));
    skipJsonSpace(text, pos);
    if (pos >= text.size()) {
      return false;
    }
    if (text[pos] == ',') {
      ++pos;
      continue;
    }
    if (text[pos] == '}') {
      ++pos;
      skipJsonSpace(text, pos);
      return pos == text.size();
    }
    return false;
  }
}

const JsonField* findJsonField(const std::vector<std::pair<std::string, JsonField>>& fields,
                               const std::string& key) noexcept {
  for (const auto& entry : fields) {
    if (entry.first == key) {
      return &entry.second;
    }
  }
  return nullptr;
}

bool readJsonU32(const std::vector<std::pair<std::string, JsonField>>& fields,
                 const std::string& key,
                 std::uint32_t& out,
                 std::string& why) {
  const JsonField* field = findJsonField(fields, key);
  if (field == nullptr) {
    why = "missing field '" + key + "'";
    return false;
  }
  if (field->kind != JsonField::Kind::Number) {
    why = "field '" + key + "' must be an unsigned number";
    return false;
  }
  long long value = 0;
  if (!parseStrictLongLong(field->text, value)) {
    why = "field '" + key + "' must be an unsigned integer";
    return false;
  }
  if (value < 0) {
    why = "field '" + key + "' must not be negative";
    return false;
  }
  if (static_cast<unsigned long long>(value) >
      static_cast<unsigned long long>(std::numeric_limits<std::uint32_t>::max())) {
    why = "field '" + key + "' is out of range";
    return false;
  }
  out = static_cast<std::uint32_t>(value);
  return true;
}

bool readJsonDouble(const std::vector<std::pair<std::string, JsonField>>& fields,
                    const std::string& key,
                    double& out,
                    std::string& why) {
  const JsonField* field = findJsonField(fields, key);
  if (field == nullptr) {
    why = "missing field '" + key + "'";
    return false;
  }
  if (field->kind != JsonField::Kind::Number) {
    why = "field '" + key + "' must be a number";
    return false;
  }
  double value = 0.0;
  if (!parseStrictDouble(field->text, value)) {
    why = "field '" + key + "' is not a valid number";
    return false;
  }
  if (value < 0.0 || value > kMaxProfileMetric) {
    why = "field '" + key + "' is out of range";
    return false;
  }
  out = value;
  return true;
}

bool readJsonString(const std::vector<std::pair<std::string, JsonField>>& fields,
                    const std::string& key,
                    std::string& out,
                    std::string& why) {
  const JsonField* field = findJsonField(fields, key);
  if (field == nullptr) {
    why = "missing field '" + key + "'";
    return false;
  }
  if (field->kind != JsonField::Kind::String) {
    why = "field '" + key + "' must be a string";
    return false;
  }
  out = field->text;
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// FighterProfile
// ---------------------------------------------------------------------------

std::uint32_t FighterProfile::xpForNextLevel() const noexcept {
  const std::uint64_t lvl = static_cast<std::uint64_t>(level == 0u ? 1u : level);
  const std::uint64_t need = static_cast<std::uint64_t>(kLevelBaseXp) +
                             (lvl - 1u) * static_cast<std::uint64_t>(kLevelXpStep);
  return clampToU32(need);
}

double FighterProfile::levelProgressRatio() const noexcept {
  const double need = static_cast<double>(std::max<std::uint32_t>(1u, xpForNextLevel()));
  const double ratio = static_cast<double>(xp) / need;
  if (!(ratio > 0.0)) {
    return 0.0;
  }
  return std::min(ratio, 1.0);
}

std::uint32_t FighterProfile::addXp(std::uint32_t delta_xp) noexcept {
  xp = addCreditsClamped(xp, delta_xp);
  std::uint32_t levels_gained = 0u;
  std::uint32_t threshold = xpForNextLevel();
  while (xp >= threshold) {
    xp -= threshold;
    if (level < std::numeric_limits<std::uint32_t>::max()) {
      ++level;
    }
    ++levels_gained;
    const std::uint32_t next_threshold = xpForNextLevel();
    if (next_threshold == threshold && xp < threshold) {
      break;
    }
    threshold = next_threshold;
  }
  return levels_gained;
}

// ---------------------------------------------------------------------------
// HideoutAndEconomySystem
// ---------------------------------------------------------------------------

HideoutAndEconomySystem::HideoutAndEconomySystem() {
  resetDefaults();
}

void HideoutAndEconomySystem::resetDefaults() {
  profile_ = FighterProfile{};

  HideoutModuleState workbench{};
  workbench.kind = HideoutModuleKind::Workbench;
  workbench.name = "WORKBENCH";
  workbench.level = 0u;
  workbench.max_level = 3u;
  modules_[0] = workbench;

  HideoutModuleState med_station{};
  med_station.kind = HideoutModuleKind::MedStation;
  med_station.name = "MED STATION";
  med_station.level = 0u;
  med_station.max_level = 3u;
  modules_[1] = med_station;

  HideoutModuleState generator{};
  generator.kind = HideoutModuleKind::Generator;
  generator.name = "GENERATOR";
  generator.level = 0u;
  generator.max_level = 3u;
  modules_[2] = generator;

  HideoutModuleState stash_vault{};
  stash_vault.kind = HideoutModuleKind::StashVault;
  stash_vault.name = "STASH VAULT";
  stash_vault.level = 0u;
  stash_vault.max_level = 3u;
  modules_[3] = stash_vault;

  HideoutModuleState shooting_range{};
  shooting_range.kind = HideoutModuleKind::ShootingRange;
  shooting_range.name = "SHOOTING RANGE";
  shooting_range.level = 0u;
  shooting_range.max_level = 3u;
  modules_[4] = shooting_range;

  refreshModuleCosts();

  recipes_ = makeRecipes();
  market_ = makeMarket();
}

void HideoutAndEconomySystem::refreshModuleCosts() noexcept {
  for (HideoutModuleState& mod : modules_) {
    if (mod.level > mod.max_level) {
      mod.level = mod.max_level;
    }
    if (mod.level < mod.max_level) {
      const ModuleCostRow& row = kModuleCosts[static_cast<std::size_t>(mod.level)];
      mod.next_credits_cost = row.credits;
      mod.next_scrap_cost = row.scrap;
      mod.next_elec_cost = row.elec;
    } else {
      mod.next_credits_cost = 0u;
      mod.next_scrap_cost = 0u;
      mod.next_elec_cost = 0u;
    }
    mod.bonus_summary = moduleBonusSummary(mod.kind, mod.level);
    if (mod.level >= mod.max_level) {
      mod.bonus_summary += " / MAX LEVEL";
    }
  }
}

bool HideoutAndEconomySystem::upgradeModule(HideoutModuleKind kind,
                                           std::uint32_t& player_credits,
                                           std::string* out_log) {
  HideoutModuleState* mod = findModule(modules_, kind);
  if (mod == nullptr) {
    writeLog(out_log, "UNKNOWN HIDEOUT MODULE");
    return false;
  }
  if (mod->level >= mod->max_level) {
    writeLog(out_log, mod->name + ": MAX LEVEL");
    return false;
  }
  if (player_credits < mod->next_credits_cost) {
    writeLog(out_log, mod->name + ": NOT ENOUGH CREDITS");
    return false;
  }
  if (profile_.scrap_parts < mod->next_scrap_cost) {
    writeLog(out_log, mod->name + ": NOT ENOUGH SCRAP PARTS");
    return false;
  }
  if (profile_.electronics_parts < mod->next_elec_cost) {
    writeLog(out_log, mod->name + ": NOT ENOUGH ELECTRONICS");
    return false;
  }

  const std::uint32_t paid_credits = mod->next_credits_cost;
  const std::uint32_t paid_scrap = mod->next_scrap_cost;
  const std::uint32_t paid_elec = mod->next_elec_cost;

  player_credits -= paid_credits;
  profile_.scrap_parts -= paid_scrap;
  profile_.electronics_parts -= paid_elec;
  ++mod->level;

  const std::uint32_t levels_gained = profile_.addXp(kUpgradeXpReward);
  refreshModuleCosts();

  std::string log = mod->name + " UPGRADED TO LV" + std::to_string(mod->level) + " (-" +
                    std::to_string(paid_credits) + "cr -" + std::to_string(paid_scrap) +
                    "scrap -" + std::to_string(paid_elec) + "elec) +" +
                    std::to_string(kUpgradeXpReward) + "XP";
  if (levels_gained > 0u) {
    log += " LEVEL UP x" + std::to_string(levels_gained);
  }
  writeLog(out_log, std::move(log));
  return true;
}

HideoutBonuses HideoutAndEconomySystem::computeBonuses() const noexcept {
  HideoutBonuses bonuses{};
  const std::uint8_t workbench = moduleLevel(modules_, HideoutModuleKind::Workbench);
  const std::uint8_t med_level = moduleLevel(modules_, HideoutModuleKind::MedStation);
  const std::uint8_t stash_level = moduleLevel(modules_, HideoutModuleKind::StashVault);
  const std::uint8_t range_level = moduleLevel(modules_, HideoutModuleKind::ShootingRange);

  if (workbench >= 3u) {
    bonuses.repair_cost_scale = 0.65;
  } else if (workbench >= 1u) {
    bonuses.repair_cost_scale = 0.88;
  }
  bonuses.craft_tier2_unlocked = workbench >= 2u;

  bonuses.heal_speed_scale = 1.0 + 0.15 * static_cast<double>(med_level);
  bonuses.recoil_control_scale = 1.0 - 0.05 * static_cast<double>(range_level);
  bonuses.extra_stash_slots = static_cast<std::uint16_t>(4u * stash_level);
  return bonuses;
}

bool HideoutAndEconomySystem::craftRecipe(std::uint32_t recipe_id,
                                          std::uint32_t& player_credits,
                                          CraftOutputKind* out_kind,
                                          std::uint16_t* out_qty,
                                          std::string* out_log) {
  const CraftRecipe* recipe = nullptr;
  for (const CraftRecipe& candidate : recipes_) {
    if (candidate.recipe_id == recipe_id) {
      recipe = &candidate;
      break;
    }
  }
  if (recipe == nullptr) {
    writeLog(out_log, "UNKNOWN CRAFT RECIPE ID " + std::to_string(recipe_id));
    return false;
  }

  const std::uint8_t workbench = moduleLevel(modules_, HideoutModuleKind::Workbench);
  if (workbench < recipe->min_workbench_level) {
    writeLog(out_log, "WORKBENCH LV" + std::to_string(recipe->min_workbench_level) +
                          " REQUIRED FOR " + recipe->label);
    return false;
  }
  if (profile_.scrap_parts < recipe->scrap_cost) {
    writeLog(out_log, "NOT ENOUGH SCRAP PARTS FOR " + recipe->label);
    return false;
  }
  if (profile_.electronics_parts < recipe->electronics_cost) {
    writeLog(out_log, "NOT ENOUGH ELECTRONICS FOR " + recipe->label);
    return false;
  }
  if (player_credits < recipe->credits_fee) {
    writeLog(out_log, "NOT ENOUGH CREDITS FOR " + recipe->label);
    return false;
  }

  player_credits -= recipe->credits_fee;
  profile_.scrap_parts -= recipe->scrap_cost;
  profile_.electronics_parts -= recipe->electronics_cost;
  const std::uint32_t levels_gained = profile_.addXp(kCraftXpReward);

  if (out_kind != nullptr) {
    *out_kind = recipe->output_kind;
  }
  if (out_qty != nullptr) {
    *out_qty = recipe->output_qty;
  }

  std::string log = "CRAFTED " + recipe->label + " (-" + std::to_string(recipe->credits_fee) +
                    "cr -" + std::to_string(recipe->scrap_cost) + "scrap -" +
                    std::to_string(recipe->electronics_cost) + "elec) +" +
                    std::to_string(kCraftXpReward) + "XP";
  if (levels_gained > 0u) {
    log += " LEVEL UP x" + std::to_string(levels_gained);
  }
  writeLog(out_log, std::move(log));
  return true;
}

void HideoutAndEconomySystem::salvageLootIntoParts(std::uint32_t value_credits,
                                                   std::uint32_t* out_scrap,
                                                   std::uint32_t* out_elec) noexcept {
  std::uint32_t scrap =
      std::max<std::uint32_t>(1u, value_credits / kSalvageCreditsPerScrap);
  std::uint32_t elec = 0u;
  if (value_credits >= kSalvageElecThreshold) {
    elec = value_credits / kSalvageCreditsPerElec;
  }

  const std::uint8_t generator = moduleLevel(modules_, HideoutModuleKind::Generator);
  if (generator > 0u) {
    const std::uint64_t percent =
        100u + static_cast<std::uint64_t>(kGeneratorSalvagePercentPerLevel) * generator;
    const std::uint64_t boosted_scrap =
        (static_cast<std::uint64_t>(scrap) * percent + 50u) / 100u;
    const std::uint64_t boosted_elec =
        (static_cast<std::uint64_t>(elec) * percent + 50u) / 100u;
    scrap = clampToU32(boosted_scrap);
    elec = clampToU32(boosted_elec);
  }

  profile_.scrap_parts = addCreditsClamped(profile_.scrap_parts, scrap);
  profile_.electronics_parts = addCreditsClamped(profile_.electronics_parts, elec);

  if (out_scrap != nullptr) {
    *out_scrap = scrap;
  }
  if (out_elec != nullptr) {
    *out_elec = elec;
  }
}

void HideoutAndEconomySystem::stepMarketPrices(double elapsed_s) noexcept {
  double t = elapsed_s;
  if (!std::isfinite(t) || t < 0.0) {
    t = 0.0;
  }
  for (std::size_t i = 0; i < market_.size(); ++i) {
    MarketListing& listing = market_[i];
    const double phase = kMarketPhaseStep * static_cast<double>(i);
    const double wave =
        kMarketPrimaryAmplitude * std::sin(kMarketPrimaryOmega * t + phase) +
        kMarketSecondaryAmplitude *
            std::sin(kMarketSecondaryOmega * t + phase * 1.7);
    double demand = kMarketDemandCenter + wave;
    demand = std::clamp(demand, kMarketDemandMin, kMarketDemandMax);
    listing.demand_index = demand;

    const double raw = static_cast<double>(listing.base_price) * demand;
    const long long priced = std::llround(raw);
    const long long safe_price = std::max<long long>(priced, 1LL);
    listing.current_price = static_cast<std::uint32_t>(
        std::min<long long>(safe_price, std::numeric_limits<std::uint32_t>::max()));
  }
}

bool HideoutAndEconomySystem::buyMarketListing(std::uint32_t listing_id,
                                               std::uint32_t& player_credits,
                                               CraftOutputKind* out_kind,
                                               std::string* out_log) {
  MarketListing* listing = nullptr;
  for (MarketListing& candidate : market_) {
    if (candidate.listing_id == listing_id) {
      listing = &candidate;
      break;
    }
  }
  if (listing == nullptr) {
    writeLog(out_log, "UNKNOWN MARKET LISTING ID " + std::to_string(listing_id));
    return false;
  }
  if (listing->stock == 0u) {
    writeLog(out_log, listing->item_name + ": OUT OF STOCK");
    return false;
  }
  if (player_credits < listing->current_price) {
    writeLog(out_log, listing->item_name + ": NOT ENOUGH CREDITS");
    return false;
  }

  const std::uint32_t paid = listing->current_price;
  player_credits -= paid;
  --listing->stock;

  listing->demand_index =
      std::min(kMarketDemandMax, listing->demand_index + kMarketBuyDemandNudge);
  const double raw = static_cast<double>(listing->base_price) * listing->demand_index;
  const long long priced = std::max<long long>(std::llround(raw), 1LL);
  listing->current_price = static_cast<std::uint32_t>(
      std::min<long long>(priced, std::numeric_limits<std::uint32_t>::max()));

  if (out_kind != nullptr) {
    *out_kind = listing->kind;
  }
  writeLog(out_log, "BOUGHT " + listing->item_name + " FOR " + std::to_string(paid) +
                        "cr FROM " + listing->seller_clan);
  return true;
}

std::uint32_t HideoutAndEconomySystem::sellPartsOnMarket(std::uint32_t scrap_qty,
                                                         std::uint32_t elec_qty,
                                                         std::uint32_t& player_credits) {
  const std::uint32_t sellable_scrap = std::min(scrap_qty, profile_.scrap_parts);
  const std::uint32_t sellable_elec = std::min(elec_qty, profile_.electronics_parts);

  const std::uint64_t earned =
      static_cast<std::uint64_t>(sellable_scrap) * kScrapResalePrice +
      static_cast<std::uint64_t>(sellable_elec) * kElecResalePrice;

  profile_.scrap_parts -= sellable_scrap;
  profile_.electronics_parts -= sellable_elec;
  const std::uint32_t total = clampToU32(earned);
  player_credits = addCreditsClamped(player_credits, total);
  return total;
}

std::string HideoutAndEconomySystem::saveProfileJson(std::uint32_t stash_credits) const {
  std::string out;
  out.reserve(384u);
  out += "{\"version\":";
  out += std::to_string(kProfileJsonVersion);
  out += ",\"callsign\":";
  out += escapeJsonString(profile_.callsign);
  out += ",\"clan_tag\":";
  out += escapeJsonString(profile_.clan_tag);
  out += ",\"level\":";
  out += std::to_string(profile_.level);
  out += ",\"xp\":";
  out += std::to_string(profile_.xp);
  out += ",\"raids\":";
  out += std::to_string(profile_.raids_extracted);
  out += ",\"kills\":";
  out += std::to_string(profile_.kills_total);
  out += ",\"headshots\":";
  out += std::to_string(profile_.headshots_total);
  out += ",\"scrap\":";
  out += std::to_string(profile_.scrap_parts);
  out += ",\"electronics\":";
  out += std::to_string(profile_.electronics_parts);
  out += ",\"best_killhouse_s\":";
  out += formatJsonDouble(profile_.best_killhouse_s);
  out += ",\"best_moa\":";
  out += formatJsonDouble(profile_.best_moa);
  out += ",\"stash_credits\":";
  out += std::to_string(stash_credits);
  out += ",\"hideout\":[";
  for (std::size_t i = 0; i < modules_.size(); ++i) {
    if (i != 0u) {
      out.push_back(',');
    }
    out += std::to_string(static_cast<unsigned>(modules_[i].level));
  }
  out += "]}";
  return out;
}

bool HideoutAndEconomySystem::loadProfileJson(const std::string& json_text,
                                              std::uint32_t* out_stash_credits,
                                              std::string* why) {
  std::string local_why;
  std::vector<std::pair<std::string, JsonField>> fields;
  if (!parseFlatJsonObject(json_text, fields)) {
    if (why != nullptr) {
      *why = "malformed profile JSON";
    }
    return false;
  }

  std::uint32_t version = 0u;
  if (!readJsonU32(fields, "version", version, local_why)) {
    if (why != nullptr) {
      *why = local_why;
    }
    return false;
  }
  if (version != kProfileJsonVersion) {
    if (why != nullptr) {
      *why = "unsupported profile JSON version";
    }
    return false;
  }

  FighterProfile parsed{};
  std::uint32_t stash_credits = 0u;
  std::uint32_t level = 0u;

  if (!readJsonString(fields, "callsign", parsed.callsign, local_why) ||
      !readJsonString(fields, "clan_tag", parsed.clan_tag, local_why) ||
      !readJsonU32(fields, "level", level, local_why) ||
      !readJsonU32(fields, "xp", parsed.xp, local_why) ||
      !readJsonU32(fields, "raids", parsed.raids_extracted, local_why) ||
      !readJsonU32(fields, "kills", parsed.kills_total, local_why) ||
      !readJsonU32(fields, "headshots", parsed.headshots_total, local_why) ||
      !readJsonU32(fields, "scrap", parsed.scrap_parts, local_why) ||
      !readJsonU32(fields, "electronics", parsed.electronics_parts, local_why) ||
      !readJsonDouble(fields, "best_killhouse_s", parsed.best_killhouse_s, local_why) ||
      !readJsonDouble(fields, "best_moa", parsed.best_moa, local_why) ||
      !readJsonU32(fields, "stash_credits", stash_credits, local_why)) {
    if (why != nullptr) {
      *why = local_why;
    }
    return false;
  }

  if (level < 1u || static_cast<long long>(level) > kMaxProfileLevel) {
    if (why != nullptr) {
      *why = "field 'level' is out of range";
    }
    return false;
  }
  parsed.level = level;

  const JsonField* hideout = findJsonField(fields, "hideout");
  if (hideout == nullptr) {
    if (why != nullptr) {
      *why = "missing field 'hideout'";
    }
    return false;
  }
  if (hideout->kind != JsonField::Kind::IntegerArray) {
    if (why != nullptr) {
      *why = "field 'hideout' must be an array of module levels";
    }
    return false;
  }
  if (hideout->int_count != kHideoutLevelCount) {
    if (why != nullptr) {
      *why = "field 'hideout' must hold 5 module levels";
    }
    return false;
  }

  std::array<std::uint8_t, kHideoutLevelCount> parsed_levels{};
  for (std::size_t i = 0; i < kHideoutLevelCount; ++i) {
    const long long value = hideout->ints[i];
    if (value < 0 || value > 3) {
      if (why != nullptr) {
        *why = "field 'hideout' level is out of range";
      }
      return false;
    }
    parsed_levels[i] = static_cast<std::uint8_t>(value);
  }

  // Only commit once the whole payload validated, so a rejected document
  // never corrupts the live profile.
  profile_ = parsed;
  for (std::size_t i = 0; i < modules_.size(); ++i) {
    modules_[i].level = parsed_levels[i];
  }
  refreshModuleCosts();

  if (out_stash_credits != nullptr) {
    *out_stash_credits = stash_credits;
  }
  if (why != nullptr) {
    why->clear();
  }
  return true;
}

}  // namespace shooter::gameplay
