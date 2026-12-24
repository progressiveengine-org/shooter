// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-15 Optics 2.0 & Ballistics regression coverage:
// - Subsonic ammunition modifiers & labels,
// - Calibrated Mil-Dot / BDC reticle drops (zeroing, drag, Subsonic drop),
// - LPVO zoom steps, perspective FOV, and 45-degree canted backup sight,
// - Barrel/suppressor thermal heat buildup, cooling, and mirage sway,
// - 3D Scope Glint angular cone, range/magnification gating, and BVH occlusion.
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "gameplay/optics_and_ballistics2.hpp"
#include "spatial/bvh3d.hpp"
#include "weapons/weapon_core.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::weapons;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

const BallisticReticleDropTick* findTick(const std::vector<BallisticReticleDropTick>& ticks,
                                         double dist) {
  for (const BallisticReticleDropTick& t : ticks) {
    if (std::abs(t.distance_m - dist) < 1e-6) {
      return &t;
    }
  }
  return nullptr;
}

void testSubsonicAmmoModifiers() {
  const AmmoBallisticModifiers sub = ammoModifiers(AmmoType::Subsonic);
  assert(std::string(sub.code) == "SUB");
  assert(nearlyEqual(sub.damage_scale, 0.88));
  assert(nearlyEqual(sub.armor_pen_scale, 0.78));
  assert(nearlyEqual(sub.velocity_scale, 0.42));
  assert(nearlyEqual(sub.drag_scale, 1.15));
  assert(nearlyEqual(sub.wear_scale, 0.90));
  assert(!sub.tracer_glow);
  assert(sub.is_subsonic);
  assert(std::string(ammoTypeLabel(AmmoType::Subsonic)) == "SUBSONIC");

  // Existing ammo types remain non-subsonic.
  assert(!ammoModifiers(AmmoType::FMJ).is_subsonic);
  assert(!ammoModifiers(AmmoType::AP).is_subsonic);
  assert(!ammoModifiers(AmmoType::HP).is_subsonic);
  assert(!ammoModifiers(AmmoType::Tracer).is_subsonic);

  const WeaponSpec carbine = presetCarbine556();
  const WeaponSpec fmj = applyAmmoModifiers(carbine, AmmoType::FMJ);
  const WeaponSpec sub_spec = applyAmmoModifiers(carbine, AmmoType::Subsonic);
  assert(sub_spec.muzzle_velocity_mps < fmj.muzzle_velocity_mps * 0.5);
  assert(sub_spec.muzzle_velocity_mps < 400.0);
  assert(sub_spec.drag_coeff > fmj.drag_coeff);
  assert(sub_spec.base_damage < fmj.base_damage);
  assert(sub_spec.wear_per_shot < fmj.wear_per_shot);

  std::printf("[PASS] Subsonic ammo modifiers and label\n");
}

void testCalibratedReticleDrops() {
  const WeaponSpec carbine = presetCarbine556();
  const WeaponSpec bolt = presetBoltRifle762();

  const auto fmj_100 = computeCalibratedReticleDrops(carbine, AmmoType::FMJ, 100.0);
  assert(fmj_100.size() == 6u);
  const double expected_dists[6] = {50.0, 100.0, 150.0, 200.0, 250.0, 300.0};
  for (std::size_t i = 0; i < 6u; ++i) {
    assert(nearlyEqual(fmj_100[i].distance_m, expected_dists[i]));
    assert(fmj_100[i].flight_time_s > 0.0);
    assert(std::isfinite(fmj_100[i].drop_mrad));
    assert(fmj_100[i].is_zero_mark == (std::abs(expected_dists[i] - 100.0) < 1.0));
    if (i > 0u) {
      assert(fmj_100[i].flight_time_s > fmj_100[i - 1u].flight_time_s);
    }
  }

  const BallisticReticleDropTick* fmj_100m_100 = findTick(fmj_100, 100.0);
  const BallisticReticleDropTick* fmj_100m_200 = findTick(fmj_100, 200.0);
  const BallisticReticleDropTick* fmj_100m_300 = findTick(fmj_100, 300.0);
  assert(fmj_100m_100 != nullptr && fmj_100m_200 != nullptr && fmj_100m_300 != nullptr);
  assert(std::abs(fmj_100m_100->drop_mrad) < 0.5);
  assert(fmj_100m_200->drop_mrad > 0.0);
  assert(fmj_100m_300->drop_mrad > fmj_100m_200->drop_mrad);

  // Subsonic rounds drop substantially more at 300 m than FMJ.
  const auto sub_100 = computeCalibratedReticleDrops(carbine, AmmoType::Subsonic, 100.0);
  const BallisticReticleDropTick* sub_100m_100 = findTick(sub_100, 100.0);
  const BallisticReticleDropTick* sub_100m_300 = findTick(sub_100, 300.0);
  assert(sub_100m_100 != nullptr && sub_100m_300 != nullptr);
  assert(std::abs(sub_100m_100->drop_mrad) < 0.6);
  assert(sub_100m_300->drop_mrad > fmj_100m_300->drop_mrad * 2.0);
  assert(sub_100m_300->flight_time_s > fmj_100m_300->flight_time_s);

  // Zeroing 100 m vs 300 m shifts drop curve appropriately.
  const auto fmj_300 = computeCalibratedReticleDrops(carbine, AmmoType::FMJ, 300.0);
  const BallisticReticleDropTick* fmj_300m_100 = findTick(fmj_300, 100.0);
  const BallisticReticleDropTick* fmj_300m_300 = findTick(fmj_300, 300.0);
  assert(fmj_300m_100 != nullptr && fmj_300m_300 != nullptr);
  assert(fmj_300m_100->is_zero_mark == false);
  assert(fmj_300m_300->is_zero_mark == true);
  assert(fmj_300m_100->drop_mrad < 0.0);
  assert(fmj_300m_300->drop_mrad < fmj_100m_300->drop_mrad);
  assert(std::abs(fmj_300m_300->drop_mrad) < 0.6);

  // Bolt-action preset calibration at 200 m.
  const auto bolt_200 = computeCalibratedReticleDrops(bolt, AmmoType::FMJ, 200.0);
  const BallisticReticleDropTick* bolt_200m_200 = findTick(bolt_200, 200.0);
  assert(bolt_200m_200 != nullptr);
  assert(bolt_200m_200->is_zero_mark == true);
  assert(std::abs(bolt_200m_200->drop_mrad) < 0.2);

  std::printf("[PASS] Calibrated Mil-Dot / BDC reticle drops\n");
}

void testLpvoZoomCantedAndFov() {
  OpticsBallisticsController ctrl;
  const WeaponSpec carbine = presetCarbine556();

  ctrl.reset();
  assert(nearlyEqual(ctrl.state().target_zoom, 4.0));
  assert(nearlyEqual(ctrl.state().current_zoom, 4.0));

  // Stepping down 4 -> 2 -> 1 and clamping at 1.
  assert(nearlyEqual(ctrl.adjustZoom(-1), 2.0));
  assert(nearlyEqual(ctrl.adjustZoom(-1), 1.0));
  assert(nearlyEqual(ctrl.adjustZoom(-1), 1.0));

  // Stepping up 1 -> 2 -> 4 -> 6 and clamping at 6.
  assert(nearlyEqual(ctrl.adjustZoom(1), 2.0));
  assert(nearlyEqual(ctrl.adjustZoom(1), 4.0));
  assert(nearlyEqual(ctrl.adjustZoom(1), 6.0));
  assert(nearlyEqual(ctrl.adjustZoom(1), 6.0));

  // Zoom smoothing.
  ctrl.reset();
  ctrl.setTargetZoom(6.0);
  ctrl.step(0.016, carbine, AmmoType::FMJ, 100.0, true, true);
  assert(ctrl.state().current_zoom > 4.0 && ctrl.state().current_zoom < 6.0);
  for (int i = 0; i < 120; ++i) {
    ctrl.step(0.016, carbine, AmmoType::FMJ, 100.0, true, true);
  }
  assert(std::abs(ctrl.state().current_zoom - 6.0) < 0.01);

  // Effective FOV: hipfire, magnified ADS, and in ADS with 1.25x red dot.
  constexpr double kPi = 3.14159265358979323846;
  ctrl.reset();
  ctrl.setTargetZoom(4.0);
  for (int i = 0; i < 120; ++i) {
    ctrl.step(0.016, carbine, AmmoType::FMJ, 100.0, true, true);
  }
  assert(nearlyEqual(ctrl.state().current_zoom, 4.0, 1e-3));
  assert(nearlyEqual(ctrl.effectiveFovDeg(90.0, 0.0, true), 90.0, 1e-4));

  const double expected_4x_fov =
      2.0 * std::atan(std::tan(90.0 * 0.5 * kPi / 180.0) / 4.0) * 180.0 / kPi;
  const double fov_4x = ctrl.effectiveFovDeg(90.0, 1.0, true);
  assert(nearlyEqual(fov_4x, expected_4x_fov, 1e-3));
  assert(fov_4x > 10.0 && fov_4x < 90.0);

  const double expected_reddot_fov =
      2.0 * std::atan(std::tan(90.0 * 0.5 * kPi / 180.0) / 1.25) * 180.0 / kPi;
  const double fov_reddot = ctrl.effectiveFovDeg(90.0, 1.0, false);
  assert(nearlyEqual(fov_reddot, expected_reddot_fov, 1e-3));
  assert(fov_reddot > fov_4x && fov_reddot < 90.0);

  // Scope overlay visibility gating.
  assert(ctrl.shouldShowScopeOverlay(0.9, true));
  assert(!ctrl.shouldShowScopeOverlay(0.5, true));
  assert(!ctrl.shouldShowScopeOverlay(0.9, false));

  // 45-degree canted sight smoothly disables scope overlay and switches FOV.
  assert(ctrl.toggleCantedSight());
  assert(ctrl.state().canted_active);
  for (int i = 0; i < 12; ++i) {
    ctrl.step(0.016, carbine, AmmoType::FMJ, 100.0, true, true);
  }
  assert(ctrl.state().canted_alpha > 0.35);
  assert(!ctrl.shouldShowScopeOverlay(0.95, true));
  assert(nearlyEqual(ctrl.effectiveFovDeg(90.0, 1.0, true), expected_reddot_fov, 1e-3));

  // Turning canted off restores magnified scope overlay.
  assert(!ctrl.toggleCantedSight());
  for (int i = 0; i < 60; ++i) {
    ctrl.step(0.016, carbine, AmmoType::FMJ, 100.0, true, true);
  }
  assert(ctrl.state().canted_alpha < 0.35);
  assert(ctrl.shouldShowScopeOverlay(0.95, true));

  // Zooming to 1x disables scope overlay.
  ctrl.setTargetZoom(1.0);
  for (int i = 0; i < 120; ++i) {
    ctrl.step(0.016, carbine, AmmoType::FMJ, 100.0, true, true);
  }
  assert(ctrl.state().current_zoom < 1.75);
  assert(!ctrl.shouldShowScopeOverlay(0.95, true));

  std::printf("[PASS] LPVO zoom steps, canted sight, and perspective FOV\n");
}

void testBarrelHeatAndCalibrationState() {
  OpticsBallisticsController ctrl;
  const WeaponSpec carbine = presetCarbine556();

  ctrl.reset();
  assert(nearlyEqual(ctrl.state().barrel_heat, 0.0));
  assert(nearlyEqual(ctrl.state().mirage_sway_mult, 1.0));

  // Suppressed carbine heats faster than unsuppressed.
  ctrl.onShotFired(1, false);
  const double unsuppressed_heat = ctrl.state().barrel_heat;
  assert(nearlyEqual(unsuppressed_heat, 0.085));

  ctrl.reset();
  ctrl.onShotFired(1, true);
  const double suppressed_heat = ctrl.state().barrel_heat;
  assert(nearlyEqual(suppressed_heat, 0.13));
  assert(suppressed_heat > unsuppressed_heat);

  // Weapon-class heat gains.
  ctrl.reset();
  ctrl.onShotFired(4, false);
  assert(nearlyEqual(ctrl.state().barrel_heat, 0.14));

  ctrl.reset();
  ctrl.onShotFired(6, false);
  assert(nearlyEqual(ctrl.state().barrel_heat, 0.055));

  // Heating above mirage threshold boosts sway multiplier.
  ctrl.reset();
  for (int i = 0; i < 10; ++i) {
    ctrl.onShotFired(1, true);
  }
  assert(nearlyEqual(ctrl.state().barrel_heat, 1.0));
  ctrl.step(0.016, carbine, AmmoType::Subsonic, 200.0, true, true);
  assert(ctrl.state().barrel_heat > 0.72 && ctrl.state().barrel_heat <= 1.0);
  assert(ctrl.state().mirage_sway_mult > 1.0);
  assert(ctrl.state().subsonic_active);
  assert(!ctrl.state().reticle_drops.empty());
  assert(ctrl.state().zeroing_pitch_rad > 0.0);

  // Cooling over time and Subsonic state toggling.
  const double heat_before = ctrl.state().barrel_heat;
  ctrl.step(2.0, carbine, AmmoType::FMJ, 200.0, true, true);
  assert(ctrl.state().barrel_heat < heat_before);
  assert(!ctrl.state().subsonic_active);

  // Calibration recomputes when zeroing changes.
  const double pitch_200 = ctrl.state().zeroing_pitch_rad;
  ctrl.step(0.016, carbine, AmmoType::FMJ, 300.0, true, true);
  assert(ctrl.state().zeroing_pitch_rad > pitch_200);

  std::printf("[PASS] Barrel/suppressor heat, cooling, mirage, and reticle calibration\n");
}

void testScopeGlint() {
  spatial::Bvh3D empty_world;
  const Vec3 sniper_eye{0.0, 1.5, 0.0};
  const Vec3 viewer_eye{0.0, 1.5, -50.0};
  const Vec3 aim_at_viewer{0.0, 0.0, -1.0};

  // Strong on-axis glint within range and magnification threshold.
  const double axis_4x = evaluateScopeGlintIntensity(
      sniper_eye, aim_at_viewer, 4.0, viewer_eye, empty_world, 1.0);
  assert(axis_4x > 0.4 && axis_4x <= 1.0);

  const double axis_6x = evaluateScopeGlintIntensity(
      sniper_eye, aim_at_viewer, 6.0, viewer_eye, empty_world, 1.0);
  assert(axis_6x >= axis_4x);
  assert(nearlyEqual(axis_6x, 1.0, 1e-4));

  // Low magnification (< 2.2) gives zero glint.
  assert(nearlyEqual(evaluateScopeGlintIntensity(
                         sniper_eye, aim_at_viewer, 2.0, viewer_eye, empty_world, 1.0),
                     0.0));

  // Distance bounds: too close (< 3.5 m) and too far (> 160 m).
  const Vec3 too_close{0.0, 1.5, -2.0};
  const Vec3 too_far{0.0, 1.5, -200.0};
  assert(nearlyEqual(evaluateScopeGlintIntensity(
                         sniper_eye, aim_at_viewer, 4.0, too_close, empty_world, 1.0),
                     0.0));
  assert(nearlyEqual(evaluateScopeGlintIntensity(
                         sniper_eye, aim_at_viewer, 4.0, too_far, empty_world, 1.0),
                     0.0));

  // Looking away (backward or 45 deg off-axis) gives zero glint.
  const Vec3 away{0.0, 0.0, 1.0};
  assert(nearlyEqual(evaluateScopeGlintIntensity(
                         sniper_eye, away, 4.0, viewer_eye, empty_world, 1.0),
                     0.0));
  const Vec3 off_45{
      std::sin(45.0 * 3.14159265358979323846 / 180.0),
      0.0,
      -std::cos(45.0 * 3.14159265358979323846 / 180.0)};
  assert(nearlyEqual(evaluateScopeGlintIntensity(
                         sniper_eye, off_45, 4.0, viewer_eye, empty_world, 1.0),
                     0.0));

  // Partial angle inside 22-degree cone gives intermediate intensity.
  const double rad_10 = 10.0 * 3.14159265358979323846 / 180.0;
  const Vec3 off_10{std::sin(rad_10), 0.0, -std::cos(rad_10)};
  const double axis_10 = evaluateScopeGlintIntensity(
      sniper_eye, off_10, 4.0, viewer_eye, empty_world, 1.0);
  assert(axis_10 > 0.0 && axis_10 < axis_4x);

  // Lower ambient sun factor dims glint without zeroing it.
  const double dim_sun = evaluateScopeGlintIntensity(
      sniper_eye, aim_at_viewer, 4.0, viewer_eye, empty_world, 0.0);
  assert(dim_sun > 0.0 && dim_sun < axis_4x);

  // BVH wall between sniper and viewer completely occludes glint.
  std::vector<spatial::Triangle> tris;
  spatial::appendBoxTriangles(tris,
                              Vec3{0.0, 1.5, -25.0},
                              Vec3{5.0, 3.0, 0.25},
                              9001,
                              CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete,
                              0.5);
  spatial::Bvh3D occluded_world;
  occluded_world.build(std::move(tris));
  const double blocked = evaluateScopeGlintIntensity(
      sniper_eye, aim_at_viewer, 4.0, viewer_eye, occluded_world, 1.0);
  assert(nearlyEqual(blocked, 0.0));

  // updateScopeGlints fills every source's intensity.
  std::vector<ScopeGlintSource> sources;
  ScopeGlintSource visible{};
  visible.owner_id = 101;
  visible.eye_pos = sniper_eye;
  visible.aim_dir = aim_at_viewer;
  visible.magnification = 4.0;
  visible.hostile = true;
  sources.push_back(visible);

  ScopeGlintSource hidden{};
  hidden.owner_id = 102;
  hidden.eye_pos = sniper_eye;
  hidden.aim_dir = away;
  hidden.magnification = 4.0;
  hidden.hostile = true;
  sources.push_back(hidden);

  OpticsBallisticsController ctrl;
  ctrl.updateScopeGlints(sources, viewer_eye, empty_world, 1.0);
  assert(sources.size() == 2u);
  assert(sources[0].glint_intensity > 0.4);
  assert(nearlyEqual(sources[1].glint_intensity, 0.0));

  ctrl.updateScopeGlints(sources, viewer_eye, occluded_world, 1.0);
  assert(nearlyEqual(sources[0].glint_intensity, 0.0));

  std::printf("[PASS] 3D Scope Glint angular, distance, and BVH occlusion\n");
}

}  // namespace

int main() {
  testSubsonicAmmoModifiers();
  testCalibratedReticleDrops();
  testLpvoZoomCantedAndFov();
  testBarrelHeatAndCalibrationState();
  testScopeGlint();
  std::printf("optics_and_ballistics2_test passed\n");
  return 0;
}
