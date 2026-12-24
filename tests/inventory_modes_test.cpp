// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "gameplay/inventory_and_modes.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::weapons;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testAttachments() {
  const WeaponSpec base = presetCarbine556();

  // Suppressor: sound_range_scale *= 0.40, recoil_scale *= 0.90, suppressed = true.
  {
    WeaponLoadoutModifiers mods{};
    const WeaponSpec spec =
        applyAttachments(base, {AttachmentKind::Suppressor}, &mods);
    assert(mods.suppressed);
    assert(nearlyEqual(mods.sound_range_scale, 0.40));
    assert(nearlyEqual(mods.recoil_scale, 0.90));
    assert(nearlyEqual(spec.recoil_pitch_rad, base.recoil_pitch_rad * 0.90));
    assert(nearlyEqual(spec.recoil_yaw_std_rad, base.recoil_yaw_std_rad * 0.90));
  }

  // RedDotOptic: ads_fov_scale = min(ads_fov_scale, 0.72), spread_scale *= 0.92,
  // ads_in_time_s *= 0.90.
  {
    WeaponLoadoutModifiers mods{};
    const WeaponSpec spec =
        applyAttachments(base, {AttachmentKind::RedDotOptic}, &mods);
    assert(!mods.suppressed);
    assert(nearlyEqual(mods.ads_fov_scale, 0.65));
    assert(nearlyEqual(mods.spread_scale, 0.92));
    assert(nearlyEqual(spec.ads_in_time_s, base.ads_in_time_s * 0.90));
    assert(nearlyEqual(spec.ads_fov_scale, 0.65));
    assert(nearlyEqual(spec.spread_hip_base_rad, base.spread_hip_base_rad * 0.92));
    assert(nearlyEqual(spec.spread_ads_base_rad, base.spread_ads_base_rad * 0.92));

    WeaponSpec wide_base = base;
    wide_base.ads_fov_scale = 0.90;
    WeaponLoadoutModifiers wide_mods{};
    const WeaponSpec wide_spec =
        applyAttachments(wide_base, {AttachmentKind::RedDotOptic}, &wide_mods);
    assert(nearlyEqual(wide_mods.ads_fov_scale, 0.72));
    assert(nearlyEqual(wide_spec.ads_fov_scale, 0.72));
  }

  // Scope4x: ads_fov_scale = 0.25, spread_scale *= 0.65, ads_in_time_s *= 1.35.
  {
    WeaponLoadoutModifiers mods{};
    const WeaponSpec spec =
        applyAttachments(base, {AttachmentKind::Scope4x}, &mods);
    assert(nearlyEqual(mods.ads_fov_scale, 0.25));
    assert(nearlyEqual(mods.spread_scale, 0.65));
    assert(nearlyEqual(spec.ads_fov_scale, 0.25));
    assert(nearlyEqual(spec.ads_in_time_s, base.ads_in_time_s * 1.35));
    assert(nearlyEqual(spec.spread_hip_base_rad, base.spread_hip_base_rad * 0.65));
    assert(nearlyEqual(spec.spread_ads_base_rad, base.spread_ads_base_rad * 0.65));
  }

  // ExtendedMag: bonus_mag_capacity += 15, reload_tactical_s *= 1.12,
  // reload_empty_s *= 1.12.
  {
    WeaponLoadoutModifiers mods{};
    const WeaponSpec spec =
        applyAttachments(base, {AttachmentKind::ExtendedMag}, &mods);
    assert(mods.bonus_mag_capacity == 15);
    assert(spec.mag_capacity == static_cast<std::uint16_t>(base.mag_capacity + 15));
    assert(nearlyEqual(spec.reload_tactical_s, base.reload_tactical_s * 1.12));
    assert(nearlyEqual(spec.reload_empty_s, base.reload_empty_s * 1.12));
  }

  // VerticalGrip: recoil_scale *= 0.78, spread_scale *= 0.90.
  {
    WeaponLoadoutModifiers mods{};
    const WeaponSpec spec =
        applyAttachments(base, {AttachmentKind::VerticalGrip}, &mods);
    assert(nearlyEqual(mods.recoil_scale, 0.78));
    assert(nearlyEqual(mods.spread_scale, 0.90));
    assert(nearlyEqual(spec.recoil_pitch_rad, base.recoil_pitch_rad * 0.78));
    assert(nearlyEqual(spec.recoil_yaw_std_rad, base.recoil_yaw_std_rad * 0.78));
    assert(nearlyEqual(spec.spread_hip_base_rad, base.spread_hip_base_rad * 0.90));
    assert(nearlyEqual(spec.spread_ads_base_rad, base.spread_ads_base_rad * 0.90));
  }

  // Combined loadout composes all modifiers cleanly.
  {
    WeaponLoadoutModifiers mods{};
    const WeaponSpec spec = applyAttachments(
        base,
        {AttachmentKind::Suppressor, AttachmentKind::Scope4x,
         AttachmentKind::ExtendedMag, AttachmentKind::VerticalGrip},
        &mods);
    assert(mods.suppressed);
    assert(nearlyEqual(mods.sound_range_scale, 0.40));
    assert(nearlyEqual(mods.recoil_scale, 0.90 * 0.78));
    assert(nearlyEqual(mods.spread_scale, 0.65 * 0.90));
    assert(nearlyEqual(mods.ads_fov_scale, 0.25));
    assert(mods.bonus_mag_capacity == 15);
    assert(spec.mag_capacity == static_cast<std::uint16_t>(base.mag_capacity + 15));
  }

  std::printf("[PASS] applyAttachments for all five attachment kinds\n");
}

void testInventoryConsumablesAndLoot() {
  PlayerInventory inv;
  inv.grantDefaultKit();
  assert(inv.ammo_by_caliber[1] == 120);
  assert(inv.ammo_by_caliber[2] == 60);
  assert(inv.ammo_by_caliber[3] == 40);
  assert(inv.armor_plates == 2);
  assert(inv.medkits == 1);

  WorldLootRegistry registry;

  // Spawn overlapping drops to verify nearest-pickup selection.
  LootItem ammo_box{};
  ammo_box.item_id = 10;
  ammo_box.kind = LootItemKind::AmmoBox;
  ammo_box.subtype = 1;
  ammo_box.quantity = 30;
  ammo_box.label = "556_ammo";
  registry.spawnDrop({1.2, 0.0, 0.0}, ammo_box);

  LootItem plate_item{};
  plate_item.item_id = 11;
  plate_item.kind = LootItemKind::ArmorPlate;
  plate_item.quantity = 1;
  plate_item.label = "plate";
  registry.spawnDrop({0.4, 0.0, 0.0}, plate_item);

  LootItem medkit_item{};
  medkit_item.item_id = 12;
  medkit_item.kind = LootItemKind::Medkit;
  medkit_item.quantity = 1;
  medkit_item.label = "medkit";
  registry.spawnDrop({0.0, 0.0, 0.5}, medkit_item);

  LootItem att_item{};
  att_item.item_id = 13;
  att_item.kind = LootItemKind::Attachment;
  att_item.subtype = static_cast<std::uint16_t>(AttachmentKind::Suppressor);
  att_item.label = "suppressor";
  registry.spawnDrop({0.6, 0.0, 0.0}, att_item);

  LootItem intel_item{};
  intel_item.item_id = 14;
  intel_item.kind = LootItemKind::ValuableIntel;
  intel_item.quantity = 2;
  intel_item.value_credits = 500;
  intel_item.label = "intel";
  registry.spawnDrop({0.8, 0.0, 0.0}, intel_item);

  // Nearest first: plate at 0.4 m, then medkit at 0.5 m, then suppressor at 0.6 m,
  // then intel at 0.8 m, then ammo at 1.2 m.
  LootItem picked{};
  assert(registry.tryPickupNearest({0.0, 0.0, 0.0}, 2.0, inv, &picked));
  assert(picked.kind == LootItemKind::ArmorPlate);
  assert(inv.armor_plates == 3);

  assert(registry.tryPickupNearest({0.0, 0.0, 0.0}, 2.0, inv, &picked));
  assert(picked.kind == LootItemKind::Medkit);
  assert(inv.medkits == 2);

  assert(registry.tryPickupNearest({0.0, 0.0, 0.0}, 2.0, inv, &picked));
  assert(picked.kind == LootItemKind::Attachment);
  assert(inv.primary_attachments.size() == 1u);
  assert(inv.primary_attachments[0] == AttachmentKind::Suppressor);

  assert(registry.tryPickupNearest({0.0, 0.0, 0.0}, 2.0, inv, &picked));
  assert(picked.kind == LootItemKind::ValuableIntel);
  assert(inv.backpack.size() == 1u);
  assert(inv.backpackValue() == 1000);

  assert(registry.tryPickupNearest({0.0, 0.0, 0.0}, 2.0, inv, &picked));
  assert(picked.kind == LootItemKind::AmmoBox);
  assert(inv.ammo_by_caliber[1] == 150);

  // All drops picked up within radius -> returns false.
  assert(!registry.tryPickupNearest({0.0, 0.0, 0.0}, 5.0, inv, &picked));

  // Attachment deduplication via direct pickupItem.
  LootItem dup_att = att_item;
  dup_att.item_id = 15;
  assert(inv.pickupItem(dup_att));
  assert(inv.primary_attachments.size() == 1u);

  // Armor plate insertion: requires damaged armor, takes 1.8 s.
  CharacterProxyState ch{};
  ch.entity_id = 100;
  ch.health = 80.0f;
  ch.armor = 20.0f;
  ch.alive = true;

  assert(inv.startInsertArmorPlate(ch));
  assert(inv.using_plate);
  assert(inv.using_medkit == false);
  assert(!inv.startUseMedkit(ch));  // Blocked while using plate.
  assert(!inv.startInsertArmorPlate(ch));  // Already active.

  inv.stepConsumables(ch, 1.0);
  assert(inv.using_plate);
  assert(nearlyEqual(inv.plate_timer_s, 0.8));
  assert(inv.armor_plates == 3);

  inv.stepConsumables(ch, 0.8);
  assert(!inv.using_plate);
  assert(nearlyEqual(inv.plate_timer_s, 0.0));
  assert(inv.armor_plates == 2);
  assert(nearlyEqual(static_cast<double>(ch.armor), 70.0));

  // Full armor blocks insertion.
  ch.armor = 100.0f;
  assert(!inv.startInsertArmorPlate(ch));

  // Medkit healing: requires damaged health, takes 2.5 s.
  assert(inv.startUseMedkit(ch));
  assert(inv.using_medkit);
  assert(inv.using_plate == false);
  assert(!inv.startInsertArmorPlate(ch));  // Blocked while using medkit.

  inv.stepConsumables(ch, 1.5);
  assert(inv.using_medkit);
  assert(nearlyEqual(inv.medkit_timer_s, 1.0));
  assert(inv.medkits == 2);

  inv.stepConsumables(ch, 1.0);
  assert(!inv.using_medkit);
  assert(nearlyEqual(inv.medkit_timer_s, 0.0));
  assert(inv.medkits == 1);
  assert(nearlyEqual(static_cast<double>(ch.health), 100.0));  // 80 + 60 clamped to 100.

  // Cancellation on death for both consumables.
  ch.health = 30.0f;
  ch.armor = 10.0f;
  assert(inv.startInsertArmorPlate(ch));
  const std::uint8_t plates_before = inv.armor_plates;
  ch.alive = false;
  inv.stepConsumables(ch, 2.0);
  assert(!inv.using_plate);
  assert(nearlyEqual(inv.plate_timer_s, 0.0));
  assert(inv.armor_plates == plates_before);
  assert(nearlyEqual(static_cast<double>(ch.armor), 10.0));

  ch.alive = true;
  assert(inv.startUseMedkit(ch));
  const std::uint8_t medkits_before = inv.medkits;
  ch.alive = false;
  inv.stepConsumables(ch, 3.0);
  assert(!inv.using_medkit);
  assert(nearlyEqual(inv.medkit_timer_s, 0.0));
  assert(inv.medkits == medkits_before);
  assert(nearlyEqual(static_cast<double>(ch.health), 30.0));

  std::printf("[PASS] PlayerInventory pickup, consumable timers, and death cancellation\n");
}

void testDominationMode() {
  GameModeController ctrl;
  ctrl.initDomination(20.0);
  assert(ctrl.mode() == GameModeKind::Domination);
  ctrl.addCaptureZone("A", {0.0, 0.0, 0.0}, 6.0);
  assert(ctrl.captureZones().size() == 1u);

  const double dt = 0.1;

  // Team 0 player inside zone A captures it: rate 0.25/s -> 4.0 s to reach +1.0.
  CharacterProxyState t0{};
  t0.entity_id = 1;
  t0.team_id = 0;
  t0.position = {2.0, 0.0, 0.0};
  t0.alive = true;

  std::vector<CharacterProxyState> chars{t0};
  for (int i = 0; i < 39; ++i) {
    ctrl.stepDomination(chars, dt);
  }
  assert(ctrl.captureZones()[0].owner_team == -1);
  assert(ctrl.captureZones()[0].progress < 1.0);
  assert(ctrl.teamScore(0) == 0.0);

  ctrl.stepDomination(chars, dt);  // 4.0 s total.
  assert(nearlyEqual(ctrl.captureZones()[0].progress, 1.0));
  assert(ctrl.captureZones()[0].owner_team == 0);
  assert(!ctrl.captureZones()[0].contested);

  // Continuously stepping awards 2.0 pts/s after ownership.
  const double score_at_capture = ctrl.teamScore(0);
  for (int i = 0; i < 50; ++i) {  // 5.0 s.
    ctrl.stepDomination(chars, dt);
  }
  assert(nearlyEqual(ctrl.teamScore(0), score_at_capture + 10.0, 1e-3));
  assert(ctrl.winnerTeam() == -1);

  // Team 1 enters zone A -> contested freeze on progress and scoring.
  const double progress_before_contest = ctrl.captureZones()[0].progress;
  const double score_before_contest = ctrl.teamScore(0);
  CharacterProxyState t1{};
  t1.entity_id = 2;
  t1.team_id = 1;
  t1.position = {-2.0, 0.0, 0.0};
  t1.alive = true;
  chars.push_back(t1);

  for (int i = 0; i < 20; ++i) {  // 2.0 s contested.
    ctrl.stepDomination(chars, dt);
  }
  assert(ctrl.captureZones()[0].contested);
  assert(nearlyEqual(ctrl.captureZones()[0].progress, progress_before_contest));
  assert(nearlyEqual(ctrl.teamScore(0), score_before_contest));

  // Team 0 alone remains to finish reaching score_limit_ = 20.0 and wins.
  chars.pop_back();
  for (int i = 0; i < 60; ++i) {  // 6.0 s -> +12.0 pts (total 22.0).
    ctrl.stepDomination(chars, dt);
  }
  assert(ctrl.teamScore(0) >= 20.0);
  assert(ctrl.winnerTeam() == 0);

  // Verify team 1 can capture a fresh zone and secure ownership.
  GameModeController ctrl2;
  ctrl2.initDomination(50.0);
  ctrl2.addCaptureZone("B", {10.0, 0.0, 0.0}, 5.0);
  CharacterProxyState t1_only{};
  t1_only.entity_id = 9;
  t1_only.team_id = 1;
  t1_only.position = {10.0, 0.0, 0.0};
  t1_only.alive = true;
  std::vector<CharacterProxyState> chars2{t1_only};
  for (int i = 0; i < 40; ++i) {
    ctrl2.stepDomination(chars2, dt);
  }
  assert(nearlyEqual(ctrl2.captureZones()[0].progress, -1.0));
  assert(ctrl2.captureZones()[0].owner_team == 1);

  std::printf("[PASS] Domination capture, contest freeze, scoring, and victory\n");
}

void testExtractionMode() {
  GameModeController ctrl;
  ctrl.initExtraction();
  assert(ctrl.mode() == GameModeKind::Extraction);
  ctrl.addExtractionZone("LZ", {50.0, 0.0, 0.0}, 5.0, 5.0);
  assert(ctrl.extractionZones().size() == 1u);

  PlayerInventory inv;
  inv.grantDefaultKit();

  // Two intel items worth 1500 credits total.
  LootItem intel1{};
  intel1.item_id = 1;
  intel1.kind = LootItemKind::ValuableIntel;
  intel1.quantity = 1;
  intel1.value_credits = 900;
  intel1.label = "intel_a";
  inv.pickupItem(intel1);

  LootItem intel2{};
  intel2.item_id = 2;
  intel2.kind = LootItemKind::ValuableIntel;
  intel2.quantity = 1;
  intel2.value_credits = 600;
  intel2.label = "intel_b";
  inv.pickupItem(intel2);

  assert(inv.backpack.size() == 2u);
  assert(inv.backpackValue() == 1500);

  std::unordered_map<EntityId, PlayerInventory> inventories;
  CharacterProxyState player{};
  player.entity_id = 42;
  player.position = {50.0, 0.0, 0.0};
  player.alive = true;
  inventories[player.entity_id] = inv;

  std::vector<CharacterProxyState> chars{player};
  std::vector<ExtractionReceipt> receipts;

  // Hold for 4.75 s (exact binary step): no extraction yet.
  const double dt = 0.125;
  for (int i = 0; i < 38; ++i) {
    ctrl.stepExtraction(chars, inventories, dt, receipts);
  }
  assert(receipts.empty());
  assert(inventories[42].extracted_credits == 0);

  // Step 39 and 40 -> reaches 5.0 s and extracts.
  for (int i = 0; i < 2; ++i) {
    ctrl.stepExtraction(chars, inventories, dt, receipts);
  }
  assert(receipts.size() == 1u);
  assert(receipts[0].player_id == 42);
  assert(receipts[0].credits_extracted == 1500);
  assert(receipts[0].items_extracted == 2u);
  assert(inventories[42].extracted_credits == 1500);
  assert(inventories[42].backpack.empty());
  assert(inventories[42].backpackValue() == 0);
  assert(nearlyEqual(ctrl.extractionZones()[0].player_progress_s.at(42), 0.0));

  // Leaving the zone resets progress back to 0.
  for (int i = 0; i < 16; ++i) {
    ctrl.stepExtraction(chars, inventories, dt, receipts);
  }
  assert(nearlyEqual(ctrl.extractionZones()[0].player_progress_s.at(42), 2.0, 1e-3));
  chars[0].position = {0.0, 0.0, 0.0};
  ctrl.stepExtraction(chars, inventories, dt, receipts);
  assert(nearlyEqual(ctrl.extractionZones()[0].player_progress_s.at(42), 0.0));

  // Death also prevents extraction progress.
  chars[0].position = {50.0, 0.0, 0.0};
  chars[0].alive = false;
  for (int i = 0; i < 50; ++i) {
    ctrl.stepExtraction(chars, inventories, dt, receipts);
  }
  assert(receipts.size() == 1u);

  std::printf("[PASS] Extraction hold timer, receipt issuance, and progress reset\n");
}

}  // namespace

int main() {
  testAttachments();
  testInventoryConsumablesAndLoot();
  testDominationMode();
  testExtractionMode();
  std::printf("inventory_modes_test passed\n");
  return 0;
}
