// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/gadgets_and_recon.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr double kPi = 3.14159265358979323846;

// --- FPV recon drone tuning -------------------------------------------------
constexpr double kDroneRadiusM = 0.24;
constexpr double kDroneSpeedMps = 10.5;
constexpr double kDroneLaunchForwardM = 1.2;
constexpr double kDroneLaunchUpM = 1.7;
constexpr double kDroneLaunchPitchRad = -0.15;
constexpr double kDroneMinBatteryRatio = 0.08;
constexpr double kDroneBatteryDrainPerS = 0.022;
constexpr double kDroneBatteryRechargePerS = 0.08;
constexpr double kDroneMinPitchRad = -1.25;
constexpr double kDroneMaxPitchRad = 1.1;
constexpr double kDroneSpotRangeM = 45.0;
constexpr double kDroneMaxStepDtS = 0.1;
constexpr double kDroneSlideRetention = 0.85;
constexpr int kDroneSlideIterations = 3;
// Shift turbo pushes the forward axis past 1.0; the axial clamp must allow it.
constexpr double kDroneMaxAxialInput = 2.0;
constexpr double kDroneVelocityBlendPerS = 11.0;
constexpr std::uint32_t kFlyCollisionMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
    CollisionLayer::kDrivable;

// --- Binocular rangefinder tuning ------------------------------------------
constexpr double kRangefinderMaxRangeM = 300.0;
constexpr double kRangefinderCharacterRadiusM = 0.55;
constexpr double kCharacterBodyHeightM = 1.8;
constexpr double kCharacterEyeHeightM = 1.62;
constexpr double kZeroingStepsM[4] = {50.0, 100.0, 200.0, 300.0};
constexpr double kBinocularZoomLevels[3] = {2.0, 4.0, 8.0};

// --- Tripwire / C4 tuning ---------------------------------------------------
constexpr double kTripwirePlaceForwardM = 1.1;
constexpr double kTripwireAnchorHeightM = 0.35;
constexpr double kTripwireBeamLengthM = 3.6;
constexpr double kTripwireTriggerRadiusM = 0.55;
constexpr double kTripwireHitRadiusM = 0.28;
constexpr double kC4ReachM = 3.2;
constexpr double kC4FallbackOffsetM = 1.4;
constexpr double kC4DoorAttachRangeM = 2.4;
constexpr double kC4DoorBreachRangeM = 3.2;
constexpr double kC4SecurityDamage = 200.0;
constexpr double kC4SurfaceOffsetM = 0.05;

// --- Destructible light tuning ---------------------------------------------
constexpr double kLightHitRadiusM = 0.36;
constexpr double kLightSpawnHeightM = 2.8;
constexpr double kLightDarknessBonus = 0.34;
constexpr double kLightDarknessRadiusM = 9.0;
constexpr double kLightDarknessFloorBandM = 2.5;
constexpr std::uint32_t kLightWarmColorHex = 0xfff0d4u;

// Total WebGL 2 fragment-light budget: 4 fixtures = 2 per floor band on the two
// lowest reachable bands. Keeping the default count at 4 keeps per-pixel light
// looping cheap on mobile GPUs while the corridor still reads as lit.
constexpr std::size_t kLightDefaultBandCount = 2;
constexpr std::size_t kLightFixturesPerBand = 2;

// Two fixtures per floor band, offset along the corridor / parking decks.
constexpr double kLightBandOffsetXM[2] = {-3.4, 3.4};
constexpr double kLightBandOffsetZM[2] = {-6.5, -12.5};
constexpr double kLightFallbackFloorStepM = 3.85;

[[nodiscard]] bool intersectRaySphere(const Vec3& origin,
                                      const Vec3& unit_dir,
                                      const Vec3& center,
                                      double radius,
                                      double max_t,
                                      double& out_t) noexcept {
  if (radius <= 0.0 || max_t < 0.0) {
    return false;
  }
  const Vec3 oc = origin - center;
  const double b = dot(oc, unit_dir);
  const double c = dot(oc, oc) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) {
    return false;
  }
  const double sqrt_disc = std::sqrt(disc);
  double t = -b - sqrt_disc;
  if (t < 0.0) {
    t = -b + sqrt_disc;
  }
  if (t < 0.0 || t > max_t) {
    return false;
  }
  out_t = t;
  return true;
}

/** Right-hand horizontal vector matching `lookDirection(yaw, 0)`. */
[[nodiscard]] Vec3 horizontalRight(double yaw_rad) noexcept {
  return {std::cos(yaw_rad), 0.0, -std::sin(yaw_rad)};
}

struct SegmentClosest {
  double s = 0.0;  // Parameter along segment A in [0, 1].
  double t = 0.0;  // Parameter along segment B in [0, 1].
  Vec3 point_a{};
  Vec3 point_b{};
  double distance_sq = 0.0;
};

/**
 * Closest approach between two finite segments (Ericson, Real-Time Collision
 * Detection, 5.1.9). Used for tripwire beam vs. character body capsule tests.
 */
[[nodiscard]] SegmentClosest closestBetweenSegments(const Vec3& a0,
                                                    const Vec3& a1,
                                                    const Vec3& b0,
                                                    const Vec3& b1) noexcept {
  const Vec3 d1 = a1 - a0;
  const Vec3 d2 = b1 - b0;
  const Vec3 r = a0 - b0;
  const double aa = dot(d1, d1);
  const double ee = dot(d2, d2);
  const double ff = dot(d2, r);

  double s = 0.0;
  double t = 0.0;
  if (aa <= 1e-12 && ee <= 1e-12) {
    s = 0.0;
    t = 0.0;
  } else if (aa <= 1e-12) {
    s = 0.0;
    t = std::clamp(ff / ee, 0.0, 1.0);
  } else {
    const double c = dot(d1, r);
    if (ee <= 1e-12) {
      t = 0.0;
      s = std::clamp(-c / aa, 0.0, 1.0);
    } else {
      const double b = dot(d1, d2);
      const double denom = aa * ee - b * b;
      s = (denom > 1e-12) ? std::clamp((b * ff - c * ee) / denom, 0.0, 1.0) : 0.0;
      t = (b * s + ff) / ee;
      if (t < 0.0) {
        t = 0.0;
        s = std::clamp(-c / aa, 0.0, 1.0);
      } else if (t > 1.0) {
        t = 1.0;
        s = std::clamp((b - c) / aa, 0.0, 1.0);
      }
    }
  }

  SegmentClosest out{};
  out.s = s;
  out.t = t;
  out.point_a = a0 + d1 * s;
  out.point_b = b0 + d2 * t;
  out.distance_sq = lengthSq(out.point_a - out.point_b);
  return out;
}

[[nodiscard]] bool hasClearLineOfSight(const spatial::Bvh3D& bvh,
                                       const Vec3& from,
                                       const Vec3& to) noexcept {
  if (bvh.empty()) {
    return true;
  }
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (dist <= 1e-4) {
    return true;
  }
  RayQuery rq{};
  rq.origin = from;
  rq.dir = delta * (1.0 / dist);
  rq.t_min = 0.05;
  rq.t_max = std::max(0.05, dist - 0.05);
  rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
  rq.backface_cull = false;
  return !bvh.anyHit(rq);
}

/** True when static geometry clearly blocks the segment before `limit_t`. */
[[nodiscard]] bool rayBlockedByWorld(const spatial::Bvh3D& bvh,
                                     const Vec3& from,
                                     const Vec3& dir,
                                     double limit_t) noexcept {
  if (bvh.empty() || limit_t <= 0.0) {
    return false;
  }
  RayQuery rq{};
  rq.origin = from;
  rq.dir = dir;
  rq.t_min = 0.02;
  rq.t_max = limit_t;
  rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                  CollisionLayer::kDrivable;
  rq.backface_cull = false;
  return bvh.anyHit(rq);
}

[[nodiscard]] Vec3 characterBodyCenter(const CharacterProxyState& ch) noexcept {
  return ch.position + Vec3{0.0, kCharacterBodyHeightM * 0.5, 0.0};
}

[[nodiscard]] Vec3 doorAnchor(const InteractiveDoor& door) noexcept {
  return door.hinge_pos + Vec3{door.half_extents.x, 0.0, 0.0};
}

[[nodiscard]] double nearestZeroingStep(double distance_m) noexcept {
  double best = kZeroingStepsM[1];
  double best_delta = std::numeric_limits<double>::infinity();
  for (double step : kZeroingStepsM) {
    const double delta = std::fabs(distance_m - step);
    if (delta < best_delta) {
      best_delta = delta;
      best = step;
    }
  }
  return best;
}

}  // namespace

void GadgetsAndReconSystem::clear() {
  drone_ = FpvReconDrone{};
  binos_ = BinocularsState{};
  tripwires_.clear();
  c4_charges_.clear();
  lights_.clear();
  tripwire_ammo_ = 2;
  c4_ammo_ = 2;
  next_mine_id_ = 1;
  next_c4_id_ = 1;
  next_light_id_ = 1;
}

void GadgetsAndReconSystem::spawnDefaultLights(const Vec3& spawn_pos,
                                               const std::vector<double>& floor_ys) {
  lights_.clear();
  next_light_id_ = 1;

  std::vector<double> bands;
  bands.reserve(kLightDefaultBandCount);
  for (double floor_y : floor_ys) {
    if (!std::isfinite(floor_y)) {
      continue;
    }
    if (bands.size() >= kLightDefaultBandCount) {
      break;
    }
    bands.push_back(floor_y);
  }
  if (bands.empty()) {
    bands.push_back(spawn_pos.y);
  }
  // The lowest band and the next (upper) band must each own a shootable pair,
  // so guarantee two bands even when the arena only reports a single floor.
  while (bands.size() < kLightDefaultBandCount) {
    bands.push_back(bands.back() + kLightFallbackFloorStepM);
  }

  // Hard cap of 4 default fixtures (2 lower band + 2 upper band).
  for (std::size_t band = 0; band < kLightDefaultBandCount; ++band) {
    const double floor_y = bands[band];
    for (std::size_t slot = 0; slot < kLightFixturesPerBand; ++slot) {
      DestructibleLightFixture light{};
      light.floor_index = static_cast<int>(band);
      light.position = spawn_pos + Vec3{kLightBandOffsetXM[slot],
                                        (floor_y - spawn_pos.y) + kLightSpawnHeightM,
                                        kLightBandOffsetZM[slot]};
      light.color_hex = kLightWarmColorHex;
      light.base_intensity = 1.15;
      light.radius_m = 12.0;
      light.hp = 15.0;
      light.destroyed = false;
      addLightFixture(light);
    }
  }
}

// ---------------------------------------------------------------------------
// FPV Recon Drone
// ---------------------------------------------------------------------------

bool GadgetsAndReconSystem::toggleDrone(const Vec3& operator_pos, double operator_yaw_rad) {
  if (drone_.active) {
    recallDrone();
    return false;
  }
  if (drone_.battery_ratio < kDroneMinBatteryRatio) {
    return false;
  }

  const double yaw = std::isfinite(operator_yaw_rad) ? operator_yaw_rad : 0.0;
  const Vec3 forward = lookDirection(yaw, 0.0);
  drone_.position = operator_pos + forward * kDroneLaunchForwardM +
                    Vec3{0.0, kDroneLaunchUpM, 0.0};
  drone_.velocity = Vec3{};
  drone_.yaw_rad = yaw;
  drone_.pitch_rad = kDroneLaunchPitchRad;
  drone_.active = true;
  drone_.spotted_entities.clear();
  binos_.active = false;
  return true;
}

void GadgetsAndReconSystem::recallDrone() {
  drone_.active = false;
  drone_.velocity = Vec3{};
  drone_.spotted_entities.clear();
}

void GadgetsAndReconSystem::stepDrone(double dt_s,
                                      const Vec3& operator_pos,
                                      double move_fwd,
                                      double move_right,
                                      double move_up,
                                      double dyaw_rad,
                                      double dpitch_rad,
                                      const spatial::Bvh3D& bvh,
                                      const net::AuthoritativeCellWorld* world,
                                      GadgetTickOutput* out) {
  const double dt = (std::isfinite(dt_s) && dt_s > 0.0)
                        ? std::min(dt_s, kDroneMaxStepDtS)
                        : 0.0;
  if (!drone_.active || dt <= 0.0) {
    return;
  }

  const double dyaw = std::isfinite(dyaw_rad) ? dyaw_rad : 0.0;
  const double dpitch = std::isfinite(dpitch_rad) ? dpitch_rad : 0.0;
  drone_.yaw_rad += dyaw;
  drone_.pitch_rad =
      std::clamp(drone_.pitch_rad + dpitch, kDroneMinPitchRad, kDroneMaxPitchRad);

  // Forward (axial) input accepts up to 2.0 so holding Shift turbo flies at 1.8x
  // while ordinary keyboard/gamepad callers stay inside the [-1, 1] range.
  const double in_fwd = std::isfinite(move_fwd)
                            ? std::clamp(move_fwd, -kDroneMaxAxialInput, kDroneMaxAxialInput)
                            : 0.0;
  const double in_right = std::isfinite(move_right) ? std::clamp(move_right, -1.0, 1.0) : 0.0;
  const double in_up = std::isfinite(move_up) ? std::clamp(move_up, -1.0, 1.0) : 0.0;

  // True 3D FPV gimbal: the forward vector follows the camera pitch, so W climbs
  // while looking up and dives while looking down. Strafe stays horizontal and
  // vertical translation is a separate axis, exactly like an FPV quad.
  const Vec3 forward = lookDirection(drone_.yaw_rad, drone_.pitch_rad);
  const Vec3 right = horizontalRight(drone_.yaw_rad);
  const Vec3 up{0.0, 1.0, 0.0};
  const Vec3 target_velocity = forward * (in_fwd * kDroneSpeedMps) +
                               right * (in_right * kDroneSpeedMps) +
                               up * (in_up * kDroneSpeedMps);

  // Inertial blend keeps stick input crisp without jittering on single-frame taps.
  const double velocity_blend = std::min(1.0, dt * kDroneVelocityBlendPerS);
  drone_.velocity = lerp(drone_.velocity, target_velocity, velocity_blend);
  const Vec3 velocity = drone_.velocity;

  // Swept-sphere flight with tangential sliding so the drone never tunnels
  // through walls, ceilings, or parking-deck slabs.
  Vec3 position = drone_.position;
  Vec3 remaining = velocity * dt;
  if (!bvh.empty()) {
    for (int iteration = 0; iteration < kDroneSlideIterations; ++iteration) {
      if (lengthSq(remaining) <= 1e-12) {
        break;
      }
      const spatial::SphereSweepHit hit =
          bvh.sweepSphere(position, remaining, kDroneRadiusM, kFlyCollisionMask);
      if (!hit.hit) {
        position += remaining;
        remaining = Vec3{};
        break;
      }
      position = position + remaining * hit.t + hit.normal * 0.01;
      Vec3 leftover = remaining * (1.0 - std::clamp(hit.t, 0.0, 1.0));
      leftover -= hit.normal * dot(leftover, hit.normal);
      remaining = leftover * kDroneSlideRetention;
    }
  } else {
    position += remaining;
  }
  drone_.position = position;

  // Hard leash back to the operator so the scout never escapes its bubble.
  const Vec3 offset = drone_.position - operator_pos;
  const double range_m = length(offset);
  if (range_m > drone_.max_range_m && range_m > 1e-6) {
    drone_.position = operator_pos + offset * (drone_.max_range_m / range_m);
    drone_.velocity = Vec3{};
  }

  // Battery drain, with an automatic recall on empty cells.
  drone_.battery_ratio = std::max(0.0, drone_.battery_ratio - kDroneBatteryDrainPerS * dt);
  if (drone_.battery_ratio <= 0.0) {
    drone_.battery_ratio = 0.0;
    if (out != nullptr) {
      out->log_messages.push_back("[DRONE] BATTERY DEPLETED - AUTO RECALL");
    }
    recallDrone();
    return;
  }

  // Auto-spot hostiles (`team_id != 0`) with clear BVH line of sight.
  if (world == nullptr) {
    return;
  }
  std::vector<EntityId> visible;
  for (const auto& slot : world->players()) {
    const CharacterProxyState& ch = slot.character;
    if (!ch.alive || ch.health <= 0.0f || ch.entity_id == kInvalidEntityId ||
        ch.team_id == 0) {
      continue;
    }
    const Vec3 target = ch.position + Vec3{0.0, kCharacterEyeHeightM, 0.0};
    if (distance(drone_.position, target) > kDroneSpotRangeM) {
      continue;
    }
    if (!hasClearLineOfSight(bvh, drone_.position, target)) {
      continue;
    }
    visible.push_back(ch.entity_id);
  }

  std::size_t newly_spotted = 0;
  for (EntityId id : visible) {
    if (std::find(drone_.spotted_entities.begin(), drone_.spotted_entities.end(), id) ==
        drone_.spotted_entities.end()) {
      ++newly_spotted;
      if (out != nullptr) {
        out->log_messages.push_back("[DRONE] SPOTTED HOSTILE TARGET");
      }
    }
  }
  drone_.spotted_entities = std::move(visible);
  if (out != nullptr) {
    out->newly_spotted_count += newly_spotted;
  }
}

// ---------------------------------------------------------------------------
// Binoculars & Thermal
// ---------------------------------------------------------------------------

void GadgetsAndReconSystem::toggleBinoculars() noexcept {
  binos_.active = !binos_.active;
  if (binos_.active) {
    recallDrone();
  }
}

void GadgetsAndReconSystem::cycleBinocularsZoom() noexcept {
  std::size_t index = 0;
  for (std::size_t i = 0; i < 3; ++i) {
    if (std::fabs(binos_.zoom_level - kBinocularZoomLevels[i]) < 0.01) {
      index = i;
      break;
    }
  }
  binos_.zoom_level = kBinocularZoomLevels[(index + 1) % 3];
}

void GadgetsAndReconSystem::toggleThermal() noexcept {
  binos_.thermal_active = !binos_.thermal_active;
}

void GadgetsAndReconSystem::updateBinocularsRangefinder(
    const Vec3& eye_pos,
    const Vec3& look_dir,
    const spatial::Bvh3D& bvh,
    const net::AuthoritativeCellWorld* world) noexcept {
  const Vec3 dir = normalized(look_dir, {0.0, 0.0, -1.0});

  double structure_t = kRangefinderMaxRangeM;
  bool structure_hit = false;
  Vec3 structure_point{};
  if (!bvh.empty()) {
    RayQuery rq{};
    rq.origin = eye_pos;
    rq.dir = dir;
    rq.t_min = 0.0;
    rq.t_max = kRangefinderMaxRangeM;
    rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                    CollisionLayer::kDrivable;
    rq.backface_cull = false;
    const RayHit hit = bvh.raycast(rq);
    if (hit.hit) {
      structure_hit = true;
      structure_t = std::max(0.0, hit.t);
      structure_point = hit.point;
    }
  }

  // Closest alive character straddling the laser within 0.55 m of the ray axis.
  const Vec3 ray_end = eye_pos + dir * kRangefinderMaxRangeM;
  bool character_hit = false;
  double character_t = 0.0;
  std::string character_label;
  Vec3 character_point{};
  if (world != nullptr) {
    for (const auto& slot : world->players()) {
      const CharacterProxyState& ch = slot.character;
      if (!ch.alive || ch.health <= 0.0f || ch.entity_id == kInvalidEntityId) {
        continue;
      }
      const Vec3 body_bottom = ch.position;
      const Vec3 body_top = ch.position + Vec3{0.0, kCharacterBodyHeightM, 0.0};
      const SegmentClosest closest =
          closestBetweenSegments(eye_pos, ray_end, body_bottom, body_top);
      if (closest.distance_sq > kRangefinderCharacterRadiusM * kRangefinderCharacterRadiusM) {
        continue;
      }
      const double t = closest.s * kRangefinderMaxRangeM;
      if (character_hit && t >= character_t) {
        continue;
      }
      character_hit = true;
      character_t = t;
      character_point = closest.point_a;
      character_label = (ch.team_id == 0) ? "ALLY" : "HOSTILE";
    }
  }

  if (character_hit && (!structure_hit || character_t <= structure_t)) {
    binos_.target_label = character_label;
    binos_.measured_distance_m = character_t;
    binos_.aim_point = character_point;
  } else if (structure_hit) {
    binos_.target_label = "STRUCTURE";
    binos_.measured_distance_m = structure_t;
    binos_.aim_point = structure_point;
  } else {
    binos_.target_label.clear();
    binos_.measured_distance_m = 0.0;
    binos_.aim_point = ray_end;
  }

  if (binos_.measured_distance_m > 0.0) {
    binos_.recommended_zeroing_m = nearestZeroingStep(binos_.measured_distance_m);
  } else {
    binos_.recommended_zeroing_m = kZeroingStepsM[1];
  }
}

// ---------------------------------------------------------------------------
// Tripwire Mines
// ---------------------------------------------------------------------------

std::uint32_t GadgetsAndReconSystem::placeTripwireMine(const Vec3& player_pos,
                                                       double yaw_rad,
                                                       const spatial::Bvh3D& bvh,
                                                       std::uint8_t owner_team,
                                                       std::string* out_log) {
  if (tripwire_ammo_ <= 0) {
    if (out_log != nullptr) {
      *out_log = "[GADGET] NO TRIPWIRE MINES LEFT";
    }
    return 0;
  }

  const double yaw = std::isfinite(yaw_rad) ? yaw_rad : 0.0;
  const Vec3 forward = lookDirection(yaw, 0.0);
  const Vec3 right = horizontalRight(yaw);

  TripwireMine mine{};
  mine.mine_id = next_mine_id_++;
  mine.anchor_pos = player_pos + forward * kTripwirePlaceForwardM +
                    Vec3{0.0, kTripwireAnchorHeightM, 0.0};
  mine.owner_team = owner_team;
  mine.hp = 20.0;
  mine.armed = true;
  mine.detonated = false;

  // Cast across the corridor to find the opposite wall for the trip beam.
  Vec3 beam_end = mine.anchor_pos + right * kTripwireBeamLengthM;
  if (!bvh.empty()) {
    RayQuery rq{};
    rq.origin = mine.anchor_pos;
    rq.dir = right;
    rq.t_min = 0.0;
    rq.t_max = kTripwireBeamLengthM;
    rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                    CollisionLayer::kDrivable;
    rq.backface_cull = false;
    const RayHit hit = bvh.raycast(rq);
    if (hit.hit) {
      beam_end = hit.point;
    }
  }
  mine.beam_end_pos = beam_end;

  --tripwire_ammo_;
  tripwires_.push_back(mine);
  if (out_log != nullptr) {
    *out_log = "[GADGET] LASER TRIPWIRE ARMED";
  }
  return mine.mine_id;
}

// ---------------------------------------------------------------------------
// Remote C4 Breacher
// ---------------------------------------------------------------------------

std::uint32_t GadgetsAndReconSystem::plantC4Charge(const Vec3& eye_pos,
                                                   const Vec3& look_dir,
                                                   const spatial::Bvh3D& bvh,
                                                   const InteractiveWorldSystem* iw,
                                                   std::uint8_t owner_team,
                                                   std::string* out_log) {
  if (c4_ammo_ <= 0) {
    if (out_log != nullptr) {
      *out_log = "[C4] NO BREACH CHARGES LEFT";
    }
    return 0;
  }

  const Vec3 dir = normalized(look_dir, {0.0, 0.0, -1.0});

  RemoteC4Charge charge{};
  charge.charge_id = next_c4_id_++;
  charge.owner_team = owner_team;
  charge.armed = true;
  charge.detonated = false;

  bool stuck_to_surface = false;
  if (!bvh.empty()) {
    RayQuery rq{};
    rq.origin = eye_pos;
    rq.dir = dir;
    rq.t_min = 0.0;
    rq.t_max = kC4ReachM;
    rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                    CollisionLayer::kDrivable;
    rq.backface_cull = false;
    const RayHit hit = bvh.raycast(rq);
    if (hit.hit) {
      stuck_to_surface = true;
      charge.position = hit.point + hit.normal * kC4SurfaceOffsetM;
      charge.surface_normal = hit.normal;
    }
  }
  if (!stuck_to_surface) {
    charge.position = eye_pos + dir * kC4FallbackOffsetM;
    charge.surface_normal = -dir;
  }

  charge.attached_door_id = 0;
  if (iw != nullptr) {
    double best_dist = kC4DoorAttachRangeM;
    for (const InteractiveDoor& door : iw->doors()) {
      const double dist_m = distance(charge.position, doorAnchor(door));
      if (dist_m <= best_dist) {
        best_dist = dist_m;
        charge.attached_door_id = door.door_id;
      }
    }
  }

  --c4_ammo_;
  c4_charges_.push_back(charge);
  if (out_log != nullptr) {
    *out_log = "[C4] BREACH CHARGE PLANTED (PRESS [=] TO DETONATE)";
  }
  return charge.charge_id;
}

GadgetTickOutput GadgetsAndReconSystem::detonateArmedC4(const spatial::Bvh3D& bvh,
                                                       InteractiveWorldSystem* iw,
                                                       SecurityAndEventsSystem* sec,
                                                       net::AuthoritativeCellWorld* world) {
  GadgetTickOutput out{};
  for (RemoteC4Charge& charge : c4_charges_) {
    if (!charge.armed || charge.detonated) {
      continue;
    }
    charge.armed = false;
    charge.detonated = true;

    // 1) Blast through every door in range, including keycard-locked ones.
    if (iw != nullptr) {
      if (charge.attached_door_id != 0) {
        iw->toggleDoorById(charge.attached_door_id, /*force_breach=*/true);
      }
      for (const InteractiveDoor& door : iw->doors()) {
        if (door.door_id == charge.attached_door_id) {
          continue;
        }
        if (distance(charge.position, doorAnchor(door)) <= kC4DoorBreachRangeM) {
          iw->toggleDoorById(door.door_id, /*force_breach=*/true);
        }
      }
    }

    // 2) Overpressure shreds nearby security cameras and auto turrets.
    if (sec != nullptr) {
      for (const SecurityCamera& cam : sec->cameras()) {
        if (cam.destroyed) {
          continue;
        }
        const double dist_m = distance(charge.position, cam.mount_pos);
        if (dist_m > charge.blast_radius_m) {
          continue;
        }
        std::string sec_log;
        sec->applyBulletHit(charge.position,
                            normalized(cam.mount_pos - charge.position, {0.0, 0.0, -1.0}),
                            dist_m + 1.0,
                            kC4SecurityDamage,
                            &sec_log);
        if (!sec_log.empty()) {
          out.log_messages.push_back(sec_log);
        }
      }
      for (const AutoTurret& turret : sec->turrets()) {
        if (turret.destroyed) {
          continue;
        }
        const Vec3 turret_center = turret.base_pos + Vec3{0.0, 0.72, 0.0};
        const double dist_m = distance(charge.position, turret_center);
        if (dist_m > charge.blast_radius_m) {
          continue;
        }
        std::string sec_log;
        sec->applyBulletHit(charge.position,
                            normalized(turret_center - charge.position, {0.0, 0.0, -1.0}),
                            dist_m + 1.0,
                            kC4SecurityDamage,
                            &sec_log);
        if (!sec_log.empty()) {
          out.log_messages.push_back(sec_log);
        }
      }
    }

    // 3) Body damage for everyone caught in the blast.
    applyBlastDamage(charge.position, charge.blast_radius_m, charge.blast_damage, bvh, world);

    GadgetDetonationEvent event{};
    event.position = charge.position;
    event.radius_m = charge.blast_radius_m;
    event.is_c4 = true;
    event.summary = "[C4] REMOTE CHARGE DETONATED - STRUCTURE BREACHED";
    out.detonations.push_back(std::move(event));
    out.log_messages.push_back("[C4] REMOTE CHARGE DETONATED - STRUCTURE BREACHED");
  }
  return out;
}

void GadgetsAndReconSystem::addInventoryCharges(int tripwires, int c4_charges) noexcept {
  tripwire_ammo_ = std::max(0, tripwire_ammo_ + tripwires);
  c4_ammo_ = std::max(0, c4_ammo_ + c4_charges);
}

// ---------------------------------------------------------------------------
// Destructible Ceiling Lights
// ---------------------------------------------------------------------------

std::uint32_t GadgetsAndReconSystem::addLightFixture(const DestructibleLightFixture& light) {
  DestructibleLightFixture placed = light;
  if (placed.light_id == 0) {
    placed.light_id = next_light_id_++;
  } else if (placed.light_id >= next_light_id_) {
    next_light_id_ = placed.light_id + 1;
  }
  const std::uint32_t id = placed.light_id;
  lights_.push_back(std::move(placed));
  return id;
}

bool GadgetsAndReconSystem::applyBulletHit(const Vec3& ray_origin,
                                           const Vec3& ray_dir,
                                           double max_t,
                                           double damage,
                                           const spatial::Bvh3D& bvh,
                                           net::AuthoritativeCellWorld* world,
                                           GadgetTickOutput* out) {
  if (!std::isfinite(max_t) || max_t < 0.0 || !std::isfinite(damage)) {
    return false;
  }
  const Vec3 dir = normalized(ray_dir, {0.0, 0.0, 0.0});
  if (lengthSq(dir) <= 0.5) {
    return false;
  }

  bool found = false;
  bool hit_light = false;
  std::size_t hit_index = 0;
  double closest_t = max_t;

  for (std::size_t i = 0; i < lights_.size(); ++i) {
    const DestructibleLightFixture& light = lights_[i];
    if (light.destroyed) {
      continue;
    }
    double t = 0.0;
    if (intersectRaySphere(ray_origin, dir, light.position, kLightHitRadiusM, max_t, t) &&
        (!found || t < closest_t)) {
      found = true;
      hit_light = true;
      hit_index = i;
      closest_t = t;
    }
  }

  const Vec3 ray_end = ray_origin + dir * max_t;
  for (std::size_t i = 0; i < tripwires_.size(); ++i) {
    const TripwireMine& mine = tripwires_[i];
    if (!mine.armed || mine.detonated || mine.hp <= 0.0) {
      continue;
    }
    const Vec3 beam_mid = (mine.anchor_pos + mine.beam_end_pos) * 0.5;
    double t = 0.0;
    if (intersectRaySphere(ray_origin, dir, beam_mid, kTripwireHitRadiusM, max_t, t) &&
        (!found || t < closest_t)) {
      found = true;
      hit_light = false;
      hit_index = i;
      closest_t = t;
    }
    // Also accept a hit anywhere along the stretched trip beam.
    const SegmentClosest closest =
        closestBetweenSegments(ray_origin, ray_end, mine.anchor_pos, mine.beam_end_pos);
    if (closest.distance_sq <= kTripwireHitRadiusM * kTripwireHitRadiusM) {
      const double s_t = std::clamp(closest.s, 0.0, 1.0) * max_t;
      if (!found || s_t < closest_t) {
        found = true;
        hit_light = false;
        hit_index = i;
        closest_t = s_t;
      }
    }
  }

  if (!found) {
    return false;
  }

  // A wall in front of the fixture stops the round before it can shatter it.
  if (rayBlockedByWorld(bvh, ray_origin, dir, std::max(0.0, closest_t - 0.30))) {
    return false;
  }

  if (hit_light) {
    DestructibleLightFixture& light = lights_[hit_index];
    light.hp -= std::max(0.0, damage);
    if (light.hp <= 0.0) {
      light.hp = 0.0;
      light.destroyed = true;
      if (out != nullptr) {
        out->light_shattered = true;
        out->shattered_light_pos = light.position;
        out->log_messages.push_back(
            "[LIGHTING] CEILING LAMP SHATTERED - DARKNESS STEALTH +");
      }
    }
    return true;
  }

  TripwireMine& mine = tripwires_[hit_index];
  mine.armed = false;
  mine.detonated = true;
  const Vec3 blast_center = (mine.anchor_pos + mine.beam_end_pos) * 0.5;
  applyBlastDamage(blast_center, mine.blast_radius_m, mine.blast_damage, bvh, world);
  if (out != nullptr) {
    GadgetDetonationEvent event{};
    event.position = blast_center;
    event.radius_m = mine.blast_radius_m;
    event.is_c4 = false;
    event.summary = "[TRIPWIRE] SHOT - DETONATED";
    out->detonations.push_back(std::move(event));
    out->log_messages.push_back("[TRIPWIRE] SHOT BY BULLET - DETONATED");
  }
  return true;
}

GadgetTickOutput GadgetsAndReconSystem::stepWorld(double dt_s,
                                                   const spatial::Bvh3D& bvh,
                                                   net::AuthoritativeCellWorld* world) {
  GadgetTickOutput out{};
  const double dt = (std::isfinite(dt_s) && dt_s > 0.0) ? std::min(dt_s, 0.25) : 0.0;

  // Recalled drones trickle-charge on the operator's dock.
  if (!drone_.active && dt > 0.0) {
    drone_.battery_ratio =
        std::min(1.0, drone_.battery_ratio + kDroneBatteryRechargePerS * dt);
  }

  if (world == nullptr) {
    return out;
  }

  for (TripwireMine& mine : tripwires_) {
    if (!mine.armed || mine.detonated) {
      continue;
    }
    bool tripped = false;
    for (const auto& slot : world->players()) {
      const CharacterProxyState& ch = slot.character;
      if (!ch.alive || ch.health <= 0.0f || ch.team_id == mine.owner_team) {
        continue;
      }
      const Vec3 body_bottom = ch.position;
      const Vec3 body_top = ch.position + Vec3{0.0, kCharacterBodyHeightM, 0.0};
      const SegmentClosest closest = closestBetweenSegments(
          mine.anchor_pos, mine.beam_end_pos, body_bottom, body_top);
      if (closest.distance_sq <= kTripwireTriggerRadiusM * kTripwireTriggerRadiusM) {
        tripped = true;
        break;
      }
    }
    if (!tripped) {
      continue;
    }

    mine.armed = false;
    mine.detonated = true;
    const Vec3 blast_center = (mine.anchor_pos + mine.beam_end_pos) * 0.5;
    applyBlastDamage(blast_center, mine.blast_radius_m, mine.blast_damage, bvh, world);

    GadgetDetonationEvent event{};
    event.position = blast_center;
    event.radius_m = mine.blast_radius_m;
    event.is_c4 = false;
    event.summary = "[TRIPWIRE] DETONATED ON HOSTILE";
    out.detonations.push_back(std::move(event));
    out.log_messages.push_back("[TRIPWIRE] DETONATED ON HOSTILE");
  }

  return out;
}

double GadgetsAndReconSystem::brokenLightDarknessBonus(const Vec3& pos) const noexcept {
  for (const DestructibleLightFixture& light : lights_) {
    if (!light.destroyed) {
      continue;
    }
    if (std::fabs(pos.y - light.position.y) >= kLightDarknessFloorBandM) {
      continue;
    }
    const double horizontal_m =
        std::hypot(pos.x - light.position.x, pos.z - light.position.z);
    if (horizontal_m <= kLightDarknessRadiusM) {
      return kLightDarknessBonus;
    }
  }
  return 0.0;
}

bool GadgetsAndReconSystem::hasArmedC4() const noexcept {
  for (const RemoteC4Charge& charge : c4_charges_) {
    if (charge.armed && !charge.detonated) {
      return true;
    }
  }
  return false;
}

std::size_t GadgetsAndReconSystem::intactLightCount() const noexcept {
  std::size_t count = 0;
  for (const DestructibleLightFixture& light : lights_) {
    if (!light.destroyed) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// Shared blast resolution
// ---------------------------------------------------------------------------

void GadgetsAndReconSystem::applyBlastDamage(const Vec3& center,
                                             double radius_m,
                                             double max_damage,
                                             const spatial::Bvh3D& bvh,
                                             net::AuthoritativeCellWorld* world) {
  if (world == nullptr || !(radius_m > 0.0) || !(max_damage > 0.0)) {
    return;
  }

  for (auto& slot : world->playersMut()) {
    CharacterProxyState& ch = slot.character;
    if (!ch.alive || ch.health <= 0.0f) {
      continue;
    }
    const Vec3 target = characterBodyCenter(ch);
    const double dist_m = distance(center, target);
    if (dist_m > radius_m) {
      continue;
    }
    const double falloff = std::clamp(1.0 - dist_m / radius_m, 0.0, 1.0);
    if (falloff <= 0.0) {
      continue;
    }
    if (!hasClearLineOfSight(bvh, center, target)) {
      continue;
    }

    float remaining = static_cast<float>(max_damage * falloff);
    if (ch.armor > 0.0f) {
      const float absorbed = std::min(ch.armor, remaining);
      ch.armor -= absorbed;
      remaining -= absorbed;
    }
    if (remaining > 0.0f) {
      ch.health -= remaining;
    }
    if (ch.health <= 0.0f) {
      ch.health = 0.0f;
      ch.alive = false;
    }
  }
}

}  // namespace shooter::gameplay
