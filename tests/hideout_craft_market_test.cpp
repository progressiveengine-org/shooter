// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/hideout_craft_market.hpp"

namespace {

using namespace shooter::gameplay;

bool nearlyEqual(double a, double b, double eps = 1e-9) {
  return std::abs(a - b) <= eps;
}

const HideoutModuleState& moduleAt(const HideoutAndEconomySystem& sys, HideoutModuleKind kind) {
  for (const HideoutModuleState& mod : sys.modules()) {
    if (mod.kind == kind) {
      return mod;
    }
  }
  assert(false && "module kind not found");
  return sys.modules()[0];
}

const MarketListing& listingAt(const HideoutAndEconomySystem& sys, std::uint32_t id) {
  for (const MarketListing& listing : sys.market()) {
    if (listing.listing_id == id) {
      return listing;
    }
  }
  assert(false && "market listing not found");
  return sys.market()[0];
}

void testXpProgression() {
  FighterProfile profile{};
  assert(profile.level == 1u);
  assert(profile.xp == 0u);
  assert(profile.xpForNextLevel() == 250u);
  assert(nearlyEqual(profile.levelProgressRatio(), 0.0));

  // Partial progress, no level up.
  assert(profile.addXp(100u) == 0u);
  assert(profile.level == 1u);
  assert(profile.xp == 100u);
  assert(nearlyEqual(profile.levelProgressRatio(), 100.0 / 250.0));

  // Exactly reaching the threshold levels up once.
  assert(profile.addXp(150u) == 1u);
  assert(profile.level == 2u);
  assert(profile.xp == 0u);
  assert(profile.xpForNextLevel() == 430u);  // 250 + 180

  // One big chunk can cross several levels: 430 + 610 = 1040 needed for Lv4.
  const std::uint32_t gained = profile.addXp(1100u);
  assert(gained == 2u);
  assert(profile.level == 4u);
  assert(profile.xp == 1100u - 430u - 610u);
  assert(profile.xp == 60u);

  // Level thresholds scale linearly.
  const FighterProfile& const_profile = profile;
  assert(const_profile.xpForNextLevel() == 250u + 3u * 180u);
  assert(const_profile.levelProgressRatio() > 0.0);
  assert(const_profile.levelProgressRatio() <= 1.0);

  // Overflow-safe accumulation.
  FighterProfile heavy{};
  heavy.addXp(0u);
  assert(heavy.level == 1u);
}

void testHideoutDefaults() {
  HideoutAndEconomySystem sys{};
  assert(sys.profile().scrap_parts == 8u);
  assert(sys.profile().electronics_parts == 4u);
  assert(sys.profile().callsign == "OPERATOR-01");
  assert(sys.profile().clan_tag == "PE-LAB");

  assert(sys.modules().size() == 5u);
  const char* expected_names[5] = {"WORKBENCH", "MED STATION", "GENERATOR", "STASH VAULT",
                                   "SHOOTING RANGE"};
  for (std::size_t i = 0; i < sys.modules().size(); ++i) {
    const HideoutModuleState& mod = sys.modules()[i];
    assert(mod.name == expected_names[i]);
    assert(mod.kind == static_cast<HideoutModuleKind>(i));
    assert(mod.level == 0u);
    assert(mod.max_level == 3u);
    assert(mod.next_credits_cost == 250u);
    assert(mod.next_scrap_cost == 3u);
    assert(mod.next_elec_cost == 1u);
    assert(!mod.bonus_summary.empty());
  }

  const HideoutBonuses base = sys.computeBonuses();
  assert(nearlyEqual(base.repair_cost_scale, 1.0));
  assert(nearlyEqual(base.heal_speed_scale, 1.0));
  assert(nearlyEqual(base.recoil_control_scale, 1.0));
  assert(base.extra_stash_slots == 0u);
  assert(!base.craft_tier2_unlocked);

  assert(sys.recipes().size() == 12u);
  assert(sys.market().size() == 8u);

  // Recipe table matches the design contract exactly (6 base + 3 Step-16 recipes
  // + 3 Step-18 wildlife field-crafting recipes).
  const std::uint32_t expected_ids[12] = {1u, 2u, 3u, 4u, 5u,
                                          6u, 7u, 8u, 9u, 10u,
                                          11u, 12u};
  const std::uint32_t expected_scrap[12] = {2u, 2u, 2u, 2u, 3u, 4u,
                                            2u, 2u, 3u, 1u, 2u, 1u};
  const std::uint32_t expected_elec[12] = {0u, 1u, 1u, 0u, 1u, 2u,
                                           1u, 1u, 1u, 0u, 1u, 1u};
  const std::uint32_t expected_fee[12] = {30u, 35u, 40u, 45u, 60u, 95u,
                                          45u, 45u, 60u, 20u, 45u, 30u};
  const std::uint32_t expected_gate[12] = {0u, 0u, 0u, 0u, 1u, 1u,
                                           0u, 0u, 1u, 0u, 1u, 0u};
  const std::uint32_t expected_qty[12] = {30u, 30u, 1u, 1u, 1u, 1u,
                                          1u, 1u, 30u, 1u, 1u, 1u};
  for (std::size_t i = 0; i < sys.recipes().size(); ++i) {
    const CraftRecipe& recipe = sys.recipes()[i];
    assert(recipe.recipe_id == expected_ids[i]);
    // Every recipe index still lines up 1:1 with its CraftOutputKind ordinal,
    // including the three Step-18 wildlife recipes appended at the tail.
    assert(static_cast<std::uint32_t>(recipe.output_kind) == i);
    assert(recipe.scrap_cost == expected_scrap[i]);
    assert(recipe.electronics_cost == expected_elec[i]);
    assert(recipe.credits_fee == expected_fee[i]);
    assert(static_cast<std::uint32_t>(recipe.min_workbench_level) == expected_gate[i]);
    assert(static_cast<std::uint32_t>(recipe.output_qty) == expected_qty[i]);
    assert(!recipe.icon_key.empty());
    assert(!recipe.label.empty());
  }
  assert(sys.recipes()[5].label == "CRAFT REMOTE C4 CHARGE");
  assert(sys.recipes()[5].icon_key == "grenade_launcher_40mm");
  assert(sys.recipes()[4].label == "CRAFT TRIPWIRE MINE");
  assert(sys.recipes()[4].icon_key == "barrel_explosive");
  assert(sys.recipes()[2].label == "CRAFT GAS MASK FILTER");
  assert(sys.recipes()[2].icon_key == "old_gas_mask");
  assert(sys.recipes()[3].label == "CRAFT FIELD MEDKIT");
  assert(sys.recipes()[3].icon_key == "medical_box");
  assert(sys.recipes()[6].label == "PSY-BLOCKER INJECTOR");
  assert(sys.recipes()[6].icon_key == "medkit");
  assert(sys.recipes()[7].label == "ANTI-SHOCK GROUNDING PATCH");
  assert(sys.recipes()[7].icon_key == "armor_plate");
  assert(sys.recipes()[8].label == "ELITE AP-TUNGSTEN PACK (x30)");
  assert(sys.recipes()[8].icon_key == "ammo_box");
  assert(sys.recipes()[9].label == "CRAFT VENISON FIELD RATION");
  assert(sys.recipes()[9].icon_key == "medical_box");
  assert(sys.recipes()[10].label == "CRAFT GHILLIE STEALTH WRAP");
  assert(sys.recipes()[10].icon_key == "suppressor");
  assert(sys.recipes()[11].label == "CRAFT VENOM ANTIDOTE");
  assert(sys.recipes()[11].icon_key == "medkit");

  // Step-18 wildlife recipes are approachable early-game: at most one Tier-1
  // gate, cheap scrap/electronics, and every fee stays inside a starter wallet.
  std::size_t wildlife_tier0 = 0u;
  for (std::size_t i = 9u; i < sys.recipes().size(); ++i) {
    const CraftRecipe& recipe = sys.recipes()[i];
    assert(recipe.scrap_cost <= 2u);
    assert(recipe.electronics_cost <= 1u);
    assert(recipe.credits_fee <= 50u);
    assert(recipe.output_qty == 1u);
    if (recipe.min_workbench_level == 0u) {
      ++wildlife_tier0;
    }
  }
  assert(wildlife_tier0 == 2u);

  // Market listings cover the six dynamic items from distinct factions.
  bool seen_trader = false;
  bool seen_signal = false;
  bool seen_warden = false;
  for (const MarketListing& listing : sys.market()) {
    assert(listing.stock > 0u);
    assert(listing.current_price == listing.base_price);
    assert(nearlyEqual(listing.demand_index, 1.0));
    assert(listing.current_price >= 100u);
    if (listing.seller_clan == "[TRADER]") {
      seen_trader = true;
    } else if (listing.seller_clan == "[SIGNAL]") {
      seen_signal = true;
    } else if (listing.seller_clan == "[WARDEN]") {
      seen_warden = true;
    }
  }
  assert(seen_trader && seen_signal && seen_warden);
}

void testUpgradePathAndBonuses() {
  HideoutAndEconomySystem sys{};
  std::uint32_t credits = 100000u;
  std::string log;

  // Stock up on parts so the full 0..3 ladder is affordable.
  sys.profileMut().scrap_parts = 400u;
  sys.profileMut().electronics_parts = 200u;

  // --- Workbench: Lv1 -12% repair, Lv2 tier-2 unlock, Lv3 -35% repair. ---
  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  assert(!log.empty());
  assert(moduleAt(sys, HideoutModuleKind::Workbench).level == 1u);
  assert(credits == 100000u - 250u);
  assert(sys.profile().scrap_parts == 400u - 3u);
  assert(sys.profile().electronics_parts == 200u - 1u);
  assert(sys.profile().xp == 120u);  // +120 XP per upgrade
  assert(moduleAt(sys, HideoutModuleKind::Workbench).next_credits_cost == 500u);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).next_scrap_cost == 5u);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).next_elec_cost == 2u);

  HideoutBonuses bonuses = sys.computeBonuses();
  assert(nearlyEqual(bonuses.repair_cost_scale, 0.88));
  assert(!bonuses.craft_tier2_unlocked);

  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  bonuses = sys.computeBonuses();
  assert(nearlyEqual(bonuses.repair_cost_scale, 0.88));
  assert(bonuses.craft_tier2_unlocked);

  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  bonuses = sys.computeBonuses();
  assert(nearlyEqual(bonuses.repair_cost_scale, 0.65));
  assert(moduleAt(sys, HideoutModuleKind::Workbench).level == 3u);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).next_credits_cost == 0u);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).next_scrap_cost == 0u);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).next_elec_cost == 0u);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).bonus_summary.find("MAX LEVEL") !=
         std::string::npos);

  // Max level upgrades are rejected without touching credits.
  const std::uint32_t credits_before_max = credits;
  assert(!sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  assert(credits == credits_before_max);
  assert(moduleAt(sys, HideoutModuleKind::Workbench).level == 3u);
  assert(log.find("MAX LEVEL") != std::string::npos);

  // --- MedStation: +15%/+30%/+45% heal speed. ---
  for (std::uint32_t step = 1u; step <= 3u; ++step) {
    assert(sys.upgradeModule(HideoutModuleKind::MedStation, credits, &log));
    assert(moduleAt(sys, HideoutModuleKind::MedStation).level == step);
    assert(nearlyEqual(sys.computeBonuses().heal_speed_scale, 1.0 + 0.15 * step));
  }
  assert(nearlyEqual(sys.computeBonuses().heal_speed_scale, 1.45));

  // --- StashVault: +4/+8/+12 extra slots. ---
  for (std::uint32_t step = 1u; step <= 3u; ++step) {
    assert(sys.upgradeModule(HideoutModuleKind::StashVault, credits, &log));
    assert(sys.computeBonuses().extra_stash_slots == 4u * step);
  }
  assert(sys.computeBonuses().extra_stash_slots == 12u);

  // --- ShootingRange: -5%/-10%/-15% recoil. ---
  for (std::uint32_t step = 1u; step <= 3u; ++step) {
    assert(sys.upgradeModule(HideoutModuleKind::ShootingRange, credits, &log));
    assert(nearlyEqual(sys.computeBonuses().recoil_control_scale, 1.0 - 0.05 * step));
  }
  assert(nearlyEqual(sys.computeBonuses().recoil_control_scale, 0.85));

  // --- Generator: powers workbench, boosts salvage yield. ---
  std::uint32_t scrap_out = 0u;
  std::uint32_t elec_out = 0u;
  const std::uint32_t scrap_before_gen = sys.profile().scrap_parts;
  sys.salvageLootIntoParts(300u, &scrap_out, &elec_out);
  assert(scrap_out == 4u);  // 300 / 75
  assert(elec_out == 1u);   // 300 / 180
  assert(sys.profile().scrap_parts == scrap_before_gen + 4u);

  assert(sys.upgradeModule(HideoutModuleKind::Generator, credits, &log));
  assert(moduleAt(sys, HideoutModuleKind::Generator).level == 1u);

  const std::uint32_t scrap_before_boost = sys.profile().scrap_parts;
  sys.salvageLootIntoParts(300u, &scrap_out, &elec_out);
  assert(scrap_out == 5u);  // 4 * 1.25 rounded
  assert(elec_out == 1u);   // 1 * 1.25 rounded
  assert(sys.profile().scrap_parts == scrap_before_boost + 5u);

  // Small loot always yields at least one scrap part.
  sys.salvageLootIntoParts(10u, &scrap_out, &elec_out);
  assert(scrap_out >= 1u);
  assert(elec_out == 0u);

  // Unaffordable upgrades fail cleanly and leave state untouched.
  std::uint32_t poor_credits = 10u;
  const std::uint8_t generator_level = moduleAt(sys, HideoutModuleKind::Generator).level;
  assert(!sys.upgradeModule(HideoutModuleKind::Generator, poor_credits, &log));
  assert(poor_credits == 10u);
  assert(moduleAt(sys, HideoutModuleKind::Generator).level == generator_level);
  assert(!log.empty());
}

void testWorkbenchGatingAndCrafting() {
  HideoutAndEconomySystem sys{};
  sys.profileMut().scrap_parts = 40u;
  sys.profileMut().electronics_parts = 20u;
  std::uint32_t credits = 5000u;
  std::string log;
  CraftOutputKind kind = CraftOutputKind::AmmoAp;
  std::uint16_t qty = 0u;

  // Tier-2 gate at Workbench Lv0 must block the remote C4 charge.
  assert(!sys.craftRecipe(6u, credits, &kind, &qty, &log));
  assert(credits == 5000u);
  assert(sys.profile().scrap_parts == 40u);
  assert(sys.profile().electronics_parts == 20u);
  assert(sys.profile().xp == 0u);
  assert(!log.empty());

  // Tripwire mine is gated behind Workbench Lv1 as well.
  assert(!sys.craftRecipe(5u, credits, &kind, &qty, &log));
  assert(credits == 5000u);

  // Tier-0 recipes craft right away.
  assert(sys.craftRecipe(1u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::AmmoAp);
  assert(qty == 30u);
  assert(credits == 5000u - 30u);
  assert(sys.profile().scrap_parts == 40u - 2u);
  assert(sys.profile().xp == 45u);

  // Upgrade the workbench to unlock the tier-2 recipes.
  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  const std::uint32_t credits_before_c4 = credits;
  const std::uint32_t scrap_before_c4 = sys.profile().scrap_parts;
  const std::uint32_t elec_before_c4 = sys.profile().electronics_parts;

  assert(sys.craftRecipe(6u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::RemoteC4);
  assert(qty == 1u);
  assert(credits == credits_before_c4 - 95u);
  assert(sys.profile().scrap_parts == scrap_before_c4 - 4u);
  assert(sys.profile().electronics_parts == elec_before_c4 - 2u);

  assert(sys.craftRecipe(5u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::TripwireMine);
  assert(qty == 1u);

  // Unknown recipe ids are rejected.
  assert(!sys.craftRecipe(99u, credits, &kind, &qty, &log));
  assert(!log.empty());

  // Insufficient parts are rejected without deduction.
  std::uint32_t credits_after = credits;
  sys.profileMut().scrap_parts = 0u;
  assert(!sys.craftRecipe(3u, credits, &kind, &qty, &log));
  assert(credits == credits_after);
  assert(sys.profile().scrap_parts == 0u);

  // Insufficient credits are rejected without deduction.
  sys.profileMut().scrap_parts = 50u;
  sys.profileMut().electronics_parts = 50u;
  std::uint32_t broke = 5u;
  assert(!sys.craftRecipe(4u, broke, &kind, &qty, &log));
  assert(broke == 5u);
  assert(sys.profile().scrap_parts == 50u);

  // XP awards can push the operator across a level boundary.
  HideoutAndEconomySystem fresh{};
  fresh.profileMut().scrap_parts = 100u;
  std::uint32_t wage = 5000u;
  for (int i = 0; i < 6; ++i) {
    assert(fresh.craftRecipe(1u, wage, &kind, &qty, &log));
  }
  assert(fresh.profile().xp == 45u * 6u - 250u);
  assert(fresh.profile().level == 2u);
}

void testStep16CountermeasureRecipesAndMarket() {
  HideoutAndEconomySystem sys{};
  sys.profileMut().scrap_parts = 20u;
  sys.profileMut().electronics_parts = 10u;
  std::uint32_t credits = 2000u;
  std::string log;
  CraftOutputKind kind = CraftOutputKind::AmmoAp;
  std::uint16_t qty = 0u;

  // Elite AP rounds require Workbench Lv1.
  assert(!sys.craftRecipe(9u, credits, &kind, &qty, &log));
  assert(credits == 2000u);
  assert(sys.profile().scrap_parts == 20u);

  // PsyBlocker and AntiShock are craftable at Workbench Lv0.
  assert(sys.craftRecipe(7u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::PsyBlocker);
  assert(qty == 1u);
  assert(credits == 2000u - 45u);
  assert(sys.profile().scrap_parts == 20u - 2u);
  assert(sys.profile().electronics_parts == 10u - 1u);
  assert(sys.profile().xp == 45u);

  assert(sys.craftRecipe(8u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::AntiShock);
  assert(qty == 1u);
  assert(credits == 2000u - 45u - 45u);
  assert(sys.profile().scrap_parts == 18u - 2u);
  assert(sys.profile().electronics_parts == 9u - 1u);

  // Upgrade Workbench to Lv1 to unlock EliteApRounds (x30).
  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  const std::uint32_t credits_before_elite = credits;
  const std::uint32_t scrap_before_elite = sys.profile().scrap_parts;
  const std::uint32_t elec_before_elite = sys.profile().electronics_parts;
  assert(sys.craftRecipe(9u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::EliteApRounds);
  assert(qty == 30u);
  assert(credits == credits_before_elite - 60u);
  assert(sys.profile().scrap_parts == scrap_before_elite - 3u);
  assert(sys.profile().electronics_parts == elec_before_elite - 1u);

  // Market listings 7 (PsyBlocker) and 8 (AntiShock) can be bought directly.
  const std::uint32_t wallet_before = credits;
  const std::uint32_t psy_price = listingAt(sys, 7u).current_price;
  assert(listingAt(sys, 7u).kind == CraftOutputKind::PsyBlocker);
  assert(sys.buyMarketListing(7u, credits, &kind, &log));
  assert(kind == CraftOutputKind::PsyBlocker);
  assert(credits == wallet_before - psy_price);

  const std::uint32_t shock_price = listingAt(sys, 8u).current_price;
  assert(listingAt(sys, 8u).kind == CraftOutputKind::AntiShock);
  assert(sys.buyMarketListing(8u, credits, &kind, &log));
  assert(kind == CraftOutputKind::AntiShock);
  assert(credits == wallet_before - psy_price - shock_price);
}

void testStep18WildlifeCraftRecipes() {
  HideoutAndEconomySystem sys{};
  sys.profileMut().scrap_parts = 12u;
  sys.profileMut().electronics_parts = 6u;
  std::uint32_t credits = 1000u;
  std::string log;
  CraftOutputKind kind = CraftOutputKind::AmmoAp;
  std::uint16_t qty = 0u;

  // Enum ordinals stay stable and contiguous with the legacy recipe table.
  assert(static_cast<std::uint32_t>(CraftOutputKind::EliteApRounds) == 8u);
  assert(static_cast<std::uint32_t>(CraftOutputKind::HuntingRation) == 9u);
  assert(static_cast<std::uint32_t>(CraftOutputKind::GhillieWrap) == 10u);
  assert(static_cast<std::uint32_t>(CraftOutputKind::VenomAntidote) == 11u);

  // Venison / boar field ration crafts at Workbench Lv0.
  assert(sys.craftRecipe(10u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::HuntingRation);
  assert(qty == 1u);
  assert(credits == 1000u - 20u);
  assert(sys.profile().scrap_parts == 12u - 1u);
  assert(sys.profile().electronics_parts == 6u);
  assert(sys.profile().xp == 45u);
  assert(log.find("VENISON") != std::string::npos);

  // Spider-gland venom antidote also crafts at Workbench Lv0.
  assert(sys.craftRecipe(12u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::VenomAntidote);
  assert(qty == 1u);
  assert(credits == 1000u - 20u - 30u);
  assert(sys.profile().scrap_parts == 11u - 1u);
  assert(sys.profile().electronics_parts == 6u - 1u);
  assert(log.find("VENOM ANTIDOTE") != std::string::npos);

  // The ghillie wrap is the one Tier-1 gated wildlife recipe: it must be
  // rejected while the workbench is still bare, without spending anything.
  const std::uint32_t credits_before_wrap = credits;
  const std::uint32_t scrap_before_wrap = sys.profile().scrap_parts;
  const std::uint32_t elec_before_wrap = sys.profile().electronics_parts;
  assert(!sys.craftRecipe(11u, credits, &kind, &qty, &log));
  assert(credits == credits_before_wrap);
  assert(sys.profile().scrap_parts == scrap_before_wrap);
  assert(sys.profile().electronics_parts == elec_before_wrap);
  assert(log.find("WORKBENCH LV1") != std::string::npos);

  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  const std::uint32_t credits_before_wrap2 = credits;
  const std::uint32_t scrap_before_wrap2 = sys.profile().scrap_parts;
  const std::uint32_t elec_before_wrap2 = sys.profile().electronics_parts;
  assert(sys.craftRecipe(11u, credits, &kind, &qty, &log));
  assert(kind == CraftOutputKind::GhillieWrap);
  assert(qty == 1u);
  assert(credits == credits_before_wrap2 - 45u);
  assert(sys.profile().scrap_parts == scrap_before_wrap2 - 2u);
  assert(sys.profile().electronics_parts == elec_before_wrap2 - 1u);

  // Every wildlife recipe is reachable a second time, so the hunting loop can be
  // repeated during a single raid run.
  sys.profileMut().scrap_parts = 10u;
  sys.profileMut().electronics_parts = 10u;
  credits = 400u;
  assert(sys.craftRecipe(10u, credits, &kind, &qty, &log));
  assert(sys.craftRecipe(11u, credits, &kind, &qty, &log));
  assert(sys.craftRecipe(12u, credits, &kind, &qty, &log));
  assert(credits == 400u - 20u - 45u - 30u);

  // Out-of-part rejection leaves the wallet and the parts untouched.
  sys.profileMut().scrap_parts = 0u;
  const std::uint32_t broke_credits = credits;
  assert(!sys.craftRecipe(10u, credits, &kind, &qty, &log));
  assert(credits == broke_credits);
  assert(sys.profile().scrap_parts == 0u);
}

void testDynamicFleaMarket() {
  HideoutAndEconomySystem sys{};
  const std::uint32_t base_ap = listingAt(sys, 1u).base_price;
  const std::uint32_t price_t0 = listingAt(sys, 1u).current_price;
  assert(price_t0 == base_ap);

  // Deterministic drift: the demand index stays inside its band and prices
  // follow round(base * demand).
  bool price_changed = false;
  for (int step = 1; step <= 40; ++step) {
    sys.stepMarketPrices(0.25 * static_cast<double>(step));
    for (const MarketListing& listing : sys.market()) {
      assert(listing.demand_index >= 0.70);
      assert(listing.demand_index <= 1.55);
      const long long expected =
          static_cast<long long>(std::llround(static_cast<double>(listing.base_price) *
                                             listing.demand_index));
      assert(static_cast<long long>(listing.current_price) == expected);
    }
    if (listingAt(sys, 1u).current_price != price_t0) {
      price_changed = true;
    }
  }
  assert(price_changed);

  // Repeatable: the same timeline reproduces the same curve.
  HideoutAndEconomySystem mirror{};
  mirror.stepMarketPrices(10.0);
  sys.stepMarketPrices(10.0);
  assert(listingAt(sys, 1u).current_price == listingAt(mirror, 1u).current_price);
  assert(listingAt(sys, 6u).current_price == listingAt(mirror, 6u).current_price);

  // Different listings drift out of phase.
  bool phase_seen = false;
  for (const MarketListing& listing : sys.market()) {
    if (!nearlyEqual(listing.demand_index, listingAt(sys, 1u).demand_index, 1e-6)) {
      phase_seen = true;
    }
  }
  assert(phase_seen);

  // Buying decrements stock, charges the listed price and nudges demand up.
  std::uint32_t credits = 5000u;
  std::string log;
  CraftOutputKind kind = CraftOutputKind::AmmoAp;
  const std::uint16_t stock_before = listingAt(sys, 1u).stock;
  const std::uint32_t price_before = listingAt(sys, 1u).current_price;
  const double demand_before = listingAt(sys, 1u).demand_index;

  assert(sys.buyMarketListing(1u, credits, &kind, &log));
  assert(kind == CraftOutputKind::AmmoAp);
  assert(credits == 5000u - price_before);
  assert(listingAt(sys, 1u).stock == stock_before - 1u);
  assert(listingAt(sys, 1u).demand_index >= demand_before);
  assert(listingAt(sys, 1u).demand_index <= 1.55);
  assert(!log.empty());

  // Buying everything drains the stock, then fails cleanly.
  while (listingAt(sys, 1u).stock > 0u) {
    assert(sys.buyMarketListing(1u, credits, &kind, &log));
  }
  const std::uint32_t credits_drained = credits;
  assert(!sys.buyMarketListing(1u, credits, &kind, &log));
  assert(credits == credits_drained);

  // Unknown listing ids and insufficient credits fail cleanly.
  assert(!sys.buyMarketListing(77u, credits, &kind, &log));
  std::uint32_t broke = 1u;
  assert(!sys.buyMarketListing(2u, broke, &kind, &log));
  assert(broke == 1u);

  // Selling parts pays the fixed resale rates.
  std::uint32_t wallet = 100u;
  sys.profileMut().scrap_parts = 10u;
  sys.profileMut().electronics_parts = 4u;
  const std::uint32_t earned = sys.sellPartsOnMarket(10u, 4u, wallet);
  assert(earned == 10u * 35u + 4u * 85u);
  assert(wallet == 100u + earned);
  assert(sys.profile().scrap_parts == 0u);
  assert(sys.profile().electronics_parts == 0u);

  // Selling more than owned only sells what is available.
  sys.profileMut().scrap_parts = 3u;
  sys.profileMut().electronics_parts = 1u;
  const std::uint32_t partial = sys.sellPartsOnMarket(99u, 99u, wallet);
  assert(partial == 3u * 35u + 1u * 85u);
  assert(sys.profile().scrap_parts == 0u);

  // Selling nothing is a no-op.
  const std::uint32_t wallet_before = wallet;
  assert(sys.sellPartsOnMarket(5u, 5u, wallet) == 0u);
  assert(wallet == wallet_before);
}

void testProfileJsonRoundTrip() {
  HideoutAndEconomySystem sys{};
  std::uint32_t credits = 90000u;
  std::string log;

  sys.profileMut().callsign = "OP\"R \\ UNIT-7\tZULU";
  sys.profileMut().clan_tag = "[PE-LAB]";
  sys.profileMut().raids_extracted = 27u;
  sys.profileMut().kills_total = 456u;
  sys.profileMut().headshots_total = 133u;
  sys.profileMut().best_killhouse_s = 42.375;
  sys.profileMut().best_moa = 0.73;
  sys.profileMut().scrap_parts = 200u;
  sys.profileMut().electronics_parts = 100u;

  // Level up a few times and upgrade every module to a distinct level.
  sys.profileMut().addXp(1200u);
  assert(sys.profile().level >= 3u);

  assert(sys.upgradeModule(HideoutModuleKind::Workbench, credits, &log));
  assert(sys.upgradeModule(HideoutModuleKind::MedStation, credits, &log));
  assert(sys.upgradeModule(HideoutModuleKind::MedStation, credits, &log));
  assert(sys.upgradeModule(HideoutModuleKind::Generator, credits, &log));
  assert(sys.upgradeModule(HideoutModuleKind::ShootingRange, credits, &log));
  assert(sys.upgradeModule(HideoutModuleKind::ShootingRange, credits, &log));
  assert(sys.upgradeModule(HideoutModuleKind::ShootingRange, credits, &log));

  const std::uint32_t stash_credits = 7654u;
  const std::string saved = sys.saveProfileJson(stash_credits);

  // Compact single-line contract.
  assert(saved.front() == '{');
  assert(saved.back() == '}');
  assert(saved.find('\n') == std::string::npos);
  assert(saved.find('\r') == std::string::npos);
  for (const char c : saved) {
    const unsigned char uc = static_cast<unsigned char>(c);
    assert(uc >= 0x20u && uc <= 0x7Eu);
  }
  assert(saved.find("\"hideout\":[") != std::string::npos);
  assert(saved.find("\"stash_credits\":7654") != std::string::npos);
  assert(saved.find("\\\"") != std::string::npos);  // escaped quote in callsign
  assert(saved.find("\\\\") != std::string::npos);  // escaped backslash
  assert(saved.find("\\t") != std::string::npos);   // escaped tab

  // Round-trip into a fresh system.
  HideoutAndEconomySystem restored{};
  std::uint32_t restored_stash = 0u;
  std::string why = "unset";
  assert(restored.loadProfileJson(saved, &restored_stash, &why));
  assert(why.empty());
  assert(restored_stash == stash_credits);

  assert(restored.profile().callsign == sys.profile().callsign);
  assert(restored.profile().clan_tag == sys.profile().clan_tag);
  assert(restored.profile().level == sys.profile().level);
  assert(restored.profile().xp == sys.profile().xp);
  assert(restored.profile().raids_extracted == 27u);
  assert(restored.profile().kills_total == 456u);
  assert(restored.profile().headshots_total == 133u);
  assert(restored.profile().scrap_parts == sys.profile().scrap_parts);
  assert(restored.profile().electronics_parts == sys.profile().electronics_parts);
  assert(nearlyEqual(restored.profile().best_killhouse_s, 42.375));
  assert(nearlyEqual(restored.profile().best_moa, 0.73));

  // All five hideout levels survive the trip, in enum order.
  for (std::size_t i = 0; i < sys.modules().size(); ++i) {
    assert(restored.modules()[i].level == sys.modules()[i].level);
    assert(restored.modules()[i].kind == sys.modules()[i].kind);
    assert(restored.modules()[i].name == sys.modules()[i].name);
  }
  assert(restored.modules()[0].level == 1u);
  assert(restored.modules()[1].level == 2u);
  assert(restored.modules()[2].level == 1u);
  assert(restored.modules()[3].level == 0u);
  assert(restored.modules()[4].level == 3u);

  // Derived state is recomputed from the restored levels.
  assert(nearlyEqual(restored.computeBonuses().repair_cost_scale,
                     sys.computeBonuses().repair_cost_scale));
  assert(nearlyEqual(restored.computeBonuses().heal_speed_scale,
                     sys.computeBonuses().heal_speed_scale));
  assert(nearlyEqual(restored.computeBonuses().recoil_control_scale,
                     sys.computeBonuses().recoil_control_scale));
  assert(restored.computeBonuses().extra_stash_slots ==
         sys.computeBonuses().extra_stash_slots);
  assert(!restored.computeBonuses().craft_tier2_unlocked);

  // Restored upgrade costs continue the ladder rather than restarting it.
  assert(moduleAt(restored, HideoutModuleKind::Workbench).next_credits_cost == 500u);
  assert(moduleAt(restored, HideoutModuleKind::MedStation).next_credits_cost == 900u);
  assert(moduleAt(sys, HideoutModuleKind::ShootingRange).next_credits_cost == 0u);
  assert(moduleAt(restored, HideoutModuleKind::ShootingRange).bonus_summary.find("MAX LEVEL") !=
         std::string::npos);

  // Saving the restored state reproduces the identical payload.
  assert(restored.saveProfileJson(stash_credits) == saved);

  // Loading the same document twice is idempotent.
  std::uint32_t second_stash = 0u;
  assert(restored.loadProfileJson(saved, &second_stash, nullptr));
  assert(second_stash == stash_credits);

  // Default profile JSON is also single-line and self-consistent.
  HideoutAndEconomySystem plain{};
  const std::string plain_json = plain.saveProfileJson(0u);
  assert(plain_json.find('\n') == std::string::npos);
  HideoutAndEconomySystem plain_restored{};
  assert(plain_restored.loadProfileJson(plain_json, nullptr, nullptr));
  assert(plain_restored.profile().callsign == plain.profile().callsign);
  assert(plain_restored.modules()[0].level == 0u);
}

void testProfileJsonRejection() {
  HideoutAndEconomySystem sys{};
  sys.profileMut().callsign = "KEEP-ME";
  sys.profileMut().kills_total = 12u;
  const std::uint32_t stash_before = 4321u;

  const std::string good = sys.saveProfileJson(stash_before);

  const std::vector<std::string> bad_documents = {
      "",
      "   ",
      "not json",
      "null",
      "[]",
      good.substr(0u, good.size() - 1u),                                    // truncated
      good + "trailing",                                                    // trailing garbage
      "{\"version\":99}",                                                   // missing fields
      "{\"callsign\":\"A\"}",                                               // missing level
      "{\"version\":1,\"callsign\":\"A\",\"clan_tag\":\"B\",\"level\":0}",    // level too low
      "{\"version\":1,\"callsign\":\"A\",\"clan_tag\":\"B\",\"level\":1,"
      "\"xp\":-5}",
      "{\"version\":1,\"callsign\":7,\"clan_tag\":\"B\"}",                  // wrong type
      "{\"version\":1,\"callsign\":\"A\",\"clan_tag\":\"B\",\"level\":1,"
      "\"xp\":0,\"raids\":0,\"kills\":0,\"headshots\":0,\"scrap\":0,"
      "\"electronics\":0,\"best_killhouse_s\":0,\"best_moa\":0,"
      "\"stash_credits\":0,\"hideout\":[0,0,0]}",                            // wrong arity
      "{\"version\":1,\"callsign\":\"A\",\"clan_tag\":\"B\",\"level\":1,"
      "\"xp\":0,\"raids\":0,\"kills\":0,\"headshots\":0,\"scrap\":0,"
      "\"electronics\":0,\"best_killhouse_s\":0,\"best_moa\":0,"
      "\"stash_credits\":0,\"hideout\":[0,0,0,0,9]}",                        // level too high
      "{\"version\":1,\"callsign\":\"A\",\"clan_tag\":\"B\",\"level\":1,"
      "\"xp\":0,\"raids\":0,\"kills\":0,\"headshots\":0,\"scrap\":0,"
      "\"electronics\":0,\"best_killhouse_s\":\"NaN\",\"best_moa\":0,"
      "\"stash_credits\":0,\"hideout\":[0,0,0,0,0]}",                        // wrong type
      "{\"version\":1,\"callsign\":\"unterminated}",
  };

  for (const std::string& document : bad_documents) {
    std::uint32_t out_stash = 999u;
    std::string why;
    const bool ok = sys.loadProfileJson(document, &out_stash, &why);
    assert(!ok);
    assert(!why.empty());
    // Rejection must not corrupt the live state.
    assert(sys.profile().callsign == "KEEP-ME");
    assert(sys.profile().kills_total == 12u);
    assert(sys.modules()[0].level == 0u);
    assert(out_stash == 999u);
  }

  // The live system still loads its own valid document afterwards.
  std::uint32_t stash_after = 0u;
  std::string why_after;
  assert(sys.loadProfileJson(good, &stash_after, &why_after));
  assert(stash_after == stash_before);
  assert(sys.profile().callsign == "KEEP-ME");
}

int runAll() {
  testXpProgression();
  std::puts("[ok] xp progression");
  testHideoutDefaults();
  std::puts("[ok] hideout defaults and tables");
  testUpgradePathAndBonuses();
  std::puts("[ok] hideout upgrades and bonuses");
  testWorkbenchGatingAndCrafting();
  std::puts("[ok] workbench gating and crafting");
  testStep16CountermeasureRecipesAndMarket();
  std::puts("[ok] step16 countermeasure recipes and market");
  testStep18WildlifeCraftRecipes();
  std::puts("[ok] step18 wildlife craft recipes");
  testDynamicFleaMarket();
  std::puts("[ok] dynamic flea market");
  testProfileJsonRoundTrip();
  std::puts("[ok] profile json round-trip");
  testProfileJsonRejection();
  std::puts("[ok] profile json rejection");
  return 0;
}

}  // namespace

int main() {
  return runAll();
}
