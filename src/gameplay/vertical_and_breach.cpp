// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/vertical_and_breach.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "spatial/vertical_traversal.h"
#endif

namespace shooter::gameplay {

namespace {

// --- Ladder / zipline tuning ------------------------------------------------
/** Climber body offset in front of the rung plane (matches `pe_spatial`). */
constexpr double kLadderStandoffM = 0.42;
/** Horizontal reach that still grabs a ladder while walking past it. */
constexpr double kLadderAttachRadiusM = 1.65;
/** Vertical slack above the top lip and below the bottom rung. */
constexpr double kLadderAttachSlackYM = 0.9;
/** Degenerate ladder heights are lifted to this bound before any division. */
constexpr double kMinLadderHeightM = 0.1;
/** The climber steps this far off the rails when dismounting onto a deck. */
constexpr double kLadderDismountEscapeM = 0.55;
/** Rider hangs this far below the sagged cable. */
constexpr double kZiplineHangOffsetM = 1.68;
/** Grapple reach around a zipline start anchor. */
constexpr double kZiplineAttachRadiusM = 2.4;
/** Fallback upper deck height when the arena reports a single floor. */
constexpr double kDefaultUpperFloorOffsetM = 4.0;
/** Minimum assembled ladder height for the default rig. */
constexpr double kDefaultLadderHeightM = 2.4;
/** Cable height above the deck at every default zipline start anchor. */
constexpr double kDefaultZiplineAnchorLiftM = 2.4;
/** Courtyard landing height above the ground floor. */
constexpr double kDefaultZiplineLandingLiftM = 2.4;
constexpr double kDefaultZiplineSpeedMps = 12.5;
constexpr double kDefaultZiplineSagM = 0.55;
constexpr double kCorridorZiplineSpeedMps = 11.0;
constexpr double kCorridorZiplineSagM = 0.42;
/** Default rig layout, measured from the arena spawn point. */
constexpr double kWestLadderOffsetX = -6.5;
constexpr double kWestLadderOffsetZ = -9.0;
constexpr double kEastLadderOffsetX = 7.5;
constexpr double kEastLadderOffsetZ = -14.0;
constexpr double kCourtyardLandingOffsetX = 4.5;
constexpr double kCourtyardLandingOffsetZ = 3.5;
constexpr double kCorridorLandingOffsetX = -3.0;
constexpr double kCorridorLandingOffsetZ = -24.0;
/** Second span keeps a gentle drop so it reads as an upper-corridor crossing. */
constexpr double kCorridorLandingDropM = 1.0;

// --- Optiwand / snake-cam tuning -------------------------------------------
constexpr double kOptiwandDoorRangeM = 2.6;
constexpr double kOptiwandUnderDoorDropM = 0.24;
constexpr double kOptiwandUnderDoorReachM = 0.78;
constexpr double kOptiwandCornerLateralM = 0.72;
constexpr double kOptiwandPeekUpM = 0.35;
constexpr double kOptiwandPeekForwardM = 0.55;
constexpr double kOptiwandWallProbeM = 1.25;
constexpr double kOptiwandScanRangeM = 28.0;
/** 60 deg half-angle cone: cos(60 deg) = 0.5. */
constexpr double kOptiwandConeDotMin = 0.5;
constexpr double kOptiwandTagDurationS = 12.0;
constexpr double kOptiwandTargetChestOffsetYM = 1.25;
constexpr double kOptiwandCameraHousingOffsetYM = 0.28;

// --- Door kick breach tuning -----------------------------------------------
constexpr double kBreachDoorRangeM = 3.0;
constexpr double kBreachStaggerRadiusM = 7.0;

/** Upper bound that keeps a single `step(...)` call frame-rate independent. */
constexpr double kMaxStepDtS = 0.2;
/** End tolerance shared with `pe_spatial` ladder stepping. */
constexpr double kEndTolerance = 1e-4;

/** Gadget tag ids are offset so they never collide with entity ids. */
constexpr std::uint64_t kCameraTagBase = 1000000u;
constexpr std::uint64_t kTurretTagBase = 2000000u;
constexpr std::uint64_t kTripwireTagBase = 3000000u;

constexpr std::uint32_t kPeekLayerMask = CollisionLayer::kWorldStatic |
                                         CollisionLayer::kPenetrableCover |
                                         CollisionLayer::kDrivable;

[[nodiscard]] double horizontalDistance(const Vec3& a, const Vec3& b) noexcept {
  const double dx = a.x - b.x;
  const double dz = a.z - b.z;
  return std::sqrt(dx * dx + dz * dz);
}

[[nodiscard]] double clampProgress(double t) noexcept {
  if (!std::isfinite(t)) {
    return 0.0;
  }
  return std::clamp(t, 0.0, 1.0);
}

[[nodiscard]] bool isFiniteVec(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

/** Unit horizontal ladder normal pointing toward the climber. */
[[nodiscard]] Vec3 ladderNormal(const LadderProp& ladder) noexcept {
  if (!isFiniteVec(ladder.facing_normal)) {
    return {0.0, 0.0, 1.0};
  }
  const double horizontal = std::sqrt(ladder.facing_normal.x * ladder.facing_normal.x +
                                      ladder.facing_normal.z * ladder.facing_normal.z);
  if (!std::isfinite(horizontal) || horizontal < 1e-9) {
    return {0.0, 0.0, 1.0};
  }
  return {ladder.facing_normal.x / horizontal, 0.0, ladder.facing_normal.z / horizontal};
}

/** Yaw whose +Z facing normal turns `from` toward `target` around +Y. */
[[nodiscard]] double approachYawRad(const Vec3& from, const Vec3& target) noexcept {
  const double dx = target.x - from.x;
  const double dz = target.z - from.z;
  if (std::abs(dx) < 1e-9 && std::abs(dz) < 1e-9) {
    return 0.0;
  }
  return std::atan2(dx, dz);
}

[[nodiscard]] bool hasClearLineOfSight(const spatial::Bvh3D& bvh,
                                       const Vec3& from,
                                       const Vec3& to) noexcept {
  if (bvh.empty()) {
    return true;
  }
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (!std::isfinite(dist) || dist <= 1e-4) {
    return true;
  }
  RayQuery query{};
  query.origin = from;
  query.dir = delta * (1.0 / dist);
  query.t_min = 0.05;
  query.t_max = std::max(0.05, dist - 0.05);
  query.layer_mask = kPeekLayerMask;
  query.backface_cull = false;
  return !bvh.anyHit(query);
}

// ---------------------------------------------------------------------------
// Climb / ride sampling (PE `pe_spatial/vertical_traversal` or clean fallback)
// ---------------------------------------------------------------------------

struct ClimbSample {
  Vec3 position{};
  double progress_t = 0.0;
  bool reached_top = false;
  bool reached_bottom = false;
};

struct RideSample {
  Vec3 position{};
  Vec3 velocity{};
  double progress_t = 0.0;
  bool finished = false;
};

#if SH_HAS_PROGRESSIVE_ENGINE

[[nodiscard]] fs::Vector3 toEngine(const Vec3& v) noexcept {
  return fs::Vector3(v.x, v.y, v.z);
}

[[nodiscard]] Vec3 fromEngine(const fs::Vector3& v) noexcept {
  return Vec3{v.x, v.y, v.z};
}

[[nodiscard]] fs::spatial::LadderVolume makeLadderVolume(const LadderProp& ladder) noexcept {
  fs::spatial::LadderVolume volume{};
  volume.id = ladder.id;
  volume.bottom_pos = toEngine(ladder.bottom_pos);
  volume.height_m = ladder.height_m;
  volume.facing_normal = toEngine(ladder.facing_normal);
  volume.width_m = ladder.width_m;
  volume.climb_speed_mps = ladder.climb_speed_mps;
  volume.attach_radius_m = kLadderAttachRadiusM;
  return volume;
}

[[nodiscard]] fs::spatial::ZiplineTrack makeZiplineTrack(const ZiplineProp& zipline) noexcept {
  fs::spatial::ZiplineTrack track{};
  track.id = zipline.id;
  track.start_pos = toEngine(zipline.start_pos);
  track.end_pos = toEngine(zipline.end_pos);
  track.speed_mps = zipline.speed_mps;
  track.sag_m = zipline.sag_m;
  track.attach_radius_m = kZiplineAttachRadiusM;
  return track;
}

[[nodiscard]] Vec3 ladderSamplePos(const LadderProp& ladder, double t) noexcept {
  return fromEngine(makeLadderVolume(ladder).sampleClimberPos(t, kLadderStandoffM));
}

[[nodiscard]] Vec3 ziplineSamplePoint(const ZiplineProp& zipline, double t) noexcept {
  return fromEngine(makeZiplineTrack(zipline).samplePoint(t));
}

[[nodiscard]] ClimbSample stepClimb(const LadderProp& ladder,
                                    double current_t,
                                    double vertical_input,
                                    double dt_s) noexcept {
  const fs::spatial::LadderVolume volume = makeLadderVolume(ladder);
  const fs::spatial::LadderStepOutput walked =
      fs::spatial::stepLadderClimb(volume, current_t, vertical_input, dt_s, kLadderStandoffM);
  ClimbSample sample{};
  sample.position = fromEngine(walked.position);
  sample.progress_t = walked.progress_t;
  sample.reached_top = walked.reached_top;
  sample.reached_bottom = walked.reached_bottom;
  return sample;
}

[[nodiscard]] RideSample stepRide(const ZiplineProp& zipline,
                                  double current_t,
                                  bool reverse,
                                  double dt_s) noexcept {
  const fs::spatial::ZiplineTrack track = makeZiplineTrack(zipline);
  const fs::spatial::ZiplineStepOutput slid =
      fs::spatial::stepZiplineRide(track, current_t, reverse, dt_s, kZiplineHangOffsetM);
  RideSample sample{};
  sample.position = fromEngine(slid.position);
  sample.velocity = fromEngine(slid.velocity);
  sample.progress_t = slid.progress_t;
  sample.finished = slid.finished;
  return sample;
}

#else  // clean-room fallback with identical math

[[nodiscard]] Vec3 ladderSamplePos(const LadderProp& ladder, double t) noexcept {
  const Vec3 normal = ladderNormal(ladder);
  const double clamped = clampProgress(t);
  const double height = std::max(ladder.height_m, kMinLadderHeightM);
  return Vec3{ladder.bottom_pos.x + normal.x * kLadderStandoffM,
              ladder.bottom_pos.y + clamped * height,
              ladder.bottom_pos.z + normal.z * kLadderStandoffM};
}

[[nodiscard]] Vec3 ziplineSamplePoint(const ZiplineProp& zipline, double t) noexcept {
  const double clamped = clampProgress(t);
  const double sag = std::isfinite(zipline.sag_m) ? zipline.sag_m : 0.0;
  Vec3 point{zipline.start_pos.x + (zipline.end_pos.x - zipline.start_pos.x) * clamped,
             zipline.start_pos.y + (zipline.end_pos.y - zipline.start_pos.y) * clamped,
             zipline.start_pos.z + (zipline.end_pos.z - zipline.start_pos.z) * clamped};
  point.y -= 4.0 * sag * clamped * (1.0 - clamped);
  return point;
}

[[nodiscard]] ClimbSample stepClimb(const LadderProp& ladder,
                                    double current_t,
                                    double vertical_input,
                                    double dt_s) noexcept {
  ClimbSample sample{};
  const double height = std::max(ladder.height_m, kMinLadderHeightM);
  const double speed = std::isfinite(ladder.climb_speed_mps) ? ladder.climb_speed_mps : 0.0;
  const double dt = (std::isfinite(dt_s) && dt_s > 0.0) ? dt_s : 0.0;
  const double input = std::isfinite(vertical_input) ? vertical_input : 0.0;
  const double t0 = clampProgress(current_t);
  sample.progress_t = clampProgress(t0 + (input * speed * dt) / height);
  sample.reached_top = sample.progress_t >= 1.0 - kEndTolerance && input > 0.0;
  sample.reached_bottom = sample.progress_t <= kEndTolerance && input < 0.0;
  sample.position = ladderSamplePos(ladder, sample.progress_t);
  return sample;
}

[[nodiscard]] RideSample stepRide(const ZiplineProp& zipline,
                                  double current_t,
                                  bool reverse,
                                  double dt_s) noexcept {
  RideSample sample{};
  const double chord = std::max(distance(zipline.start_pos, zipline.end_pos), 0.25);
  const double speed =
      std::isfinite(zipline.speed_mps) ? std::max(0.0, zipline.speed_mps) : 0.0;
  const double dt = (std::isfinite(dt_s) && dt_s > 0.0) ? dt_s : 0.0;
  const double dir_sign = reverse ? -1.0 : 1.0;
  const double raw_t = clampProgress(current_t) + dir_sign * (speed * dt) / chord;
  sample.finished = reverse ? (raw_t <= 0.0) : (raw_t >= 1.0);
  sample.progress_t = clampProgress(raw_t);

  const Vec3 cable = ziplineSamplePoint(zipline, sample.progress_t);
  sample.position = Vec3{cable.x, cable.y - kZiplineHangOffsetM, cable.z};

  const Vec3 chord_dir = zipline.end_pos - zipline.start_pos;
  const double sag = std::isfinite(zipline.sag_m) ? zipline.sag_m : 0.0;
  const double slope = -4.0 * sag * (1.0 - 2.0 * sample.progress_t);
  const Vec3 tangent =
      normalized(Vec3{chord_dir.x, chord_dir.y + slope, chord_dir.z}, {0.0, 0.0, 0.0});
  sample.velocity = tangent * (dir_sign * speed);
  return sample;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

[[nodiscard]] Vec3 ziplineRiderPos(const ZiplineProp& zipline, double t) noexcept {
  const Vec3 cable = ziplineSamplePoint(zipline, t);
  return Vec3{cable.x, cable.y - kZiplineHangOffsetM, cable.z};
}

// ---------------------------------------------------------------------------
// Attach candidate queries
// ---------------------------------------------------------------------------

[[nodiscard]] const LadderProp* findLadderById(const std::vector<LadderProp>& ladders,
                                               std::uint32_t id) noexcept {
  if (id == 0) {
    return nullptr;
  }
  for (const LadderProp& ladder : ladders) {
    if (ladder.id == id) {
      return &ladder;
    }
  }
  return nullptr;
}

[[nodiscard]] const ZiplineProp* findZiplineById(const std::vector<ZiplineProp>& ziplines,
                                                 std::uint32_t id) noexcept {
  if (id == 0) {
    return nullptr;
  }
  for (const ZiplineProp& zipline : ziplines) {
    if (zipline.id == id) {
      return &zipline;
    }
  }
  return nullptr;
}

/** Nearest grabbable ladder rail: horizontal reach plus bottom/top lip slack. */
[[nodiscard]] const LadderProp* findAttachableLadder(
    const std::vector<LadderProp>& ladders,
    const Vec3& pos,
    double* out_initial_t = nullptr) noexcept {
  if (out_initial_t != nullptr) {
    *out_initial_t = 0.0;
  }
  if (!isFiniteVec(pos)) {
    return nullptr;
  }
  const LadderProp* best = nullptr;
  double best_dist = kLadderAttachRadiusM;
  double best_t = 0.0;
  for (const LadderProp& ladder : ladders) {
    const double height = std::max(ladder.height_m, 0.0);
    const double low_y = ladder.bottom_pos.y - kLadderAttachSlackYM;
    const double high_y = ladder.bottom_pos.y + height + kLadderAttachSlackYM;
    if (pos.y < low_y || pos.y > high_y) {
      continue;
    }
    const double dist = horizontalDistance(pos, ladder.bottom_pos);
    if (!std::isfinite(dist) || dist > best_dist) {
      continue;
    }
    best = &ladder;
    best_dist = dist;
    best_t = clampProgress((pos.y - ladder.bottom_pos.y) / std::max(height, kMinLadderHeightM));
  }
  if (best != nullptr && out_initial_t != nullptr) {
    *out_initial_t = best_t;
  }
  return best;
}

/** Nearest zipline whose start anchor is within grapple reach. */
[[nodiscard]] const ZiplineProp* findAttachableZipline(
    const std::vector<ZiplineProp>& ziplines,
    const Vec3& pos) noexcept {
  if (!isFiniteVec(pos)) {
    return nullptr;
  }
  const ZiplineProp* best = nullptr;
  double best_dist = kZiplineAttachRadiusM;
  for (const ZiplineProp& zipline : ziplines) {
    const double dist = distance(pos, zipline.start_pos);
    if (!std::isfinite(dist) || dist > best_dist) {
      continue;
    }
    best = &zipline;
    best_dist = dist;
  }
  return best;
}

}  // namespace

bool isOneHandedZiplineWeapon(std::uint16_t weapon_id) noexcept {
  // Pistol 9mm (2) and SMG 9mm (6) can be fired one-handed while riding the cable.
  return weapon_id == 2 || weapon_id == 6;
}

void VerticalAndBreachController::clear() {
  next_ladder_id_ = 1;
  next_zipline_id_ = 1;
  ladders_.clear();
  ziplines_.clear();
  state_ = VerticalBreachState{};
}

std::uint32_t VerticalAndBreachController::addLadder(const Vec3& bottom_pos,
                                                     double height_m,
                                                     double yaw_rad,
                                                     std::string label) {
  LadderProp ladder{};
  ladder.id = next_ladder_id_;
  if (next_ladder_id_ < std::numeric_limits<std::uint32_t>::max()) {
    ++next_ladder_id_;
  }
  ladder.bottom_pos = isFiniteVec(bottom_pos) ? bottom_pos : Vec3{};
  ladder.height_m =
      std::max(std::isfinite(height_m) ? height_m : kDefaultLadderHeightM, kMinLadderHeightM);
  const double yaw = std::isfinite(yaw_rad) ? yaw_rad : 0.0;
  // A 0 rad yaw plants the rungs against a wall on -Z, so the rails face +Z.
  ladder.facing_normal = Vec3{std::sin(yaw), 0.0, std::cos(yaw)};
  ladder.label = std::move(label);
  ladders_.push_back(std::move(ladder));
  return ladders_.back().id;
}

std::uint32_t VerticalAndBreachController::addZipline(const Vec3& start_pos,
                                                      const Vec3& end_pos,
                                                      double speed_mps,
                                                      double sag_m,
                                                      std::string label) {
  ZiplineProp zipline{};
  zipline.id = next_zipline_id_;
  if (next_zipline_id_ < std::numeric_limits<std::uint32_t>::max()) {
    ++next_zipline_id_;
  }
  zipline.start_pos = isFiniteVec(start_pos) ? start_pos : Vec3{};
  zipline.end_pos = isFiniteVec(end_pos) ? end_pos : Vec3{};
  zipline.speed_mps =
      (std::isfinite(speed_mps) && speed_mps > 0.0) ? speed_mps : kDefaultZiplineSpeedMps;
  zipline.sag_m = (std::isfinite(sag_m) && sag_m >= 0.0) ? sag_m : kDefaultZiplineSagM;
  zipline.label = std::move(label);
  ziplines_.push_back(std::move(zipline));
  return ziplines_.back().id;
}

void VerticalAndBreachController::spawnDefaultVerticalRig(
    const Vec3& spawn_pos,
    const std::vector<double>& floor_ys) {
  clear();
  const Vec3 base = isFiniteVec(spawn_pos) ? spawn_pos : Vec3{};
  const double y0 = floor_ys.empty() ? base.y : floor_ys.front();
  const double y1 = (floor_ys.size() > 1) ? floor_ys[1] : (y0 + kDefaultUpperFloorOffsetM);
  const double height = std::max(y1 - y0, kDefaultLadderHeightM);

  // Two industrial steel ladders bridge the ground deck to the upper deck,
  // planted on the open courtyard sightlines either side of the spawn point.
  const Vec3 ladder_west_base{base.x + kWestLadderOffsetX, y0, base.z + kWestLadderOffsetZ};
  const Vec3 ladder_east_base{base.x + kEastLadderOffsetX, y0, base.z + kEastLadderOffsetZ};
  addLadder(ladder_west_base, height, approachYawRad(ladder_west_base, base),
            "STEEL LADDER WEST");
  addLadder(ladder_east_base, height, approachYawRad(ladder_east_base, base),
            "STEEL LADDER EAST");

  // 1) Fast descent from the upper deck straight down into the courtyard.
  addZipline(Vec3{ladder_west_base.x, y1 + kDefaultZiplineAnchorLiftM, ladder_west_base.z},
             Vec3{base.x + kCourtyardLandingOffsetX, y0 + kDefaultZiplineLandingLiftM,
                  base.z + kCourtyardLandingOffsetZ},
             kDefaultZiplineSpeedMps, kDefaultZiplineSagM, "COURTYARD DESCENT ZIPLINE");

  // 2) Upper corridor span across the ramp void on the far side of the arena.
  addZipline(Vec3{ladder_east_base.x, y1 + kDefaultZiplineAnchorLiftM, ladder_east_base.z},
             Vec3{base.x + kCorridorLandingOffsetX, y1 + kCorridorLandingDropM,
                  base.z + kCorridorLandingOffsetZ},
             kCorridorZiplineSpeedMps, kCorridorZiplineSagM, "UPPER CORRIDOR ZIPLINE");
}

bool VerticalAndBreachController::tryAttachOrDismount(const Vec3& player_pos,
                                                      std::uint16_t active_weapon_id,
                                                      std::string* out_log) {
  if (state_.mode != VerticalMoveMode::None) {
    forceDismount();
    if (out_log != nullptr) {
      *out_log = "DISMOUNTED";
    }
    return true;
  }

  double initial_t = 0.0;
  if (const LadderProp* ladder = findAttachableLadder(ladders_, player_pos, &initial_t)) {
    state_.mode = VerticalMoveMode::ClimbingLadder;
    state_.active_id = ladder->id;
    state_.progress_t = initial_t;
    state_.zipline_reverse = false;
    state_.one_handed_fire_allowed = false;
    state_.override_position = ladderSamplePos(*ladder, initial_t);
    state_.override_velocity = Vec3{0.0, 0.0, 0.0};
    state_.interact_prompt = "[E]/[SPACE] DISMOUNT LADDER";
    if (out_log != nullptr) {
      *out_log = "CLIMBING " + ladder->label;
    }
    return true;
  }

  if (const ZiplineProp* zipline = findAttachableZipline(ziplines_, player_pos)) {
    state_.mode = VerticalMoveMode::RidingZipline;
    state_.active_id = zipline->id;
    state_.progress_t = 0.0;
    state_.zipline_reverse = false;
    state_.one_handed_fire_allowed = isOneHandedZiplineWeapon(active_weapon_id);
    state_.override_position = ziplineRiderPos(*zipline, 0.0);
    state_.override_velocity = Vec3{0.0, 0.0, 0.0};
    state_.interact_prompt = "[SPACE] DROP FROM ZIPLINE";
    if (out_log != nullptr) {
      *out_log = "RIDING " + zipline->label;
    }
    return true;
  }

  return false;
}

void VerticalAndBreachController::forceDismount() noexcept {
  state_.mode = VerticalMoveMode::None;
  state_.active_id = 0;
  state_.progress_t = 0.0;
  state_.zipline_reverse = false;
  state_.one_handed_fire_allowed = false;
  state_.override_velocity = Vec3{0.0, 0.0, 0.0};
  state_.interact_prompt.clear();
}

bool VerticalAndBreachController::toggleOptiwand(const Vec3& player_pos,
                                                 const Vec3& eye_pos,
                                                 double yaw_rad,
                                                 const CoverApertureCombatState& cover,
                                                 const InteractiveWorldSystem* iw,
                                                 const spatial::Bvh3D& bvh,
                                                 std::string* out_log) {
  if (state_.optiwand.mode != OptiwandMode::Inactive) {
    closeOptiwand();
    if (out_log != nullptr) {
      *out_log = "OPTIWAND STOWED";
    }
    return true;
  }

  const double yaw = std::isfinite(yaw_rad) ? yaw_rad : 0.0;
  const Vec3 forward = lookDirection(yaw, 0.0);
  const Vec3 right{std::cos(yaw), 0.0, -std::sin(yaw)};

  // 1) Snake cam under the nearest closed door.
  if (iw != nullptr) {
    const InteractiveDoor* nearest_door = nullptr;
    double best_dist = kOptiwandDoorRangeM;
    for (const InteractiveDoor& door : iw->doors()) {
      if (door.is_open) {
        continue;
      }
      const double dist = horizontalDistance(player_pos, door.hinge_pos);
      if (!std::isfinite(dist) || dist > best_dist) {
        continue;
      }
      nearest_door = &door;
      best_dist = dist;
    }
    if (nearest_door != nullptr) {
      const Vec3 approach =
          normalized(Vec3{nearest_door->hinge_pos.x - player_pos.x, 0.0,
                          nearest_door->hinge_pos.z - player_pos.z},
                     forward);
      OptiwandState& wand = state_.optiwand;
      wand.mode = OptiwandMode::UnderDoor;
      wand.door_id = nearest_door->door_id;
      wand.camera_eye =
          Vec3{nearest_door->hinge_pos.x + approach.x * kOptiwandUnderDoorReachM,
               nearest_door->hinge_pos.y + kOptiwandUnderDoorDropM,
               nearest_door->hinge_pos.z + approach.z * kOptiwandUnderDoorReachM};
      wand.camera_yaw_rad = yaw;
      wand.camera_pitch_rad = 0.0;
      wand.status_label = "UNDER-DOOR SNAKE CAM";
      if (out_log != nullptr) {
        *out_log = "OPTIWAND: SNAKE CAM UNDER DOOR";
      }
      return true;
    }
  }

  // 2) Around cover corners, or a plain wall face right in front of the eye.
  bool wall_ahead = false;
  if (!bvh.empty()) {
    RayQuery probe{};
    probe.origin = eye_pos;
    probe.dir = normalized(forward, {0.0, 0.0, -1.0});
    probe.t_min = 0.0;
    probe.t_max = kOptiwandWallProbeM;
    probe.layer_mask = kPeekLayerMask;
    probe.backface_cull = false;
    wall_ahead = bvh.anyHit(probe);
  }
  if (!cover.in_cover && !wall_ahead) {
    if (out_log != nullptr) {
      *out_log = "NO PEEK POSITION";
    }
    return false;
  }

  Vec3 offset{};
  switch (cover.cover_type) {
    case CoverApertureType::CornerLeft:
      offset = right * -kOptiwandCornerLateralM;
      break;
    case CoverApertureType::CornerRight:
      offset = right * kOptiwandCornerLateralM;
      break;
    default:
      offset = Vec3{0.0, kOptiwandPeekUpM, 0.0} + forward * kOptiwandPeekForwardM;
      break;
  }

  OptiwandState& wand = state_.optiwand;
  wand.mode = OptiwandMode::AroundCorner;
  wand.door_id = 0;
  wand.camera_eye = eye_pos + offset;
  wand.camera_yaw_rad = yaw;
  wand.camera_pitch_rad = 0.0;
  wand.status_label = "AROUND-CORNER OPTIWAND";
  if (out_log != nullptr) {
    *out_log = "OPTIWAND: PEEKING AROUND CORNER";
  }
  return true;
}

void VerticalAndBreachController::closeOptiwand() noexcept {
  state_.optiwand.mode = OptiwandMode::Inactive;
  state_.optiwand.door_id = 0;
  state_.optiwand.status_label.clear();
  state_.optiwand.camera_eye = Vec3{};
  // Tags survive stowing so the HUD keeps showing them until they time out.
}

DoorBreachOutcome VerticalAndBreachController::executeDoorBreach(
    const Vec3& actor_pos,
    double actor_yaw_rad,
    InteractiveWorldSystem& iw,
    const net::AuthoritativeCellWorld* world,
    EntityId actor_entity_id) {
  DoorBreachOutcome outcome{};

  const InteractiveDoor* nearest_door = nullptr;
  double best_dist = kBreachDoorRangeM;
  for (const InteractiveDoor& door : iw.doors()) {
    if (door.is_open) {
      continue;
    }
    const double dist = horizontalDistance(actor_pos, door.hinge_pos);
    if (!std::isfinite(dist) || dist > best_dist) {
      continue;
    }
    nearest_door = &door;
    best_dist = dist;
  }

  if (nearest_door == nullptr) {
    outcome.log_message = "NO DOOR IN BREACH RANGE";
    return outcome;
  }

  const std::uint32_t door_id = nearest_door->door_id;
  const Vec3 door_pos = nearest_door->hinge_pos;

  // Boot the door off its hinges: a forced toggle clears the lock, marks the leaf
  // as breached and slams it fully open in a single violent action.
  iw.toggleDoorById(door_id, /*force_breach=*/true);

  outcome.breached = true;
  outcome.door_id = door_id;
  outcome.door_pos = door_pos;

  if (world != nullptr) {
    for (const auto& slot : world->players()) {
      const CharacterProxyState& ch = slot.character;
      if (!ch.alive || ch.team_id == 0 || ch.entity_id == actor_entity_id) {
        continue;
      }
      if (distance(ch.position, door_pos) > kBreachStaggerRadiusM) {
        continue;
      }
      outcome.staggered_entities.push_back(ch.entity_id);
    }
  }

  outcome.log_message = "DOOR BREACHED! Hostiles staggered.";
  (void)actor_yaw_rad;
  return outcome;
}

void VerticalAndBreachController::step(double dt_s,
                                       const Vec3& player_pos,
                                       double yaw_rad,
                                       double pitch_rad,
                                       double move_forward_input,
                                       bool jump_pressed,
                                       std::uint16_t active_weapon_id,
                                       const CoverApertureCombatState& cover,
                                       const spatial::Bvh3D& bvh,
                                       const InteractiveWorldSystem* iw,
                                       const net::AuthoritativeCellWorld* world,
                                       const SecurityAndEventsSystem* sec,
                                       const GadgetsAndReconSystem* gadgets,
                                       EntityId local_player_id) {
  const double dt =
      (std::isfinite(dt_s) && dt_s > 0.0) ? std::min(dt_s, kMaxStepDtS) : 0.0;

  // --- Ladder climb ---
  if (state_.mode == VerticalMoveMode::ClimbingLadder) {
    const LadderProp* ladder = findLadderById(ladders_, state_.active_id);
    if (ladder == nullptr) {
      forceDismount();
    } else if (jump_pressed) {
      forceDismount();
    } else {
      const double input =
          std::clamp(std::isfinite(move_forward_input) ? move_forward_input : 0.0, -1.0, 1.0);
      const ClimbSample sample = stepClimb(*ladder, state_.progress_t, input, dt);
      state_.progress_t = sample.progress_t;
      state_.override_position = sample.position;
      if (sample.reached_top && input > 0.0) {
        // Step off onto the upper deck, clear of the rails.
        const Vec3 normal = ladderNormal(*ladder);
        state_.override_position =
            Vec3{ladder->bottom_pos.x + normal.x * kLadderDismountEscapeM,
                 ladder->bottom_pos.y + std::max(ladder->height_m, kMinLadderHeightM),
                 ladder->bottom_pos.z + normal.z * kLadderDismountEscapeM};
        forceDismount();
      } else if (sample.reached_bottom && input < 0.0) {
        const Vec3 normal = ladderNormal(*ladder);
        state_.override_position =
            Vec3{ladder->bottom_pos.x + normal.x * kLadderDismountEscapeM, ladder->bottom_pos.y,
                 ladder->bottom_pos.z + normal.z * kLadderDismountEscapeM};
        forceDismount();
      }
    }
  } else if (state_.mode == VerticalMoveMode::RidingZipline) {
    const ZiplineProp* zipline = findZiplineById(ziplines_, state_.active_id);
    if (zipline == nullptr) {
      forceDismount();
    } else {
      state_.one_handed_fire_allowed = isOneHandedZiplineWeapon(active_weapon_id);
      if (jump_pressed) {
        forceDismount();
      } else {
        const RideSample ride =
            stepRide(*zipline, state_.progress_t, state_.zipline_reverse, dt);
        state_.progress_t = ride.progress_t;
        state_.override_position = ride.position;
        state_.override_velocity = ride.velocity;
        if (ride.finished) {
          forceDismount();
        }
      }
    }
  }

  // --- Contextual `[E]` / `[SPACE]` prompt ---
  if (state_.mode == VerticalMoveMode::ClimbingLadder) {
    state_.interact_prompt = "[E]/[SPACE] DISMOUNT LADDER";
  } else if (state_.mode == VerticalMoveMode::RidingZipline) {
    state_.interact_prompt = "[SPACE] DROP FROM ZIPLINE";
  } else if (findAttachableLadder(ladders_, player_pos, nullptr) != nullptr) {
    state_.interact_prompt = "[E] CLIMB LADDER";
  } else if (findAttachableZipline(ziplines_, player_pos) != nullptr) {
    state_.interact_prompt = "[E] RIDE ZIPLINE";
  } else {
    state_.interact_prompt.clear();
  }

  // --- Optiwand probe, target scanning and tag decay ---
  if (state_.optiwand.mode != OptiwandMode::Inactive) {
    state_.optiwand.camera_yaw_rad = std::isfinite(yaw_rad) ? yaw_rad : 0.0;
    state_.optiwand.camera_pitch_rad = std::isfinite(pitch_rad) ? pitch_rad : 0.0;
  }

  for (auto it = state_.optiwand.marked_targets.begin();
       it != state_.optiwand.marked_targets.end();) {
    it->remaining_s -= dt;
    if (it->remaining_s <= 0.0) {
      it = state_.optiwand.marked_targets.erase(it);
    } else {
      ++it;
    }
  }

  if (state_.optiwand.mode != OptiwandMode::Inactive) {
    scanOptiwandTargets(bvh, world, sec, gadgets, local_player_id);
  }

  (void)cover;
  (void)iw;
}

void VerticalAndBreachController::scanOptiwandTargets(
    const spatial::Bvh3D& bvh,
    const net::AuthoritativeCellWorld* world,
    const SecurityAndEventsSystem* sec,
    const GadgetsAndReconSystem* gadgets,
    EntityId local_player_id) {
  OptiwandState& wand = state_.optiwand;
  const Vec3 eye = wand.camera_eye;
  const Vec3 forward =
      normalized(lookDirection(wand.camera_yaw_rad, wand.camera_pitch_rad), {0.0, 0.0, -1.0});

  auto consider = [&](std::uint64_t tag_id,
                      const Vec3& pos,
                      const char* label,
                      bool is_gadget) {
    if (tag_id == 0 || !isFiniteVec(pos)) {
      return;
    }
    const Vec3 delta = pos - eye;
    const double dist = length(delta);
    if (!std::isfinite(dist) || dist <= 1e-4 || dist > kOptiwandScanRangeM) {
      return;
    }
    if (dot(delta * (1.0 / dist), forward) <= kOptiwandConeDotMin) {
      return;
    }
    if (!hasClearLineOfSight(bvh, eye, pos)) {
      return;
    }
    for (OptiwandMarkedTarget& existing : wand.marked_targets) {
      if (existing.tag_id != tag_id) {
        continue;
      }
      existing.position = pos;
      existing.label = label;
      existing.is_gadget = is_gadget;
      existing.remaining_s = kOptiwandTagDurationS;
      return;
    }
    OptiwandMarkedTarget tag{};
    tag.tag_id = tag_id;
    tag.position = pos;
    tag.label = label;
    tag.is_gadget = is_gadget;
    tag.remaining_s = kOptiwandTagDurationS;
    wand.marked_targets.push_back(std::move(tag));
  };

  if (world != nullptr) {
    for (const auto& slot : world->players()) {
      const CharacterProxyState& ch = slot.character;
      if (!ch.alive || ch.team_id == 0 || ch.entity_id == local_player_id) {
        continue;
      }
      consider(static_cast<std::uint64_t>(ch.entity_id),
               ch.position + Vec3{0.0, kOptiwandTargetChestOffsetYM, 0.0}, "HOSTILE", false);
    }
  }

  if (sec != nullptr) {
    for (const SecurityCamera& camera : sec->cameras()) {
      if (camera.destroyed) {
        continue;
      }
      consider(kCameraTagBase + camera.camera_id,
               camera.mount_pos + Vec3{0.0, -kOptiwandCameraHousingOffsetYM, 0.0}, "CAMERA",
               true);
    }
    for (const AutoTurret& turret : sec->turrets()) {
      if (turret.destroyed) {
        continue;
      }
      consider(kTurretTagBase + turret.turret_id, turret.base_pos, "TURRET", true);
    }
  }

  if (gadgets != nullptr) {
    for (const TripwireMine& mine : gadgets->tripwires()) {
      if (!mine.armed || mine.detonated) {
        continue;
      }
      consider(kTripwireTagBase + mine.mine_id, mine.anchor_pos, "TRIPWIRE", true);
    }
  }
}

}  // namespace shooter::gameplay
