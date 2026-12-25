// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Persistent Fighter Profile, Clan Tag & Career Progression
// ---------------------------------------------------------------------------

struct FighterProfile {
  std::string callsign = "OPERATOR-01";
  std::string clan_tag = "PE-LAB";
  std::uint32_t level = 1;
  std::uint32_t xp = 0;
  std::uint32_t raids_extracted = 0;
  std::uint32_t kills_total = 0;
  std::uint32_t headshots_total = 0;
  std::uint32_t scrap_parts = 8;
  std::uint32_t electronics_parts = 4;
  double best_killhouse_s = 0.0;
  double best_moa = 0.0;

  [[nodiscard]] std::uint32_t xpForNextLevel() const noexcept;
  [[nodiscard]] double levelProgressRatio() const noexcept;
  /** Awards XP, leveling up automatically. Returns number of levels gained. */
  std::uint32_t addXp(std::uint32_t delta_xp) noexcept;
};

// ---------------------------------------------------------------------------
// Safe-Zone Hideout Modules (Upgradable Base Stations)
// ---------------------------------------------------------------------------

enum class HideoutModuleKind : std::uint8_t {
  Workbench = 0,
  MedStation = 1,
  Generator = 2,
  StashVault = 3,
  ShootingRange = 4,
};

struct HideoutModuleState {
  HideoutModuleKind kind = HideoutModuleKind::Workbench;
  std::string name;
  std::uint8_t level = 0;      // 0..3
  std::uint8_t max_level = 3;
  std::uint32_t next_credits_cost = 300;
  std::uint32_t next_scrap_cost = 4;
  std::uint32_t next_elec_cost = 1;
  std::string bonus_summary;
};

struct HideoutBonuses {
  double repair_cost_scale = 1.0;    // down to 0.65 at Workbench Lv3
  double heal_speed_scale = 1.0;     // up to 1.45 at MedStation Lv3
  double recoil_control_scale = 1.0; // down to 0.85 at ShootingRange Lv3
  std::uint16_t extra_stash_slots = 0;
  bool craft_tier2_unlocked = false;
};

// ---------------------------------------------------------------------------
// Workbench Crafting & Dynamic Flea Market Board
// ---------------------------------------------------------------------------

enum class CraftOutputKind : std::uint8_t {
  AmmoAp = 0,
  AmmoTracer = 1,
  GasMaskFilter = 2,
  Medkit = 3,
  TripwireMine = 4,
  RemoteC4 = 5,
  PsyBlocker = 6,
  AntiShock = 7,
  EliteApRounds = 8,
  // Step 18: field-crafting recipes harvested from the natural forest wildlife.
  HuntingRation = 9,   // Venison / boar field ration: health + stamina boost.
  GhillieWrap = 10,    // Forest pelt and silk ghillie wrap: 45 s stealth buff.
  VenomAntidote = 11,  // Spider-gland venom antidote: cure + 20 s resistance.
};

struct CraftRecipe {
  std::uint32_t recipe_id = 0;
  CraftOutputKind output_kind = CraftOutputKind::AmmoAp;
  std::string label;
  std::string icon_key;
  std::uint32_t scrap_cost = 2;
  std::uint32_t electronics_cost = 0;
  std::uint32_t credits_fee = 25;
  std::uint8_t min_workbench_level = 0;
  std::uint16_t output_qty = 1;
};

struct MarketListing {
  std::uint32_t listing_id = 0;
  std::string item_name;
  std::string icon_key;
  std::string seller_clan;
  std::uint32_t base_price = 150;
  std::uint32_t current_price = 150;
  double demand_index = 1.0;  // [0.65..1.65] drifts dynamically
  std::uint16_t stock = 5;
  CraftOutputKind kind = CraftOutputKind::AmmoAp;
};

/**
 * Unified Hideout upgrade, Workbench crafting, Flea Market economy, and
 * persistent Fighter Profile manager with clean deterministic JSON save/load.
 */
class HideoutAndEconomySystem {
 public:
  HideoutAndEconomySystem();

  void resetDefaults();

  // --- Hideout Upgrades ---
  bool upgradeModule(HideoutModuleKind kind,
                     std::uint32_t& player_credits,
                     std::string* out_log = nullptr);
  [[nodiscard]] HideoutBonuses computeBonuses() const noexcept;
  [[nodiscard]] const std::array<HideoutModuleState, 5>& modules() const noexcept {
    return modules_;
  }

  // --- Crafting & Salvage ---
  bool craftRecipe(std::uint32_t recipe_id,
                   std::uint32_t& player_credits,
                   CraftOutputKind* out_kind = nullptr,
                   std::uint16_t* out_qty = nullptr,
                   std::string* out_log = nullptr);

  void salvageLootIntoParts(std::uint32_t value_credits,
                            std::uint32_t* out_scrap = nullptr,
                            std::uint32_t* out_elec = nullptr) noexcept;

  // --- Dynamic Flea Market Board ---
  void stepMarketPrices(double elapsed_s) noexcept;
  bool buyMarketListing(std::uint32_t listing_id,
                        std::uint32_t& player_credits,
                        CraftOutputKind* out_kind = nullptr,
                        std::string* out_log = nullptr);
  std::uint32_t sellPartsOnMarket(std::uint32_t scrap_qty,
                                  std::uint32_t elec_qty,
                                  std::uint32_t& player_credits);

  // --- Profile Access & Deterministic Compact JSON Persistence ---
  [[nodiscard]] FighterProfile& profileMut() noexcept { return profile_; }
  [[nodiscard]] const FighterProfile& profile() const noexcept { return profile_; }
  [[nodiscard]] const std::vector<CraftRecipe>& recipes() const noexcept { return recipes_; }
  [[nodiscard]] const std::vector<MarketListing>& market() const noexcept { return market_; }

  [[nodiscard]] std::string saveProfileJson(std::uint32_t stash_credits) const;
  bool loadProfileJson(const std::string& json_text,
                       std::uint32_t* out_stash_credits = nullptr,
                       std::string* why = nullptr);

 private:
  FighterProfile profile_{};
  std::array<HideoutModuleState, 5> modules_{};
  std::vector<CraftRecipe> recipes_;
  std::vector<MarketListing> market_;

  void refreshModuleCosts() noexcept;
};

}  // namespace shooter::gameplay
