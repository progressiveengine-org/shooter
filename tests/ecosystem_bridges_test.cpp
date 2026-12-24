// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/skinning.h"
#endif

#include "adapters/ecosystem_bridges.hpp"
#include "net/sim_loopback.hpp"

namespace {

using namespace shooter;
using namespace shooter::adapters;

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

bool near(double a, double b, double eps) {
  return std::abs(a - b) <= eps;
}

void testBallisticsProfilesAndImpacts() {
  const ArmorSurfaceProfile steel = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::SteelRha);
  assert(near(steel.density_kg_m3, 7850.0, 1.0));
  assert(near(steel.yield_strength_pa, 950e6, 1.0));
  assert(near(steel.rha_mass_efficiency, 1.0, 1e-6));
  assert(near(steel.critical_ricochet_deg, 70.0, 1e-6));
  assert(!steel.ceramic_dwell);

  const ArmorSurfaceProfile ceramic = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::ArmorCeramic);
  assert(near(ceramic.density_kg_m3, 3200.0, 1.0));
  assert(near(ceramic.yield_strength_pa, 2500e6, 1.0));
  assert(near(ceramic.rha_mass_efficiency, 1.65, 1e-6));
  assert(near(ceramic.critical_ricochet_deg, 72.0, 1e-6));
  assert(ceramic.ceramic_dwell);

  const ArmorSurfaceProfile concrete = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::Concrete);
  assert(near(concrete.density_kg_m3, 2400.0, 1.0));
  assert(near(concrete.yield_strength_pa, 35e6, 1.0));
  assert(near(concrete.rha_mass_efficiency, 0.16, 1e-6));
  assert(near(concrete.critical_ricochet_deg, 74.0, 1e-6));

  const ArmorSurfaceProfile brick = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::BrickMasonry);
  assert(near(brick.density_kg_m3, 1850.0, 1.0));
  assert(near(brick.yield_strength_pa, 18e6, 1.0));
  assert(near(brick.rha_mass_efficiency, 0.11, 1e-6));

  const ArmorSurfaceProfile wood = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::WoodTimber);
  assert(near(wood.density_kg_m3, 550.0, 1.0));
  assert(near(wood.yield_strength_pa, 45e6, 1.0));
  assert(near(wood.rha_mass_efficiency, 0.045, 1e-6));

  const ArmorSurfaceProfile glass = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::GlassSodaLime);
  assert(near(glass.density_kg_m3, 2500.0, 1.0));
  assert(near(glass.yield_strength_pa, 50e6, 1.0));
  assert(near(glass.rha_mass_efficiency, 0.03, 1e-6));

  const ArmorSurfaceProfile soil = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::SoilAsphalt);
  assert(near(soil.density_kg_m3, 2100.0, 1.0));

  const ArmorSurfaceProfile tissue = CalibratedBallisticsAdapter::profileFor(MaterialSurfaceId::SoftTissue);
  assert(near(tissue.density_kg_m3, 1060.0, 1.0));

  CalibratedBallisticsAdapter ballistics{};
  const double m556 = 0.004;
  const double v556 = 880.0;
  const double ke_in = 0.5 * m556 * v556 * v556;

  // 1) 5.56 mm normal impact perforates 4 cm timber with conserved energy.
  {
    BallisticImpactQuery q{};
    q.caliber_id = 1;
    q.projectile_mass_kg = m556;
    q.impact_speed_mps = v556;
    q.incoming_dir = {0.0, 0.0, -1.0};
    q.surface_normal = {0.0, 0.0, 1.0};
    q.surface_material = MaterialSurfaceId::WoodTimber;
    q.estimated_thickness_m = 0.04;

    const BallisticImpactOutcome out = ballistics.evaluateImpact(q);
    assert(out.penetrated);
    assert(!out.ricocheted);
    assert(out.residual_speed_mps > 100.0 && out.residual_speed_mps < v556);
    assert(near(out.outgoing_dir.z, -1.0, 1e-6));
    const double ke_out = 0.5 * m556 * out.residual_speed_mps * out.residual_speed_mps;
    assert(near(ke_out + out.energy_deposited_j, ke_in, 1e-6));
  }

  // 2) 5.56 mm perforates 4 cm soda-lime glass with conserved energy.
  {
    BallisticImpactQuery q{};
    q.caliber_id = 1;
    q.projectile_mass_kg = m556;
    q.impact_speed_mps = v556;
    q.incoming_dir = {0.0, 0.0, -1.0};
    q.surface_normal = {0.0, 0.0, 1.0};
    q.surface_material = MaterialSurfaceId::GlassSodaLime;
    q.estimated_thickness_m = 0.04;

    const BallisticImpactOutcome out = ballistics.evaluateImpact(q);
    assert(out.penetrated);
    assert(!out.ricocheted);
    assert(out.residual_speed_mps > 100.0 && out.residual_speed_mps < v556);
    const double ke_out = 0.5 * m556 * out.residual_speed_mps * out.residual_speed_mps;
    assert(near(ke_out + out.energy_deposited_j, ke_in, 1e-6));
  }

  // 3) Ricochet off 78 deg sloped RHA steel with conserved energy.
  {
    const double obliquity_rad = 78.0 * kDegToRad;
    BallisticImpactQuery q{};
    q.caliber_id = 1;
    q.projectile_mass_kg = m556;
    q.impact_speed_mps = v556;
    q.incoming_dir = {std::sin(obliquity_rad), -std::cos(obliquity_rad), 0.0};
    q.surface_normal = {0.0, 1.0, 0.0};
    q.surface_material = MaterialSurfaceId::SteelRha;
    q.estimated_thickness_m = 0.02;

    const BallisticImpactOutcome out = ballistics.evaluateImpact(q);
    assert(out.ricocheted);
    assert(!out.penetrated);
    assert(near(out.residual_speed_mps, 0.52 * v556, 1e-6));
    // Outgoing ray must point upward away from the plate.
    assert(out.outgoing_dir.y > 0.0);
    assert(near(out.outgoing_dir.x, std::sin(obliquity_rad), 1e-6));
    assert(near(out.outgoing_dir.y, std::cos(obliquity_rad), 1e-6));
    const double ke_out = 0.5 * m556 * out.residual_speed_mps * out.residual_speed_mps;
    assert(near(ke_out + out.energy_deposited_j, ke_in, 1e-6));
  }

  // 4) Stopped by 20 cm concrete.
  {
    BallisticImpactQuery q{};
    q.caliber_id = 1;
    q.projectile_mass_kg = m556;
    q.impact_speed_mps = v556;
    q.incoming_dir = {0.0, 0.0, -1.0};
    q.surface_normal = {0.0, 0.0, 1.0};
    q.surface_material = MaterialSurfaceId::Concrete;
    q.estimated_thickness_m = 0.20;

    const BallisticImpactOutcome out = ballistics.evaluateImpact(q);
    assert(!out.penetrated);
    assert(!out.ricocheted);
    assert(near(out.residual_speed_mps, 0.0, 1e-9));
    assert(near(out.energy_deposited_j, ke_in, 1e-6));
  }

  // 5) Stopped by thick SAPI ceramic plate, and ceramic dwell specifically blunts sub-950 m/s.
  {
    BallisticImpactQuery q{};
    q.caliber_id = 1;
    q.projectile_mass_kg = m556;
    q.impact_speed_mps = v556;
    q.incoming_dir = {0.0, 0.0, -1.0};
    q.surface_normal = {0.0, 0.0, 1.0};
    q.surface_material = MaterialSurfaceId::ArmorCeramic;
    q.estimated_thickness_m = 0.035;

    const BallisticImpactOutcome thick_out = ballistics.evaluateImpact(q);
    assert(!thick_out.penetrated);
    assert(!thick_out.ricocheted);
    assert(near(thick_out.residual_speed_mps, 0.0, 1e-9));
    assert(near(thick_out.energy_deposited_j, ke_in, 1e-6));

    // Thin 6 mm ceramic tile: stopped at 880 m/s due to ceramic dwell, penetrated above 950 m/s.
    q.estimated_thickness_m = 0.006;
    const BallisticImpactOutcome dwell_out = ballistics.evaluateImpact(q);
    assert(!dwell_out.penetrated);
    assert(near(dwell_out.residual_speed_mps, 0.0, 1e-9));

    q.impact_speed_mps = 1000.0;
    const BallisticImpactOutcome fast_out = ballistics.evaluateImpact(q);
    assert(fast_out.penetrated);
    assert(fast_out.residual_speed_mps > 100.0 && fast_out.residual_speed_mps < 1000.0);
  }

  std::printf("[PASS] CalibratedBallisticsAdapter material profiles, penetration, ricochet, and ceramic dwell\n");
}

void testRigJointsHitboxesAndStances() {
  BodySimRigAdapter rig{};
  CharacterProxyState state{};
  state.position = {1.5, 0.0, -2.5};
  state.yaw_rad = 0.6f;

  ArticulatedPose20 pose{};
  pose.walk_phase_rad = 0.8;
  pose.walk_speed_norm = 0.85;
  pose.aim_elevation_rad = 0.55;
  pose.recoil_kick_rad = 0.12;
  pose.spine_pitch_rad = 0.10;
  pose.head_pitch_rad = -0.05;
  rig.setArticulatedPose(pose);

  auto allFinite = [](const std::array<Vec3, ArticulatedPose20::kJointCount>& joints) {
    for (const Vec3& p : joints) {
      if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
        return false;
      }
    }
    return true;
  };

  state.stance = Stance::Standing;
  const auto joints_stand = rig.computeJointPositions(state);
  assert(allFinite(joints_stand));

  std::vector<HitboxCapsule> capsules;
  rig.buildHitboxes(state, capsules);
  assert(capsules.size() == 12u);
  for (const auto& hc : capsules) {
    assert(std::isfinite(hc.capsule.a.x) && std::isfinite(hc.capsule.a.y) && std::isfinite(hc.capsule.a.z));
    assert(std::isfinite(hc.capsule.b.x) && std::isfinite(hc.capsule.b.y) && std::isfinite(hc.capsule.b.z));
    assert(hc.capsule.radius > 0.0);
    assert(hc.damage_multiplier > 0.0);
    assert(hc.zone != HitZone::None);
  }

  state.stance = Stance::Crouching;
  const auto joints_crouch = rig.computeJointPositions(state);
  assert(allFinite(joints_crouch));

  state.stance = Stance::Prone;
  const auto joints_prone = rig.computeJointPositions(state);
  assert(allFinite(joints_prone));

  // Cranium (joint 4) height ordering: Standing > Crouching > Prone.
  assert(joints_stand[4].y > joints_crouch[4].y + 0.25);
  assert(joints_crouch[4].y > joints_prone[4].y + 0.50);

  // Eye position follows cranium + forward eye offset across stances.
  state.stance = Stance::Standing;
  const Vec3 eye_stand = rig.eyePosition(state);
  state.stance = Stance::Crouching;
  const Vec3 eye_crouch = rig.eyePosition(state);
  state.stance = Stance::Prone;
  const Vec3 eye_prone = rig.eyePosition(state);
  assert(eye_stand.y > eye_crouch.y && eye_crouch.y > eye_prone.y);
  assert(near(eye_stand.y, joints_stand[4].y + 0.03, 1e-9));

  std::printf("[PASS] BodySimRigAdapter 20-joint pose, 12 derived hitboxes, and stance ordering\n");
}

void testAuthoritativeWorldIntegration() {
  net::AuthoritativeCellWorld world{};
  CalibratedBallisticsAdapter ballistics{};
  BodySimRigAdapter rig{};

  world.setImpactBallistics(&ballistics);
  world.setCharacterProxy(&rig);

  const EntityId shooter = world.spawnPlayer({0.0, 0.0, 0.0}, 0);
  const EntityId target = world.spawnPatrolBot({8.0, 0.0, 2.0}, {8.0, 0.0, -2.0}, 3.0, 1);
  assert(shooter != kInvalidEntityId && target != kInvalidEntityId);

  // Warm up a few ticks so the patrol bot is actively moving laterally.
  for (int i = 0; i < 10; ++i) {
    world.stepTick();
  }

  const net::AuthoritativeCellWorld::PlayerSlot* tslot = world.findPlayer(target);
  assert(tslot != nullptr);
  const float initial_health = tslot->character.health;
  const float initial_armor = tslot->character.armor;
  const Vec3 target_vel = tslot->character.velocity;
  assert(std::abs(target_vel.z) > 1.0);

  // Track the moving patrol bot each tick; fire on the ADS-stabilized tick.
  const CharacterProxyState shooter_state{ .position = {0.0, 0.0, 0.0}, .yaw_rad = 0.0f };
  const Vec3 eye = rig.eyePosition(shooter_state);
  bool target_hit = false;

  for (int i = 0; i < 14; ++i) {
    const net::AuthoritativeCellWorld::PlayerSlot* cur = world.findPlayer(target);
    assert(cur != nullptr);
    // Bot moves one step before projectile step in the next tick; aim ahead 2 ticks.
    const Vec3 predicted_target =
        cur->character.position + cur->character.velocity * (2.0 * kFixedDt) +
        Vec3{0.0, 1.25, 0.0};
    const Vec3 aim_dir = normalized(predicted_target - eye);
    const double aim_pitch = std::asin(std::clamp(aim_dir.y, -0.999, 0.999));
    const double aim_yaw = std::atan2(-aim_dir.x, -aim_dir.z);

    InputCmd cmd{};
    cmd.move_forward = 0.0f;
    cmd.move_right = 0.0f;
    cmd.yaw_rad = static_cast<float>(aim_yaw);
    cmd.pitch_rad = static_cast<float>(aim_pitch);
    cmd.buttons = InputButton::kAds | ((i == 13) ? InputButton::kFire : 0u);
    cmd.sequence = static_cast<std::uint32_t>(i + 1);
    cmd.client_rtt_ms = 0;
    world.submitInput(shooter, cmd);
    world.stepTick();

    if (i == 13) {
      assert(!world.lastTickShots().empty());
    }
    for (const auto& ev : world.lastTickImpacts()) {
      if (ev.hit_character && ev.hit_entity_id == target) {
        target_hit = true;
      }
    }
  }

  const net::AuthoritativeCellWorld::PlayerSlot* after = world.findPlayer(target);
  assert(after != nullptr);
  assert(target_hit);
  assert(after->character.health < initial_health || after->character.armor < initial_armor);

  std::printf("[PASS] AuthoritativeCellWorld live integration with BodySimRigAdapter + CalibratedBallisticsAdapter\n");
}

#if SH_HAS_PROGRESSIVE_ENGINE
void testProgressiveEngineSkeletonSync() {
  BodySimRigAdapter rig{};
  CharacterProxyState state{};
  state.position = {2.0, 0.0, -3.0};
  state.yaw_rad = 0.5f;
  state.stance = Stance::Standing;

  ArticulatedPose20 pose{};
  pose.aim_elevation_rad = 0.45;
  pose.recoil_kick_rad = 0.08;
  rig.setArticulatedPose(pose);

  const auto joints = rig.computeJointPositions(state);

  // 4-bone simplified rig: [Pelvis, Torso, Head, RightArm].
  std::vector<fs::ObjectPtr> bones4;
  for (int i = 0; i < 4; ++i) {
    bones4.push_back(fs::make<fs::Object3D>());
  }
  fs::Skeleton skel4(bones4);
  assert(skel4.boneTexture != nullptr);
  assert(skel4.boneTexture->floatData != nullptr);
  const std::uint32_t ver4_before = skel4.boneTexture->version;
  rig.applyToPeSkeleton(state, skel4);
  assert(skel4.boneTexture->version == ver4_before + 1u);
  assert(skel4.boneMatrices.size() == 4u * 16u);

  const std::size_t expected4[4] = {0u, 2u, 4u, 9u};
  for (std::size_t b = 0; b < 4u; ++b) {
    const Vec3& pos = joints[expected4[b]];
    const std::size_t base = b * 16u;
    const auto& fdata = *skel4.boneTexture->floatData;
    assert(near(static_cast<double>(fdata[base + 12u]), pos.x, 1e-4));
    assert(near(static_cast<double>(fdata[base + 13u]), pos.y, 1e-4));
    assert(near(static_cast<double>(fdata[base + 14u]), pos.z, 1e-4));
    assert(near(static_cast<double>(skel4.boneMatrices[base + 13u]),
                pos.y,
                1e-4));
  }

  // Full 20-bone body-simulator rig.
  std::vector<fs::ObjectPtr> bones20;
  for (int i = 0; i < 20; ++i) {
    bones20.push_back(fs::make<fs::Object3D>());
  }
  fs::Skeleton skel20(bones20);
  assert(skel20.boneTexture != nullptr);
  assert(skel20.boneTexture->floatData != nullptr);
  const std::uint32_t ver20_before = skel20.boneTexture->version;
  rig.applyToPeSkeleton(state, skel20);
  assert(skel20.boneTexture->version == ver20_before + 1u);
  assert(skel20.boneMatrices.size() == 20u * 16u);

  for (std::size_t b = 0; b < 20u; ++b) {
    const Vec3& pos = joints[b];
    const std::size_t base = b * 16u;
    const auto& fdata = *skel20.boneTexture->floatData;
    assert(near(static_cast<double>(fdata[base + 12u]), pos.x, 1e-4));
    assert(near(static_cast<double>(fdata[base + 13u]), pos.y, 1e-4));
    assert(near(static_cast<double>(fdata[base + 14u]), pos.z, 1e-4));
  }

  std::printf("[PASS] BodySimRigAdapter applyToPeSkeleton updates 4-bone and 20-bone fs::Skeleton boneTexture\n");
}
#endif

}  // namespace

int main() {
  testBallisticsProfilesAndImpacts();
  testRigJointsHitboxesAndStances();
  testAuthoritativeWorldIntegration();
#if SH_HAS_PROGRESSIVE_ENGINE
  testProgressiveEngineSkeletonSync();
#else
  std::printf("[SKIP] Progressive Engine skeleton sync test (SH_HAS_PROGRESSIVE_ENGINE=0)\n");
#endif
  std::printf("All ecosystem_bridges tests passed.\n");
  return 0;
}
