// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/optics_and_ballistics2.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace shooter::gameplay {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr double kDegToRad = kPi / 180.0;

constexpr double kAirDensityKgM3 = 1.225;
constexpr double kProjectileRefAreaM2 = 2.5e-5;
constexpr double kTrajDtS = 0.002;
constexpr int kMaxTrajSteps = 20000;

constexpr double kZoomRate = 10.0;
constexpr double kCantedRate = 11.0;
constexpr double kHeatCoolRate = 0.22;
constexpr double kHeatMirageThreshold = 0.72;
constexpr double kHeatMirageGain = 1.4;

constexpr double kGlintMinMagnification = 2.2;
constexpr double kGlintMinDistM = 3.5;
constexpr double kGlintMaxDistM = 160.0;
constexpr double kGlintCosCutoff = 0.927;
constexpr double kGlintCosRange = 0.073;
constexpr double kGlintAngularPower = 1.6;

constexpr double kReticleDistancesM[6] = {50.0, 100.0, 150.0, 200.0, 250.0, 300.0};

[[nodiscard]] double approach(double current, double target, double rate, double dt_s) noexcept {
  if (dt_s <= 0.0) {
    return current;
  }
  const double blend = 1.0 - std::exp(-rate * dt_s);
  return current + (target - current) * blend;
}

}  // namespace

std::vector<BallisticReticleDropTick> computeCalibratedReticleDrops(
    const weapons::WeaponSpec& spec,
    AmmoType ammo,
    double zero_distance_m,
    double gravity_mps2) {
  const weapons::WeaponSpec modified = applyAmmoModifiers(spec, ammo);
  const double pitch_rad = computeZeroingPitchRad(spec, ammo, zero_distance_m, gravity_mps2);
  const double g = std::max(0.0, gravity_mps2);
  const double v0 = std::max(1.0, modified.muzzle_velocity_mps);
  const double mass = std::max(1e-6, modified.projectile_mass_kg);
  const double drag_k =
      0.5 * kAirDensityKgM3 * kProjectileRefAreaM2 * std::max(0.0, modified.drag_coeff) / mass;

  double vx = v0 * std::cos(pitch_rad);
  double vy = v0 * std::sin(pitch_rad);
  double x = 0.0;
  double y = 0.0;
  double t = 0.0;

  std::vector<BallisticReticleDropTick> ticks;
  ticks.reserve(6u);
  std::size_t next_idx = 0u;

  for (int step = 0; step < kMaxTrajSteps && next_idx < 6u; ++step) {
    const double speed = std::sqrt(vx * vx + vy * vy);
    const double ax = -drag_k * speed * vx;
    const double ay = -g - drag_k * speed * vy;
    vx += ax * kTrajDtS;
    vy += ay * kTrajDtS;

    const double next_x = x + vx * kTrajDtS;
    const double next_y = y + vy * kTrajDtS;
    const double next_t = t + kTrajDtS;
    const double dx = next_x - x;

    while (next_idx < 6u && next_x >= kReticleDistancesM[next_idx]) {
      const double d = kReticleDistancesM[next_idx];
      const double frac = (dx > 1e-12) ? std::clamp((d - x) / dx, 0.0, 1.0) : 1.0;
      const double y_at = y + (next_y - y) * frac;
      const double t_at = t + (next_t - t) * frac;

      BallisticReticleDropTick tick{};
      tick.distance_m = d;
      tick.drop_mrad = (-y_at / std::max(d, 1.0)) * 1000.0;
      tick.flight_time_s = t_at;
      tick.is_zero_mark = (std::abs(d - zero_distance_m) < 1.0);
      ticks.push_back(tick);
      ++next_idx;
    }

    x = next_x;
    y = next_y;
    t = next_t;

    if (y < -50.0 && vy < 0.0) {
      break;
    }
  }

  // Extrapolate remaining ticks if trajectory fell short of 300 m.
  while (next_idx < 6u) {
    const double d = kReticleDistancesM[next_idx];
    const double t_extra = (d > x) ? (d - x) / std::max(1.0, std::abs(vx)) : 0.0;
    const double y_ext = y + vy * t_extra - 0.5 * g * t_extra * t_extra;

    BallisticReticleDropTick tick{};
    tick.distance_m = d;
    tick.drop_mrad = (-y_ext / std::max(d, 1.0)) * 1000.0;
    tick.flight_time_s = t + t_extra;
    tick.is_zero_mark = (std::abs(d - zero_distance_m) < 1.0);
    ticks.push_back(tick);
    ++next_idx;
  }

  return ticks;
}

double evaluateScopeGlintIntensity(const Vec3& sniper_eye,
                                   const Vec3& sniper_aim_dir,
                                   double magnification,
                                   const Vec3& viewer_eye,
                                   const spatial::Bvh3D& world,
                                   double ambient_sun_factor) noexcept {
  if (!std::isfinite(magnification) || magnification < kGlintMinMagnification) {
    return 0.0;
  }

  const Vec3 delta = viewer_eye - sniper_eye;
  const double dist = length(delta);
  if (!std::isfinite(dist) || dist < kGlintMinDistM || dist > kGlintMaxDistM) {
    return 0.0;
  }

  const Vec3 to_viewer = delta * (1.0 / dist);
  const Vec3 aim = normalized(sniper_aim_dir, {0.0, 0.0, -1.0});
  const double cos_angle = dot(aim, to_viewer);
  if (!(cos_angle > kGlintCosCutoff)) {
    return 0.0;
  }

  const double angular_peak =
      std::pow(std::clamp((cos_angle - kGlintCosCutoff) / kGlintCosRange, 0.0, 1.0),
               kGlintAngularPower);
  if (angular_peak <= 0.0) {
    return 0.0;
  }

  if (!world.empty()) {
    RayQuery rq{};
    rq.origin = sniper_eye + to_viewer * 0.15;
    rq.dir = to_viewer;
    rq.t_min = 1e-4;
    rq.t_max = dist - 0.25;
    rq.layer_mask = CollisionLayer::kWorldStatic |
                    CollisionLayer::kPenetrableCover |
                    CollisionLayer::kDrivable;
    if (world.anyHit(rq)) {
      return 0.0;
    }
  }

  const double mag_factor = std::clamp((magnification - 1.8) / 4.2, 0.25, 1.0);
  const double sun_factor = std::isfinite(ambient_sun_factor)
                                ? std::clamp(0.35 + 0.65 * ambient_sun_factor, 0.25, 1.0)
                                : 0.25;
  return std::clamp(angular_peak * mag_factor * sun_factor, 0.0, 1.0);
}

void OpticsBallisticsController::reset() noexcept {
  state_ = OpticsBallisticsState{};
  cached_weapon_id_ = 0;
  cached_ammo_ = AmmoType::FMJ;
  cached_zero_m_ = -1.0;
}

double OpticsBallisticsController::adjustZoom(int wheel_steps) noexcept {
  constexpr double kStops[4] = {1.0, 2.0, 4.0, 6.0};
  double z = std::clamp(state_.target_zoom, state_.min_zoom, state_.max_zoom);

  if (wheel_steps > 0) {
    for (int s = 0; s < wheel_steps; ++s) {
      for (int i = 0; i < 4; ++i) {
        if (kStops[i] > z + 1e-4 && kStops[i] <= state_.max_zoom + 1e-4) {
          z = kStops[i];
          break;
        }
      }
    }
  } else if (wheel_steps < 0) {
    for (int s = 0; s < -wheel_steps; ++s) {
      for (int i = 3; i >= 0; --i) {
        if (kStops[i] < z - 1e-4 && kStops[i] >= state_.min_zoom - 1e-4) {
          z = kStops[i];
          break;
        }
      }
    }
  }

  state_.target_zoom = std::clamp(z, state_.min_zoom, state_.max_zoom);
  return state_.target_zoom;
}

void OpticsBallisticsController::setTargetZoom(double zoom) noexcept {
  if (!std::isfinite(zoom)) {
    return;
  }
  state_.target_zoom = std::clamp(zoom, state_.min_zoom, state_.max_zoom);
}

bool OpticsBallisticsController::toggleCantedSight() noexcept {
  state_.canted_active = !state_.canted_active;
  return state_.canted_active;
}

void OpticsBallisticsController::setCantedSight(bool active) noexcept {
  state_.canted_active = active;
}

void OpticsBallisticsController::onShotFired(std::uint16_t weapon_id, bool suppressed) noexcept {
  double gain = 0.085;
  switch (weapon_id) {
    case 3:  // DMR
    case 4:  // Bolt-action rifle
    case 7:  // Grenade launcher
      gain = 0.14;
      break;
    case 2:  // Pistol
    case 6:  // SMG
      gain = 0.055;
      break;
    default:
      gain = 0.085;
      break;
  }
  if (suppressed) {
    gain = std::max(gain, 0.13);
  }
  state_.barrel_heat = std::clamp(state_.barrel_heat + gain, 0.0, 1.0);
}

void OpticsBallisticsController::step(double dt_s,
                                      const weapons::WeaponSpec& spec,
                                      AmmoType ammo,
                                      double zero_distance_m,
                                      bool has_magnified_optic,
                                      bool ads_active) {
  (void)has_magnified_optic;
  (void)ads_active;
  const double dt = std::max(0.0, dt_s);

  state_.current_zoom = std::clamp(
      approach(state_.current_zoom, state_.target_zoom, kZoomRate, dt),
      state_.min_zoom,
      state_.max_zoom);
  const double target_canted = state_.canted_active ? 1.0 : 0.0;
  state_.canted_alpha = std::clamp(
      approach(state_.canted_alpha, target_canted, kCantedRate, dt), 0.0, 1.0);

  state_.barrel_heat = std::clamp(state_.barrel_heat * std::exp(-kHeatCoolRate * dt), 0.0, 1.0);
  state_.mirage_sway_mult =
      1.0 + std::max(0.0, state_.barrel_heat - kHeatMirageThreshold) * kHeatMirageGain;

  state_.subsonic_active = ammoModifiers(ammo).is_subsonic;

  const bool calibration_changed = (spec.weapon_id != cached_weapon_id_) ||
                                   (ammo != cached_ammo_) ||
                                   (std::abs(zero_distance_m - cached_zero_m_) > 1e-6) ||
                                   state_.reticle_drops.empty();
  if (calibration_changed) {
    cached_weapon_id_ = spec.weapon_id;
    cached_ammo_ = ammo;
    cached_zero_m_ = zero_distance_m;
    state_.zeroing_pitch_rad = computeZeroingPitchRad(spec, ammo, zero_distance_m, kGravityMps2);
    state_.reticle_drops = computeCalibratedReticleDrops(spec, ammo, zero_distance_m, kGravityMps2);
  }
}

double OpticsBallisticsController::effectiveFovDeg(double base_fov_deg,
                                                   double ads_alpha,
                                                   bool has_magnified_optic) const noexcept {
  if (!(base_fov_deg > 0.0) || !std::isfinite(base_fov_deg)) {
    return base_fov_deg;
  }
  const double ads = std::clamp(std::isfinite(ads_alpha) ? ads_alpha : 0.0, 0.0, 1.0);
  const double base_rad = base_fov_deg * kDegToRad;
  const double tan_half_base = std::tan(base_rad * 0.5);

  double zoom_target = 1.25;
  if (has_magnified_optic && state_.canted_alpha <= 0.5) {
    zoom_target = state_.current_zoom;
  }

  const double zoom = std::max(1.0, std::lerp(1.0, zoom_target, ads));
  const double zoomed_rad = 2.0 * std::atan(tan_half_base / zoom);
  const double zoomed_deg = zoomed_rad * kRadToDeg;
  const double min_fov = std::min(10.0, base_fov_deg);
  return std::clamp(zoomed_deg, min_fov, base_fov_deg);
}

bool OpticsBallisticsController::shouldShowScopeOverlay(double ads_alpha,
                                                        bool has_magnified_optic) const noexcept {
  return has_magnified_optic &&
         ads_alpha > 0.65 &&
         state_.canted_alpha < 0.35 &&
         state_.current_zoom >= 1.75;
}

void OpticsBallisticsController::updateScopeGlints(std::vector<ScopeGlintSource>& sources,
                                                   const Vec3& viewer_eye,
                                                   const spatial::Bvh3D& world,
                                                   double ambient_sun_factor) const {
  for (ScopeGlintSource& src : sources) {
    src.glint_intensity = evaluateScopeGlintIntensity(
        src.eye_pos,
        src.aim_dir,
        src.magnification,
        viewer_eye,
        world,
        ambient_sun_factor);
  }
}

}  // namespace shooter::gameplay
