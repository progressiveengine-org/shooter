// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "gameplay/safe_zone_and_world.hpp"
#include "spatial/bvh3d.hpp"
#include "weapons/weapon_core.hpp"

namespace {

using namespace shooter;
using namespace shooter::weapons;
using namespace shooter::combat;
using namespace shooter::spatial;
using namespace shooter::gameplay;
using namespace shooter::net;

constexpr double kPi = 3.14159265358979323846;

void testBoltRifleBoltCycleAndHoldBreath() {
  const WeaponSpec& spec = presetBoltRifle762();
  assert(spec.weapon_id == 4);
  assert(spec.name == "bolt_rifle_762");
  assert(spec.caliber_id == 4);
  assert(spec.bolt_action);
  assert(spec.mag_capacity == 5);
  assert(!spec.supports_chamber_round);
  assert(spec.fire_modes_mask == (1u << 0));
  assert(findWeaponPreset(4).weapon_id == 4);
  assert(findWeaponPreset(4).name == "bolt_rifle_762");

  WeaponState state = makeInitialWeaponState(spec, 40);
  assert(state.ammo_in_mag == 5);
  assert(state.fire_mode == FireMode::Semi);
  assert(state.condition == 1.0);

  WeaponStepInput fire_in{};
  fire_in.fire_held = true;
  fire_in.rng_seed = 1234;
  const WeaponStepEvent shot1 = stepWeapon(state, spec, fire_in, 0.0, 0.0, kFixedDt);
  assert(shot1.fired);
  assert(!shot1.eject_brass);  // Bolt action defers brass ejection to mid-cycle.
  assert(state.phase == WeaponPhase::BoltCycling);
  assert(state.ammo_in_mag == 4);
  assert(state.condition < 1.0);

  // Cannot double-fire during BoltCycling even while trigger is held.
  bool ejected_mid_cycle = false;
  bool cycled_done = false;
  int ticks_elapsed = 0;
  WeaponStepInput hold_in = fire_in;
  for (int i = 0; i < 120; ++i) {
    const WeaponStepEvent ev =
        stepWeapon(state, spec, hold_in, 0.0, 0.0, kFixedDt);
    assert(!ev.fired);
    ++ticks_elapsed;
    if (ev.eject_brass && i < 55) {
      ejected_mid_cycle = true;
    }
    if (ev.bolt_cycled) {
      cycled_done = true;
      break;
    }
  }
  assert(ejected_mid_cycle);
  assert(cycled_done);
  assert(state.phase == WeaponPhase::Ready);
  assert(state.bolt_cycle_progress == 0.0);
  // 0.88s at 60 Hz -> ~53 ticks.
  assert(ticks_elapsed >= 52 && ticks_elapsed <= 54);

  // Fresh trigger pull after bolt cycle completes fires shot 2.
  hold_in.fire_held = false;
  (void)stepWeapon(state, spec, hold_in, 0.0, 0.0, kFixedDt);
  hold_in.fire_held = true;
  const WeaponStepEvent shot2 =
      stepWeapon(state, spec, hold_in, 0.0, 0.0, kFixedDt);
  assert(shot2.fired);
  assert(state.phase == WeaponPhase::BoltCycling);

  // Figure-8 sight sway reduced by hold breath (<= 0.25x amplitude).
  WeaponState sway_free = makeInitialWeaponState(spec, 40);
  WeaponState sway_hold = makeInitialWeaponState(spec, 40);
  WeaponStepInput ads_only{};
  ads_only.ads_held = true;
  WeaponStepInput ads_hold = ads_only;
  ads_hold.hold_breath_held = true;

  double max_free_yaw = 0.0;
  double max_hold_yaw = 0.0;
  for (int i = 0; i < 90; ++i) {
    (void)stepWeapon(sway_free, spec, ads_only, 0.0, 0.0, kFixedDt);
    (void)stepWeapon(sway_hold, spec, ads_hold, 0.0, 0.0, kFixedDt);
    max_free_yaw = std::max(max_free_yaw, std::abs(sway_free.sway_yaw_rad));
    max_hold_yaw = std::max(max_hold_yaw, std::abs(sway_hold.sway_yaw_rad));
  }
  assert(sway_free.ads_alpha > 0.99);
  assert(sway_hold.holding_breath);
  assert(max_free_yaw > 0.001);
  assert(max_hold_yaw <= max_free_yaw * 0.25);
}

void testLowConditionJamAndClear() {
  const WeaponSpec& spec = presetBoltRifle762();

  bool found_jam = false;
  WeaponState jam_state{};
  std::uint64_t jam_seed = 0;
  for (std::uint64_t seed = 100; seed < 500; ++seed) {
    WeaponState st = makeInitialWeaponState(spec, 40);
    st.condition = 0.05;
    WeaponStepInput in{};
    in.fire_held = true;
    in.rng_seed = seed;
    const WeaponStepEvent ev = stepWeapon(st, spec, in, 0.0, 0.0, kFixedDt);
    if (ev.fired && ev.jammed && st.phase == WeaponPhase::Jammed) {
      jam_state = st;
      jam_seed = seed;
      found_jam = true;
      break;
    }
  }
  assert(found_jam);
  assert(jam_state.phase == WeaponPhase::Jammed);

  // Release trigger, then pull again while jammed -> dry_fired and never fires.
  WeaponStepInput pull{};
  pull.fire_held = false;
  pull.rng_seed = jam_seed;
  (void)stepWeapon(jam_state, spec, pull, 0.0, 0.0, kFixedDt);
  assert(jam_state.phase == WeaponPhase::Jammed);
  pull.fire_held = true;
  const WeaponStepEvent jam_dry =
      stepWeapon(jam_state, spec, pull, 0.0, 0.0, kFixedDt);
  assert(jam_dry.dry_fired);
  assert(!jam_dry.fired);
  assert(jam_state.phase == WeaponPhase::Jammed);

  // Press reload to enter ClearingJam.
  pull.fire_held = false;
  pull.reload_pressed = true;
  (void)stepWeapon(jam_state, spec, pull, 0.0, 0.0, kFixedDt);
  assert(jam_state.phase == WeaponPhase::ClearingJam);
  assert(std::abs(jam_state.phase_timer_s - spec.jam_clear_time_s) < 1e-6);

  WeaponStepInput clear_in{};
  bool cleared = false;
  const double cond_before_clear = jam_state.condition;
  for (int i = 0; i < 90; ++i) {
    const WeaponStepEvent ev =
        stepWeapon(jam_state, spec, clear_in, 0.0, 0.0, kFixedDt);
    if (ev.jam_cleared) {
      cleared = true;
      assert(ev.eject_brass);
      break;
    }
  }
  assert(cleared);
  assert(jam_state.phase == WeaponPhase::Ready);
  assert(jam_state.condition > cond_before_clear);
}

void testSafeZonePermanentProtectionAndBotAggression() {
  WorldCombatDirector director{};
  SafeZoneVolume safe_zone{};
  safe_zone.id = 1;
  safe_zone.center = {0.0, 0.0, 0.0};
  safe_zone.radius_m = 4.0;
  safe_zone.min_y = -2.0;
  safe_zone.max_y = 6.0;
  director.addSafeZone(safe_zone);

  AuthoritativeCellWorld world{};
  Bvh3D empty_bvh{};
  world.setWorldBvh(&empty_bvh);

  const EntityId player_id = world.spawnPlayer({0.0, 0.0, 0.0}, 0);
  const EntityId bot_id = world.spawnPlayerWithId(2, {8.0, 0.0, 0.0}, 1);
  director.registerTacticalBot(bot_id, {8.0, 0.0, 0.0});
  assert(director.activeTacticalBotCount() == 1);

  WorldLootRegistry loot_registry{};
  PlayerMatchStats stats{};
  std::vector<BarrelDetonationEvent> blasts;

  // Even while player stands in Safe Zone with clear point-blank LOS to the bot,
  // live TacticalCombatBrain bot refuses to target/fire and Safe Zone restores vitals.
  for (int tick = 0; tick < 30; ++tick) {
    director.stepTacticalBots(world, empty_bvh, nullptr, kFixedDt);
    director.snapshotPreTickSafePlayers(world);
    world.stepTick();
    director.enforcePostTickSafeZoneProtection(world);
    director.processCombatEffects(world, empty_bvh, loot_registry, stats,
                                  player_id, blasts);
  }
  const auto* pslot = world.findPlayer(player_id);
  assert(pslot != nullptr);
  assert(pslot->character.alive);
  assert(pslot->character.health == 100.0f);
  assert(pslot->character.armor == 50.0f);
  assert(stats.in_safe_zone);

  // Directly damage the Safe Zone player pre-tick to verify invulnerability restoration.
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == player_id) {
      slot.character.health = 10.0f;
      slot.character.armor = 0.0f;
    }
  }
  director.snapshotPreTickSafePlayers(world);
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == player_id) {
      slot.character.health = 0.0f;
      slot.character.alive = false;
    }
  }
  director.enforcePostTickSafeZoneProtection(world);
  pslot = world.findPlayer(player_id);
  assert(pslot->character.alive);
  assert(std::abs(pslot->character.health - 10.0f) < 1e-4f);
  assert(pslot->character.armor == 0.0f);

  // Move player outside Safe Zone -> smoke cloud blocks LOS first, then clears -> bot engages.
  director.respawnPlayerInSafeZone(world, player_id, {0.0, 0.0, 0.0});
  pslot = world.findPlayer(player_id);
  assert(pslot->character.alive);
  assert(pslot->character.health == 100.0f);
  assert(pslot->character.armor == 50.0f);

  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == player_id) {
      slot.character.position = {4.5, 0.0, 0.0};  // Outside radius 4.0.
    }
  }
  assert(!director.isInsideAnySafeZone({4.5, 0.0, 0.0}));

  // Deploy an opaque smoke cloud right between player and bot.
  TacticalUtilitySystem tactical_util{};
  (void)tactical_util.deploySmoke({6.25, 1.62, 0.0}, 2.5, 14.0);
  tactical_util.step(2.5);

  bool bot_fired_in_smoke = false;
  for (int tick = 0; tick < 20; ++tick) {
    director.stepTacticalBots(world, empty_bvh, &tactical_util, kFixedDt);
    director.snapshotPreTickSafePlayers(world);
    world.stepTick();
    director.enforcePostTickSafeZoneProtection(world);
    for (const auto& shot : world.lastTickShots()) {
      if (shot.shooter_id == bot_id) {
        bot_fired_in_smoke = true;
      }
    }
  }
  assert(!bot_fired_in_smoke);
  pslot = world.findPlayer(player_id);
  assert(pslot != nullptr && pslot->character.alive && pslot->character.health == 100.0f);

  // Expire smoke cloud so LOS clears and bot engages immediately.
  tactical_util.step(15.0);
  bool bot_fired_outside = false;
  for (int tick = 0; tick < 20; ++tick) {
    director.stepTacticalBots(world, empty_bvh, &tactical_util, kFixedDt);
    director.snapshotPreTickSafePlayers(world);
    world.stepTick();
    director.enforcePostTickSafeZoneProtection(world);
    for (const auto& shot : world.lastTickShots()) {
      if (shot.shooter_id == bot_id) {
        bot_fired_outside = true;
      }
    }
  }
  assert(bot_fired_outside);
  // Bot is 3.5m away with clear LOS, so player outside Safe Zone must take damage.
  const auto* after_exit = world.findPlayer(player_id);
  assert(after_exit != nullptr);
  assert(after_exit->character.health < 100.0f || !after_exit->character.alive);
}

void testExplosiveBarrelChainReactionAndSafeZoneSparing() {
  WorldCombatDirector director{};
  SafeZoneVolume safe_zone{};
  safe_zone.id = 1;
  safe_zone.center = {0.0, 0.0, 0.0};
  safe_zone.radius_m = 4.0;
  safe_zone.min_y = -2.0;
  safe_zone.max_y = 6.0;
  director.addSafeZone(safe_zone);

  const Vec3 barrel1_pos{8.0, 0.0, 0.0};
  const Vec3 barrel2_pos{10.5, 0.0, 0.0};
  (void)director.addExplosiveBarrel(barrel1_pos, 35.0f);
  (void)director.addExplosiveBarrel(barrel2_pos, 35.0f);

  // Build BVH containing floor + barrel colliders + back wall.
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, {0.0, -0.5, 0.0}, {25.0, 0.5, 25.0}, 1,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  appendBoxTriangles(tris, barrel1_pos + Vec3{0.0, 0.525, 0.0},
                     {0.35, 0.525, 0.35}, 10, CollisionLayer::kWorldStatic,
                     MaterialSurfaceId::SteelRha, 0.5);
  appendBoxTriangles(tris, barrel2_pos + Vec3{0.0, 0.525, 0.0},
                     {0.35, 0.525, 0.35}, 11, CollisionLayer::kWorldStatic,
                     MaterialSurfaceId::SteelRha, 0.5);
  Bvh3D bvh{};
  bvh.build(std::move(tris));

  AuthoritativeCellWorld world{};
  world.setWorldBvh(&bvh);

  // Player inside Safe Zone at (-2, 0, 0) shoots Barrel 1 at (8, 0, 0) (10m away).
  const EntityId player_id = world.spawnPlayer({-2.0, 0.0, 0.0}, 0);
  // Enemy bot outside Safe Zone near Barrel 2.
  const EntityId enemy_id = world.spawnPlayerWithId(2, {11.2, 0.0, 0.0}, 1);

  WorldLootRegistry loot_registry{};
  PlayerMatchStats stats{};
  std::vector<BarrelDetonationEvent> blasts;

  // Wait for muzzle settle, then aim slightly downward at Barrel 1 and fire.
  const double dx = barrel1_pos.x - (-2.0);
  const double dy = 0.55 - 1.62;
  const double pitch = std::atan2(dy, dx);
  constexpr float kYawPlusX = static_cast<float>(-0.5 * kPi);

  bool fired = false;
  for (int tick = 0; tick < 60 && blasts.size() < 2; ++tick) {
    InputCmd cmd{};
    cmd.sequence = static_cast<std::uint32_t>(tick + 1);
    cmd.tick = world.currentTick() + 1u;
    cmd.yaw_rad = kYawPlusX;
    cmd.pitch_rad = static_cast<float>(pitch);
    if (!fired && (tick % 3) != 1) {
      cmd.buttons = InputButton::kFire;
    } else {
      cmd.buttons = InputButton::kNone;
    }
    world.submitInput(player_id, cmd);
    director.snapshotPreTickSafePlayers(world);
    world.stepTick();
    director.enforcePostTickSafeZoneProtection(world);
    director.processCombatEffects(world, bvh, loot_registry, stats,
                                  player_id, blasts);
    if (!world.lastTickShots().empty()) {
      fired = true;
    }
  }

  assert(fired);
  assert(blasts.size() == 2u);
  assert(director.barrels()[0].exploded);
  assert(director.barrels()[1].exploded);
  assert(stats.barrels_detonated == 2u);

  // Nearby enemy bot outside Safe Zone was damaged/killed; Safe Zone player took 0 damage.
  const auto* enemy_slot = world.findPlayer(enemy_id);
  assert(enemy_slot != nullptr);
  assert(!enemy_slot->character.alive || enemy_slot->character.health < 100.0f);

  const auto* player_slot = world.findPlayer(player_id);
  assert(player_slot != nullptr);
  assert(player_slot->character.alive);
  assert(player_slot->character.health == 100.0f);
  assert(player_slot->character.armor == 50.0f);
}

void testBreakableGlassAndBotKillLootDrop() {
  WorldCombatDirector director{};
  SafeZoneVolume safe_zone{};
  safe_zone.id = 1;
  safe_zone.center = {0.0, 0.0, 0.0};
  safe_zone.radius_m = 4.0;
  safe_zone.min_y = -2.0;
  safe_zone.max_y = 6.0;
  director.addSafeZone(safe_zone);

  const Vec3 glass_center{3.0, 1.0, 0.0};
  (void)director.addBreakableGlass(glass_center, {0.08, 1.2, 2.0});

  std::vector<Triangle> tris;
  appendBoxTriangles(tris, {0.0, -0.5, 0.0}, {25.0, 0.5, 25.0}, 1,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  appendBoxTriangles(tris, glass_center, {0.08, 1.2, 2.0}, 50,
                     CollisionLayer::kPenetrableCover,
                     MaterialSurfaceId::GlassSodaLime, 0.02);
  Bvh3D bvh{};
  bvh.build(std::move(tris));

  AuthoritativeCellWorld world{};
  world.setWorldBvh(&bvh);

  const EntityId player_id = world.spawnPlayer({0.0, 0.0, 0.0}, 0);
  // Register enemy bot off-axis at (4.5, 0, 3.0), outside SafeZone, in open LOS.
  const EntityId bot_id = world.spawnPlayerWithId(2, {4.5, 0.0, 3.0}, 1);
  director.registerTacticalBot(bot_id, {4.5, 0.0, 3.0});

  WorldLootRegistry loot_registry{};
  PlayerMatchStats stats{};
  std::vector<BarrelDetonationEvent> blasts;

  // 1) Shoot horizontally along +X through the glass panel.
  constexpr float kYawPlusX = static_cast<float>(-0.5 * kPi);
  for (int tick = 0; tick < 10 && !director.glassPanels()[0].shattered; ++tick) {
    InputCmd cmd{};
    cmd.sequence = static_cast<std::uint32_t>(tick + 1);
    cmd.tick = world.currentTick() + 1u;
    cmd.yaw_rad = kYawPlusX;
    cmd.pitch_rad = 0.0f;
    cmd.buttons = ((tick % 3) == 0) ? InputButton::kFire : InputButton::kNone;
    world.submitInput(player_id, cmd);
    director.snapshotPreTickSafePlayers(world);
    world.stepTick();
    director.enforcePostTickSafeZoneProtection(world);
    director.processCombatEffects(world, bvh, loot_registry, stats,
                                  player_id, blasts);
  }
  assert(director.glassPanels()[0].shattered);

  // 2) Eliminate the live TacticalCombatBrain bot by aiming directly at it and firing.
  // First step bot once so it is managed by TacticalCombatBrain (slot.is_bot == false).
  director.stepTacticalBots(world, bvh, nullptr, kFixedDt);

  const auto* bot_slot = world.findPlayer(bot_id);
  assert(bot_slot != nullptr);
  assert(bot_slot->character.alive);
  const Vec3 bot_pos = bot_slot->character.position;
  const Vec3 player_eye{0.0, 1.62, 0.0};
  const Vec3 bot_torso = bot_pos + Vec3{0.0, 1.30, 0.0};
  const Vec3 aim_vec = bot_torso - player_eye;
  const float aim_yaw = static_cast<float>(std::atan2(-aim_vec.x, -aim_vec.z));
  const float aim_pitch = static_cast<float>(
      std::atan2(aim_vec.y, std::hypot(aim_vec.x, aim_vec.z)));

  for (int tick = 0; tick < 180 && loot_registry.drops().empty(); ++tick) {
    // Keep player in Safe Zone and shoot repeatedly with carbine.
    for (auto& slot : world.playersMut()) {
      if (slot.character.entity_id == player_id) {
        slot.character.position = {0.0, 0.0, 0.0};
        slot.primary_weapon.reserve_ammo = 120;
        if (slot.primary_weapon.ammo_in_mag == 0) {
          slot.primary_weapon =
              weapons::makeInitialWeaponState(weapons::presetCarbine556(), 120);
        }
      }
    }
    InputCmd cmd{};
    cmd.sequence = static_cast<std::uint32_t>(tick + 1);
    cmd.tick = world.currentTick() + 1u;
    cmd.yaw_rad = aim_yaw;
    cmd.pitch_rad = aim_pitch;
    cmd.buttons = InputButton::kFire;
    world.submitInput(player_id, cmd);

    director.snapshotPreTickSafePlayers(world);
    world.stepTick();
    director.enforcePostTickSafeZoneProtection(world);
    director.processCombatEffects(world, bvh, loot_registry, stats,
                                  player_id, blasts);
  }

  bot_slot = world.findPlayer(bot_id);
  assert(bot_slot != nullptr);
  assert(!bot_slot->character.alive);
  assert(stats.kills == 1u);
  assert(!loot_registry.drops().empty());
  assert(!loot_registry.drops()[0].picked_up);
}

}  // namespace

int main() {
  testBoltRifleBoltCycleAndHoldBreath();
  testLowConditionJamAndClear();
  testSafeZonePermanentProtectionAndBotAggression();
  testExplosiveBarrelChainReactionAndSafeZoneSparing();
  testBreakableGlassAndBotKillLootDrop();
  std::printf("step7_weapons_safezone_ai_test passed\n");
  return 0;
}
