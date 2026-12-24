// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/cover_and_aperture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr std::uint32_t kCoverLayerMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;

constexpr double kStandingEyeHeightM = 1.62;
constexpr double kCrouchingEyeHeightM = 1.15;
constexpr double kProneEyeHeightM = 0.48;

constexpr double kProbeReachM = 1.35;
constexpr double kProbeMinWallDistM = 0.18;
constexpr double kSightClearDistM = 4.0;
constexpr double kNarrowSlitLateralM = 0.48;
constexpr double kCornerPeekLateralM = 0.52;
constexpr double kAutoPeekLateralM = 0.46;
constexpr double kAutoPeekSillMarginM = 0.22;
constexpr double kAutoPeekLintelMarginM = 0.14;

constexpr double kPeekRatePerS = 11.0;
constexpr double kEyeOffsetRatePerS = 14.0;
constexpr double kTuckRatePerS = 12.0;

constexpr double kMuzzleBelowEyeM = 0.11;
constexpr double kMuzzleRightOfEyeM = 0.10;
constexpr double kMuzzleForwardOfEyeM = 0.28;

constexpr double kBlindFireOverLiftM = 0.36;
constexpr double kBlindFireCornerShiftM = 0.58;
constexpr double kBlindFireForwardM = 0.24;
constexpr double kBlindFireSpreadMult = 2.6;

constexpr double kCoverBraceRecoilMult = 0.40;
constexpr double kCoverBraceSwayMult = 0.35;

constexpr double kStealthBonusSillCover = 0.68;
constexpr double kStealthBonusCornerCover = 0.58;
constexpr double kStealthBonusPeeking = 0.18;

constexpr double kSightRayMaxDistM = 45.0;
constexpr double kSightBoreClearDeltaM = 0.45;
constexpr double kBoreBlockRangeM = 4.0;

[[nodiscard]] inline double stanceEyeHeight(Stance stance) noexcept {
  switch (stance) {
    case Stance::Crouching:
      return kCrouchingEyeHeightM;
    case Stance::Prone:
      return kProneEyeHeightM;
    case Stance::Standing:
    default:
      return kStandingEyeHeightM;
  }
}

[[nodiscard]] inline Vec3 horizontalForward(double yaw_rad) noexcept {
  return {-std::sin(yaw_rad), 0.0, -std::cos(yaw_rad)};
}

[[nodiscard]] inline Vec3 horizontalRight(double yaw_rad) noexcept {
  return {std::cos(yaw_rad), 0.0, -std::sin(yaw_rad)};
}

[[nodiscard]] inline double moveToward(double current,
                                       double target,
                                       double max_delta) noexcept {
  const double diff = target - current;
  if (std::abs(diff) <= max_delta || max_delta <= 0.0) {
    return target;
  }
  return current + (diff > 0.0 ? max_delta : -max_delta);
}

[[nodiscard]] inline Vec3 moveTowardVec(const Vec3& current,
                                        const Vec3& target,
                                        double max_delta) noexcept {
  const Vec3 diff = target - current;
  const double dist = length(diff);
  if (dist <= max_delta || max_delta <= 0.0 || dist <= 1e-12) {
    return target;
  }
  return current + diff * (max_delta / dist);
}

void appendRotatedBoxTriangles(std::vector<spatial::Triangle>& out,
                               const Vec3& wall_base_center,
                               double yaw_rad,
                               double local_cx,
                               double local_cy,
                               double local_cz,
                               double half_x,
                               double half_y,
                               double half_z,
                               EntityId object_id,
                               std::uint32_t layer_mask,
                               MaterialSurfaceId material,
                               double thickness_hint_m) {
  if (half_x <= 1e-6 || half_y <= 1e-6 || half_z <= 1e-6) {
    return;
  }

  const double c = std::cos(yaw_rad);
  const double s = std::sin(yaw_rad);

  const auto world_point = [&](double lx, double ly, double lz) noexcept -> Vec3 {
    return {
        wall_base_center.x + lx * c + lz * s,
        wall_base_center.y + ly,
        wall_base_center.z - lx * s + lz * c,
    };
  };

  const double x0 = local_cx - half_x;
  const double x1 = local_cx + half_x;
  const double y0 = local_cy - half_y;
  const double y1 = local_cy + half_y;
  const double z0 = local_cz - half_z;
  const double z1 = local_cz + half_z;

  const std::array<Vec3, 8> corners = {
      world_point(x0, y0, z0),
      world_point(x1, y0, z0),
      world_point(x1, y1, z0),
      world_point(x0, y1, z0),
      world_point(x0, y0, z1),
      world_point(x1, y0, z1),
      world_point(x1, y1, z1),
      world_point(x0, y1, z1),
  };

  const auto emit_quad = [&](std::size_t a,
                             std::size_t b,
                             std::size_t c_idx,
                             std::size_t d) {
    spatial::Triangle t0{};
    t0.v0 = corners[a];
    t0.v1 = corners[b];
    t0.v2 = corners[c_idx];
    t0.object_id = object_id;
    t0.layer_mask = layer_mask;
    t0.material = material;
    t0.thickness_hint_m = thickness_hint_m;
    out.push_back(t0);

    spatial::Triangle t1{};
    t1.v0 = corners[a];
    t1.v1 = corners[c_idx];
    t1.v2 = corners[d];
    t1.object_id = object_id;
    t1.layer_mask = layer_mask;
    t1.material = material;
    t1.thickness_hint_m = thickness_hint_m;
    out.push_back(t1);
  };

  // Back (-Z) and Front (+Z) faces.
  emit_quad(0, 3, 2, 1);
  emit_quad(4, 5, 6, 7);
  // Bottom (-Y) and Top (+Y) faces.
  emit_quad(0, 1, 5, 4);
  emit_quad(3, 7, 6, 2);
  // Left (-X) and Right (+X) faces.
  emit_quad(0, 4, 7, 3);
  emit_quad(1, 2, 6, 5);
}

struct CoverProbeInternal {
  CoverApertureType type = CoverApertureType::None;
  bool valid = false;
  Vec3 cover_hit_point{};
  Vec3 cover_normal{0.0, 0.0, 1.0};
  double wall_distance_m = 100.0;
  double sill_height_m = 0.0;
  double aperture_top_m = 0.0;
  bool can_peek_over = false;
  bool can_peek_left = false;
  bool can_peek_right = false;
  bool can_brace_weapon = false;
  Vec3 peek_eye_offset{};
  Vec3 brace_point{};
  double recommended_lean = 0.0;
};

[[nodiscard]] RayHit castCoverRay(const spatial::Bvh3D& bvh,
                                  const Vec3& origin,
                                  const Vec3& unit_dir,
                                  double t_max) noexcept {
  RayQuery query{};
  query.origin = origin;
  query.dir = unit_dir;
  query.t_min = 0.0;
  query.t_max = t_max;
  query.layer_mask = kCoverLayerMask;
  query.backface_cull = false;
  return bvh.raycast(query);
}

[[nodiscard]] CoverProbeInternal probeCoverApertureOnBvh(
    const spatial::Bvh3D& bvh,
    const Vec3& foot_pos,
    double yaw_rad,
    Stance stance) noexcept {
  CoverProbeInternal result{};
  if (bvh.empty()) {
    return result;
  }

  const Vec3 fwd = horizontalForward(yaw_rad);
  const Vec3 right = horizontalRight(yaw_rad);
  const double eye_h = stanceEyeHeight(stance);

  // Step 1: Cast waist and chest forward rays to detect nearby cover geometry.
  bool any_chest_hit = false;
  double best_wall_dist = 1e9;
  Vec3 best_hit_point{};
  Vec3 best_hit_normal{0.0, 0.0, 1.0};

  const std::array<double, 3> chest_heights = {0.65, 0.95, 1.25};
  for (double h : chest_heights) {
    const RayHit hit = castCoverRay(bvh, foot_pos + Vec3{0.0, h, 0.0}, fwd, kProbeReachM);
    if (hit.hit && hit.t >= kProbeMinWallDistM) {
      any_chest_hit = true;
      if (hit.t < best_wall_dist) {
        best_wall_dist = hit.t;
        best_hit_point = hit.point;
        best_hit_normal = hit.normal;
      }
    }
  }

  if (!any_chest_hit) {
    return result;
  }

  result.valid = true;
  result.wall_distance_m = best_wall_dist;
  result.cover_hit_point = best_hit_point;
  result.cover_normal = best_hit_normal;

  // Step 2: Check NarrowSlit aperture (center chest clear >= 4m, both sides blocked).
  const Vec3 narrow_origin = foot_pos + Vec3{0.0, 1.25, 0.0};
  const RayHit narrow_center = castCoverRay(bvh, narrow_origin, fwd, kSightClearDistM);
  if (!narrow_center.hit) {
    const RayHit narrow_left = castCoverRay(
        bvh, narrow_origin - right * kNarrowSlitLateralM, fwd, kProbeReachM);
    const RayHit narrow_right = castCoverRay(
        bvh, narrow_origin + right * kNarrowSlitLateralM, fwd, kProbeReachM);
    if (narrow_left.hit && narrow_left.t >= kProbeMinWallDistM &&
        narrow_right.hit && narrow_right.t >= kProbeMinWallDistM) {
      result.type = CoverApertureType::NarrowSlit;
      result.wall_distance_m = std::min(narrow_left.t, narrow_right.t);
      result.cover_hit_point =
          (narrow_left.t <= narrow_right.t) ? narrow_left.point : narrow_right.point;
      result.recommended_lean = 0.0;
      result.can_peek_over = true;
      result.can_brace_weapon = true;

      // Scan low wall below and lintel above to estimate slit sill/headroom.
      double sill_h = 0.0;
      for (double h = 0.55; h <= 1.20; h += 0.05) {
        const RayHit low_hit = castCoverRay(bvh, foot_pos + Vec3{0.0, h, 0.0}, fwd, kProbeReachM);
        if (low_hit.hit && low_hit.t >= kProbeMinWallDistM) {
          sill_h = h + 0.025;
        }
      }
      double top_h = 2.65;
      for (double h = 1.35; h <= 2.25; h += 0.05) {
        const RayHit high_hit = castCoverRay(bvh, foot_pos + Vec3{0.0, h, 0.0}, fwd, kProbeReachM);
        if (high_hit.hit && high_hit.t >= kProbeMinWallDistM) {
          top_h = h - 0.025;
          break;
        }
      }
      result.sill_height_m = sill_h;
      result.aperture_top_m = std::max(top_h, 1.35);
      result.brace_point = Vec3{result.cover_hit_point.x,
                                foot_pos.y + std::max(sill_h, 1.05),
                                result.cover_hit_point.z};
      return result;
    }
  }

  // Step 3: Scan vertical heights 0.55..2.25 to classify LowCover / WindowSill.
  constexpr int kScanCount = 18;  // 0.55 .. 2.25 in 0.10 m steps.
  std::array<bool, kScanCount> blocked{};
  int first_blocked_idx = -1;
  int first_open_idx = -1;

  for (int i = 0; i < kScanCount; ++i) {
    const double h = 0.55 + static_cast<double>(i) * 0.10;
    const RayHit hit = castCoverRay(bvh, foot_pos + Vec3{0.0, h, 0.0}, fwd, kProbeReachM);
    const bool is_blocked = hit.hit && hit.t >= kProbeMinWallDistM;
    blocked[static_cast<std::size_t>(i)] = is_blocked;
    if (is_blocked && first_blocked_idx < 0) {
      first_blocked_idx = i;
    }
    if (!is_blocked && first_blocked_idx >= 0 && first_open_idx < 0 && i > first_blocked_idx) {
      first_open_idx = i;
    }
  }

  if (first_blocked_idx >= 0 && first_open_idx >= 0) {
    double sill_top = 0.55 + static_cast<double>(first_open_idx - 1) * 0.10 + 0.05;

    // Refine sill height with a downward lip ray slightly inside the wall thickness.
    const double lip_depth = best_wall_dist + 0.06;
    const Vec3 lip_origin =
        foot_pos + fwd * lip_depth + Vec3{0.0, sill_top + 0.14, 0.0};
    const RayHit lip_hit = castCoverRay(bvh, lip_origin, Vec3{0.0, -1.0, 0.0}, 0.45);
    if (lip_hit.hit) {
      const double measured = lip_hit.point.y - foot_pos.y;
      if (measured >= 0.50 && measured <= 1.75) {
        sill_top = measured;
      }
    }

    bool has_open_aperture = false;
    double lintel_bottom = -1.0;
    for (int i = 0; i < kScanCount; ++i) {
      const double h = 0.55 + static_cast<double>(i) * 0.10;
      if (h <= sill_top + 0.04) {
        continue;
      }
      if (!blocked[static_cast<std::size_t>(i)]) {
        const RayHit sight = castCoverRay(bvh, foot_pos + Vec3{0.0, h, 0.0}, fwd, kSightClearDistM);
        if (!sight.hit) {
          has_open_aperture = true;
        }
      } else if (has_open_aperture && lintel_bottom < 0.0 && h >= sill_top + 0.30) {
        lintel_bottom = h - 0.05;
      }
    }

    if (has_open_aperture) {
      result.sill_height_m = sill_top;
      result.can_peek_over = true;
      result.can_brace_weapon = true;
      result.recommended_lean = 0.0;

      double desired_eye_rel = sill_top + kAutoPeekSillMarginM;
      if (lintel_bottom > sill_top + 0.35) {
        result.type = CoverApertureType::WindowSill;
        result.aperture_top_m = lintel_bottom;
        desired_eye_rel = std::min(desired_eye_rel, lintel_bottom - kAutoPeekLintelMarginM);
      } else {
        result.type = CoverApertureType::LowCover;
        result.aperture_top_m = std::max(sill_top + 1.30, 2.65);
      }

      const double lift = std::max(0.0, desired_eye_rel - eye_h);
      result.peek_eye_offset = Vec3{0.0, lift, 0.0};
      result.brace_point = Vec3{best_hit_point.x,
                                foot_pos.y + sill_top,
                                best_hit_point.z};
      return result;
    }
  }

  // Step 4: Check lateral left/right corner openings around a full-height wall.
  const Vec3 corner_origin = foot_pos + Vec3{0.0, 1.25, 0.0};
  const RayHit center_chest = castCoverRay(bvh, corner_origin, fwd, kProbeReachM);
  if (!center_chest.hit || center_chest.t < kProbeMinWallDistM) {
    return result;
  }

  const Vec3 left_probe = foot_pos - right * kCornerPeekLateralM;
  const Vec3 right_probe = foot_pos + right * kCornerPeekLateralM;

  const bool left_clear =
      !castCoverRay(bvh, left_probe + Vec3{0.0, 1.15, 0.0}, fwd, kSightClearDistM).hit &&
      !castCoverRay(bvh, left_probe + Vec3{0.0, 1.25, 0.0}, fwd, kSightClearDistM).hit;
  const bool right_clear =
      !castCoverRay(bvh, right_probe + Vec3{0.0, 1.15, 0.0}, fwd, kSightClearDistM).hit &&
      !castCoverRay(bvh, right_probe + Vec3{0.0, 1.25, 0.0}, fwd, kSightClearDistM).hit;

  const Vec3 lateral_check_origin = foot_pos + Vec3{0.0, 1.15, 0.0};
  const auto clampLateralShift = [&](const Vec3& lateral_unit) noexcept -> double {
    const RayHit side_hit =
        castCoverRay(bvh, lateral_check_origin, lateral_unit, kAutoPeekLateralM);
    if (side_hit.hit) {
      return std::clamp(side_hit.t - 0.12, 0.0, kAutoPeekLateralM);
    }
    return kAutoPeekLateralM;
  };

  if (left_clear) {
    const double shift = clampLateralShift(-right);
    result.type = CoverApertureType::CornerLeft;
    result.can_peek_left = true;
    result.can_brace_weapon = true;
    result.recommended_lean = -1.0;
    result.peek_eye_offset = right * (-shift);
    result.cover_hit_point = center_chest.point;
    result.wall_distance_m = center_chest.t;
    result.sill_height_m = 0.0;
    result.aperture_top_m = 2.65;
    result.brace_point =
        Vec3{left_probe.x, foot_pos.y + 1.15, left_probe.z};
    return result;
  }

  if (right_clear) {
    const double shift = clampLateralShift(right);
    result.type = CoverApertureType::CornerRight;
    result.can_peek_right = true;
    result.can_brace_weapon = true;
    result.recommended_lean = 1.0;
    result.peek_eye_offset = right * shift;
    result.cover_hit_point = center_chest.point;
    result.wall_distance_m = center_chest.t;
    result.sill_height_m = 0.0;
    result.aperture_top_m = 2.65;
    result.brace_point =
        Vec3{right_probe.x, foot_pos.y + 1.15, right_probe.z};
    return result;
  }

  // Solid wide wall with no aperture or corner opening.
  result.type = CoverApertureType::None;
  result.valid = false;
  return result;
}

}  // namespace

const char* coverApertureTypeName(CoverApertureType type) noexcept {
  switch (type) {
    case CoverApertureType::LowCover:
      return "LOW COVER";
    case CoverApertureType::WindowSill:
      return "WINDOW SILL";
    case CoverApertureType::CornerLeft:
      return "CORNER LEFT";
    case CoverApertureType::CornerRight:
      return "CORNER RIGHT";
    case CoverApertureType::NarrowSlit:
      return "NARROW SLIT";
    case CoverApertureType::None:
    default:
      return "NONE";
  }
}

double weaponBarrelLengthMeters(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 2:  // Pistol 9mm
      return 0.36;
    case 6:  // SMG 9mm
      return 0.50;
    case 7:  // 40mm Launcher
      return 0.68;
    case 1:  // Carbine 5.56
      return 0.78;
    case 5:  // Shotgun 12G
      return 0.86;
    case 3:  // DMR 7.62
      return 0.94;
    case 4:  // Bolt 7.62
      return 1.04;
    default:
      return 0.78;
  }
}

void appendTacticalWindowTriangles(std::vector<spatial::Triangle>& out,
                                   const TacticalWindowProp& win,
                                   EntityId object_id) {
  const double half_w = win.width_m * 0.5;
  const double half_ap = win.aperture_width_m * 0.5;
  const double half_t = win.thickness_m * 0.5;
  const double sill = std::max(0.0, win.sill_height_m);
  const double ap_h = std::max(0.0, win.aperture_height_m);
  const double wall_h = std::max(sill + ap_h, win.wall_height_m);

  // 1. Lower sill wall: full width, height [0 .. sill_height_m].
  if (sill > 1e-6) {
    appendRotatedBoxTriangles(out, win.center, win.yaw_rad,
                              0.0, sill * 0.5, 0.0,
                              half_w, sill * 0.5, half_t,
                              object_id, CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete, win.thickness_m);
  }

  // 2. Top lintel header: full width, height [sill + ap_h .. wall_h].
  const double lintel_bottom = sill + ap_h;
  const double lintel_height = wall_h - lintel_bottom;
  if (lintel_height > 1e-6) {
    appendRotatedBoxTriangles(out, win.center, win.yaw_rad,
                              0.0, lintel_bottom + lintel_height * 0.5, 0.0,
                              half_w, lintel_height * 0.5, half_t,
                              object_id, CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete, win.thickness_m);
  }

  // 3. Left and right jamb pillars spanning the aperture vertical range.
  const double jamb_width = half_w - half_ap;
  if (jamb_width > 1e-6 && ap_h > 1e-6) {
    const double jamb_cx = half_ap + jamb_width * 0.5;
    const double jamb_cy = sill + ap_h * 0.5;
    // Left jamb: [-width/2 .. -aperture_width/2].
    appendRotatedBoxTriangles(out, win.center, win.yaw_rad,
                              -jamb_cx, jamb_cy, 0.0,
                              jamb_width * 0.5, ap_h * 0.5, half_t,
                              object_id, CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete, win.thickness_m);
    // Right jamb: [+aperture_width/2 .. +width/2].
    appendRotatedBoxTriangles(out, win.center, win.yaw_rad,
                              jamb_cx, jamb_cy, 0.0,
                              jamb_width * 0.5, ap_h * 0.5, half_t,
                              object_id, CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete, win.thickness_m);
  }
}

void CoverApertureController::reset() {
  state_ = CoverApertureCombatState{};
  next_window_id_ = 1;
  windows_.clear();
}

std::uint32_t CoverApertureController::addTacticalWindow(
    const TacticalWindowProp& win,
    std::vector<spatial::Triangle>* out_tris,
    WorldCombatDirector* director) {
  TacticalWindowProp placed = win;
  if (placed.prop_id == 0) {
    placed.prop_id = next_window_id_++;
  } else if (placed.prop_id >= next_window_id_) {
    next_window_id_ = placed.prop_id + 1;
  }

  if (out_tris != nullptr) {
    appendTacticalWindowTriangles(
        *out_tris, placed, static_cast<EntityId>(9400u + placed.prop_id));
  }

  if (director != nullptr && placed.has_glass) {
    const double mid_y =
        placed.center.y + placed.sill_height_m + placed.aperture_height_m * 0.5;
    const Vec3 glass_center{placed.center.x, mid_y, placed.center.z};
    const double c = std::abs(std::cos(placed.yaw_rad));
    const double s = std::abs(std::sin(placed.yaw_rad));
    const double half_ap_w = placed.aperture_width_m * 0.5;
    const double glass_thick = 0.06;
    const Vec3 glass_half_extents{
        c * half_ap_w + s * glass_thick,
        placed.aperture_height_m * 0.5,
        s * half_ap_w + c * glass_thick,
    };
    placed.linked_glass_id =
        director->addBreakableGlass(glass_center, glass_half_extents);
  }

  const std::uint32_t id = placed.prop_id;
  windows_.push_back(placed);
  return id;
}

void CoverApertureController::spawnDefaultTacticalWindows(
    const Vec3& spawn_pos,
    const std::vector<double>& floor_ys,
    std::vector<spatial::Triangle>& out_tris,
    WorldCombatDirector* director) {
  windows_.clear();
  next_window_id_ = 1;

  const double ground_y = floor_ys.empty() ? spawn_pos.y : floor_ys.front();
  const bool has_upper_deck = floor_ys.size() >= 2;
  const double mid_y = has_upper_deck ? floor_ys[1] : ground_y;

  const auto make_window = [](const Vec3& pos, double yaw_rad) -> TacticalWindowProp {
    TacticalWindowProp win{};
    win.center = pos;
    win.yaw_rad = yaw_rad;
    win.width_m = 2.6;
    win.aperture_width_m = 1.25;
    win.sill_height_m = 1.05;
    win.aperture_height_m = 1.05;
    win.wall_height_m = 2.65;
    win.thickness_m = 0.24;
    win.has_glass = true;
    win.glass_broken = false;
    return win;
  };

  // Ground combat lane 1 (~11m ahead of spawn).
  addTacticalWindow(make_window(Vec3{spawn_pos.x,
                                     ground_y,
                                     spawn_pos.z - 11.0},
                                0.0),
                    &out_tris, director);

  // Ground lane 2 on the left flank (~17m ahead of spawn).
  addTacticalWindow(make_window(Vec3{spawn_pos.x - 6.2,
                                     ground_y,
                                     spawn_pos.z - 17.0},
                                0.0),
                    &out_tris, director);

  // Upper/mid deck window or right-flank corridor window.
  addTacticalWindow(make_window(Vec3{spawn_pos.x + 5.8,
                                     mid_y,
                                     spawn_pos.z - 14.0},
                                0.0),
                    &out_tris, director);

  // Far flank / deep combat lane window.
  addTacticalWindow(make_window(Vec3{spawn_pos.x + (has_upper_deck ? -5.8 : 5.8),
                                     has_upper_deck ? mid_y : ground_y,
                                     spawn_pos.z - (has_upper_deck ? 20.0 : 17.0)},
                                0.0),
                    &out_tris, director);
}

void CoverApertureController::syncWindowGlassState(
    const WorldCombatDirector& director) noexcept {
  const std::vector<BreakableGlassPanel>& panels = director.glassPanels();
  for (TacticalWindowProp& win : windows_) {
    if (!win.has_glass || win.linked_glass_id == 0) {
      continue;
    }
    for (const BreakableGlassPanel& panel : panels) {
      if (panel.id == win.linked_glass_id) {
        win.glass_broken = panel.shattered;
        break;
      }
    }
  }
}

Vec3 CoverApertureController::effectiveMuzzleOrigin(
    const Vec3& active_eye_pos,
    const Vec3& aim_dir,
    const Vec3& right_dir) const noexcept {
  if (state_.blind_fire_active) {
    return active_eye_pos + state_.blind_fire_muzzle_offset;
  }
  const Vec3 aim_unit = normalized(aim_dir, {0.0, 0.0, -1.0});
  const double r_len_sq = right_dir.x * right_dir.x + right_dir.z * right_dir.z;
  const Vec3 right_unit = (r_len_sq > 1e-12)
                              ? (right_dir * (1.0 / std::sqrt(r_len_sq)))
                              : Vec3{1.0, 0.0, 0.0};
  return active_eye_pos - Vec3{0.0, kMuzzleBelowEyeM, 0.0} +
         right_unit * kMuzzleRightOfEyeM + aim_unit * kMuzzleForwardOfEyeM;
}

void CoverApertureController::step(double dt_s,
                                   const CharacterProxyState& ch,
                                   const Vec3& base_eye_pos,
                                   const Vec3& aim_dir,
                                   std::uint16_t weapon_id,
                                   bool ads_held,
                                   bool blind_fire_held,
                                   const spatial::Bvh3D& bvh) noexcept {
  const double dt =
      (std::isfinite(dt_s) && dt_s > 0.0) ? std::clamp(dt_s, 0.0, 0.1) : 0.0;

  // Reuse the character's yaw so cover probing stays aligned with facing.
  const double yaw_rad = static_cast<double>(ch.yaw_rad);
  const Vec3 fwd = horizontalForward(yaw_rad);
  const Vec3 right = horizontalRight(yaw_rad);
  const Vec3 aim_unit = normalized(aim_dir, fwd);
  const double stance_eye_h = stanceEyeHeight(ch.stance);
  const double foot_y = base_eye_pos.y - stance_eye_h;

  // 1. Probe nearby cover and window aperture geometry on the world BVH.
  CoverProbeInternal probe{};
  if (ch.alive && !bvh.empty()) {
    const Vec3 foot_pos{ch.position.x, foot_y, ch.position.z};
    // Use character foot XZ and consistent floor elevation derived from eye.
    probe = probeCoverApertureOnBvh(bvh, foot_pos, yaw_rad, ch.stance);
  }

  const bool in_cover = (probe.valid && probe.type != CoverApertureType::None);
  state_.cover_type = in_cover ? probe.type : CoverApertureType::None;
  state_.in_cover = in_cover;
  state_.cover_hit_point = probe.cover_hit_point;
  state_.brace_point = probe.brace_point;
  state_.sill_height_m = probe.sill_height_m;
  state_.aperture_top_m = probe.aperture_top_m;
  state_.recommended_lean = probe.recommended_lean;

  // 2. Context Auto-Peek on ADS.
  const bool blind_fire_active = in_cover && blind_fire_held;
  const bool auto_peeking = in_cover && ads_held && !blind_fire_held;
  state_.auto_peeking = auto_peeking;
  state_.blind_fire_active = blind_fire_active;

  const double peek_target = auto_peeking ? 1.0 : 0.0;
  state_.peek_alpha = std::clamp(
      moveToward(state_.peek_alpha, peek_target, kPeekRatePerS * dt), 0.0, 1.0);

  Vec3 target_peek_offset{};
  if (in_cover) {
    if (probe.type == CoverApertureType::WindowSill ||
        probe.type == CoverApertureType::LowCover) {
      double desired_eye_rel = std::max(
          probe.sill_height_m + kAutoPeekSillMarginM,
          (stance_eye_h < probe.sill_height_m + 0.25)
              ? (stance_eye_h + 0.16)
              : stance_eye_h);
      if (probe.type == CoverApertureType::WindowSill &&
          probe.aperture_top_m > probe.sill_height_m + 0.25) {
        desired_eye_rel = std::min(
            desired_eye_rel, probe.aperture_top_m - kAutoPeekLintelMarginM);
      }
      const double lift_y =
          std::max(0.0, (foot_y + desired_eye_rel) - base_eye_pos.y);
      target_peek_offset = Vec3{0.0, lift_y, 0.0};
    } else if (probe.type == CoverApertureType::CornerLeft ||
               probe.type == CoverApertureType::CornerRight) {
      const double side = probe.recommended_lean;
      const Vec3 lateral_dir = right * side;
      const Vec3 side_origin = base_eye_pos;
      const RayHit side_hit =
          castCoverRay(bvh, side_origin, lateral_dir, kAutoPeekLateralM);
      const double shift =
          side_hit.hit ? std::clamp(side_hit.t - 0.12, 0.0, kAutoPeekLateralM)
                       : kAutoPeekLateralM;
      target_peek_offset = lateral_dir * shift;
    }
  }

  const Vec3 desired_eye_offset = target_peek_offset * state_.peek_alpha;
  state_.peek_eye_offset =
      moveTowardVec(state_.peek_eye_offset, desired_eye_offset, kEyeOffsetRatePerS * dt);
  state_.peek_lean_roll_rad =
      -0.10 * state_.recommended_lean * state_.peek_alpha;

  // Automatic Cover Bracing: stabilized when ADS auto-peeking or in a narrow slit.
  const bool braced =
      in_cover && (auto_peeking || (ads_held && probe.type == CoverApertureType::NarrowSlit));
  state_.cover_braced = braced;
  state_.recoil_mult = braced ? kCoverBraceRecoilMult : 1.0;
  state_.sway_mult = braced ? kCoverBraceSwayMult : 1.0;

  // 3. Head-Sheltered Blind-Fire.
  if (blind_fire_active) {
    state_.blind_fire_side = probe.recommended_lean;
    if (std::abs(probe.recommended_lean) > 0.5) {
      state_.blind_fire_muzzle_offset =
          right * (kBlindFireCornerShiftM * probe.recommended_lean) +
          fwd * kBlindFireForwardM;
    } else {
      state_.blind_fire_muzzle_offset =
          Vec3{0.0, kBlindFireOverLiftM, 0.0} + fwd * kBlindFireForwardM;
    }
    state_.blind_fire_spread_mult = kBlindFireSpreadMult;
  } else {
    state_.blind_fire_side = 0.0;
    state_.blind_fire_muzzle_offset = Vec3{};
    state_.blind_fire_spread_mult = 1.0;
  }

  // 4. Height-over-Bore Clearance and Close-Wall Weapon Tuck.
  const Vec3 active_eye = base_eye_pos + state_.peek_eye_offset;
  const Vec3 muzzle = effectiveMuzzleOrigin(active_eye, aim_unit, right);
  const double barrel_len = weaponBarrelLengthMeters(weapon_id);

  // Cast optic sightline up to 45 m.
  const RayHit sight_hit =
      castCoverRay(bvh, active_eye, aim_unit, kSightRayMaxDistM);
  const double sight_dist = sight_hit.hit ? sight_hit.t : kSightRayMaxDistM;

  // Close-wall weapon tuck check when aiming into a very close wall.
  const bool over_open_aperture =
      in_cover && (auto_peeking || blind_fire_active) &&
      probe.type != CoverApertureType::None;
  double tuck_target = 0.0;
  if (sight_hit.hit && sight_dist < barrel_len && !over_open_aperture) {
    const double denom = std::max(0.18, barrel_len * 0.65);
    tuck_target = std::clamp((barrel_len - sight_dist) / denom, 0.0, 1.0);
  }
  state_.weapon_tuck_alpha = std::clamp(
      moveToward(state_.weapon_tuck_alpha, tuck_target, kTuckRatePerS * dt), 0.0, 1.0);

  // Bore obstruction check: compare barrel ray from muzzle against eye sightline.
  bool bore_blocked = false;
  Vec3 bore_block_point{};

  if (!bvh.empty()) {
    // Check segment active_eye -> muzzle for immediate wall clipping.
    const Vec3 eye_to_muzzle = muzzle - active_eye;
    const double em_len = length(eye_to_muzzle);
    if (em_len > 1e-4) {
      const RayHit em_hit =
          castCoverRay(bvh, active_eye, eye_to_muzzle * (1.0 / em_len), em_len);
      if (em_hit.hit && em_hit.t >= 0.02 && em_hit.t < em_len - 0.02) {
        bore_blocked = true;
        bore_block_point = em_hit.point;
      }
    }

    if (!bore_blocked) {
      const double bore_probe_max = std::min(kBoreBlockRangeM, kSightRayMaxDistM);
      const RayHit bore_hit = castCoverRay(bvh, muzzle, aim_unit, bore_probe_max);
      if (bore_hit.hit && bore_hit.t >= 0.02 && bore_hit.t <= bore_probe_max &&
          sight_dist > bore_hit.t + kSightBoreClearDeltaM) {
        bore_blocked = true;
        bore_block_point = bore_hit.point;
      }
    }
  }

  state_.bore_blocked = bore_blocked;
  state_.bore_block_point = bore_block_point;

  // 5. Cover Stealth Bonus and HUD Badge/Prompt.
  if (!in_cover) {
    state_.cover_stealth_bonus = 0.0;
    state_.cover_badge.clear();
    state_.cover_prompt.clear();
  } else {
    state_.cover_badge = coverApertureTypeName(state_.cover_type);
    if (state_.blind_fire_active) {
      state_.cover_prompt = state_.cover_badge + " | HEAD-SHELTERED BLIND-FIRE";
    } else if (state_.auto_peeking) {
      state_.cover_prompt = state_.cover_badge + " | BRACED AUTO-PEEK";
    } else {
      state_.cover_prompt = state_.cover_badge + " | RMB AUTO-PEEK | ALT+LMB BLIND-FIRE";
    }

    if (!state_.auto_peeking && !state_.blind_fire_active) {
      state_.cover_stealth_bonus =
          (state_.cover_type == CoverApertureType::WindowSill ||
           state_.cover_type == CoverApertureType::LowCover)
              ? kStealthBonusSillCover
              : kStealthBonusCornerCover;
    } else {
      state_.cover_stealth_bonus = kStealthBonusPeeking;
    }
  }
}

AiCoverPeekSuggestion evaluateAiCoverPeek(const Vec3& agent_pos,
                                          double yaw_rad,
                                          Stance stance,
                                          const spatial::Bvh3D& bvh) noexcept {
  AiCoverPeekSuggestion suggestion{};
  const CoverProbeInternal probe =
      probeCoverApertureOnBvh(bvh, agent_pos, yaw_rad, stance);
  if (probe.valid && probe.type != CoverApertureType::None) {
    suggestion.has_cover = true;
    suggestion.type = probe.type;
    suggestion.lean_direction = probe.recommended_lean;
    suggestion.peek_offset = probe.peek_eye_offset;
  }
  return suggestion;
}

}  // namespace shooter::gameplay
