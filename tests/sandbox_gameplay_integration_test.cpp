// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "adapters/ecosystem_bridges.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "input/actionmap.h"
#include "net/sim_loopback.hpp"
#include "render/combat_hud.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

namespace {

using namespace shooter;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testActionMapCustomBindingsAdsLookAndJsonRoundTrip() {
  fs::input::ActionMap map;
  map.loadDefaultShooterProfile();
  map.bindKey("on_foot", "interact", "KeyE");
  map.bindKey("on_foot", "cycle_attachment", "KeyF");
  map.bindKey("on_foot", "use_plate", "Digit4");
  map.bindKey("on_foot", "use_medkit", "Digit5");
  map.bindKey("on_foot", "toggle_mode", "KeyM");

  fs::input::LookSettings look{};
  look.sensitivity = 0.0022;
  look.adsSensitivityScale = 0.55;
  look.invertY = false;
  map.setLookSettings(look);

  // Edge detection for custom gameplay actions.
  assert(!map.wasPressed("interact"));
  map.feedKey("KeyE", true);
  map.beginTick();
  assert(map.isDown("interact"));
  assert(map.wasPressed("interact"));
  map.beginTick();
  assert(map.isDown("interact"));
  assert(!map.wasPressed("interact"));
  map.feedKey("KeyE", false);
  map.beginTick();
  assert(!map.isDown("interact"));
  assert(map.wasReleased("interact"));

  map.feedKey("KeyF", true);
  map.feedKey("Digit4", true);
  map.feedKey("Digit5", true);
  map.feedKey("KeyM", true);
  map.beginTick();
  assert(map.wasPressed("cycle_attachment"));
  assert(map.wasPressed("use_plate"));
  assert(map.wasPressed("use_medkit"));
  assert(map.wasPressed("toggle_mode"));
  map.clearHeldState();
  map.beginTick();

  // Axes from default shooter profile.
  map.feedKey("KeyW", true);
  map.feedKey("KeyD", true);
  map.beginTick();
  assert(nearlyEqual(map.axis("move_y"), 1.0));
  assert(nearlyEqual(map.axis("move_x"), 1.0));
  map.clearHeldState();
  map.beginTick();

  // Mouse delta scaling with ADS.
  map.feedMouseDelta(100.0, -50.0);
  const auto hip_delta = map.consumeLookDelta(false);
  assert(nearlyEqual(hip_delta.first, -100.0 * 0.0022));
  assert(nearlyEqual(hip_delta.second, 50.0 * 0.0022));
  const auto drained = map.consumeLookDelta(false);
  assert(nearlyEqual(drained.first, 0.0));
  assert(nearlyEqual(drained.second, 0.0));

  map.feedMouseDelta(100.0, -50.0);
  const auto ads_delta = map.consumeLookDelta(true);
  assert(nearlyEqual(ads_delta.first, -100.0 * 0.0022 * 0.55));
  assert(nearlyEqual(ads_delta.second, 50.0 * 0.0022 * 0.55));

  // JSON serialization & deserialization round-trip.
  const std::string json = map.toJson();
  fs::input::ActionMap restored;
  restored.loadDefaultShooterProfile();
  restored.clearActionBindings("on_foot", "interact");
  assert(restored.fromJson(json));

  assert(restored.activeProfile() == "on_foot");
  assert(nearlyEqual(restored.lookSettings().sensitivity, 0.0022));
  assert(nearlyEqual(restored.lookSettings().adsSensitivityScale, 0.55));
  restored.feedKey("KeyE", true);
  restored.feedKey("Digit4", true);
  restored.feedKey("KeyM", true);
  restored.beginTick();
  assert(restored.wasPressed("interact"));
  assert(restored.wasPressed("use_plate"));
  assert(restored.wasPressed("toggle_mode"));

  std::printf("[PASS] ActionMap custom gameplay actions, ADS look scaling, and JSON round-trip\n");
}

void testLiveWorldAdaptersInventoryLootAndModes() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe);

  adapters::CalibratedBallisticsAdapter ballistics{};
  adapters::BodySimRigAdapter rig{};
  net::AuthoritativeCellWorld server{};
  server.setWorldBvh(&bvh);
  server.setImpactBallistics(&ballistics);
  server.setCharacterProxy(&rig);
  server.setLagCompensationEnabled(true);

  const EntityId local_id = server.spawnPlayer(spec.player_spawn_pos, 0);
  (void)local_id;
  assert(server.findPlayer(local_id) != nullptr);

  // WorldLootRegistry + PlayerInventory pickup.
  gameplay::PlayerInventory inv{};
  inv.grantDefaultKit();
  gameplay::WorldLootRegistry loot{};

  gameplay::LootItem intel{};
  intel.item_id = 1;
  intel.kind = gameplay::LootItemKind::ValuableIntel;
  intel.quantity = 2;
  intel.value_credits = 600;
  intel.label = "Intel Case";
  loot.spawnDrop({spec.player_spawn_pos.x + 1.2, 0.0, spec.player_spawn_pos.z}, intel);

  gameplay::LootItem plate{};
  plate.item_id = 2;
  plate.kind = gameplay::LootItemKind::ArmorPlate;
  plate.quantity = 1;
  plate.value_credits = 120;
  plate.label = "ArmorPlate";
  loot.spawnDrop({spec.player_spawn_pos.x + 2.4, 0.0, spec.player_spawn_pos.z}, plate);

  gameplay::LootItem picked{};
  assert(loot.tryPickupNearest(spec.player_spawn_pos, 3.0, inv, &picked));
  assert(picked.kind == gameplay::LootItemKind::ValuableIntel);
  assert(inv.backpackValue() == 1200u);
  assert(loot.tryPickupNearest(spec.player_spawn_pos, 3.0, inv, &picked));
  assert(picked.kind == gameplay::LootItemKind::ArmorPlate);
  assert(inv.armor_plates == 3u);
  assert(!loot.tryPickupNearest(spec.player_spawn_pos, 3.0, inv, &picked));

  // Curated attachment presets via applyAttachments.
  gameplay::WeaponLoadoutModifiers mods{};
  const weapons::WeaponSpec mod_spec = gameplay::applyAttachments(
      weapons::presetCarbine556(),
      {gameplay::AttachmentKind::Scope4x,
       gameplay::AttachmentKind::ExtendedMag,
       gameplay::AttachmentKind::Suppressor},
      &mods);
  assert(mods.suppressed);
  assert(nearlyEqual(mods.sound_range_scale, 0.40));
  assert(mods.bonus_mag_capacity == 15u);
  assert(mod_spec.mag_capacity == 45u);
  assert(nearlyEqual(mod_spec.ads_fov_scale, 0.25));

  // Live AuthoritativeCellWorld tick with adapters active.
  bool any_shot = false;
  for (int i = 0; i < 5; ++i) {
    InputCmd cmd{};
    cmd.tick = static_cast<Tick>(i + 1);
    cmd.sequence = static_cast<std::uint32_t>(i + 1);
    cmd.buttons = InputButton::kFire;
    server.submitInput(local_id, cmd);
    server.stepTick();
    if (!server.lastTickShots().empty()) {
      any_shot = true;
    }
  }
  assert(any_shot);

  // Domination mode: Team 0 captures zone A and scores.
  gameplay::GameModeController modes{};
  modes.initDomination(100.0);
  modes.addCaptureZone("A", {0.0, 0.0, 0.0}, 6.0);
  CharacterProxyState cap{};
  cap.entity_id = 10;
  cap.team_id = 0;
  cap.position = {1.0, 0.0, 0.0};
  cap.alive = true;
  std::vector<CharacterProxyState> cap_chars{cap};
  for (int i = 0; i < 40; ++i) {
    modes.stepDomination(cap_chars, 0.1);
  }
  assert(modes.captureZones()[0].owner_team == 0);
  for (int i = 0; i < 10; ++i) {
    modes.stepDomination(cap_chars, 0.1);
  }
  assert(modes.teamScore(0) > 0.0);

  // Extraction mode: hold zone and bank credits receipt.
  modes.initExtraction();
  modes.addExtractionZone("LZ", {0.0, 0.0, 0.0}, 5.0, 2.0);
  std::unordered_map<EntityId, gameplay::PlayerInventory> invs;
  invs[cap.entity_id] = inv;
  std::vector<gameplay::ExtractionReceipt> receipts;
  for (int i = 0; i < 22; ++i) {
    modes.stepExtraction(cap_chars, invs, 0.1, receipts);
  }
  assert(receipts.size() == 1u);
  assert(receipts[0].player_id == cap.entity_id);
  assert(receipts[0].credits_extracted == 1200u);
  assert(invs[cap.entity_id].extracted_credits == 1200u);
  assert(invs[cap.entity_id].backpackValue() == 0u);

  std::printf("[PASS] Live AuthoritativeCellWorld adapters, inventory/loot, attachments, and game modes\n");
}

#if SH_HAS_PROGRESSIVE_ENGINE

std::size_t countNonZeroAlphaInBox(const std::vector<std::uint8_t>& rgba,
                                   int w,
                                   int h,
                                   int x0,
                                   int y0,
                                   int x1,
                                   int y1) {
  assert(rgba.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
  const int cx0 = std::max(0, x0);
  const int cy0 = std::max(0, y0);
  const int cx1 = std::min(w, x1);
  const int cy1 = std::min(h, y1);
  std::size_t count = 0u;
  for (int y = cy0; y < cy1; ++y) {
    for (int x = cx0; x < cx1; ++x) {
      const std::size_t idx =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
           static_cast<std::size_t>(x)) *
          4u;
      if (rgba[idx + 3u] > 0u) {
        ++count;
      }
    }
  }
  return count;
}

void testCombatHudStep5PaintingAndSceneSync() {
  // 1) CombatHudRenderer painting full Step-5 Domination HUD.
  render::CombatHudRenderer hud;
  hud.init(800, 450);
  render::CombatHudState state{};
  state.map_label = "PARKHAUS";
  state.mode_label = "DOMINATION";
  state.team0_score = 42.0;
  state.team1_score = 18.0;
  state.winner_team = -1;
  state.zones = {
      render::HudZoneBadge{"A", 0, 1.0, false},
      render::HudZoneBadge{"B", 1, -1.0, false},
      render::HudZoneBadge{"C", -1, 0.4, true},
  };
  state.attachment_summary = "[SUPP + REDDOT + GRIP]";
  state.armor_plates = 3u;
  state.medkits = 2u;
  state.consumable_progress = 0.45;
  state.consumable_label = "INSERTING ARMOR PLATE";

  hud.paint(state);
  const auto& dom_pixels = hud.rgbaPixels();
  assert(dom_pixels.size() == static_cast<std::size_t>(800 * 450 * 4));
  assert(countNonZeroAlphaInBox(dom_pixels, 800, 450, 200, 44, 600, 170) > 0u);
  assert(countNonZeroAlphaInBox(dom_pixels, 800, 450, 540, 326, 784, 434) > 0u);
  assert(countNonZeroAlphaInBox(dom_pixels, 800, 450, 16, 326, 244, 434) > 0u);
  assert(countNonZeroAlphaInBox(dom_pixels, 800, 450, 260, 260, 540, 320) > 0u);

  // 2) CombatHudRenderer painting Extraction HUD with progress bar and banner.
  render::CombatHudState ext_state{};
  ext_state.map_label = "RANGE";
  ext_state.mode_label = "EXTRACTION";
  ext_state.backpack_credits = 1250;
  ext_state.extracted_credits = 500;
  ext_state.extraction_progress = 0.72;
  ext_state.consumable_progress = 0.30;
  ext_state.consumable_label = "APPLYING MEDKIT";
  hud.paint(ext_state);
  assert(countNonZeroAlphaInBox(hud.rgbaPixels(), 800, 450, 200, 44, 600, 150) > 0u);

  // 3) ShooterPeScene::syncObjectivesAndLoot populating zone_meshes & loot_meshes.
  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe);
  assert(spec.bvh_triangle_count > 100u);
  assert(pe.scene != nullptr && pe.dynamic_group != nullptr);

  gameplay::GameModeController modes{};
  modes.initDomination(100.0);
  modes.addCaptureZone("A", {-8.0, 0.0, 4.0}, 5.0);
  modes.addCaptureZone("B", {0.0, 0.0, -8.0}, 5.0);
  modes.addCaptureZone("C", {8.0, 0.0, -16.0}, 5.0);

  gameplay::WorldLootRegistry loot{};
  gameplay::LootItem intel{};
  intel.item_id = 1;
  intel.kind = gameplay::LootItemKind::ValuableIntel;
  intel.label = "Intel";
  loot.spawnDrop({1.0, 0.0, 4.0}, intel);

  gameplay::LootItem med{};
  med.item_id = 2;
  med.kind = gameplay::LootItemKind::Medkit;
  med.label = "Medkit";
  loot.spawnDrop({2.0, 0.0, 4.0}, med);

  const std::size_t dyn_before = pe.dynamic_group->children.size();
  pe.syncObjectivesAndLoot(modes, loot, 1.5);
  assert(pe.zone_ring_geometry != nullptr);
  assert(pe.loot_crate_geometry != nullptr);
  assert(pe.zone_meshes.size() == 3u);
  assert(pe.loot_meshes.size() == 2u);
  assert(pe.dynamic_group->children.size() == dyn_before + 5u);
  for (const auto& zm : pe.zone_meshes) {
    assert(zm != nullptr && zm->visible);
  }
  for (const auto& lm : pe.loot_meshes) {
    assert(lm != nullptr && lm->visible);
  }

  // Switch to Extraction mode on same scene and verify extraction beacon pillar sync.
  modes.initExtraction();
  modes.addExtractionZone("LZ", {0.0, 0.0, 12.0}, 4.5, 5.0);
  pe.syncObjectivesAndLoot(modes, loot, 2.0);
  assert(pe.zone_meshes.size() == 3u);
  assert(pe.zone_meshes[0]->visible);
  assert(!pe.zone_meshes[1]->visible);
  assert(!pe.zone_meshes[2]->visible);

  std::printf("[PASS] CombatHudRenderer Step-5 paint and ShooterPeScene objective/loot sync\n");
}

#else

void testHeadlessFallback() {
  std::printf("[SKIP] PE scene/HUD render sync requires SH_HAS_PROGRESSIVE_ENGINE\n");
}

#endif

}  // namespace

int main() {
  testActionMapCustomBindingsAdsLookAndJsonRoundTrip();
  testLiveWorldAdaptersInventoryLootAndModes();
#if SH_HAS_PROGRESSIVE_ENGINE
  testCombatHudStep5PaintingAndSceneSync();
#else
  testHeadlessFallback();
#endif
  std::printf("sandbox_gameplay_integration_test passed\n");
  return 0;
}
