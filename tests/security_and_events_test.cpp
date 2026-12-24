// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/interactive_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::net;
using namespace shooter::spatial;

constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] bool near(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps;
}

[[nodiscard]] Bvh3D buildWallBvh(const Vec3& center, const Vec3& half_extents) {
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, center, half_extents, 1001,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete);
  Bvh3D bvh;
  bvh.build(std::move(tris));
  return bvh;
}

// ---------------------------------------------------------------------------
// 1. Camera panning, LOS detection, alarm trigger, and BVH wall occlusion
// ---------------------------------------------------------------------------

void testCameraPanningDetectionAndWallOcclusion() {
  SecurityAndEventsSystem sec;
  InteractiveWorldSystem iw;
  AuthoritativeCellWorld world;
  Bvh3D empty_bvh;

  // Custom camera facing -Z at y = 3.0, sweeping around yaw = 0.
  SecurityCamera cam{};
  cam.floor_index = 0;
  cam.label = "TEST CCTV";
  cam.mount_pos = Vec3{0.0, 3.0, 0.0};
  cam.base_yaw_rad = 0.0;
  cam.sweep_arc_rad = 0.85;
  cam.sweep_speed_rad_s = 0.7;
  cam.pitch_down_rad = -0.32;
  cam.detection_range_m = 22.0;
  cam.cone_half_angle_rad = 0.45;
  const std::uint32_t cam_id = sec.addCamera(cam);
  assert(cam_id == 1);
  assert(sec.cameras().size() == 1);

  // Spawn a nearby hostile bot so we verify alarm redirection.
  const EntityId bot_a = world.spawnPatrolBot(Vec3{-10.0, 0.0, -10.0},
                                              Vec3{-12.0, 0.0, -10.0}, 4.0, 1);
  world.spawnPatrolBot(Vec3{-40.0, 0.0, -40.0}, Vec3{-42.0, 0.0, -42.0}, 4.0, 1);
  (void)bot_a;

  // Player standing outside the camera cone cannot trigger detection.
  const Vec3 behind_cam{0.0, 0.0, 5.0};
  const double initial_yaw = sec.cameras()[0].current_yaw_rad;
  const SecurityEventTickOutput pan_out =
      sec.step(0.25, behind_cam, true, false, 1.0, empty_bvh, iw, &world);
  assert(!pan_out.camera_alarm_triggered);
  assert(!sec.cameras()[0].alerted);
  assert(!near(sec.cameras()[0].current_yaw_rad, initial_yaw));
  assert(near(sec.cameras()[0].current_yaw_rad,
              cam.base_yaw_rad + std::sin(0.7 * 0.25) * cam.sweep_arc_rad, 1e-6));

  // Clear LOS directly in front of the camera: alert ramps up and alarm fires.
  const Vec3 player_front{0.0, 0.0, -9.0};
  const double eye_y = player_front.y + 1.45;
  const double dx = player_front.x - cam.mount_pos.x;
  const double dy = eye_y - cam.mount_pos.y;
  const double dz = player_front.z - cam.mount_pos.z;
  const double horiz = std::hypot(dx, dz);
  const double exact_yaw = std::atan2(-dx, -dz);
  const double exact_pitch = std::atan2(dy, horiz);
  // Configure a stationary camera pointed directly at player eye.
  SecurityAndEventsSystem aimed;
  SecurityCamera aimed_cam = cam;
  aimed_cam.base_yaw_rad = exact_yaw;
  aimed_cam.current_yaw_rad = exact_yaw;
  aimed_cam.sweep_arc_rad = 0.0;
  aimed_cam.pitch_down_rad = exact_pitch;
  aimed_cam.cone_half_angle_rad = 0.35;
  aimed.addCamera(aimed_cam);

  // Run for ~1.1s at 0.1s steps; alarm needs 1/1.15 ~= 0.87s to trigger.
  bool alarm_seen = false;
  bool alarm_log_seen = false;
  for (int i = 0; i < 12; ++i) {
    const auto tick =
        aimed.step(0.1, player_front, true, false, 1.0, empty_bvh, iw, &world);
    if (tick.camera_alarm_triggered) {
      alarm_seen = true;
      assert(distance(tick.alarm_pos, player_front) < 1e-6);
    }
    for (const std::string& msg : tick.log_messages) {
      if (msg.find("CCTV DETECTED HOSTILE") != std::string::npos) {
        alarm_log_seen = true;
      }
    }
    if (alarm_seen) {
      break;
    }
  }
  assert(alarm_seen);
  assert(alarm_log_seen);
  assert(aimed.cameras()[0].alerted);
  assert(near(aimed.cameras()[0].alert_level, 1.0, 1e-6));

  // Nearest hostile bots were redirected toward the player's spotted position.
  const AuthoritativeCellWorld::PlayerSlot* redirected = world.findPlayer(bot_a);
  assert(redirected != nullptr);
  assert(redirected->bot_heading_to_b);
  assert(distance(redirected->bot_patrol_b, player_front) < 1e-6);

  // Radio cooldown prevents alarm spam during the 6.0 s cooldown window.
  const auto cooldown_tick =
      aimed.step(0.1, player_front, true, false, 1.0, empty_bvh, iw, &world);
  assert(!cooldown_tick.camera_alarm_triggered);
  assert(aimed.cameras()[0].radio_cooldown_s > 5.0);

  // Wall occlusion via BVH blocks camera LOS even inside the cone.
  const Vec3 wall_center{0.0, 1.5, -4.5};
  const Bvh3D wall_bvh = buildWallBvh(wall_center, Vec3{4.0, 3.0, 0.35});
  SecurityAndEventsSystem occluded;
  occluded.addCamera(aimed_cam);
  for (int i = 0; i < 15; ++i) {
    const auto tick =
        occluded.step(0.1, player_front, true, false, 1.0, wall_bvh, iw, &world);
    assert(!tick.camera_alarm_triggered);
  }
  assert(!occluded.cameras()[0].alerted);
  assert(near(occluded.cameras()[0].alert_level, 0.0, 1e-6));

  // Stealth visibility scale shrinks detection range, preventing detection from far away.
  const Vec3 far_player{0.0, 0.0, -17.0};
  const double far_dx = far_player.x - cam.mount_pos.x;
  const double far_dy = 1.45 - cam.mount_pos.y;
  const double far_dz = far_player.z - cam.mount_pos.z;
  const double far_yaw = std::atan2(-far_dx, -far_dz);
  const double far_pitch = std::atan2(far_dy, std::hypot(far_dx, far_dz));
  SecurityAndEventsSystem stealth_sys;
  SecurityCamera far_cam = cam;
  far_cam.base_yaw_rad = far_yaw;
  far_cam.current_yaw_rad = far_yaw;
  far_cam.sweep_arc_rad = 0.0;
  far_cam.pitch_down_rad = far_pitch;
  far_cam.cone_half_angle_rad = 0.4;
  stealth_sys.addCamera(far_cam);
  for (int i = 0; i < 4; ++i) {
    const auto tick = stealth_sys.step(0.25, far_player, true, false, 0.35,
                                       empty_bvh, iw, &world);
    assert(!tick.camera_alarm_triggered);
  }
  assert(!stealth_sys.cameras()[0].alerted);

  std::printf("[PASS] Test 1: Camera panning, LOS alarm, redirection, and wall occlusion\n");
}

// ---------------------------------------------------------------------------
// 2. Floor PowerBreakerBox disables cameras & turrets and restoring re-enables
// ---------------------------------------------------------------------------

void testFloorPowerBreakerDisablesAndRestoresSecurity() {
  SecurityAndEventsSystem sec;
  InteractiveWorldSystem iw;
  iw.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});

  const Vec3 spawn{0.0, 0.0, 0.0};
  const std::vector<double> floors{0.0, 3.85, 7.7};
  sec.spawnDefaultSecurity(spawn, floors, Vec3{0.0, 7.7, -18.0});

  assert(sec.cameras().size() == 3);
  assert(sec.turrets().size() == 2);
  assert(near(sec.defaultAirdropPad().x, 0.0) && near(sec.defaultAirdropPad().y, 7.7) &&
         near(sec.defaultAirdropPad().z, -18.0));

  // Verify cameras and turrets stay at least 14 m away from safe camp spawn.
  for (const SecurityCamera& c : sec.cameras()) {
    assert(distance(c.mount_pos, spawn) >= 14.0);
  }
  for (const AutoTurret& t : sec.turrets()) {
    assert(distance(t.base_pos, spawn) >= 14.0);
  }

  // Build a dedicated 1-camera + 1-turret test rig on deck 0 powered by breaker 0.
  SecurityAndEventsSystem sys;
  SecurityCamera cam{};
  cam.floor_index = 0;
  cam.mount_pos = Vec3{0.0, 3.0, 0.0};
  cam.base_yaw_rad = 0.0;
  cam.current_yaw_rad = 0.0;
  cam.sweep_arc_rad = 0.0;
  cam.pitch_down_rad = -0.365;
  cam.cone_half_angle_rad = 0.5;
  sys.addCamera(cam);

  AutoTurret turret{};
  turret.floor_index = 0;
  turret.base_pos = Vec3{0.0, 0.0, 1.5};
  turret.yaw_rad = 0.0;
  turret.pitch_rad = 0.0;
  turret.range_m = 20.0;
  turret.fire_interval_s = 0.2;
  sys.addTurret(turret);

  const Bvh3D empty_bvh;
  const Vec3 player_pos{0.0, 0.0, -6.0};

  // Powered baseline: both camera and turret are active; turret shoots player.
  const auto powered_tick =
      sys.step(0.25, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(sys.cameras()[0].powered);
  assert(sys.turrets()[0].powered);
  assert(sys.activeCameraCount() == 1);
  assert(sys.activeTurretCount() == 1);
  assert(powered_tick.turret_fired);
  assert(near(powered_tick.player_damage_taken, sys.turrets()[0].damage_per_shot));

  // Cut deck 0 power breaker (floor 0 min_y = -2.0, max_y = 2.8).
  const std::uint32_t deck0_breaker = iw.breakers()[0].breaker_id;
  assert(iw.toggleBreakerById(deck0_breaker));
  assert(!iw.breakers()[0].power_on);

  const auto cut_tick =
      sys.step(0.25, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(!sys.cameras()[0].powered);
  assert(!sys.turrets()[0].powered);
  assert(!sys.cameras()[0].alerted);
  assert(near(sys.cameras()[0].alert_level, 0.0));
  assert(!sys.turrets()[0].locked_on);
  assert(!cut_tick.turret_fired);
  assert(near(cut_tick.player_damage_taken, 0.0));
  assert(!cut_tick.camera_alarm_triggered);
  assert(sys.activeCameraCount() == 0);
  assert(sys.activeTurretCount() == 0);

  // Run many ticks while unpowered: zero alarms and zero damage.
  for (int i = 0; i < 20; ++i) {
    const auto tick =
        sys.step(0.2, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
    assert(!tick.camera_alarm_triggered);
    assert(!tick.turret_fired);
    assert(near(tick.player_damage_taken, 0.0));
  }

  // Restore floor power: camera and turret immediately come back online.
  assert(iw.toggleBreakerById(deck0_breaker));
  assert(iw.breakers()[0].power_on);
  const auto restored_tick =
      sys.step(0.25, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(sys.cameras()[0].powered);
  assert(sys.turrets()[0].powered);
  assert(sys.activeCameraCount() == 1);
  assert(sys.activeTurretCount() == 1);
  assert(restored_tick.turret_fired);
  assert(restored_tick.player_damage_taken > 0.0);

  std::printf("[PASS] Test 2: Floor breaker disables and restores cameras & turrets\n");
}

// ---------------------------------------------------------------------------
// 3. Destroying cameras and turrets via applyBulletHit
// ---------------------------------------------------------------------------

void testBulletDestroysCamerasAndTurrets() {
  SecurityAndEventsSystem sec;

  SecurityCamera cam{};
  cam.label = "CCTV";
  cam.mount_pos = Vec3{0.0, 2.5, -5.0};
  cam.hp = 35.0;
  const std::uint32_t cam_id = sec.addCamera(cam);
  assert(cam_id == 1);

  AutoTurret turret{};
  turret.label = "TURRET";
  turret.base_pos = Vec3{4.0, 0.0, -5.0};
  turret.hp = 60.0;  // Override default 120 so two hits destroy it.
  const std::uint32_t turret_id = sec.addTurret(turret);
  assert(turret_id == 1);

  // Shoot the camera from (0, 2.5, 0) along -Z with 20 damage -> not destroyed yet.
  std::string log;
  assert(sec.applyBulletHit(Vec3{0.0, 2.5, 0.0}, Vec3{0.0, 0.0, -1.0}, 20.0, 20.0, &log));
  assert(!sec.cameras()[0].destroyed);
  assert(near(sec.cameras()[0].hp, 15.0));
  assert(log.empty());

  // Finish the camera: destroys it permanently and emits log.
  assert(sec.applyBulletHit(Vec3{0.0, 2.5, 0.0}, Vec3{0.0, 0.0, -1.0}, 20.0, 20.0, &log));
  assert(sec.cameras()[0].destroyed);
  assert(near(sec.cameras()[0].hp, 0.0));
  assert(log == "[SECURITY] CCTV CAM #1 DESTROYED");

  // Further shots against the already-destroyed camera do not register a hit.
  log.clear();
  assert(!sec.applyBulletHit(Vec3{0.0, 2.5, 0.0}, Vec3{0.0, 0.0, -1.0}, 20.0, 50.0, &log));
  assert(log.empty());

  // Shoot the turret center: base_pos + {0, 0.72, 0} = (4.0, 0.72, -5.0).
  const Vec3 turret_center{4.0, 0.72, -5.0};
  assert(sec.applyBulletHit(turret_center + Vec3{0.0, 0.0, 5.0}, Vec3{0.0, 0.0, -1.0}, 20.0, 30.0, &log));
  assert(!sec.turrets()[0].destroyed);
  assert(near(sec.turrets()[0].hp, 30.0));

  assert(sec.applyBulletHit(turret_center + Vec3{0.0, 0.0, 5.0}, Vec3{0.0, 0.0, -1.0}, 20.0, 35.0, &log));
  assert(sec.turrets()[0].destroyed);
  assert(!sec.turrets()[0].locked_on);
  assert(log == "[SECURITY] AUTO TURRET #1 DESTROYED");

  // Verify closest-hit selection picks the nearer of overlapping targets.
  SecurityAndEventsSystem picker;
  SecurityCamera near_cam{};
  near_cam.mount_pos = Vec3{0.0, 2.0, -3.0};
  near_cam.hp = 20.0;
  picker.addCamera(near_cam);
  AutoTurret far_turret{};
  far_turret.base_pos = Vec3{0.0, 2.0 - 0.72, -10.0};
  far_turret.hp = 60.0;
  picker.addTurret(far_turret);
  assert(picker.applyBulletHit(Vec3{0.0, 2.0, 0.0}, Vec3{0.0, 0.0, -1.0}, 30.0, 25.0, &log));
  assert(picker.cameras()[0].destroyed);
  assert(!picker.turrets()[0].destroyed);
  assert(near(picker.turrets()[0].hp, 60.0));

  // Miss returns false.
  assert(!picker.applyBulletHit(Vec3{0.0, 2.0, 0.0}, Vec3{0.0, 1.0, 0.0}, 30.0, 25.0, &log));

  std::printf("[PASS] Test 3: Bullet hits destroy cameras and turrets permanently\n");
}

// ---------------------------------------------------------------------------
// 4. Turret firing damage and safe-zone immunity
// ---------------------------------------------------------------------------

void testTurretFiringAndSafeZoneImmunity() {
  SecurityAndEventsSystem sec;
  InteractiveWorldSystem iw;
  Bvh3D empty_bvh;

  AutoTurret turret{};
  turret.base_pos = Vec3{0.0, 0.0, -12.0};
  turret.range_m = 25.0;
  turret.fire_interval_s = 0.24;
  turret.damage_per_shot = 12.0;
  sec.addTurret(turret);

  const Vec3 player_pos{0.0, 0.0, 0.0};

  // Inside safe zone: turret must never lock on or damage the player.
  for (int i = 0; i < 10; ++i) {
    const auto safe_tick =
        sec.step(0.20, player_pos, true, true, 1.0, empty_bvh, iw, nullptr);
    assert(!safe_tick.turret_fired);
    assert(near(safe_tick.player_damage_taken, 0.0));
    assert(!sec.turrets()[0].locked_on);
  }

  // Outside safe zone: turret slews, locks on, and fires bursts for 12 damage.
  const auto fire_tick =
      sec.step(0.20, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(sec.turrets()[0].locked_on);
  assert(fire_tick.turret_fired);
  assert(near(fire_tick.player_damage_taken, 12.0));
  assert(distance(fire_tick.turret_target, Vec3{0.0, 1.25, 0.0}) < 1e-6);

  // Immediately next tick: cooldown prevents instant firing.
  const auto cooldown_tick =
      sec.step(0.10, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(!cooldown_tick.turret_fired);
  assert(near(cooldown_tick.player_damage_taken, 0.0));

  // After cooldown elapses (0.10 + 0.15 = 0.25 >= 0.24), fires again.
  const auto second_fire =
      sec.step(0.15, player_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(second_fire.turret_fired);
  assert(near(second_fire.player_damage_taken, 12.0));

  // Out of range (> 25 m) clears lock-on and stops firing.
  const Vec3 far_pos{0.0, 0.0, 20.0};
  const auto far_tick =
      sec.step(0.25, far_pos, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(!sec.turrets()[0].locked_on);
  assert(!far_tick.turret_fired);
  assert(near(far_tick.player_damage_taken, 0.0));

  std::printf("[PASS] Test 4: Turret firing damage and safe-zone immunity\n");
}

// ---------------------------------------------------------------------------
// 5. Airdrop descent -> touchdown -> looting grants keycard + credits + weapon
// ---------------------------------------------------------------------------

void testAirdropDescentLandingAndLoot() {
  SecurityAndEventsSystem sec;
  InteractiveWorldSystem iw;
  Bvh3D empty_bvh;

  const Vec3 drop_ground{0.0, 7.7, -18.0};
  sec.triggerAirdrop(drop_ground, 12.6);  // 3.0s descent at 4.2 m/s.
  assert(sec.airdrop().active);
  assert(!sec.airdrop().landed);
  assert(!sec.airdrop().looted);
  assert(near(sec.airdrop().ground_y, 7.7));
  assert(near(sec.airdrop().position.y, 20.3));
  assert(sec.airdrop().reward_credits == 850);
  assert(sec.airdrop().reward_keycard_id == 101);
  assert(sec.airdrop().reward_weapon_id == 7);

  // No prompt or loot while crate is still descending.
  const Vec3 player_at_pad{0.0, 7.7, -18.0};
  assert(sec.nearestAirdropPrompt(player_at_pad).empty());
  std::uint32_t loot_cr = 99;
  std::uint16_t loot_wpn = 99;
  assert(sec.lootAirdropNearest(player_at_pad, &iw, &loot_cr, &loot_wpn).empty());
  assert(loot_cr == 0 && loot_wpn == 0);
  assert(!iw.hasKeycard(101));

  // Step 11 ticks of 0.25s = 2.75s -> descends 11.55m, still airborne (y=8.75).
  for (int i = 0; i < 11; ++i) {
    const auto out =
        sec.step(0.25, player_at_pad, true, false, 1.0, empty_bvh, iw, nullptr);
    assert(!out.airdrop_landed_now);
    assert(!sec.airdrop().landed);
  }
  assert(near(sec.airdrop().position.y, 20.3 - 11.55, 1e-6));

  // 12th tick lands the crate on ground_y and emits landing event + orange smoke log.
  const auto land_tick =
      sec.step(0.25, player_at_pad, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(land_tick.airdrop_landed_now);
  assert(sec.airdrop().landed);
  assert(near(sec.airdrop().position.y, 7.7));
  bool landed_log = false;
  for (const std::string& msg : land_tick.log_messages) {
    if (msg.find("SUPPLY CRATE LANDED") != std::string::npos) {
      landed_log = true;
    }
  }
  assert(landed_log);

  // Smoke timer decrements once landed.
  const double smoke_before = sec.airdrop().smoke_remaining_s;
  sec.step(0.25, player_at_pad, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(sec.airdrop().smoke_remaining_s < smoke_before);
  assert(near(sec.airdrop().smoke_remaining_s, smoke_before - 0.25, 1e-6));

  // Prompt shows nearby; far away returns empty.
  assert(sec.nearestAirdropPrompt(Vec3{0.0, 7.7, -35.0}, 3.2).empty());
  assert(sec.lootAirdropNearest(Vec3{0.0, 7.7, -35.0}, &iw, &loot_cr, &loot_wpn, 3.2)
             .empty());
  assert(sec.nearestAirdropPrompt(player_at_pad, 3.2) ==
         "[E] LOOT AIRDROP CRATE (KEYCARD #101 + 850 CR)");

  // Looting grants keycard #101, 850 credits, rare weapon #7 and logs expected line.
  const std::string loot_log =
      sec.lootAirdropNearest(player_at_pad, &iw, &loot_cr, &loot_wpn, 3.2);
  assert(loot_log == "[AIRDROP] LOOTED +850 CR + KEYCARD #101 + RARE LAUNCHER");
  assert(loot_cr == 850);
  assert(loot_wpn == 7);
  assert(iw.hasKeycard(101));
  assert(sec.airdrop().looted);
  assert(sec.nearestAirdropPrompt(player_at_pad, 3.2).empty());

  // Second loot attempt finds an already looted crate.
  assert(sec.lootAirdropNearest(player_at_pad, &iw, &loot_cr, &loot_wpn, 3.2).empty());

  std::printf("[PASS] Test 5: Airdrop descent, landing, prompt, and looting rewards\n");
}

// ---------------------------------------------------------------------------
// 6. Boss patrol spawn (heavy HP/armor) and defeat detection
// ---------------------------------------------------------------------------

void testBossPatrolSpawnAndDefeat() {
  SecurityAndEventsSystem sec;
  InteractiveWorldSystem iw;
  AuthoritativeCellWorld world;
  Bvh3D empty_bvh;

  const Vec3 anchor{0.0, 0.0, -16.0};
  sec.triggerBossPatrol(anchor, &world);
  assert(sec.bossEvent().active);
  assert(!sec.bossEvent().defeated);
  assert(sec.bossEvent().boss_callsign == "WARDEN HEAVY-01");
  assert(sec.bossEvent().squad_entity_ids.size() == 3);

  const EntityId boss_id = sec.bossEvent().squad_entity_ids[0];
  const EntityId escort_a = sec.bossEvent().squad_entity_ids[1];
  const EntityId escort_b = sec.bossEvent().squad_entity_ids[2];

  const auto* boss_slot = world.findPlayer(boss_id);
  assert(boss_slot != nullptr);
  assert(near(boss_slot->character.health, 260.0));
  assert(near(boss_slot->character.armor, 120.0));
  assert(boss_slot->character.team_id == 1);

  const auto* escort_a_slot = world.findPlayer(escort_a);
  const auto* escort_b_slot = world.findPlayer(escort_b);
  assert(escort_a_slot != nullptr && escort_b_slot != nullptr);
  assert(near(escort_a_slot->character.health, 140.0));
  assert(near(escort_a_slot->character.armor, 80.0));
  assert(near(escort_b_slot->character.health, 140.0));
  assert(near(escort_b_slot->character.armor, 80.0));

  // With all 3 alive, boss is not defeated.
  const auto alive_tick =
      sec.step(0.1, Vec3{0.0, 0.0, 0.0}, true, false, 1.0, empty_bvh, iw, &world);
  assert(!alive_tick.boss_defeated_now);
  assert(!sec.bossEvent().defeated);

  // Kill only the boss and one escort: squad still has a survivor.
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == boss_id ||
        slot.character.entity_id == escort_a) {
      slot.character.alive = false;
      slot.character.health = 0.0f;
    }
  }
  const auto partial_tick =
      sec.step(0.1, Vec3{0.0, 0.0, 0.0}, true, false, 1.0, empty_bvh, iw, &world);
  assert(!partial_tick.boss_defeated_now);
  assert(!sec.bossEvent().defeated);

  // Kill the remaining escort: boss defeat fires once with bounty log.
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == escort_b) {
      slot.character.alive = false;
      slot.character.health = 0.0f;
    }
  }
  const auto defeat_tick =
      sec.step(0.1, Vec3{0.0, 0.0, 0.0}, true, false, 1.0, empty_bvh, iw, &world);
  assert(defeat_tick.boss_defeated_now);
  assert(sec.bossEvent().defeated);
  bool defeat_log = false;
  for (const std::string& msg : defeat_tick.log_messages) {
    if (msg.find("WARDEN HEAVY-01 ELIMINATED (+1200 CR)") != std::string::npos) {
      defeat_log = true;
    }
  }
  assert(defeat_log);

  // Defeat event only triggers on the transition tick.
  const auto after_tick =
      sec.step(0.1, Vec3{0.0, 0.0, 0.0}, true, false, 1.0, empty_bvh, iw, &world);
  assert(!after_tick.boss_defeated_now);

  // Triggering without a world still marks event active with empty squad ids.
  SecurityAndEventsSystem standalone;
  standalone.triggerBossPatrol(anchor, nullptr);
  assert(standalone.bossEvent().active);
  assert(standalone.bossEvent().squad_entity_ids.empty());
  const auto no_world_tick =
      standalone.step(0.1, anchor, true, false, 1.0, empty_bvh, iw, nullptr);
  assert(!no_world_tick.boss_defeated_now);

  std::printf("[PASS] Test 6: Boss patrol spawn stats and squad defeat detection\n");
}

// ---------------------------------------------------------------------------
// 7. clear() resets all state and IDs
// ---------------------------------------------------------------------------

void testClearResetsStateAndIds() {
  SecurityAndEventsSystem sec;
  InteractiveWorldSystem iw;
  sec.spawnDefaultSecurity(Vec3{0.0, 0.0, 0.0}, {0.0, 3.85}, Vec3{0.0, 3.85, -18.0});
  sec.triggerAirdrop(Vec3{0.0, 0.0, -10.0}, 10.0);
  sec.triggerBossPatrol(Vec3{0.0, 0.0, -12.0}, nullptr);

  sec.clear();
  assert(sec.cameras().empty());
  assert(sec.turrets().empty());
  assert(!sec.airdrop().active);
  assert(!sec.airdrop().landed);
  assert(!sec.bossEvent().active);
  assert(!sec.bossEvent().defeated);
  assert(sec.activeCameraCount() == 0);
  assert(sec.activeTurretCount() == 0);

  SecurityCamera cam{};
  assert(sec.addCamera(cam) == 1);
  AutoTurret turret{};
  assert(sec.addTurret(turret) == 1);

  (void)iw;
  std::printf("[PASS] Test 7: clear() resets state and ID counters\n");
}

}  // namespace

int main() {
  testCameraPanningDetectionAndWallOcclusion();
  testFloorPowerBreakerDisablesAndRestoresSecurity();
  testBulletDestroysCamerasAndTurrets();
  testTurretFiringAndSafeZoneImmunity();
  testAirdropDescentLandingAndLoot();
  testBossPatrolSpawnAndDefeat();
  testClearResetsStateAndIds();
  std::printf("security_and_events_test passed\n");
  return 0;
}
