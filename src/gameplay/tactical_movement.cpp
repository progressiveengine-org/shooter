// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/tactical_movement.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace shooter::gameplay {

namespace {

constexpr double kMountStandingMinM = 0.75;
constexpr double kMountStandingMaxM = 1.48;
constexpr double kMountCrouchMinM = 0.45;
constexpr double kMountCrouchMaxM = 1.05;
constexpr double kMountProneMinM = 0.15;
constexpr double kMountProneMaxM = 0.55;

constexpr double kMountRayReachM = 1.15;
constexpr double kMountRayStartM = 0.05;
constexpr double kMountMinObstacleDistM = 0.25;
constexpr double kMountMaxObstacleDistM = 1.10;
constexpr double kMountHeadroomStepM = 0.45;
constexpr double kMountHeadroomReachM = 1.20;
constexpr double kMountTopForwardNudgeM = 0.12;
constexpr double kMountTopProbeMarginM = 0.30;
constexpr double kMountMinTopNormalY = 0.65;
constexpr double kMountStandingHeights[3] = {0.65, 0.95, 1.20};
constexpr double kMountCrouchHeights[2] = {0.45, 0.72};

constexpr double kProneBipodHeightM = 0.28;
constexpr double kProneBipodForwardM = 0.65;
constexpr double kProneGroundProbeLiftM = 1.20;
constexpr double kProneGroundProbeDepthM = 2.00;
constexpr double kProneFlatnessToleranceM = 0.60;

constexpr double kProneRiseProbeStartM = 0.35;
constexpr double kProneRiseBlockedM = 1.15;
constexpr double kProneRiseProbeReachM = 1.45;
constexpr double kProneScanStartM = 0.10;
constexpr double kProneScanReachM = 1.90;
constexpr double kStandingClearanceM = 1.55;

constexpr double kSlideDurationS = 0.62;
constexpr double kSlideCooldownS = 1.10;
constexpr double kSlideStartSpeedMps = 8.4;
constexpr double kSlideEndSpeedMps = 2.0;
constexpr double kSlideMinSpeedMps = 3.2;
constexpr double kSlideMinForwardInput = 0.35;
constexpr double kSlideWallProbeM = 0.45;
constexpr double kSlideWaistProbeY = 0.55;

constexpr double kStandingEyeHeightM = 1.62;
constexpr double kCrouchEyeHeightM = 1.15;
constexpr double kProneEyeHeightM = 0.45;
constexpr double kLeanMaxLateralM = 0.38;
constexpr double kLeanArcDropM = 0.06;
constexpr double kLeanRollRad = 0.14;
constexpr double kLeanSmoothRate = 10.0;
constexpr double kLeanWallMarginM = 0.18;

constexpr double kMountedRecoilMult = 0.35;
constexpr double kMountedSwayMult = 0.35;
constexpr double kMountAutoUnmountDistanceM = 0.65;

constexpr double kCheckMagDurationS = 2.4;
constexpr double kMaxStepDtS = 0.10;

constexpr std::uint32_t kProbeLayerMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
    CollisionLayer::kDrivable;

struct HeightWindow {
  double min_m = 0.0;
  double max_m = 0.0;
};

[[nodiscard]] HeightWindow mountHeightWindow(Stance stance) noexcept {
  switch (stance) {
    case Stance::Standing:
      return {kMountStandingMinM, kMountStandingMaxM};
    case Stance::Crouching:
      return {kMountCrouchMinM, kMountCrouchMaxM};
    case Stance::Prone:
      return {kMountProneMinM, kMountProneMaxM};
  }
  return {kMountStandingMinM, kMountStandingMaxM};
}

[[nodiscard]] Vec3 yawForward(double yaw_rad) noexcept {
  return {-std::sin(yaw_rad), 0.0, -std::cos(yaw_rad)};
}

[[nodiscard]] Vec3 yawRight(double yaw_rad) noexcept {
  return {std::cos(yaw_rad), 0.0, -std::sin(yaw_rad)};
}

[[nodiscard]] double stanceEyeHeight(Stance stance) noexcept {
  switch (stance) {
    case Stance::Standing:
      return kStandingEyeHeightM;
    case Stance::Crouching:
      return kCrouchEyeHeightM;
    case Stance::Prone:
      return kProneEyeHeightM;
  }
  return kStandingEyeHeightM;
}

[[nodiscard]] bool withinWindow(double value, const HeightWindow& window) noexcept {
  return value >= window.min_m && value <= window.max_m;
}

[[nodiscard]] RayHit castDown(const spatial::Bvh3D& bvh,
                              const Vec3& origin,
                              double reach_m) noexcept {
  RayQuery query{};
  query.origin = origin;
  query.dir = {0.0, -1.0, 0.0};
  query.t_min = 0.0;
  query.t_max = std::max(0.0, reach_m);
  query.layer_mask = kProbeLayerMask;
  return bvh.raycast(query);
}

[[nodiscard]] bool forwardIsClear(const spatial::Bvh3D& bvh,
                                 const Vec3& origin,
                                 const Vec3& forward,
                                 double reach_m) noexcept {
  RayQuery query{};
  query.origin = origin;
  query.dir = forward;
  query.t_min = 0.02;
  query.t_max = reach_m;
  query.layer_mask = kProbeLayerMask;
  return !bvh.raycast(query).hit;
}

}  // namespace

const char* magCheckLabel(MagCheckEstimate est) noexcept {
  switch (est) {
    case MagCheckEstimate::Empty:
      return "EMPTY";
    case MagCheckEstimate::AlmostEmpty:
      return "ALMOST EMPTY";
    case MagCheckEstimate::LessThanHalf:
      return "< HALF";
    case MagCheckEstimate::AboutHalf:
      return "~ HALF";
    case MagCheckEstimate::MoreThanHalf:
      return "> HALF";
    case MagCheckEstimate::Full:
      return "FULL";
  }
  return "FULL";
}

MagCheckEstimate evaluateMagCheck(std::uint16_t ammo_in_mag,
                                  std::uint16_t mag_capacity,
                                  bool round_in_chamber) noexcept {
  if (ammo_in_mag == 0) {
    return round_in_chamber ? MagCheckEstimate::AlmostEmpty
                            : MagCheckEstimate::Empty;
  }
  const double capacity = static_cast<double>(std::max<std::uint16_t>(1u, mag_capacity));
  const double ratio = static_cast<double>(ammo_in_mag) / capacity;
  if (ratio >= 0.88) {
    return MagCheckEstimate::Full;
  }
  if (ratio >= 0.60) {
    return MagCheckEstimate::MoreThanHalf;
  }
  if (ratio >= 0.38) {
    return MagCheckEstimate::AboutHalf;
  }
  if (ratio >= 0.16) {
    return MagCheckEstimate::LessThanHalf;
  }
  return MagCheckEstimate::AlmostEmpty;
}

WeaponMountProbeResult probeWeaponMountAhead(const Vec3& player_pos,
                                            double yaw_rad,
                                            Stance stance,
                                            const spatial::Bvh3D& bvh) noexcept {
  WeaponMountProbeResult result{};
  if (bvh.empty()) {
    return result;
  }

  const Vec3 forward = yawForward(yaw_rad);

  if (stance == Stance::Prone) {
    // Prone bipod deployment: flat ground ahead, or the floor directly under the body.
    bool flat_ground = false;
    const RayHit ahead_ground = castDown(
        bvh, player_pos + forward * kProneBipodForwardM + Vec3{0.0, kProneGroundProbeLiftM, 0.0},
        kProneGroundProbeDepthM);
    if (ahead_ground.hit && ahead_ground.normal.y >= kMountMinTopNormalY &&
        std::abs(ahead_ground.point.y - player_pos.y) <= kProneFlatnessToleranceM) {
      flat_ground = true;
    }
    if (!flat_ground) {
      const RayHit under_player = castDown(bvh, player_pos + Vec3{0.0, kProneGroundProbeLiftM, 0.0},
                                           kProneGroundProbeDepthM);
      if (under_player.hit && under_player.normal.y >= kMountMinTopNormalY &&
          std::abs(under_player.point.y - player_pos.y) <= kProneFlatnessToleranceM) {
        flat_ground = true;
      }
    }
    if (!flat_ground) {
      return result;
    }
    result.can_mount = true;
    result.rest_pos =
        player_pos + forward * kProneBipodForwardM + Vec3{0.0, kProneBipodHeightM, 0.0};
    result.surface_normal = {0.0, 1.0, 0.0};
    result.surface_height_m = kProneBipodHeightM;
    return result;
  }

  const HeightWindow window = mountHeightWindow(stance);
  const double* heights = (stance == Stance::Crouching) ? kMountCrouchHeights
                                                        : kMountStandingHeights;
  const std::size_t height_count =
      (stance == Stance::Crouching) ? 2u : 3u;

  const double top_probe_origin_y = player_pos.y + window.max_m + kMountTopProbeMarginM;
  const double top_probe_depth =
      top_probe_origin_y - (player_pos.y + window.min_m - kMountTopProbeMarginM);

  double best_distance = kMountRayReachM + 1.0;

  for (std::size_t i = 0; i < height_count; ++i) {
    const double probe_height = heights[i];

    RayQuery obstacle_query{};
    obstacle_query.origin = player_pos + Vec3{0.0, probe_height, 0.0};
    obstacle_query.dir = forward;
    obstacle_query.t_min = kMountRayStartM;
    obstacle_query.t_max = kMountRayReachM;
    obstacle_query.layer_mask = kProbeLayerMask;
    const RayHit obstacle_hit = bvh.raycast(obstacle_query);
    if (!obstacle_hit.hit) {
      continue;
    }
    if (obstacle_hit.t < kMountMinObstacleDistM || obstacle_hit.t > kMountMaxObstacleDistM) {
      continue;
    }
    if (obstacle_hit.t >= best_distance) {
      continue;
    }

    // Look for the braceable lip on top of the obstacle.
    const Vec3 top_origin{obstacle_hit.point.x + forward.x * kMountTopForwardNudgeM,
                          top_probe_origin_y,
                          obstacle_hit.point.z + forward.z * kMountTopForwardNudgeM};
    const RayHit top_hit = castDown(bvh, top_origin, top_probe_depth);
    if (!top_hit.hit || top_hit.normal.y < kMountMinTopNormalY) {
      continue;
    }
    const double lip_height_m = top_hit.point.y - player_pos.y;
    if (!withinWindow(lip_height_m, window)) {
      continue;
    }

    // Headroom above the contact point (or straight above the lip) must be open.
    const bool headroom_clear =
        forwardIsClear(bvh, obstacle_hit.point + Vec3{0.0, kMountHeadroomStepM, 0.0}, forward,
                       kMountHeadroomReachM);
    const bool lip_clear = forwardIsClear(
        bvh, top_hit.point + Vec3{0.0, kMountHeadroomStepM, 0.0}, forward, kMountHeadroomReachM);
    if (!headroom_clear && !lip_clear) {
      continue;
    }

    best_distance = obstacle_hit.t;
    result.can_mount = true;
    result.rest_pos = top_hit.point;
    result.surface_normal = top_hit.normal;
    result.surface_height_m = lip_height_m;
  }

  return result;
}

void TacticalMovementController::reset() { state_ = TacticalMovementState{}; }

void TacticalMovementController::setLeanTarget(double target) noexcept {
  state_.lean_target = std::clamp(target, -1.0, 1.0);
}

bool TacticalMovementController::toggleProne(CharacterProxyState& ch,
                                            const spatial::Bvh3D& bvh) noexcept {
  if (ch.stance != Stance::Prone) {
    ch.stance = Stance::Prone;
    state_.prone_active = true;
    state_.sliding = false;
    state_.slide_timer_s = 0.0;
    state_.slide_speed_mps = 0.0;
    return true;
  }

  // Rising from prone: verify the body can unfold without clipping a ceiling.
  RayQuery block_query{};
  block_query.origin = ch.position + Vec3{0.0, kProneRiseProbeStartM, 0.0};
  block_query.dir = {0.0, 1.0, 0.0};
  block_query.t_min = 0.0;
  block_query.t_max = kProneRiseProbeReachM;
  block_query.layer_mask = kProbeLayerMask;
  const RayHit block_hit = bvh.raycast(block_query);
  if (block_hit.hit && block_hit.t < kProneRiseBlockedM) {
    ch.stance = Stance::Prone;
    state_.prone_active = true;
    return false;
  }

  RayQuery scan_query{};
  scan_query.origin = ch.position + Vec3{0.0, kProneScanStartM, 0.0};
  scan_query.dir = {0.0, 1.0, 0.0};
  scan_query.t_min = 0.0;
  scan_query.t_max = kProneScanReachM;
  scan_query.layer_mask = kProbeLayerMask;
  const RayHit scan_hit = bvh.raycast(scan_query);
  const double free_height_m =
      kProneScanStartM + (scan_hit.hit ? scan_hit.t : kProneScanReachM);

  ch.stance = (free_height_m >= kStandingClearanceM) ? Stance::Standing : Stance::Crouching;
  state_.prone_active = false;
  unmountWeapon();
  return true;
}

bool TacticalMovementController::tryStartSprintSlide(CharacterProxyState& ch,
                                                     double yaw_rad,
                                                     double move_forward,
                                                     bool sprinting) noexcept {
  if (!ch.grounded || ch.stance == Stance::Prone || state_.sliding ||
      state_.slide_cooldown_s > 0.0) {
    return false;
  }

  const double horiz_speed = std::hypot(ch.velocity.x, ch.velocity.z);
  const bool sprint_intent = sprinting && move_forward > kSlideMinForwardInput;
  if (!sprint_intent && horiz_speed < kSlideMinSpeedMps) {
    return false;
  }

  state_.sliding = true;
  state_.slide_timer_s = kSlideDurationS;
  state_.slide_cooldown_s = kSlideCooldownS;
  state_.slide_speed_mps = kSlideStartSpeedMps;
  state_.slide_dir = yawForward(yaw_rad);
  ch.stance = Stance::Crouching;
  unmountWeapon();
  return true;
}

bool TacticalMovementController::toggleWeaponMount(const CharacterProxyState& ch,
                                                   const spatial::Bvh3D& bvh) noexcept {
  if (state_.weapon_mounted) {
    unmountWeapon();
    return false;
  }

  const WeaponMountProbeResult probe =
      probeWeaponMountAhead(ch.position, static_cast<double>(ch.yaw_rad), ch.stance, bvh);
  if (!probe.can_mount) {
    return false;
  }

  state_.weapon_mounted = true;
  state_.mount_anchor_pos = ch.position;
  state_.mount_recoil_mult = kMountedRecoilMult;
  state_.mount_sway_mult = kMountedSwayMult;
  return true;
}

void TacticalMovementController::unmountWeapon() noexcept {
  state_.weapon_mounted = false;
  state_.mount_anchor_pos = {};
  state_.mount_recoil_mult = 1.0;
  state_.mount_sway_mult = 1.0;
}

void TacticalMovementController::startCheckMag(std::uint16_t ammo_in_mag,
                                               std::uint16_t mag_capacity,
                                               bool round_in_chamber) {
  state_.check_mag_timer_s = kCheckMagDurationS;
  const MagCheckEstimate estimate = evaluateMagCheck(ammo_in_mag, mag_capacity, round_in_chamber);
  state_.last_mag_estimate = estimate;
  std::string label = "MAG: ";
  label += magCheckLabel(estimate);
  if (round_in_chamber) {
    label += " (+1)";
  }
  state_.last_mag_label = std::move(label);
}

void TacticalMovementController::step(double dt_s,
                                      CharacterProxyState& ch,
                                      const spatial::Bvh3D& bvh) noexcept {
  const double dt = std::clamp(dt_s, 0.0, kMaxStepDtS);
  state_.prone_active = (ch.stance == Stance::Prone);

  state_.slide_cooldown_s = std::max(0.0, state_.slide_cooldown_s - dt);
  state_.check_mag_timer_s = std::max(0.0, state_.check_mag_timer_s - dt);

  // Smooth Q/E lean, disabled while prone or sliding.
  const bool lean_allowed = !(state_.sliding || state_.prone_active);
  const double lean_target = lean_allowed ? state_.lean_target : 0.0;
  const double lean_alpha = std::clamp(kLeanSmoothRate * dt, 0.0, 1.0);
  state_.lean_amount += (lean_target - state_.lean_amount) * lean_alpha;

  const double yaw = static_cast<double>(ch.yaw_rad);
  const Vec3 camera_right = yawRight(yaw);
  const Vec3 base_eye = ch.position + Vec3{0.0, stanceEyeHeight(ch.stance), 0.0};

  const double lateral_m = kLeanMaxLateralM * state_.lean_amount;
  const double arc_m = -kLeanArcDropM * std::abs(state_.lean_amount);
  Vec3 desired_offset = camera_right * lateral_m + Vec3{0.0, arc_m, 0.0};

  // BVH wall clearance: never let the camera/head clip through static geometry.
  // The clamp is measured on the horizontal lean axis so the 0.18 m wall margin
  // applies exactly to lateral displacement, not to the slanted ray length.
  const double lateral_sign = (state_.lean_amount >= 0.0) ? 1.0 : -1.0;
  const Vec3 lean_axis = camera_right * lateral_sign;
  const double desired_lateral_m = kLeanMaxLateralM * std::abs(state_.lean_amount);
  double clearance_scale = 1.0;
  if (!bvh.empty() && desired_lateral_m > 1e-6) {
    RayQuery clearance_query{};
    clearance_query.origin = base_eye;
    clearance_query.dir = lean_axis;
    clearance_query.t_min = 0.0;
    clearance_query.t_max = desired_lateral_m + kLeanWallMarginM;
    clearance_query.layer_mask = kProbeLayerMask;
    const RayHit clearance_hit = bvh.raycast(clearance_query);
    if (clearance_hit.hit) {
      const double allowed_lateral_m =
          std::clamp(clearance_hit.t - kLeanWallMarginM, 0.0, desired_lateral_m);
      clearance_scale = allowed_lateral_m / desired_lateral_m;
    }
  }

  desired_offset = desired_offset * clearance_scale;
  state_.lean_eye_offset = desired_offset;
  state_.lean_roll_rad = -kLeanRollRad * (state_.lean_amount * clearance_scale);

  // Sprint-slide momentum burst with smooth deceleration and wall stop.
  if (state_.sliding) {
    if (state_.slide_timer_s <= 0.0) {
      state_.sliding = false;
      state_.slide_speed_mps = 0.0;
    } else {
      const double speed_u = std::clamp(state_.slide_timer_s / kSlideDurationS, 0.0, 1.0);
      state_.slide_speed_mps =
          kSlideEndSpeedMps + (kSlideStartSpeedMps - kSlideEndSpeedMps) * speed_u;

      bool blocked = false;
      if (!bvh.empty()) {
        RayQuery waist_query{};
        waist_query.origin = ch.position + Vec3{0.0, kSlideWaistProbeY, 0.0};
        waist_query.dir = state_.slide_dir;
        waist_query.t_min = 0.0;
        waist_query.t_max = kSlideWallProbeM;
        waist_query.layer_mask = kProbeLayerMask;
        blocked = bvh.raycast(waist_query).hit;
      }

      if (blocked) {
        state_.sliding = false;
        state_.slide_timer_s = 0.0;
        state_.slide_speed_mps = 0.0;
        ch.stance = Stance::Crouching;
      } else {
        ch.position += state_.slide_dir * (state_.slide_speed_mps * dt);
        ch.stance = Stance::Crouching;
        state_.slide_timer_s -= dt;
        if (state_.slide_timer_s <= 0.0) {
          state_.slide_timer_s = 0.0;
          state_.sliding = false;
          state_.slide_speed_mps = 0.0;
        }
      }
    }
  }

  // A braced weapon detaches as soon as the operator leaves the bracing spot.
  if (state_.weapon_mounted) {
    if (state_.sliding ||
        distance(ch.position, state_.mount_anchor_pos) > kMountAutoUnmountDistanceM) {
      unmountWeapon();
    }
  }
}

}  // namespace shooter::gameplay
