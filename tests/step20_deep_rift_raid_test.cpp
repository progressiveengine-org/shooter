// SPDX-License-Identifier: AGPL-3.0-only
//
// Step 20 Flagship 5-Floor Raid Dungeon ("Waldau Deep Rift") verification test:
// - Floor 1: Collapsed Granite Adit (ledges in BVH, Chasm requiring TimberBridge,
//            KINETIC and CorruptedFactoryBot ambushes, power switch -> airlock/lift).
// - Floor 2: Marshak Vitrified Galleries (scorched glass halls, dual plasma-electric
//            arcs countered by GroundingPylon, VOLT-PACK & AEGIS-BREACHER + mini-boss
//            SLAG GOLEM, bulkhead power switch, first Squad Safe Room with BarrelStove).
// - Floor 3: Flooded Acid Collector & 0.62g Low-G Shaft (acid vats requiring Gas Mask
//            + TimberBridge, 0.62g vertical platforming ledges in BVH, GRAV-BEHEMOTH /
//            PSY-WEAVER / ACID-HUSK waves, Hidden Blueprint Vault chest).
// - Floor 4: Subterranean -75 C Cryo Pocket & Blast Airlock (-75 C hypothermia/drain
//            halted by BarrelStove, cracking ThinIce bridged by TimberBridge,
//            PolarBear / Yeti / Phantom ambushes, hold-the-line airlock breach ambush).
// - Floor 5: Shattered Tungsten Belt Arena (colossal Tungsten Belt cover ring in BVH,
//            twin allied Union Mechs, 3-phase Raid Boss RIFT-LEVIATHAN: Phase 1 armored
//            weakpoints & escort summon -> Phase 2 cover-shattering seismic wave &
//            igniting electric arcs countered by mid-fight GroundingPylon -> Phase 3
//            enraged exposed-core damage amplification -> Raid Trophy drop & Extraction Lift).
// - 3D Dungeon3DRenderer verification across ALL 5 floors with strictly ZERO dynamic fs::Light.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "gameplay/deep_rift_raid.hpp"
#include "gameplay/dungeon_system.hpp"
#include "net/sim_loopback.hpp"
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

const DungeonActiveEnemy* findBoss(const DungeonSystem& sys) {
  for (const auto& e : sys.activeEnemies()) {
    if (e.is_boss && e.alive) {
      return &e;
    }
  }
  return nullptr;
}

DungeonShotResult shootEnemy(DungeonSystem& sys,
                             const DungeonActiveEnemy& target,
                             float damage,
                             bool armor_piercing) {
  const Vec3 origin{target.position.x, target.position.y + 1.65, target.position.z + 5.0};
  const Vec3 dir{0.0, 0.0, -1.0};
  return sys.fireShot(origin, dir, 15.0, damage, armor_piercing);
}

void testFullFiveFloorVerticalProgression() {
  DungeonSystem sys;
  sys.loadDungeon(makeWaldauDeepRiftRaidDungeon(), DungeonDifficultyTier::Normal, 1u);
  sys.setResources(80u, 40u);
  CHECK(sys.definition().dungeon_id == "waldau_deep_rift");
  CHECK(sys.definition().floors.size() == 5u);

  // =========================================================================
  // FLOOR 1: Collapsed Granite Adit
  // =========================================================================
  {
    const FloorLayout* f1 = sys.currentFloor();
    CHECK(f1 != nullptr && f1->floor_number == 1u);
    CHECK(f1->rooms.size() == 3u);
    CHECK(!f1->rooms[0].ledges.empty());

    // Step near entry -> triggers CorruptedFactoryBot + Kinetic ambush wave.
    DungeonTickInput in{};
    in.player_pos = {0.0, 0.0, 12.0};
    in.dt_s = 0.2;
    (void)sys.step(in);
    bool has_bot = false;
    bool has_kinetic = false;
    for (const auto& e : sys.activeEnemies()) {
      if (e.is_hero_entity && e.hero_kind == HeroEntityKind::CorruptedFactoryBot) has_bot = true;
      if (!e.is_hero_entity && e.mob_kind == MobKind::Kinetic) has_kinetic = true;
    }
    CHECK(has_bot && has_kinetic);

    // Chasm at z=0.5 deals damage until spanned by TimberBridge.
    in.player_pos = {0.0, 0.0, 0.5};
    CHECK(sys.step(in).chasm_damage > 2.0);
    std::string why;
    CHECK(sys.tryPlaceAt(BuildableKind::TimberBridge, {0.0, 0.0, 0.5}, 0.0, &why) != 0u);
    const DungeonTickOutput spanned = sys.step(in);
    CHECK(spanned.supported_by_bridge && spanned.chasm_damage == 0.0);

    // Flip Power Switch 2101 at {8.4, 0, -13.2} -> opens airlock & unlocks Lift to Floor 2!
    in.player_pos = {8.4, 0.0, -13.2};
    in.interact_pressed = true;
    (void)sys.step(in);
    CHECK(f1->airlocks[0].is_open);
    CHECK(f1->transitions[0].unlocked);

    // Ride Shaft Lift to Floor 2.
    in.player_pos = {0.0, 0.0, -28.5};
    in.interact_pressed = true;
    const DungeonTickOutput to_f2 = sys.step(in);
    CHECK(to_f2.floor_changed && to_f2.active_floor_number == 2u);
    std::printf("[PASS] Floor 1 (Collapsed Granite Adit): ledges, Chasm+Bridge, Bot/Kinetic, Lift -> F2\n");
  }

  // =========================================================================
  // FLOOR 2: Marshak Vitrified Galleries + Slag Golem + Squad Safe Room #1
  // =========================================================================
  {
    const FloorLayout* f2 = sys.currentFloor();
    CHECK(f2 != nullptr && f2->floor_number == 2u);

    // Trigger Marshak wave -> verify VoltPack, AegisBreacher & SlagGolem mini-boss!
    DungeonTickInput in{};
    in.player_pos = {0.0, -22.0, 14.0};
    in.dt_s = 0.2;
    (void)sys.step(in);
    bool has_volt = false;
    bool has_aegis = false;
    bool has_slag = false;
    for (const auto& e : sys.activeEnemies()) {
      if (!e.is_hero_entity && e.mob_kind == MobKind::VoltPack) has_volt = true;
      if (!e.is_hero_entity && e.mob_kind == MobKind::AegisBreacher) has_aegis = true;
      if (e.is_hero_entity && e.hero_kind == HeroEntityKind::SlagGolem && e.is_boss) has_slag = true;
    }
    CHECK(has_volt && has_aegis && has_slag);

    // GroundingPylon suppresses Marshak Plasma Conduit A at {0, -22, 1.5}.
    in.player_pos = {0.0, -22.0, 1.5};
    const double raw_elec = sys.step(in).electric_damage;
    CHECK(raw_elec > 2.0);
    std::string why;
    CHECK(sys.tryPlaceAt(BuildableKind::GroundingPylon, {3.0, -22.0, 1.5}, 0.0, &why) != 0u);
    const DungeonTickOutput shielded = sys.step(in);
    CHECK(shielded.shielded_by_pylon && shielded.electric_damage < raw_elec * 0.25);

    // Flip bulkhead switch 2201, verify Lift still requires Slag Golem defeated.
    in.player_pos = {9.5, -22.0, -13.0};
    in.interact_pressed = true;
    (void)sys.step(in);
    CHECK(f2->airlocks[0].is_open);
    in.player_pos = {0.0, -22.0, -29.0};
    in.interact_pressed = true;
    const DungeonTickOutput blocked_lift = sys.step(in);
    CHECK(!blocked_lift.floor_changed);

    // Squad Safe Room #1 checkpoint heals & has built-in BarrelStove.
    in.player_pos = {-4.8, -22.0, -23.5};
    in.interact_pressed = false;
    const DungeonTickOutput safe = sys.step(in);
    CHECK(safe.heal_amount > 2.0 && safe.warmed_by_stove);

    // Defeat mini-boss Slag Golem -> earns trophy & unlocks descent to Floor 3!
    const DungeonActiveEnemy* slag = findBoss(sys);
    CHECK(slag != nullptr);
    while (slag != nullptr && slag->alive) {
      (void)shootEnemy(sys, *slag, 260.0f, true);
      slag = findBoss(sys);
    }
    CHECK(sys.isFloorBossDefeated());
    CHECK(!sys.raidTrophies().empty());

    in.player_pos = {0.0, -22.0, -29.0};
    in.interact_pressed = true;
    const DungeonTickOutput to_f3 = sys.step(in);
    CHECK(to_f3.floor_changed && to_f3.active_floor_number == 3u);
    std::printf("[PASS] Floor 2 (Marshak Galleries): Plasma Arcs+Pylon, Slag Golem, Safe Room #1 -> F3\n");
  }

  // =========================================================================
  // FLOOR 3: Flooded Acid Collector & 0.62g Low-G Shaft + Hidden Blueprint Vault
  // =========================================================================
  {
    const FloorLayout* f3 = sys.currentFloor();
    CHECK(f3 != nullptr && f3->floor_number == 3u);
    CHECK(std::abs(f3->gravity_scale - 0.62) < 1e-4);
    CHECK(f3->rooms.size() == 3u);
    CHECK(f3->rooms[1].ledges.size() >= 4u);

    // Verify BVH includes elevated 0.62g Low-G platform ledges!
    spatial::Bvh3D bvh3;
    CHECK(rebuildDungeonCollisionBvh(sys, bvh3) >= 180u);
    RayQuery ledge_ray{};
    ledge_ray.origin = {-6.2, -41.0, -0.5};
    ledge_ray.dir = {0.0, -1.0, 0.0};
    ledge_ray.t_min = 0.05;
    ledge_ray.t_max = 3.0;
    ledge_ray.layer_mask = CollisionLayer::kWorldStatic;
    const RayHit ledge_hit = bvh3.raycast(ledge_ray);
    CHECK(ledge_hit.hit && ledge_hit.point.y >= -42.5 && ledge_hit.point.y <= -41.9);

    // Trigger Low-G Acid Swarm -> GravBehemoth, PsyWeaver, AcidHusk present.
    DungeonTickInput in{};
    in.player_pos = {0.0, -44.0, 16.0};
    in.dt_s = 0.2;
    (void)sys.step(in);
    bool has_grav = false;
    bool has_psy = false;
    bool has_acid = false;
    for (const auto& e : sys.activeEnemies()) {
      if (e.mob_kind == MobKind::GravBehemoth) has_grav = true;
      if (e.mob_kind == MobKind::PsyWeaver) has_psy = true;
      if (e.mob_kind == MobKind::AcidHusk) has_acid = true;
    }
    CHECK(has_grav && has_psy && has_acid);

    // Acid Vat A: Gas Mask reduces damage; TimberBridge eliminates it completely.
    in.player_pos = {0.0, -44.0, 10.5};
    in.gas_mask_equipped = false;
    const double bare_acid = sys.step(in).acid_damage;
    in.gas_mask_equipped = true;
    in.gas_mask_filter_ratio = 1.0;
    const double masked_acid = sys.step(in).acid_damage;
    CHECK(bare_acid > 2.0 && masked_acid < bare_acid * 0.5);
    std::string why;
    CHECK(sys.tryPlaceAt(BuildableKind::TimberBridge, {0.0, -44.0, 10.5}, 0.0, &why) != 0u);
    CHECK(sys.step(in).acid_damage == 0.0);

    // Open Hidden Blueprint Vault in East alcove Room 303!
    in.player_pos = {19.0, -44.0, -8.0};
    in.interact_pressed = true;
    (void)sys.step(in);
    CHECK(!sys.collectedBlueprints().empty());
    CHECK(sys.collectedBlueprints().front() == "WALDAU MARSHAK COIL MK-III");

    // Flip Drop Breaker 2301 & descend Low-G Shaft to Floor 4.
    in.player_pos = {-9.6, -44.0, -16.5};
    in.interact_pressed = true;
    (void)sys.step(in);
    in.player_pos = {0.0, -44.0, -17.8};
    in.interact_pressed = true;
    const DungeonTickOutput to_f4 = sys.step(in);
    CHECK(to_f4.floor_changed && to_f4.active_floor_number == 4u);
    std::printf("[PASS] Floor 3 (Acid Collector & 0.62g Low-G Shaft): Mask+Bridge, Ledges, Blueprint Vault -> F4\n");
  }

  // =========================================================================
  // FLOOR 4: Subterranean -75 C Cryo Pocket & Hold-The-Line Blast Airlock
  // =========================================================================
  {
    const FloorLayout* f4 = sys.currentFloor();
    CHECK(f4 != nullptr && f4->floor_number == 4u);

    // Trigger Cryo predators: Yeti, PolarBear, Phantom!
    DungeonTickInput in{};
    in.player_pos = {0.0, -68.0, 14.0};
    in.dt_s = 0.25;
    (void)sys.step(in);
    bool has_yeti = false;
    bool has_bear = false;
    bool has_phantom = false;
    for (const auto& e : sys.activeEnemies()) {
      if (e.is_hero_entity && e.hero_kind == HeroEntityKind::Yeti) has_yeti = true;
      if (e.is_hero_entity && e.hero_kind == HeroEntityKind::PolarBear) has_bear = true;
      if (!e.is_hero_entity && e.mob_kind == MobKind::Phantom) has_phantom = true;
    }
    CHECK(has_yeti && has_bear && has_phantom);

    // -75 C Cryo Pocket causes hypothermia & suit battery drain -> BarrelStove halts both!
    in.player_pos = {0.0, -68.0, -6.0};
    const double bat_start = sys.suitBatteryRatio();
    const DungeonTickOutput cold = sys.step(in);
    CHECK(cold.local_temp_c <= -70.0 && cold.cryo_damage > 0.5);
    CHECK(sys.suitBatteryRatio() < bat_start);
    std::string why;
    CHECK(sys.tryPlaceAt(BuildableKind::BarrelStove, {1.5, -68.0, -6.0}, 0.0, &why) != 0u);
    const DungeonTickOutput warmed = sys.step(in);
    CHECK(warmed.warmed_by_stove && warmed.cryo_damage == 0.0);

    // Bridge cracking ThinIce at z = 2.0.
    CHECK(sys.tryPlaceAt(BuildableKind::TimberBridge, {0.0, -68.0, 2.0}, 0.0, &why) != 0u);
    in.player_pos = {0.0, -68.0, 2.0};
    CHECK(sys.step(in).thin_ice_damage == 0.0);

    // Flip Frozen Airlock Override Switch 2401 -> Airlock requires hold-the-line breach!
    in.player_pos = {8.8, -68.0, -14.2};
    in.interact_pressed = true;
    (void)sys.step(in);
    CHECK(!f4->airlocks[0].locked);
    CHECK(!f4->airlocks[0].is_open);  // Still closed until breached!

    // Hold position at Airlock 3401 -> spawns BLAST AIRLOCK BREACH AMBUSH wave & completes breach!
    const std::size_t enemies_before_breach = sys.activeEnemies().size();
    in.player_pos = {0.0, -68.0, -15.5};
    in.interact_pressed = false;
    for (int i = 0; i < 30; ++i) {
      (void)sys.step(in);
    }
    CHECK(sys.activeEnemies().size() > enemies_before_breach);
    CHECK(f4->airlocks[0].is_open);

    // Ride Heavy Lift to Floor 5 (Shattered Tungsten Arena)!
    in.player_pos = {0.0, -68.0, -29.8};
    in.interact_pressed = true;
    const DungeonTickOutput to_f5 = sys.step(in);
    CHECK(to_f5.floor_changed && to_f5.active_floor_number == 5u);
    std::printf("[PASS] Floor 4 (-75 C Cryo Pocket & Hold-The-Line Airlock): Stove, Ice, Breach Ambush -> F5\n");
  }

  // =========================================================================
  // FLOOR 5: Shattered Tungsten Belt Arena & 3-Phase Raid Boss RIFT-LEVIATHAN
  // =========================================================================
  {
    const FloorLayout* f5 = sys.currentFloor();
    CHECK(f5 != nullptr && f5->floor_number == 5u);
    CHECK(f5->allies.size() == 2u);
    CHECK(f5->allies[0].kind == HeroEntityKind::UnionMech);

    // Trigger RIFT-LEVIATHAN wave at breach entry and verify breach staging safety leash:
    // standing idle at spawn for 40 ticks must never be spawn-camped by boss or escorts!
    DungeonTickInput in{};
    in.player_pos = f5->spawn_pos;
    in.dt_s = 0.25;
    const DungeonTickOutput enter_f5 = sys.step(in);
    CHECK(enter_f5.boss_active && enter_f5.boss_name == "RIFT-LEVIATHAN");
    CHECK(enter_f5.boss_phase == 1u);
    for (int i = 0; i < 40; ++i) {
      const DungeonTickOutput idle = sys.step(in);
      CHECK(idle.player_damage == 0.0);
    }
    for (const auto& en : sys.activeEnemies()) {
      const double dx = en.position.x - f5->spawn_pos.x;
      const double dz = en.position.z - f5->spawn_pos.z;
      CHECK(std::hypot(dx, dz) >= 6.0);
    }

    // Place a tactical Barricade inside the Tungsten Arena to verify Phase-2 seismic cover shatter!
    std::string why;
    const std::uint32_t bar_id =
        sys.tryPlaceAt(BuildableKind::Barricade, {4.5, -96.0, 6.0}, 0.0, &why);
    CHECK(bar_id != 0u);
    float bar_hp_p1 = 0.0f;
    for (const auto& st : sys.builtStructures()) {
      if (st.structure_id == bar_id) bar_hp_p1 = st.hp;
    }

    // PHASE 1: Armored carapace reduces standard damage (0.70x) vs AP/weakpoint (1.30x) & summons escorts!
    const DungeonActiveEnemy* boss = findBoss(sys);
    CHECK(boss != nullptr);
    const DungeonShotResult s_fmj = shootEnemy(sys, *boss, 100.0f, false);
    const DungeonShotResult s_ap = shootEnemy(sys, *boss, 100.0f, true);
    CHECK(s_fmj.hit_enemy && s_ap.hit_enemy);
    CHECK(s_ap.damage_applied > s_fmj.damage_applied * 1.5);
    (void)sys.step(in);
    CHECK(sys.phase1MinionsSummoned());

    // Push RIFT-LEVIATHAN into PHASE 2 (<= 70% HP): seismic shatter + igniting arena electric arcs!
    while (boss != nullptr && boss->boss_phase < 2u) {
      (void)shootEnemy(sys, *boss, 240.0f, true);
      boss = findBoss(sys);
    }
    CHECK(boss != nullptr && boss->boss_phase == 2u);
    const DungeonTickOutput p2_tick = sys.step(in);
    CHECK(p2_tick.boss_phase == 2u);
    CHECK(sys.isPhase2ArcsActivated());
    CHECK(!p2_tick.seismic_wave_origins.empty());
    // Verify Phase-2 seismic wave physically damaged our arena Barricade!
    float bar_hp_p2 = bar_hp_p1;
    for (const auto& st : sys.builtStructures()) {
      if (st.structure_id == bar_id) bar_hp_p2 = st.hp;
    }
    CHECK(bar_hp_p2 < bar_hp_p1);

    // Mid-fight tactical building: place GroundingPylon beside player in Phase 2 to redirect boss plasma arcs!
    in.player_pos = {-11.5, -96.0, -2.0};
    CHECK(sys.tryPlaceAt(BuildableKind::GroundingPylon, {-9.5, -96.0, -2.0}, 0.0, &why) != 0u);
    bool saw_redirected_arc = false;
    for (int i = 0; i < 16; ++i) {
      const DungeonTickOutput t = sys.step(in);
      for (const auto& a : t.arcs) {
        if (a.grounded_to_pylon) saw_redirected_arc = true;
      }
    }
    CHECK(saw_redirected_arc);

    // Push RIFT-LEVIATHAN into PHASE 3 (<= 35% HP): enraged exposed core takes amplified damage!
    while (boss != nullptr && boss->boss_phase < 3u) {
      (void)shootEnemy(sys, *boss, 240.0f, true);
      boss = findBoss(sys);
    }
    CHECK(boss != nullptr && boss->boss_phase == 3u);
    const DungeonShotResult s_p3_fmj = shootEnemy(sys, *boss, 100.0f, false);
    CHECK(s_p3_fmj.damage_applied > s_fmj.damage_applied * 1.7);  // Exposed core vulnerability!

    // Extraction Lift must stay locked until RIFT-LEVIATHAN is slain.
    in.player_pos = {0.0, -96.0, -19.8};
    in.interact_pressed = true;
    CHECK(!sys.step(in).extracted_success);

    // Slay RIFT-LEVIATHAN -> drops "LEVIATHAN EQUATORIAL CORE" trophy & unlocks Extraction Lift!
    std::string trophy;
    while (boss != nullptr && boss->alive) {
      const DungeonShotResult kill_shot = shootEnemy(sys, *boss, 350.0f, true);
      if (!kill_shot.trophy_dropped.empty()) {
        trophy = kill_shot.trophy_dropped;
      }
      boss = findBoss(sys);
    }
    CHECK(sys.isFloorBossDefeated());
    CHECK(trophy == "LEVIATHAN EQUATORIAL CORE");

    // Ride unlocked Surface Extraction Lift -> RAID COMPLETE!
    in.player_pos = {0.0, -96.0, -19.8};
    in.interact_pressed = true;
    const DungeonTickOutput extracted = sys.step(in);
    CHECK(extracted.extracted_success);
    CHECK(sys.totalCreditsEarned() >= 4000u);
    std::printf("[PASS] Floor 5 (Shattered Tungsten Arena): 3-Phase RIFT-LEVIATHAN, Mid-Fight Building, Trophy & Extraction\n");
  }
}

void testDeepFloorPhysicsGrounding() {
  // Regression guard: ensure deep subterranean floors (Floor 4 at Y=-68 m and
  // Floor 5 at Y=-96 m) stay firmly grounded under stepCharacterPhysics rather
  // than triggering any shallow surface void-fallback clamp!
  DungeonSystem sys;
  sys.loadDungeon(makeWaldauDeepRiftRaidDungeon(), DungeonDifficultyTier::Normal, 4u);
  for (std::uint32_t floor_num : {4u, 5u}) {
    CHECK(sys.transitionToFloor(floor_num));
    const FloorLayout* fl = sys.currentFloor();
    CHECK(fl != nullptr);
    spatial::Bvh3D bvh;
    CHECK(rebuildDungeonCollisionBvh(sys, bvh) >= 120u);

    CharacterProxyState ch{};
    ch.position = fl->spawn_pos;
    ch.grounded = true;
    ch.alive = true;
    InputCmd cmd{};
    for (int i = 0; i < 60; ++i) {
      net::stepCharacterKinematics(ch, cmd, bvh, kFixedDt);
    }
    CHECK(std::abs(ch.position.y - fl->floor_y_m) < 0.20);
    CHECK(ch.grounded);
  }

  // Verify Floor 3 physical 0.62g Low-G jump apex rises dramatically higher than 1.0g
  // so squads can physically vault up onto the elevated +1.6 m Low-G platform pads!
  {
    CHECK(sys.transitionToFloor(3u));
    const FloorLayout* f3 = sys.currentFloor();
    CHECK(f3 != nullptr);
    spatial::Bvh3D bvh3;
    CHECK(rebuildDungeonCollisionBvh(sys, bvh3) >= 120u);

    auto measure_jump_apex = [&](double g_scale) -> double {
      CharacterProxyState c{};
      c.position = f3->spawn_pos;
      c.grounded = true;
      c.alive = true;
      double max_rise = 0.0;
      for (int i = 0; i < 80; ++i) {
        InputCmd cmd{};
        cmd.buttons = (i == 0) ? InputButton::kJump : 0u;
        net::stepCharacterKinematics(c, cmd, bvh3, kFixedDt, g_scale);
        max_rise = std::max(max_rise, c.position.y - f3->floor_y_m);
      }
      return max_rise;
    };
    const double apex_1g = measure_jump_apex(1.0);
    const double apex_lowg = measure_jump_apex(f3->gravity_scale);
    CHECK(apex_lowg > apex_1g * 1.45);
    CHECK(apex_lowg >= 1.65);
  }
  std::printf("[PASS] Deep subterranean physics grounding (F4/F5) & Floor-3 0.62g Low-G jump apex verified\n");
}

void testAllFiveFloorsRenderWithZeroDynamicLights() {
#if SH_HAS_PROGRESSIVE_ENGINE
  DungeonSystem sys;
  sys.loadDungeon(makeWaldauDeepRiftRaidDungeon(), DungeonDifficultyTier::Normal, 1u);
  for (std::uint32_t floor_num = 1u; floor_num <= 5u; ++floor_num) {
    CHECK(sys.transitionToFloor(floor_num));
    spatial::Bvh3D bvh;
    ShooterPeScene pe_scene;
    const ArenaGeometrySpec spec = buildDungeonFloorArena(sys, bvh, &pe_scene);
    CHECK(spec.bvh_triangle_count >= 120u);
    pe_scene.dungeon_renderer.sync(sys, &pe_scene.dungeon_props, 1.5);
    const DungeonRenderStats st = pe_scene.dungeon_renderer.stats();
    CHECK(st.floor_number == floor_num);
    CHECK(st.static_arch_mesh_count >= 45u);
    CHECK(st.cc0_prop_instance_count + st.deferred_prop_count >= 12u);
    CHECK(st.dynamic_light_count == 0u);
    CHECK(pe_scene.dungeon_renderer.countLightsUnderRoot() == 0u);
  }
  std::printf("[PASS] 3D Renderer audit across all 5 Waldau Deep Rift floors (0 dynamic fs::Light)\n");
#else
  std::printf("[SKIP] Progressive Engine unavailable; skipped 3D render check\n");
#endif
}

}  // namespace

int main() {
  testFullFiveFloorVerticalProgression();
  testDeepFloorPhysicsGrounding();
  testAllFiveFloorsRenderWithZeroDynamicLights();
  std::printf("[ALL PASS] Step 20 Flagship 5-Floor Waldau Deep Rift Raid tests succeeded!\n");
  return 0;
}
