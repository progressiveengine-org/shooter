// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "net/sim_loopback.hpp"
#include "render/weapon_viewmodel.hpp"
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

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testStep9WeaponPresets() {
  const WeaponSpec& shotgun = presetShotgun12g();
  assert(shotgun.weapon_id == 5);
  assert(shotgun.name == "shotgun_12g");
  assert(shotgun.caliber_id == 4);
  assert(nearlyEqual(shotgun.muzzle_velocity_mps, 410.0));
  assert(nearlyEqual(shotgun.projectile_mass_kg, 0.0038));
  assert(nearlyEqual(shotgun.drag_coeff, 0.45));
  assert(nearlyEqual(shotgun.base_damage, 19.0));
  assert(nearlyEqual(shotgun.rpm, 75.0));
  assert(shotgun.mag_capacity == 8);
  assert(shotgun.supports_chamber_round);
  assert(shotgun.fire_modes_mask == (1u << 0));
  assert(shotgun.bolt_action);
  assert(nearlyEqual(shotgun.bolt_cycle_time_s, 0.58));
  assert(shotgun.pellet_count == 8);
  assert(nearlyEqual(shotgun.pellet_spread_rad, 0.042));
  assert(nearlyEqual(shotgun.reload_tactical_s, 1.8));
  assert(nearlyEqual(shotgun.reload_empty_s, 2.4));
  assert(nearlyEqual(shotgun.wear_per_shot, 0.0014));
  assert(nearlyEqual(shotgun.recoil_pitch_rad, 0.036));

  const WeaponSpec& smg = presetSmg9mm();
  assert(smg.weapon_id == 6);
  assert(smg.name == "smg_9mm");
  assert(smg.caliber_id == 2);
  assert(nearlyEqual(smg.muzzle_velocity_mps, 420.0));
  assert(nearlyEqual(smg.projectile_mass_kg, 0.0075));
  assert(nearlyEqual(smg.drag_coeff, 0.33));
  assert(nearlyEqual(smg.base_damage, 24.0));
  assert(nearlyEqual(smg.rpm, 900.0));
  assert(smg.mag_capacity == 32);
  assert(smg.fire_modes_mask == ((1u << 0) | (1u << 1) | (1u << 2)));
  assert(nearlyEqual(smg.ads_in_time_s, 0.14));
  assert(nearlyEqual(smg.reload_tactical_s, 1.35));
  assert(nearlyEqual(smg.reload_empty_s, 1.75));
  assert(nearlyEqual(smg.recoil_pitch_rad, 0.0075));
  assert(nearlyEqual(smg.spread_hip_base_rad, 0.010));

  const WeaponSpec& launcher = presetGrenadeLauncher40mm();
  assert(launcher.weapon_id == 7);
  assert(launcher.name == "launcher_40mm");
  assert(launcher.caliber_id == 5);
  assert(nearlyEqual(launcher.muzzle_velocity_mps, 68.0));
  assert(nearlyEqual(launcher.projectile_mass_kg, 0.22));
  assert(nearlyEqual(launcher.drag_coeff, 0.30));
  assert(nearlyEqual(launcher.base_damage, 135.0));
  assert(nearlyEqual(launcher.rpm, 32.0));
  assert(launcher.mag_capacity == 1);
  assert(!launcher.supports_chamber_round);
  assert(launcher.fire_modes_mask == (1u << 0));
  assert(nearlyEqual(launcher.reload_tactical_s, 2.1));
  assert(nearlyEqual(launcher.reload_empty_s, 2.1));
  assert(launcher.fires_impact_grenade);
  assert(nearlyEqual(launcher.grenade_blast_radius_m, 6.5));
  assert(nearlyEqual(launcher.grenade_max_damage, 135.0));

  assert(findWeaponPreset(5).weapon_id == 5);
  assert(findWeaponPreset(5).name == "shotgun_12g");
  assert(findWeaponPreset(6).weapon_id == 6);
  assert(findWeaponPreset(6).name == "smg_9mm");
  assert(findWeaponPreset(7).weapon_id == 7);
  assert(findWeaponPreset(7).name == "launcher_40mm");

  std::printf("[PASS] Test 1: Step-9 weapon presets (12G shotgun, 9mm SMG, 40mm launcher)\n");
}

void testShotgunBuckshotAuthoritative() {
  AuthoritativeCellWorld world{};
  Bvh3D empty_bvh{};
  world.setWorldBvh(&empty_bvh);

  // Shooter at origin facing -Z (yaw = 0); target 7.5m ahead along -Z.
  const EntityId shooter_id = world.spawnPlayer({0.0, 0.0, 0.0}, 0);
  const EntityId target_id = world.spawnPlayerWithId(2, {0.0, 0.0, -7.5}, 1);

  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == shooter_id) {
      slot.primary_weapon = makeInitialWeaponState(presetShotgun12g(), 32);
    }
  }

  // Settle ADS for 25 ticks (~0.42s > 0.24s ads_in_time_s) aiming at chest height.
  const float aim_pitch = static_cast<float>(-std::atan2(1.62 - 1.26, 7.5));
  for (int tick = 0; tick < 25; ++tick) {
    InputCmd settle{};
    settle.sequence = static_cast<std::uint32_t>(tick + 1);
    settle.tick = world.currentTick() + 1u;
    settle.yaw_rad = 0.0f;
    settle.pitch_rad = aim_pitch;
    settle.buttons = InputButton::kAds;
    world.submitInput(shooter_id, settle);
    world.stepTick();
  }

  InputCmd cmd{};
  cmd.sequence = 26;
  cmd.tick = world.currentTick() + 1u;
  cmd.yaw_rad = 0.0f;
  cmd.pitch_rad = aim_pitch;
  cmd.buttons = InputButton::kFire | InputButton::kAds;
  world.submitInput(shooter_id, cmd);
  world.stepTick();

  // 8 distinct ballistic pellets spawned in a deterministic spread cone.
  // At 410 m/s, one tick advances ~6.83m, so all 8 pellets remain in flight at 7.5m.
  const auto& active = world.projectiles().active();
  assert(active.size() == 8u);
  assert(!world.lastTickShots().empty());
  assert(world.lastTickShots()[0].weapon_id == 5);

  const Vec3 center_dir = normalized(world.lastTickShots()[0].dir);
  bool found_distinct_dirs = false;
  double min_angle = 1e9;
  double max_angle = 0.0;
  std::uint32_t first_pellet_id = 0u;
  double first_vx = 0.0;
  for (const auto& p : active) {
    if (first_pellet_id == 0u) {
      first_pellet_id = p.id;
      first_vx = p.velocity.x;
    } else if (std::abs(p.velocity.x - first_vx) > 0.05) {
      found_distinct_dirs = true;
    }
    const Vec3 dir = normalized(p.velocity);
    const double angle = std::acos(std::clamp(dot(dir, center_dir), -1.0, 1.0));
    assert(std::isfinite(angle));
    // Max angle around shot_dir = pellet cone (0.042) + small gravity droop.
    assert(angle <= 0.055);
    min_angle = std::min(min_angle, angle);
    max_angle = std::max(max_angle, angle);
  }
  assert(found_distinct_dirs);
  assert(max_angle > min_angle + 0.015);

  // Advance ticks so pellets reach the target 7.5m away and confirm multiple hits.
  std::uint32_t pellet_hits = 0u;
  for (int tick = 0; tick < 5; ++tick) {
    InputCmd idle{};
    idle.sequence = static_cast<std::uint32_t>(tick + 27);
    idle.tick = world.currentTick() + 1u;
    idle.yaw_rad = 0.0f;
    idle.pitch_rad = aim_pitch;
    world.submitInput(shooter_id, idle);
    world.stepTick();
    for (const auto& imp : world.lastTickImpacts()) {
      if (imp.hit_character && imp.hit_entity_id == target_id) {
        ++pellet_hits;
      }
    }
  }
  assert(pellet_hits >= 3u);

  const auto* target = world.findPlayer(target_id);
  assert(target != nullptr);
  assert(!target->character.alive || target->character.health < 100.0f);

  std::printf("[PASS] Test 2: Shotgun 12G 8-pellet buckshot spread and multi-hit (%u pellet hits)\n",
              pellet_hits);
}

void testGrenadeLauncherImpactAndCoverOcclusion() {
  std::vector<Triangle> tris;
  // Floor at y = -0.5 (top surface at y = 0).
  appendBoxTriangles(tris, {0.0, -0.5, 0.0}, {20.0, 0.5, 20.0}, 1,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  // Cover wall at x = 5.0 blocking line-of-sight to the sheltered target.
  appendBoxTriangles(tris, {5.0, 1.5, -1.5}, {0.25, 1.5, 1.5}, 2,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
  Bvh3D bvh{};
  bvh.build(std::move(tris));

  AuthoritativeCellWorld world{};
  world.setWorldBvh(&bvh);

  // Shooter at (0, 0, 0) facing +X (yaw = -pi/2), aiming slightly down so the
  // 40mm HE round impacts the floor at x ~ 4.0 m.
  const EntityId shooter_id = world.spawnPlayer({0.0, 0.0, 0.0}, 0);
  // Unoccluded target near the blast impact point at (4.5, 0, 0).
  const EntityId open_target_id = world.spawnPlayerWithId(2, {4.5, 0.0, 0.0}, 1);
  // Sheltered target behind the wall at (6.2, 0, -1.5), within blast radius (6.5m)
  // but occluded by the wall at x = 5.0.
  const EntityId covered_target_id = world.spawnPlayerWithId(3, {6.2, 0.0, -1.5}, 1);

  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == shooter_id) {
      slot.primary_weapon = makeInitialWeaponState(presetGrenadeLauncher40mm(), 6);
    }
  }

  // Compute downward pitch to hit the floor approximately 4 m along +X from eye y=1.62.
  const double pitch = -std::atan2(1.62, 4.0);

  bool detonated = false;
  for (int tick = 0; tick < 30 && !detonated; ++tick) {
    InputCmd cmd{};
    cmd.sequence = static_cast<std::uint32_t>(tick + 1);
    cmd.tick = world.currentTick() + 1u;
    cmd.yaw_rad = static_cast<float>(-0.5 * kPi);
    cmd.pitch_rad = static_cast<float>(pitch);
    cmd.buttons = (tick == 0) ? InputButton::kFire : InputButton::kNone;
    world.submitInput(shooter_id, cmd);
    world.stepTick();
    if (!world.lastTickDetonations().empty()) {
      detonated = true;
      const auto& det = world.lastTickDetonations()[0];
      assert(nearlyEqual(det.blast_radius_m, 6.5));
      assert(nearlyEqual(det.max_damage, 135.0));
    }
  }
  assert(detonated);
  // Impact-detonating round explodes immediately and does not linger in pool.
  assert(world.grenades().active().empty());

  const auto* open_target = world.findPlayer(open_target_id);
  const auto* covered_target = world.findPlayer(covered_target_id);
  assert(open_target != nullptr && covered_target != nullptr);
  assert(!open_target->character.alive || open_target->character.health < 100.0f);
  assert(covered_target->character.alive);
  assert(covered_target->character.health == 100.0f);
  assert(covered_target->character.armor == 50.0f);

  std::printf("[PASS] Test 3: 40mm HE impact detonation, unoccluded damage, and cover occlusion\n");
}

void testLaserSightAttachmentAndDefaultKit() {
  const WeaponSpec base = presetCarbine556();
  WeaponLoadoutModifiers mods{};
  const WeaponSpec modded =
      applyAttachments(base, {AttachmentKind::LaserSight}, &mods);

  assert(mods.has_laser_sight);
  assert(!mods.suppressed);
  assert(nearlyEqual(modded.spread_hip_base_rad, base.spread_hip_base_rad * 0.62));
  assert(nearlyEqual(modded.spread_move_penalty_rad, base.spread_move_penalty_rad * 0.80));
  assert(nearlyEqual(modded.spread_ads_base_rad, base.spread_ads_base_rad));

  // Verify default kit grants 12GA and 40MM ammo.
  PlayerInventory inv{};
  inv.grantDefaultKit();
  assert(inv.ammo_by_caliber[4] == 32);
  assert(inv.ammo_by_caliber[5] == 6);

  std::printf("[PASS] Test 4: LaserSight attachment spread reduction and default kit ammo\n");
}

void testStep9ViewmodelsAndLaserBeam() {
#if SH_HAS_PROGRESSIVE_ENGINE
  auto scene = fs::make<fs::Scene>();
  render::WeaponViewmodelRig rig{};
  rig.init(scene);
  assert(scene != nullptr);

  auto camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
  camera->position.set(0.0, 1.62, 0.0);
  camera->rotation.set(0.0, 0.0, 0.0);
  camera->updateMatrixWorld(true);

  const std::uint16_t weapons[3] = {5, 6, 7};
  for (std::uint16_t wid : weapons) {
    render::WeaponViewmodelState st{};
    st.weapon_id = wid;
    st.ads_alpha = 0.8;
    st.has_red_dot = true;
    st.has_laser_sight = true;
    st.laser_enabled = true;
    st.laser_beam_length_m = 18.5;
    st.bolt_cycle_progress = 0.35;

    rig.update(*camera, st, kFixedDt);

    fs::Object3D* pivot = scene->getObjectByName("weapon_viewmodel_pivot");
    assert(pivot != nullptr);
    assert(std::isfinite(pivot->position.x) && std::isfinite(pivot->position.y) &&
           std::isfinite(pivot->position.z));

    fs::Object3D* beam = scene->getObjectByName("weapon_laser_beam");
    fs::Object3D* dot = scene->getObjectByName("weapon_laser_dot");
    assert(beam != nullptr && dot != nullptr);
    assert(beam->visible && dot->visible);
    assert(std::isfinite(beam->scale.z) && std::abs(beam->scale.z - 18.5) < 1e-4);
    assert(std::isfinite(dot->position.z));

    fs::Object3D* reticle = scene->getObjectByName("red_dot_reticle_emitter");
    assert(reticle != nullptr);
    assert(reticle->visible);

    // Verify safe zone disables the laser beam cleanly.
    st.in_safe_zone = true;
    rig.update(*camera, st, kFixedDt);
    assert(!beam->visible && !dot->visible);
  }

  std::printf("[PASS] Test 5: 3D viewmodels (shotgun/SMG/launcher), laser beam, and red-dot reticle\n");
#else
  std::printf("[SKIP] Test 5 requires SH_HAS_PROGRESSIVE_ENGINE\n");
#endif
}

}  // namespace

int main() {
  testStep9WeaponPresets();
  testShotgunBuckshotAuthoritative();
  testGrenadeLauncherImpactAndCoverOcclusion();
  testLaserSightAttachmentAndDefaultKit();
  testStep9ViewmodelsAndLaserBeam();
  std::printf("step9_weapons_laser_test passed\n");
  return 0;
}
