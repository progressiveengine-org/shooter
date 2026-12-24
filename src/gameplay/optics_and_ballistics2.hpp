// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "spatial/bvh3d.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::gameplay {

/**
 * Single calibrated ballistic stadia point on a Mil-Dot / BDC scope reticle,
 * computed using the exact quadratic-drag + gravity trajectory of the active
 * weapon, ammo type, and zeroing distance.
 */
struct BallisticReticleDropTick {
  double distance_m = 100.0;
  double drop_mrad = 0.0;     // positive = hold below center crosshair (mrad)
  double flight_time_s = 0.0;
  bool is_zero_mark = false;
};

/**
 * World-space sniper/DMR scope glint source evaluated against the viewer's eye
 * and BVH line-of-sight so scoping snipers inside dark windows betray themselves.
 */
struct ScopeGlintSource {
  EntityId owner_id = kInvalidEntityId;
  Vec3 eye_pos{};
  Vec3 aim_dir{0.0, 0.0, -1.0};
  double magnification = 4.0;
  bool hostile = true;
  double glint_intensity = 0.0;  // [0..1] computed per frame
};

struct OpticsBallisticsState {
  double target_zoom = 4.0;      // [1.0 .. 6.0] LPVO variable magnification
  double current_zoom = 4.0;     // smoothed live magnification
  double min_zoom = 1.0;
  double max_zoom = 6.0;
  bool canted_active = false;    // 45-degree backup red-dot active
  double canted_alpha = 0.0;     // [0..1] smooth roll/transition factor
  double barrel_heat = 0.0;      // [0..1] heats per shot, glows in F9 FLIR
  double mirage_sway_mult = 1.0; // >1.0 when barrel_heat > 0.72
  bool subsonic_active = false;  // true when AmmoType::Subsonic is loaded
  double zeroing_pitch_rad = 0.0;
  std::vector<BallisticReticleDropTick> reticle_drops;
};

/**
 * Computes physically calibrated reticle drop marks (in milliradians) for
 * 50m..300m given the weapon specification, ammo type, and optic zeroing range.
 */
[[nodiscard]] std::vector<BallisticReticleDropTick> computeCalibratedReticleDrops(
    const weapons::WeaponSpec& spec,
    AmmoType ammo,
    double zero_distance_m,
    double gravity_mps2 = kGravityMps2);

/**
 * Evaluates directional 3D scope glint intensity [0..1] from a scoping observer
 * toward `viewer_eye`, checking magnification, angular alignment, and BVH LOS.
 */
[[nodiscard]] double evaluateScopeGlintIntensity(const Vec3& sniper_eye,
                                                 const Vec3& sniper_aim_dir,
                                                 double magnification,
                                                 const Vec3& viewer_eye,
                                                 const spatial::Bvh3D& world,
                                                 double ambient_sun_factor = 1.0) noexcept;

/**
 * Manages Step-15 Optics 2.0 state:
 * - LPVO variable zoom (1x -> 2x -> 4x -> 6x via scroll wheel in ADS)
 * - 45-degree Canted Backup Red-Dot toggle (`T` while ADS)
 * - Calibrated ballistic Mil-Dot / BDC reticle drops tied to zeroing & AmmoType
 * - Barrel & suppressor thermal heat buildup, FLIR signature boost, and mirage
 * - 3D Scope Glint evaluation for scoping bots and remote players
 */
class OpticsBallisticsController {
 public:
  void reset() noexcept;

  /** Steps zoom smoothly (positive wheel_steps zooms in, negative zooms out). */
  double adjustZoom(int wheel_steps) noexcept;
  void setTargetZoom(double zoom) noexcept;

  /** Toggles the 45-degree canted backup micro red-dot sight. */
  bool toggleCantedSight() noexcept;
  void setCantedSight(bool active) noexcept;

  /** Adds thermal heat when firing a shot (higher gain when suppressed). */
  void onShotFired(std::uint16_t weapon_id, bool suppressed) noexcept;

  /** Advances smooth zoom, canted roll, thermal cooling, and reticle calibration. */
  void step(double dt_s,
            const weapons::WeaponSpec& spec,
            AmmoType ammo,
            double zero_distance_m,
            bool has_magnified_optic,
            bool ads_active);

  /** Computes effective vertical FOV (deg) honoring ADS, LPVO zoom, and canted mode. */
  [[nodiscard]] double effectiveFovDeg(double base_fov_deg,
                                       double ads_alpha,
                                       bool has_magnified_optic) const noexcept;

  /** Returns true when the full-screen calibrated Mil-Dot/BDC scope lens should render. */
  [[nodiscard]] bool shouldShowScopeOverlay(double ads_alpha,
                                            bool has_magnified_optic) const noexcept;

  /** Evaluates active scope glint intensities for a list of scoping candidates. */
  void updateScopeGlints(std::vector<ScopeGlintSource>& sources,
                         const Vec3& viewer_eye,
                         const spatial::Bvh3D& world,
                         double ambient_sun_factor = 1.0) const;

  [[nodiscard]] const OpticsBallisticsState& state() const noexcept { return state_; }

 private:
  OpticsBallisticsState state_{};
  std::uint16_t cached_weapon_id_ = 0;
  AmmoType cached_ammo_ = AmmoType::FMJ;
  double cached_zero_m_ = -1.0;
};

}  // namespace shooter::gameplay
