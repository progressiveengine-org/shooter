// SPDX-License-Identifier: AGPL-3.0-only
#include "adapters/ecosystem_bridges.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/skinning.h"
#endif

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

namespace shooter::adapters {

namespace {

constexpr double kRadToDeg = 57.2957795130823208768;
constexpr double kRicochetSpeedRatio = 0.52;
constexpr double kRechtIpsonFactor = 0.92;
constexpr double kCeramicDwellThresholdMps = 950.0;
constexpr double kCeramicDwellPenaltyScale = 0.55;
constexpr double kMinCosLos = 0.15;
constexpr double kDeMarreCoeff = 4.4e-6;

[[nodiscard]] double caliberDiameterMeters(const BallisticImpactQuery& query) noexcept {
  switch (query.caliber_id) {
    case 1u:  // 5.56 mm carbine
      return 0.00556;
    case 2u:  // 9 mm pistol
      return 0.009;
    case 3u:  // 7.62 mm DMR
      return 0.00762;
    default: {
      // Scale from a 5.56 mm reference projectile mass (~4 g).
      const double mass = std::max(1e-5, query.projectile_mass_kg);
      return std::clamp(0.00556 * std::cbrt(mass / 0.004), 0.003, 0.025);
    }
  }
}

}  // namespace

ArmorSurfaceProfile CalibratedBallisticsAdapter::profileFor(
    MaterialSurfaceId id) noexcept {
  switch (id) {
    case MaterialSurfaceId::SteelRha:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::SteelRha,
          .density_kg_m3 = 7850.0,
          .yield_strength_pa = 950e6,
          .rha_mass_efficiency = 1.0,
          .critical_ricochet_deg = 70.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::ArmorCeramic:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::ArmorCeramic,
          .density_kg_m3 = 3200.0,
          .yield_strength_pa = 2500e6,
          .rha_mass_efficiency = 1.65,
          .critical_ricochet_deg = 72.0,
          .ceramic_dwell = true,
      };
    case MaterialSurfaceId::Concrete:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::Concrete,
          .density_kg_m3 = 2400.0,
          .yield_strength_pa = 35e6,
          .rha_mass_efficiency = 0.16,
          .critical_ricochet_deg = 74.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::BrickMasonry:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::BrickMasonry,
          .density_kg_m3 = 1850.0,
          .yield_strength_pa = 18e6,
          .rha_mass_efficiency = 0.11,
          .critical_ricochet_deg = 73.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::WoodTimber:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::WoodTimber,
          .density_kg_m3 = 550.0,
          .yield_strength_pa = 45e6,
          .rha_mass_efficiency = 0.045,
          .critical_ricochet_deg = 68.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::GlassSodaLime:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::GlassSodaLime,
          .density_kg_m3 = 2500.0,
          .yield_strength_pa = 50e6,
          .rha_mass_efficiency = 0.03,
          .critical_ricochet_deg = 80.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::SoilAsphalt:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::SoilAsphalt,
          .density_kg_m3 = 2100.0,
          .yield_strength_pa = 25e6,
          .rha_mass_efficiency = 0.08,
          .critical_ricochet_deg = 72.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::SoftTissue:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::SoftTissue,
          .density_kg_m3 = 1060.0,
          .yield_strength_pa = 5e6,
          .rha_mass_efficiency = 0.012,
          .critical_ricochet_deg = 89.0,
          .ceramic_dwell = false,
      };
    case MaterialSurfaceId::Generic:
    default:
      return ArmorSurfaceProfile{
          .surface = MaterialSurfaceId::Generic,
          .density_kg_m3 = 2400.0,
          .yield_strength_pa = 30e6,
          .rha_mass_efficiency = 0.25,
          .critical_ricochet_deg = 72.0,
          .ceramic_dwell = false,
      };
  }
}

BallisticImpactOutcome CalibratedBallisticsAdapter::evaluateImpact(
    const BallisticImpactQuery& query) const noexcept {
  BallisticImpactOutcome out{};

  const double mass = std::max(1e-6, query.projectile_mass_kg);
  const double v_in = std::max(0.0, query.impact_speed_mps);
  const double ke_in = 0.5 * mass * v_in * v_in;

  const Vec3 dir = normalized(query.incoming_dir, {0.0, 0.0, -1.0});
  Vec3 normal = normalized(query.surface_normal, {0.0, 1.0, 0.0});
  double nd = dot(dir, normal);
  if (nd > 0.0) {
    normal = -normal;
    nd = -nd;
  }

  const double cos_theta = std::clamp(-nd, 0.0, 1.0);
  const double obliquity_deg = std::acos(cos_theta) * kRadToDeg;
  const Vec3 reflected = normalized(dir - normal * (2.0 * nd), -dir);

  const ArmorSurfaceProfile profile = profileFor(query.surface_material);

  // Grazing impacts on rigid/projectile-resistant surfaces reflect cleanly.
  const bool allows_ricochet =
      profile.surface != MaterialSurfaceId::SoftTissue &&
      profile.surface != MaterialSurfaceId::GlassSodaLime;
  if (allows_ricochet && obliquity_deg >= profile.critical_ricochet_deg) {
    const double v_out = kRicochetSpeedRatio * v_in;
    out.ricocheted = true;
    out.penetrated = false;
    out.residual_speed_mps = v_out;
    out.outgoing_dir = reflected;
    out.energy_deposited_j = std::max(0.0, 0.5 * mass * (v_in * v_in - v_out * v_out));
    return out;
  }

  // Effective line-of-sight thickness and RHA-equivalent resistance.
  const double safe_thickness = std::max(0.0, query.estimated_thickness_m);
  const double t_los = safe_thickness / std::max(kMinCosLos, cos_theta);
  const double rha_equiv_m = t_los * profile.rha_mass_efficiency;

  // De Marre penetration scaling from kinetic energy and caliber-scaled diameter.
  const double d_m = caliberDiameterMeters(query);
  const double demarre = std::sqrt(mass) * v_in / std::pow(d_m, 0.75);
  double pen_rha_m = kDeMarreCoeff * demarre;

  // Ceramic dwell blunts sub-950 m/s penetrators.
  if (profile.ceramic_dwell && v_in < kCeramicDwellThresholdMps) {
    pen_rha_m *= kCeramicDwellPenaltyScale;
  }

  if (v_in > 1e-6 && pen_rha_m > rha_equiv_m) {
    const double ratio = std::clamp(rha_equiv_m / pen_rha_m, 0.0, 1.0);
    const double v50 = v_in * std::sqrt(ratio);
    const double v_res =
        kRechtIpsonFactor * std::sqrt(std::max(0.0, v_in * v_in - v50 * v50));
    out.penetrated = true;
    out.ricocheted = false;
    out.residual_speed_mps = v_res;
    out.outgoing_dir = dir;
    out.energy_deposited_j =
        std::max(0.0, 0.5 * mass * (v_in * v_in - v_res * v_res));
    return out;
  }

  // Stopped by surface.
  out.penetrated = false;
  out.ricocheted = false;
  out.residual_speed_mps = 0.0;
  out.outgoing_dir = reflected;
  out.energy_deposited_j = ke_in;
  return out;
}

namespace {

constexpr std::size_t kPelvisRoot = 0;
constexpr std::size_t kLumbar = 1;
constexpr std::size_t kThorax = 2;
constexpr std::size_t kCervical = 3;
constexpr std::size_t kCranium = 4;
constexpr std::size_t kMandible = 5;
constexpr std::size_t kShoulderL = 6;
constexpr std::size_t kShoulderR = 7;
constexpr std::size_t kUpperArmL = 8;
constexpr std::size_t kUpperArmR = 9;
constexpr std::size_t kForearmL = 10;
constexpr std::size_t kForearmR = 11;
constexpr std::size_t kHandL = 12;
constexpr std::size_t kHandR = 13;
constexpr std::size_t kThighL = 14;
constexpr std::size_t kThighR = 15;
constexpr std::size_t kLowerLegL = 16;
constexpr std::size_t kLowerLegR = 17;
constexpr std::size_t kFootL = 18;
constexpr std::size_t kFootR = 19;

// Right-hand grip joint (index 9) that anchors `gameplay::WeaponMountSlot::ActiveHands`.
// The 4-bone simplified rig maps its `RightArm` bone to this same joint, so the
// server-side holster contract and the rendered skeleton agree exactly.
constexpr std::size_t kRightHandJoint = 9u;
static_assert(kRightHandJoint == kUpperArmR, "right-hand joint must stay at index 9");

}  // namespace

std::array<Vec3, ArticulatedPose20::kJointCount>
BodySimRigAdapter::computeJointPositions(
    const CharacterProxyState& state) const noexcept {
  const Vec3 base_pos = state.position + pose_.root_position;
  const double yaw = static_cast<double>(state.yaw_rad) + pose_.yaw_rad;
  const double sy = std::sin(yaw);
  const double cy = std::cos(yaw);
  const Vec3 forward{-sy, 0.0, -cy};
  const Vec3 right{cy, 0.0, -sy};
  const Vec3 up{0.0, 1.0, 0.0};

  auto toWorld = [&](double rx, double uy, double fz) noexcept -> Vec3 {
    return base_pos + right * rx + up * uy + forward * fz;
  };

  const double walk_speed = std::clamp(pose_.walk_speed_norm, 0.0, 1.0);
  const double walk_phase = pose_.walk_phase_rad;
  const double stride = std::sin(walk_phase) * 0.44 * walk_speed;
  const double knee_l = std::max(0.0, std::cos(walk_phase)) * 0.52 * walk_speed;
  const double knee_r = std::max(0.0, -std::cos(walk_phase)) * 0.52 * walk_speed;
  const double bob = (std::abs(std::sin(walk_phase)) - 0.5) * 0.03 * walk_speed;

  std::array<Vec3, ArticulatedPose20::kJointCount> j{};

  if (state.stance == Stance::Prone) {
    // Prone: body lies horizontally along the forward (+fz) axis near ground, with the
    // chest and head propped up just enough to keep a low, stable ~0.48 m sight line
    // (`kCranium` 0.45 m + the 0.03 m eye offset below). Prone ignores locomotion bob.
    const double prone_arm_pitch = std::clamp(pose_.aim_elevation_rad, -0.4, 0.4);
    const double prone_elbow_fz = 0.28 + std::cos(prone_arm_pitch) * 0.10;
    const double prone_hand_fz =
        prone_elbow_fz + 0.14 + std::sin(prone_arm_pitch) * 0.12;

    j[kPelvisRoot] = toWorld(0.0, 0.18, 0.0);
    j[kLumbar] = toWorld(0.0, 0.20, 0.15);
    j[kThorax] = toWorld(0.0, 0.26, 0.42);
    j[kCervical] = toWorld(0.0, 0.34, 0.57);
    j[kCranium] = toWorld(0.0, 0.45, 0.71);
    j[kMandible] = toWorld(0.0, 0.40, 0.78);

    j[kShoulderL] = toWorld(0.18, 0.27, 0.43);
    j[kShoulderR] = toWorld(-0.18, 0.27, 0.43);
    j[kUpperArmL] = toWorld(0.24, 0.24, 0.37);
    j[kUpperArmR] = toWorld(-0.24, 0.24, 0.37);
    j[kForearmL] = toWorld(0.25, 0.19, prone_elbow_fz);
    j[kForearmR] = toWorld(-0.25, 0.19, prone_elbow_fz);
    j[kHandL] = toWorld(0.24, 0.16, prone_hand_fz);
    j[kHandR] = toWorld(-0.24, 0.16, prone_hand_fz);

    const double leg_lift_l = std::max(0.0, std::sin(walk_phase)) * 0.04 * walk_speed;
    const double leg_lift_r = std::max(0.0, -std::sin(walk_phase)) * 0.04 * walk_speed;
    j[kThighL] = toWorld(0.11, 0.16, -0.10);
    j[kThighR] = toWorld(-0.11, 0.16, -0.10);
    j[kLowerLegL] = toWorld(0.11, 0.13 + leg_lift_l, -0.47);
    j[kLowerLegR] = toWorld(-0.11, 0.13 + leg_lift_r, -0.47);
    j[kFootL] = toWorld(0.11, 0.11 + leg_lift_l * 0.5, -0.86);
    j[kFootR] = toWorld(-0.11, 0.11 + leg_lift_r * 0.5, -0.86);
    return j;
  }

  const bool crouching = (state.stance == Stance::Crouching);
  const double pelvis_y = (crouching ? 0.62 : 0.96) + bob;
  const double spine_base_pitch =
      pose_.spine_pitch_rad + (crouching ? 0.14 : 0.0) - pose_.recoil_kick_rad * 0.25;
  const double head_pitch =
      pose_.head_pitch_rad - pose_.aim_elevation_rad * 0.25 - pose_.recoil_kick_rad * 0.2;

  // Forward kinematic helper: (fz, uy) plane rotation by forward pitch angle.
  auto stepSegment = [](const std::pair<double, double>& origin_fu,
                        double delta_uy,
                        double delta_fz,
                        double pitch_rad) noexcept -> std::pair<double, double> {
    const double c = std::cos(pitch_rad);
    const double s = std::sin(pitch_rad);
    const double r_uy = delta_uy * c - delta_fz * s;
    const double r_fz = delta_uy * s + delta_fz * c;
    return {origin_fu.first + r_fz, origin_fu.second + r_uy};
  };

  const double recoil_back = std::sin(pose_.recoil_kick_rad) * 0.06;
  const std::pair<double, double> pelvis_fu{0.0, pelvis_y};
  const std::pair<double, double> lumbar_fu =
      stepSegment(pelvis_fu, 0.15, 0.0, spine_base_pitch * 0.5);
  const std::pair<double, double> thorax_fu =
      stepSegment(lumbar_fu, 0.28, -recoil_back, spine_base_pitch);
  const std::pair<double, double> cervical_fu =
      stepSegment(thorax_fu, 0.16, 0.0, spine_base_pitch * 0.75 + head_pitch * 0.5);
  const std::pair<double, double> cranium_fu =
      stepSegment(cervical_fu, 0.16, 0.02, spine_base_pitch * 0.6 + head_pitch);
  const std::pair<double, double> mandible_fu =
      stepSegment(cranium_fu, -0.085, 0.055, spine_base_pitch * 0.6 + head_pitch);

  j[kPelvisRoot] = toWorld(0.0, pelvis_fu.second, pelvis_fu.first);
  j[kLumbar] = toWorld(0.0, lumbar_fu.second, lumbar_fu.first);
  j[kThorax] = toWorld(0.0, thorax_fu.second, thorax_fu.first);
  j[kCervical] = toWorld(0.0, cervical_fu.second, cervical_fu.first);
  j[kCranium] = toWorld(0.0, cranium_fu.second, cranium_fu.first);
  j[kMandible] = toWorld(0.0, mandible_fu.second, mandible_fu.first);

  const double shoulder_y = thorax_fu.second + 0.07;
  const double shoulder_fz = thorax_fu.first;
  j[kShoulderL] = toWorld(0.19, shoulder_y, shoulder_fz);
  j[kShoulderR] = toWorld(-0.19, shoulder_y, shoulder_fz);

  const double arm_walk_l = -std::sin(walk_phase) * 0.32 * walk_speed;
  const double arm_walk_r = std::sin(walk_phase) * 0.32 * walk_speed;
  const double aim_angle = pose_.aim_elevation_rad - pose_.recoil_kick_rad * 0.6;
  const double upper_arm_len = 0.30;
  const double forearm_len = 0.28;
  const double hand_len = 0.11;

  auto placeArm = [&](std::size_t upper_idx,
                      std::size_t forearm_idx,
                      std::size_t hand_idx,
                      double rx_sign,
                      double swing_walk) {
    const double base_pitch = aim_angle + swing_walk;
    const double elbow_bend =
        std::max(0.0, aim_angle) * 0.35 + (crouching ? 0.15 : 0.0);
    const double fore_pitch = base_pitch + elbow_bend;

    const double upper_fz = shoulder_fz + upper_arm_len * std::sin(base_pitch);
    const double upper_y = shoulder_y - upper_arm_len * std::cos(base_pitch);

    const double fore_fz = upper_fz + forearm_len * std::sin(fore_pitch);
    const double fore_y = upper_y - forearm_len * std::cos(fore_pitch);

    const double hand_fz = fore_fz + hand_len * std::sin(fore_pitch);
    const double hand_y = fore_y - hand_len * std::cos(fore_pitch);

    const double arm_rx = rx_sign * 0.25;
    j[upper_idx] = toWorld(arm_rx, upper_y, upper_fz);
    j[forearm_idx] = toWorld(arm_rx + rx_sign * 0.01, fore_y, fore_fz);
    j[hand_idx] = toWorld(arm_rx, hand_y, hand_fz);
  };

  placeArm(kUpperArmL, kForearmL, kHandL, 1.0, arm_walk_l);
  placeArm(kUpperArmR, kForearmR, kHandR, -1.0, arm_walk_r);

  // Legs: hip -> knee -> ankle/foot.
  const double hip_y = pelvis_y - 0.03;
  const double hip_fz = 0.0;
  j[kThighL] = toWorld(0.11, hip_y, hip_fz);
  j[kThighR] = toWorld(-0.11, hip_y, hip_fz);

  const double thigh_len = 0.43;
  const double shin_len = 0.41;

  auto placeLeg = [&](std::size_t lower_idx,
                      std::size_t foot_idx,
                      double rx_sign,
                      double swing,
                      double knee_bend) {
    const double thigh_pitch = swing + (crouching ? 0.88 : 0.0);
    const double shin_pitch =
        crouching ? (swing * 0.2 - 0.84) : (thigh_pitch - knee_bend);

    const double knee_fz = hip_fz + thigh_len * std::sin(thigh_pitch);
    const double knee_y = hip_y - thigh_len * std::cos(thigh_pitch);

    const double ankle_fz = knee_fz + shin_len * std::sin(shin_pitch);
    const double ankle_y = knee_y - shin_len * std::cos(shin_pitch);

    j[lower_idx] = toWorld(rx_sign * 0.11, knee_y, knee_fz);
    j[foot_idx] = toWorld(rx_sign * 0.11, ankle_y, ankle_fz);
  };

  placeLeg(kLowerLegL, kFootL, 1.0, stride, knee_l);
  placeLeg(kLowerLegR, kFootR, -1.0, -stride, knee_r);

  return j;
}

void BodySimRigAdapter::buildHitboxes(
    const CharacterProxyState& state,
    std::vector<HitboxCapsule>& out_capsules) const {
  out_capsules.clear();
  out_capsules.reserve(12);

  const auto j = computeJointPositions(state);
  const Vec3 head_up = normalized(j[kCranium] - j[kCervical], {0.0, 1.0, 0.0});

  auto pushCapsule = [&](const Vec3& a,
                         const Vec3& b,
                         double radius,
                         HitZone zone,
                         double damage_multiplier) {
    HitboxCapsule hc{};
    hc.capsule.a = a;
    hc.capsule.b = b;
    hc.capsule.radius = radius;
    hc.zone = zone;
    hc.damage_multiplier = damage_multiplier;
    out_capsules.push_back(hc);
  };

  // 1-2. Head and Neck.
  pushCapsule(j[kCranium] - head_up * 0.06,
              j[kCranium] + head_up * 0.04,
              0.105,
              HitZone::Head,
              2.5);
  pushCapsule(lerp(j[kThorax], j[kCervical], 0.75),
              lerp(j[kCervical], j[kCranium], 0.25),
              0.060,
              HitZone::Neck,
              1.8);

  // 3-4. Upper and Lower Torso.
  pushCapsule(j[kLumbar], j[kThorax], 0.165, HitZone::TorsoUpper, 1.0);
  pushCapsule(j[kPelvisRoot], j[kLumbar], 0.145, HitZone::TorsoLower, 0.9);

  // 5-8. Arms.
  pushCapsule(j[kShoulderL], j[kUpperArmL], 0.070, HitZone::UpperArmL, 0.75);
  pushCapsule(j[kShoulderR], j[kUpperArmR], 0.070, HitZone::UpperArmR, 0.75);
  pushCapsule(j[kUpperArmL], j[kForearmL], 0.055, HitZone::ForearmL, 0.65);
  pushCapsule(j[kUpperArmR], j[kForearmR], 0.055, HitZone::ForearmR, 0.65);

  // 9-12. Legs.
  pushCapsule(j[kThighL], j[kLowerLegL], 0.095, HitZone::ThighL, 0.80);
  pushCapsule(j[kThighR], j[kLowerLegR], 0.095, HitZone::ThighR, 0.80);
  pushCapsule(j[kLowerLegL], j[kFootL], 0.065, HitZone::ShinL, 0.65);
  pushCapsule(j[kLowerLegR], j[kFootR], 0.065, HitZone::ShinR, 0.65);
}

Vec3 BodySimRigAdapter::eyePosition(
    const CharacterProxyState& state) const noexcept {
  const auto j = computeJointPositions(state);
  const double yaw = static_cast<double>(state.yaw_rad) + pose_.yaw_rad;
  const Vec3 forward{-std::sin(yaw), 0.0, -std::cos(yaw)};
  return j[kCranium] + forward * 0.09 + Vec3{0.0, 0.03, 0.0};
}

Vec3 BodySimRigAdapter::computeWeaponMountWorldPos(
    const CharacterProxyState& state,
    gameplay::WeaponMountSlot slot) const noexcept {
  const std::array<Vec3, ArticulatedPose20::kJointCount> joints =
      computeJointPositions(state);

  // Holster sockets ride the thorax (joint 2); the live grip rides the right-hand
  // joint 9, so the skeleton and the holster contract stay identical.
  const bool live_grip = (slot == gameplay::WeaponMountSlot::ActiveHands);
  const Vec3& anchor = live_grip ? joints[kRightHandJoint] : joints[kThorax];

  const gameplay::WeaponMountTransform mount = gameplay::defaultMountTransform(slot);
  if (mount.local_offset.x == 0.0 && mount.local_offset.y == 0.0 &&
      mount.local_offset.z == 0.0) {
    return anchor;
  }

  // Character yaw rotation around +Y maps local (+X right, +Y up, +Z backward)
  // onto world axes, matching the joint transform used by the rig above.
  const double yaw = static_cast<double>(state.yaw_rad) + pose_.yaw_rad;
  const double c = std::cos(yaw);
  const double s = std::sin(yaw);
  const Vec3& local = mount.local_offset;
  const Vec3 rotated{
      local.x * c + local.z * s,
      local.y,
      -local.x * s + local.z * c,
  };
  return anchor + rotated;
}

EcosystemLinkStatus queryEcosystemLinkStatus() noexcept {
  EcosystemLinkStatus status{};
  status.has_progressive_engine = (SH_HAS_PROGRESSIVE_ENGINE != 0);
  status.has_body_simulator = (SH_HAS_BODY_SIMULATOR != 0);
  status.has_material_simulator = (SH_HAS_MATERIAL_SIMULATOR != 0);
  status.body_bridge_mode =
      status.has_body_simulator ? "LINKED_BODY_SIMULATOR" : "CLEAN_ROOM_PROXY_20";
  status.material_bridge_mode =
      status.has_material_simulator ? "LINKED_MATERIAL_SIMULATOR" : "CALIBRATED_SI_ADAPTER";
  return status;
}

#if SH_HAS_PROGRESSIVE_ENGINE
void BodySimRigAdapter::applyToPeSkeleton(
    const CharacterProxyState& state, fs::Skeleton& skeleton) const {
  const std::size_t bone_count = skeleton.bones.size();
  if (bone_count == 0u) {
    return;
  }

  const auto joints = computeJointPositions(state);
  const double yaw = static_cast<double>(state.yaw_rad) + pose_.yaw_rad;

  auto toMatrix = [yaw](const Vec3& pos) -> fs::Matrix4 {
    fs::Matrix4 m;
    m.makeRotationY(yaw);
    m.elements[12] = pos.x;
    m.elements[13] = pos.y;
    m.elements[14] = pos.z;
    return m;
  };

  auto mapJointIndex = [bone_count](std::size_t bone_idx) noexcept -> std::size_t {
    if (bone_count == 4u) {
      // Simplified 4-bone rig: [Pelvis, Torso, Head, RightArm].
      switch (bone_idx) {
        case 0u:
          return kPelvisRoot;
        case 1u:
          return kThorax;
        case 2u:
          return kCranium;
        case 3u:
          return kUpperArmR;
        default:
          return kPelvisRoot;
      }
    }
    if (bone_count == 2u) {
      return bone_idx == 0u ? kPelvisRoot : kCranium;
    }
    if (bone_count == 3u) {
      switch (bone_idx) {
        case 0u:
          return kPelvisRoot;
        case 1u:
          return kThorax;
        default:
          return kCranium;
      }
    }
    // Full 20-joint body-simulator rig (or direct prefix mapping).
    return std::min(bone_idx, ArticulatedPose20::kJointCount - 1u);
  };

  std::vector<fs::Matrix4> mats;
  mats.reserve(bone_count);
  for (std::size_t i = 0u; i < bone_count; ++i) {
    mats.push_back(toMatrix(joints[mapJointIndex(i)]));
  }

  skeleton.setProceduralBoneMatrices(mats, false);
}
#endif

}  // namespace shooter::adapters
