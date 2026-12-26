// SPDX-License-Identifier: AGPL-3.0-only
//
// Step 19 behavioral & 3D rendering verification test:
// - Extensible multi-level dungeon framework (DungeonDefinition, FloorLayout,
//   RoomNode, AirlockDoor, PowerSwitch, DungeonHazardZone, SquadCheckpoint,
//   LootCache, EncounterWave, VerticalTransition).
// - Interactive 3D tactical building (green/red ghost preview, support validation,
//   resource deduction, seismic & acid destructibility).
// - All 5 physically verified buildables against anomalous physics:
//     1) timber_bridge   -> spans Chasm / AcidVat / ThinIce preventing damage + BVH deck
//     2) grounding_pylon -> measurably suppresses ElectricArc DPS & redirects arcs
//     3) barricade       -> blocks projectiles & charging breachers + BVH cover
//     4) barrel_stove    -> warms squad in -75 C Cryo pocket (halts hypothermia & battery drain)
//     5) baunamesh_relay -> restores jammed subterranean radar/minimap
// - 3D subterranean architecture dressed with Phase-3 Poly Haven CC0 props and
//   ZERO dynamic `fs::Light` objects under `Dungeon3DRenderer`.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "gameplay/dungeon_system.hpp"
#include "render/combat_hud.hpp"
#include "render/dungeon_3d_renderer.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "[FAIL] %s:%d: assertion failed: %s\n", __FILE__,     \
                   __LINE__, #cond);                                             \
      std::exit(1);                                                              \
    }                                                                            \
  } while (0)

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::render;

void testGhostPreviewAndSupportValidation() {
  DungeonSystem sys;
  sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(20u, 10u);
  sys.setBuildMode(true);

  // 1) Valid placement on dry Floor-1 entry hall floor (z=12 -> 3m forward = z=9).
  sys.selectBuildable(BuildableKind::Barricade);
  const BuildGhostPreview g_ok = sys.updateGhostPreview({0.0, 0.0, 12.0}, 0.0, 3.0);
  CHECK(g_ok.active);
  CHECK(g_ok.valid);
  CHECK(g_ok.has_support);
  CHECK(g_ok.enough_resources);

  // 2) Invalid placement: non-bridge structure over Floor-1 Chasm void (z=1.5 -> 3m forward = z=-1.5).
  sys.selectBuildable(BuildableKind::GroundingPylon);
  const BuildGhostPreview g_void = sys.updateGhostPreview({0.0, 0.0, 1.5}, 0.0, 3.0);
  CHECK(g_void.active);
  CHECK(!g_void.valid);
  CHECK(!g_void.has_support);

  // 3) Valid placement: TimberBridge IS allowed to span the Chasm (anchors onto banks at z=+1.3 & -4.3).
  sys.selectBuildable(BuildableKind::TimberBridge);
  const BuildGhostPreview g_bridge = sys.updateGhostPreview({0.0, 0.0, 1.5}, 0.0, 3.0);
  CHECK(g_bridge.active);
  CHECK(g_bridge.valid);
  CHECK(g_bridge.has_support);

  // 3b) Magnetic bridge-snap assist: aiming slightly angled near the Chasm brink snaps squarely across z = -1.5.
  const BuildGhostPreview g_snap = sys.updateGhostPreview({0.3, 0.0, 4.4}, 0.22, 4.6);
  CHECK(g_snap.active);
  CHECK(g_snap.valid);
  CHECK(g_snap.has_support);
  CHECK(std::abs(g_snap.position.z - (-1.5)) < 1e-6);
  CHECK(std::abs(g_snap.yaw_rad) < 1e-6);

  // 4) Invalid placement outside all rooms (deep solid rock at x = 80).
  const BuildGhostPreview g_oob = sys.updateGhostPreview({80.0, 0.0, 10.0}, 0.0, 3.0);
  CHECK(!g_oob.valid);
  CHECK(!g_oob.has_support);

  // 5) Invalid placement when out of resources.
  sys.setResources(0u, 0u);
  sys.selectBuildable(BuildableKind::Barricade);
  const BuildGhostPreview g_poor = sys.updateGhostPreview({0.0, 0.0, 12.0}, 0.0, 3.0);
  CHECK(!g_poor.valid);
  CHECK(!g_poor.enough_resources);
  std::string why;
  CHECK(sys.tryPlaceSelected(&why) == 0u);
  CHECK(!why.empty());

  std::printf("[PASS] Test 1: Green/Red build ghost preview, support & resource validation\n");
}

void testTimberBridgeSpansChasmAcidAndThinIce() {
  DungeonSystem sys;
  sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(40u, 20u);

  // A) Floor-1 Chasm at z = -1.5.
  const Vec3 chasm_center{0.0, 0.0, -1.5};
  DungeonTickInput in{};
  in.player_pos = chasm_center;
  in.dt_s = 0.25;
  const DungeonTickOutput bare_chasm = sys.step(in);
  CHECK(!bare_chasm.supported_by_bridge);
  CHECK(bare_chasm.chasm_damage > 4.0);

  std::string why;
  const std::uint32_t chasm_bridge =
      sys.tryPlaceAt(BuildableKind::TimberBridge, chasm_center, 0.0, &why);
  CHECK(chasm_bridge != 0u);
  CHECK(sys.isSupportedByTimberBridge(chasm_center));
  const DungeonTickOutput spanned_chasm = sys.step(in);
  CHECK(spanned_chasm.supported_by_bridge);
  CHECK(spanned_chasm.chasm_damage == 0.0);

  // Verify the collision BVH now provides a solid walkable bridge deck directly over the Chasm!
  spatial::Bvh3D bvh;
  const std::size_t tris = rebuildDungeonCollisionBvh(sys, bvh);
  CHECK(tris >= 120u);
  RayQuery down{};
  down.origin = {chasm_center.x, 1.5, chasm_center.z};
  down.dir = {0.0, -1.0, 0.0};
  down.t_min = 0.05;
  down.t_max = 3.0;
  down.layer_mask = CollisionLayer::kWorldStatic;
  const RayHit deck_hit = bvh.raycast(down);
  CHECK(deck_hit.hit);
  CHECK(deck_hit.point.y >= -0.05 && deck_hit.point.y <= 0.35);

  // B) Floor-2 AcidVat at z = 2.5 and ThinIce at z = -8.0.
  CHECK(sys.transitionToFloor(2u));
  const Vec3 acid_center{0.0, -18.0, 2.5};
  DungeonTickInput acid_in{};
  acid_in.player_pos = acid_center;
  acid_in.dt_s = 0.25;
  const DungeonTickOutput bare_acid = sys.step(acid_in);
  CHECK(!bare_acid.supported_by_bridge);
  CHECK(bare_acid.acid_damage > 3.0);
  CHECK(bare_acid.acid_vignette_alpha > 0.3);

  const std::uint32_t acid_bridge =
      sys.tryPlaceAt(BuildableKind::TimberBridge, acid_center, 0.0, &why);
  CHECK(acid_bridge != 0u);
  const DungeonTickOutput spanned_acid = sys.step(acid_in);
  CHECK(spanned_acid.supported_by_bridge);
  CHECK(spanned_acid.acid_damage == 0.0);

  // Verify Acid destructibility: acid slowly corrodes the bridge sitting over the AcidVat.
  float hp_before = 0.0f;
  for (const auto& st : sys.builtStructures()) {
    if (st.structure_id == acid_bridge) {
      hp_before = st.hp;
    }
  }
  for (int i = 0; i < 40; ++i) {
    DungeonTickInput idle_in{};
    idle_in.player_pos = {0.0, -18.0, 12.0};
    idle_in.dt_s = 0.25;
    (void)sys.step(idle_in);
  }
  float hp_after = 0.0f;
  for (const auto& st : sys.builtStructures()) {
    if (st.structure_id == acid_bridge) {
      hp_after = st.hp;
    }
  }
  CHECK(hp_after < hp_before);

  // C) Floor-2 ThinIce at z = -8.0: bridge keeps ice intact and deals 0 thin_ice_damage.
  const Vec3 ice_center{0.0, -18.0, -8.0};
  const std::uint32_t ice_bridge =
      sys.tryPlaceAt(BuildableKind::TimberBridge, ice_center, 0.0, &why);
  CHECK(ice_bridge != 0u);
  for (int i = 0; i < 12; ++i) {
    DungeonTickInput ice_in{};
    ice_in.player_pos = ice_center;
    ice_in.dt_s = 0.25;
    const DungeonTickOutput out = sys.step(ice_in);
    CHECK(out.supported_by_bridge);
    CHECK(out.thin_ice_damage == 0.0);
  }

  // Verify enemies on the far side of Floor-1 Chasm cannot Jesus-walk across an unbridged pit!
  {
    DungeonSystem nav_sys;
    nav_sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
    for (int i = 0; i < 40; ++i) {
      DungeonTickInput nav_in{};
      nav_in.player_pos = {0.0, 0.0, 12.0};
      nav_in.dt_s = 0.25;
      (void)nav_sys.step(nav_in);
    }
    CHECK(!nav_sys.activeEnemies().empty());
    for (const auto& en : nav_sys.activeEnemies()) {
      CHECK(en.position.z <= -3.5);
    }
  }

  std::printf("[PASS] Test 2: TimberBridge prevents Chasm/Acid/ThinIce damage, updates BVH, blocks unbridged enemy crossing & corrodes in acid\n");
}

void testGroundingPylonSuppressesElectricArcs() {
  DungeonSystem sys;
  sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(30u, 15u);

  // Floor-1 ElectricArc hazard is centered at {0, 0, -11.5}.
  const Vec3 arc_pos{0.0, 0.0, -11.5};
  double raw_electric_dmg = 0.0;
  for (int i = 0; i < 30; ++i) {
    DungeonTickInput in{};
    in.player_pos = arc_pos;
    in.dt_s = 0.1;
    const DungeonTickOutput out = sys.step(in);
    raw_electric_dmg += out.electric_damage;
  }
  CHECK(raw_electric_dmg >= 15.0);

  // Place a GroundingPylon 3 m away inside the ElectricArc gallery.
  std::string why;
  const std::uint32_t pylon_id =
      sys.tryPlaceAt(BuildableKind::GroundingPylon, {3.0, 0.0, -11.5}, 0.0, &why);
  CHECK(pylon_id != 0u);
  Vec3 tip{};
  const double supp = sys.electricArcSuppressionFactor(arc_pos, &tip);
  CHECK(supp >= 0.85);
  CHECK(tip.y > 2.0);

  double shielded_electric_dmg = 0.0;
  bool saw_grounded_arc = false;
  for (int i = 0; i < 30; ++i) {
    DungeonTickInput in{};
    in.player_pos = arc_pos;
    in.dt_s = 0.1;
    const DungeonTickOutput out = sys.step(in);
    shielded_electric_dmg += out.electric_damage;
    CHECK(out.shielded_by_pylon);
    for (const auto& arc : out.arcs) {
      if (arc.grounded_to_pylon) {
        saw_grounded_arc = true;
      }
    }
  }
  CHECK(saw_grounded_arc);
  CHECK(shielded_electric_dmg <= raw_electric_dmg * 0.25);

  std::printf("[PASS] Test 3: GroundingPylon measurably suppresses ElectricArc DPS (%.1f -> %.1f) & redirects arcs\n",
              raw_electric_dmg, shielded_electric_dmg);
}

void testBarricadeBlocksProjectilesBreachersAndSeismicDestructibility() {
  DungeonSystem sys;
  sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(30u, 15u);

  // Place Barricade inside Floor-1 Entry Chamber at z = 9.0.
  std::string why;
  const std::uint32_t bar_id =
      sys.tryPlaceAt(BuildableKind::Barricade, {0.0, 0.0, 9.0}, 0.0, &why);
  CHECK(bar_id != 0u);

  // 1) Projectile ray from z=13 toward z=5 hits the Barricade cleanly.
  Vec3 hit_pt{};
  std::uint32_t hit_id = 0u;
  CHECK(sys.rayBlockedByBarricade({0.0, 0.8, 13.0}, {0.0, 0.8, 5.0}, &hit_pt, &hit_id));
  CHECK(hit_id == bar_id);
  CHECK(std::abs(hit_pt.z - 9.0) < 0.75);

  // fireShot also stops on the Barricade rather than shooting through it.
  const DungeonShotResult shot = sys.fireShot({0.0, 0.8, 13.0}, {0.0, 0.0, -1.0}, 20.0, 40.0);
  CHECK(shot.hit);
  CHECK(shot.hit_barricade);
  CHECK(!shot.hit_enemy);

  // 2) Charging breacher attempting to pass through the Barricade is physically blocked!
  Vec3 charger_next{0.0, 0.0, 9.1};
  CHECK(sys.resolveEntityBlockedByBarricade({0.0, 0.0, 6.5}, charger_next, 0.55));
  CHECK(charger_next.z <= 8.2);

  // 3) Seismic wave damage degrades & destroys the Barricade.
  std::size_t hit_count = sys.applySeismicWaveDamage({0.0, 0.0, 10.0}, 10.0, 400.0f);
  CHECK(hit_count >= 1u);
  hit_count = sys.applySeismicWaveDamage({0.0, 0.0, 10.0}, 10.0, 400.0f);
  CHECK(!sys.rayBlockedByBarricade({0.0, 0.8, 13.0}, {0.0, 0.8, 5.0}));

  std::printf("[PASS] Test 4: Barricade blocks projectiles & breachers and breaks under seismic waves\n");
}

void testFloorTransitionBarrelStoveAndBaunameshRelay() {
  DungeonSystem sys;
  sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(40u, 20u);

  // 1) Subterranean depth jams radar initially.
  {
    DungeonTickInput in{};
    in.player_pos = {0.0, 0.0, 12.0};
    in.dt_s = 0.1;
    const DungeonTickOutput out = sys.step(in);
    CHECK(!out.radar_online);
    CHECK(out.radar_signal_strength == 0.0);
  }

  // 2) Placing a BaunaMesh Relay restores subterranean radar online!
  std::string why;
  const std::uint32_t relay_id =
      sys.tryPlaceAt(BuildableKind::BaunameshRelay, {2.0, 0.0, 11.0}, 0.0, &why);
  CHECK(relay_id != 0u);
  {
    DungeonTickInput in{};
    in.player_pos = {0.0, 0.0, 12.0};
    in.dt_s = 0.1;
    const DungeonTickOutput out = sys.step(in);
    CHECK(out.radar_online);
    CHECK(out.radar_signal_strength >= 0.90);
  }

  // 3) Activate Floor-1 Power Switch at {7.6, 0.0, -13.0} -> unlocks Airlock & Lift!
  {
    DungeonTickInput in{};
    in.player_pos = {7.6, 0.0, -13.0};
    in.interact_pressed = true;
    in.dt_s = 0.1;
    (void)sys.step(in);
    for (int i = 0; i < 15; ++i) {
      DungeonTickInput wait_in{};
      wait_in.player_pos = {7.6, 0.0, -13.0};
      wait_in.dt_s = 0.1;
      (void)sys.step(wait_in);
    }
    const FloorLayout* f1 = sys.currentFloor();
    CHECK(f1 != nullptr);
    CHECK(!f1->airlocks.empty() && f1->airlocks[0].is_open);
    CHECK(!f1->transitions.empty() && f1->transitions[0].unlocked);
  }

  // 4) Ride the Floor 1 -> Floor 2 vertical lift at {0.0, 0.0, -29.0}!
  {
    DungeonTickInput lift_in{};
    lift_in.player_pos = {0.0, 0.0, -29.0};
    lift_in.interact_pressed = true;
    lift_in.dt_s = 0.1;
    const DungeonTickOutput out = sys.step(lift_in);
    CHECK(out.floor_changed);
    CHECK(out.active_floor_number == 2u);
    CHECK(sys.currentFloorNumber() == 2u);
  }

  // 5) Floor-2 -75 C Cryo Pocket at {4.0, -18.0, -13.0} (well clear of safe pad stove at {-5.4, -21.0}):
  const Vec3 cryo_pos{4.0, -18.0, -13.0};
  double cold_damage = 0.0;
  double coldest_core = 37.0;
  double lowest_bat = 1.0;
  for (int i = 0; i < 45; ++i) {
    DungeonTickInput in{};
    in.player_pos = cryo_pos;
    in.dt_s = 0.2;
    const DungeonTickOutput out = sys.step(in);
    cold_damage += out.cryo_damage;
    coldest_core = std::min(coldest_core, out.core_body_temp_c);
    lowest_bat = std::min(lowest_bat, out.suit_battery_ratio);
    CHECK(out.local_temp_c <= -60.0);
  }
  CHECK(coldest_core < 35.0);
  CHECK(lowest_bat < 0.85);
  CHECK(cold_damage > 10.0);

  // 6) Place a BarrelStove in the Cryo Pocket -> warms to >= +14 C, stops cryo damage, recovers core temp!
  const std::uint32_t stove_id =
      sys.tryPlaceAt(BuildableKind::BarrelStove, {6.0, -18.0, -13.0}, 0.0, &why);
  CHECK(stove_id != 0u);
  double warm_damage = 0.0;
  DungeonTickOutput last_warm{};
  for (int i = 0; i < 30; ++i) {
    DungeonTickInput in{};
    in.player_pos = cryo_pos;
    in.dt_s = 0.2;
    last_warm = sys.step(in);
    warm_damage += last_warm.cryo_damage;
    CHECK(last_warm.warmed_by_stove);
    CHECK(last_warm.local_temp_c >= 14.0);
  }
  CHECK(warm_damage == 0.0);
  CHECK(last_warm.core_body_temp_c > coldest_core + 1.5);

  std::printf("[PASS] Test 5: BaunaMesh Relay restores radar, Lift transitions F1->F2, BarrelStove warms -75 C Cryo pocket\n");
}

void test3DRendererCC0PropsZeroLightsAndHudReserve() {
  // HUD reserve & CombatHudRenderer Step-19 paint check (jammed radar, cryo vignette, build bar).
  CombatHudState hud{};
  hud.dungeon_hud_active = false;
  CHECK(dungeonHudPillReserve(hud) == 0.0);
  hud.dungeon_hud_active = true;
  hud.dungeon_floor_label = "F2 ACID & CRYO -75C";
  hud.dungeon_temp_c = -75.0;
  hud.dungeon_suit_battery = 0.72;
  hud.dungeon_cryo_vignette = 0.85;
  hud.dungeon_radar_online = false;
  hud.dungeon_build_mode = true;
  hud.dungeon_selected_buildable = "BARREL STOVE";
  hud.dungeon_build_hint = "Warms Squad Inside -75 C Cryo Pockets";
  hud.dungeon_ghost_valid = true;
  CHECK(dungeonHudPillReserve(hud) >= 48.0);
  CombatHudRenderer hud_renderer;
  hud_renderer.init(640, 360);
  hud_renderer.paint(hud);
  CHECK(hud_renderer.rgbaPixels().size() == 640u * 360u * 4u);
  hud.dungeon_radar_online = true;
  hud.dungeon_ghost_valid = false;
  hud.dungeon_ghost_reason = "UNSUPPORTED OVER CHASM";
  hud_renderer.paint(hud);
  CHECK(hud_renderer.version() >= 2u);

#if SH_HAS_PROGRESSIVE_ENGINE
  DungeonSystem sys;
  sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(60u, 30u);

  ShooterPeScene pe_scene;
  const std::string models_dir = std::string(SH_SOURCE_DIR) + "/assets/models";
  const std::size_t loaded_props = pe_scene.loadDungeonPropsFromModelsDir(models_dir);
  CHECK(loaded_props == kDungeonPropKindCount);

  spatial::Bvh3D bvh;
  const ArenaGeometrySpec spec = buildDungeonFloorArena(sys, bvh, &pe_scene);
  CHECK(spec.bvh_triangle_count >= 120u);
  CHECK(pe_scene.scene != nullptr);
  CHECK(pe_scene.camera != nullptr);
  CHECK(pe_scene.dungeon_renderer.isInitialized());
  CHECK(pe_scene.dungeon_renderer.stats().cc0_prop_instance_count >= 12u);
  CHECK(pe_scene.dungeon_renderer.stats().static_arch_mesh_count >= 30u);

  // Place all 5 tactical buildables on Floor 1 and enable build ghost preview!
  sys.setBuildMode(true);
  (void)sys.updateGhostPreview({0.0, 0.0, 12.0}, 0.0, 3.0);
  CHECK(sys.tryPlaceAt(BuildableKind::TimberBridge, {0.0, 0.0, -1.5}, 0.0) != 0u);
  CHECK(sys.tryPlaceAt(BuildableKind::GroundingPylon, {3.0, 0.0, -11.5}, 0.0) != 0u);
  CHECK(sys.tryPlaceAt(BuildableKind::Barricade, {0.0, 0.0, 9.0}, 0.0) != 0u);
  CHECK(sys.tryPlaceAt(BuildableKind::BarrelStove, {-3.0, 0.0, 10.0}, 0.0) != 0u);
  CHECK(sys.tryPlaceAt(BuildableKind::BaunameshRelay, {3.0, 0.0, 10.0}, 0.0) != 0u);

  pe_scene.syncDungeon(sys, 1.25);
  CHECK(pe_scene.dungeon_renderer.stats().built_structure_mesh_count == 5u);
  CHECK(pe_scene.dungeon_renderer.countLightsUnderRoot() == 0u);
  CHECK(pe_scene.dungeon_renderer.stats().dynamic_light_count == 0u);

  // Verify Floor-2 Transition + clean hot-swap & zero dynamic fs::Light!
  CHECK(sys.transitionToFloor(2u));
  pe_scene.syncDungeon(sys, 2.50);
  CHECK(pe_scene.dungeon_renderer.builtFloorNumber() == 2u);
  CHECK(pe_scene.dungeon_renderer.stats().cc0_prop_instance_count >= 11u);
  CHECK(pe_scene.dungeon_renderer.countLightsUnderRoot() == 0u);

  // Verify deferred CC0 prop + LootCache hot-swap when library populates AFTER floor build!
  {
    ShooterPeScene late_scene;
    spatial::Bvh3D late_bvh;
    DungeonSystem late_sys;
    late_sys.loadDungeon(makeStep19ProvingDungeon(), DungeonDifficultyTier::Normal, 1u);
    (void)buildDungeonFloorArena(late_sys, late_bvh, &late_scene);
    CHECK(late_scene.dungeon_renderer.stats().cc0_prop_instance_count == 0u);
    CHECK(late_scene.dungeon_renderer.stats().deferred_prop_count >= 15u);
    CHECK(late_scene.loadDungeonPropsFromModelsDir(models_dir) == kDungeonPropKindCount);
    late_scene.syncDungeon(late_sys, 0.5);
    CHECK(late_scene.dungeon_renderer.stats().deferred_prop_count == 0u);
    CHECK(late_scene.dungeon_renderer.stats().cc0_prop_instance_count >= 20u);
    CHECK(late_scene.dungeon_renderer.countLightsUnderRoot() == 0u);
  }

  std::printf("[PASS] Test 6: Dungeon3DRenderer dressed with %zu CC0 props, hot-swap verified, 5/5 3D buildables, 0 dynamic fs::Light\n",
              loaded_props);
#else
  std::printf("[PASS] Test 6: Headless HUD reserve check passed (no PE)\n");
#endif
}

}  // namespace

int main() {
  testGhostPreviewAndSupportValidation();
  testTimberBridgeSpansChasmAcidAndThinIce();
  testGroundingPylonSuppressesElectricArcs();
  testBarricadeBlocksProjectilesBreachersAndSeismicDestructibility();
  testFloorTransitionBarrelStoveAndBaunameshRelay();
  test3DRendererCC0PropsZeroLightsAndHudReserve();
  std::printf("ALL STEP-19 DUNGEON & TACTICAL BUILDING TESTS PASSED.\n");
  return 0;
}
