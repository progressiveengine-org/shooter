// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/cover_and_aperture.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::spatial;

constexpr double kDt = 1.0 / 60.0;

[[nodiscard]] bool near(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps;
}

[[nodiscard]] RayHit castWorldRay(const Bvh3D& bvh,
                                  const Vec3& origin,
                                  const Vec3& dir,
                                  double max_dist = 50.0) {
  RayQuery query{};
  query.origin = origin;
  query.dir = normalized(dir);
  query.t_min = 0.0;
  query.t_max = max_dist;
  query.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
  return bvh.raycast(query);
}

/** Appends an axis-aligned solid concrete box into `out`. */
void addSolidBox(std::vector<Triangle>& out,
                 const Vec3& min_pt,
                 const Vec3& max_pt,
                 EntityId object_id = 8000) {
  const Vec3 center = (min_pt + max_pt) * 0.5;
  const Vec3 half = (max_pt - min_pt) * 0.5;
  appendBoxTriangles(out, center, half, object_id,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete,
                     (max_pt.z - min_pt.z));
}

// ---------------------------------------------------------------------------
// 1. Naming & weapon barrel lengths
// ---------------------------------------------------------------------------

void testNamesAndWeaponBarrelLengths() {
  assert(std::string(coverApertureTypeName(CoverApertureType::None)) == "NONE");
  assert(std::string(coverApertureTypeName(CoverApertureType::LowCover)) == "LOW COVER");
  assert(std::string(coverApertureTypeName(CoverApertureType::WindowSill)) == "WINDOW SILL");
  assert(std::string(coverApertureTypeName(CoverApertureType::CornerLeft)) == "CORNER LEFT");
  assert(std::string(coverApertureTypeName(CoverApertureType::CornerRight)) == "CORNER RIGHT");
  assert(std::string(coverApertureTypeName(CoverApertureType::NarrowSlit)) == "NARROW SLIT");

  assert(near(weaponBarrelLengthMeters(2), 0.36));
  assert(near(weaponBarrelLengthMeters(6), 0.50));
  assert(near(weaponBarrelLengthMeters(7), 0.68));
  assert(near(weaponBarrelLengthMeters(1), 0.78));
  assert(near(weaponBarrelLengthMeters(5), 0.86));
  assert(near(weaponBarrelLengthMeters(3), 0.94));
  assert(near(weaponBarrelLengthMeters(4), 1.04));
  assert(near(weaponBarrelLengthMeters(99), 0.78));
}

// ---------------------------------------------------------------------------
// 2. Tactical window geometry & aperture openness
// ---------------------------------------------------------------------------

void testTacticalWindowGeometry() {
  TacticalWindowProp win{};
  win.center = {0.0, 0.0, -5.0};
  win.yaw_rad = 0.0;
  win.width_m = 2.6;
  win.aperture_width_m = 1.2;
  win.sill_height_m = 1.05;
  win.aperture_height_m = 1.05;
  win.wall_height_m = 2.65;
  win.thickness_m = 0.24;

  std::vector<Triangle> tris;
  appendTacticalWindowTriangles(tris, win, 9401);
  assert(!tris.empty());
  for (const Triangle& t : tris) {
    assert(t.layer_mask == CollisionLayer::kWorldStatic);
    assert(t.material == MaterialSurfaceId::Concrete);
    assert(t.object_id == 9401);
  }

  Bvh3D bvh;
  bvh.build(std::move(tris));

  // Center window opening must be completely open.
  const RayHit center_hit =
      castWorldRay(bvh, {0.0, 1.55, 0.0}, {0.0, 0.0, -1.0}, 20.0);
  assert(!center_hit.hit);

  // Lower sill blocks ray at y = 0.70.
  const RayHit sill_hit =
      castWorldRay(bvh, {0.0, 0.70, 0.0}, {0.0, 0.0, -1.0}, 20.0);
  assert(sill_hit.hit);
  assert(sill_hit.material == MaterialSurfaceId::Concrete);
  assert(near(sill_hit.point.z, -5.0 + 0.12, 1e-4));

  // Left jamb blocks ray at x = -0.90, y = 1.55.
  const RayHit left_jamb_hit =
      castWorldRay(bvh, {-0.90, 1.55, 0.0}, {0.0, 0.0, -1.0}, 20.0);
  assert(left_jamb_hit.hit);
  assert(left_jamb_hit.material == MaterialSurfaceId::Concrete);

  // Right jamb blocks ray at x = +0.90, y = 1.55.
  const RayHit right_jamb_hit =
      castWorldRay(bvh, {0.90, 1.55, 0.0}, {0.0, 0.0, -1.0}, 20.0);
  assert(right_jamb_hit.hit);
  assert(right_jamb_hit.material == MaterialSurfaceId::Concrete);

  // Top lintel blocks ray at y = 2.40.
  const RayHit lintel_hit =
      castWorldRay(bvh, {0.0, 2.40, 0.0}, {0.0, 0.0, -1.0}, 20.0);
  assert(lintel_hit.hit);
  assert(lintel_hit.material == MaterialSurfaceId::Concrete);

  // Rotated window at 25 degrees must also keep its aperture open along rotated forward.
  TacticalWindowProp rotated = win;
  rotated.yaw_rad = 0.4363323129985824;  // ~25 deg
  std::vector<Triangle> rot_tris;
  appendTacticalWindowTriangles(rot_tris, rotated, 9402);
  Bvh3D rot_bvh;
  rot_bvh.build(std::move(rot_tris));

  const double yaw = rotated.yaw_rad;
  const Vec3 fwd{-std::sin(yaw), 0.0, -std::cos(yaw)};
  const Vec3 start = rotated.center - fwd * 4.0;
  const RayHit rot_open_hit =
      castWorldRay(rot_bvh, start + Vec3{0.0, 1.55, 0.0}, fwd, 10.0);
  assert(!rot_open_hit.hit);
  const RayHit rot_sill_hit =
      castWorldRay(rot_bvh, start + Vec3{0.0, 0.70, 0.0}, fwd, 10.0);
  assert(rot_sill_hit.hit);
}

// ---------------------------------------------------------------------------
// 3. Default tactical windows & glass state sync
// ---------------------------------------------------------------------------

void testDefaultTacticalWindowsAndGlassSync() {
  CoverApertureController controller;
  WorldCombatDirector director;
  std::vector<Triangle> tris;
  controller.spawnDefaultTacticalWindows({0.0, 0.0, 6.0}, {0.0, 3.85, 6.85}, tris, &director);

  assert(controller.windows().size() == 4);
  assert(director.glassPanels().size() == 4);
  assert(!tris.empty());
  for (std::size_t i = 0; i < controller.windows().size(); ++i) {
    assert(controller.windows()[i].linked_glass_id != 0);
    assert(!controller.windows()[i].glass_broken);
  }
  controller.syncWindowGlassState(director);
  for (const TacticalWindowProp& w : controller.windows()) {
    assert(!w.glass_broken);
  }
}

// ---------------------------------------------------------------------------
// 4. Window sill auto-peek, cover bracing, and Height-over-Bore clearance
// ---------------------------------------------------------------------------

void testWindowSillAutoPeekAndBoreClearance() {
  TacticalWindowProp win{};
  win.center = {0.0, 0.0, -1.2};
  win.yaw_rad = 0.0;
  win.width_m = 2.6;
  win.aperture_width_m = 1.2;
  win.sill_height_m = 1.05;
  win.aperture_height_m = 1.05;
  win.wall_height_m = 2.65;
  win.thickness_m = 0.24;

  std::vector<Triangle> tris;
  appendTacticalWindowTriangles(tris, win, 9403);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  CoverApertureController controller;
  CharacterProxyState ch{};
  ch.entity_id = 1;
  ch.position = {0.0, 0.0, 0.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Crouching;
  ch.alive = true;

  const Vec3 base_eye{0.0, 1.15, 0.0};
  const Vec3 aim_dir{0.0, 0.0, -1.0};

  // Crouching behind window sill without ADS: detected WindowSill, stealth bonus, bore blocked by sill.
  for (int i = 0; i < 6; ++i) {
    controller.step(kDt, ch, base_eye, aim_dir, 1, false, false, bvh);
  }
  CoverApertureCombatState st = controller.state();
  assert(st.in_cover);
  assert(st.cover_type == CoverApertureType::WindowSill);
  assert(!st.auto_peeking);
  assert(st.cover_stealth_bonus >= 0.5);
  assert(st.bore_blocked);
  assert(!st.cover_braced);
  assert(near(st.recoil_mult, 1.0));
  assert(st.cover_badge == "WINDOW SILL");
  assert(st.cover_prompt.find("RMB AUTO-PEEK") != std::string::npos);

  // Hold ADS: auto-peek lifts eye over sill, braces cover, and clears bore obstruction.
  for (int i = 0; i < 25; ++i) {
    controller.step(kDt, ch, base_eye, aim_dir, 1, true, false, bvh);
  }
  st = controller.state();
  assert(st.in_cover);
  assert(st.auto_peeking);
  assert(st.peek_alpha > 0.95);
  assert(st.peek_eye_offset.y > 0.15);
  assert(st.cover_braced);
  assert(near(st.recoil_mult, 0.40));
  assert(near(st.sway_mult, 0.35));
  assert(!st.bore_blocked);
  assert(st.cover_stealth_bonus <= 0.20);

  // Release ADS: smoothly drops back behind cover.
  for (int i = 0; i < 25; ++i) {
    controller.step(kDt, ch, base_eye, aim_dir, 1, false, false, bvh);
  }
  st = controller.state();
  assert(!st.auto_peeking);
  assert(st.peek_alpha < 0.05);
  assert(std::fabs(st.peek_eye_offset.y) < 0.02);
  assert(st.bore_blocked);
}

// ---------------------------------------------------------------------------
// 5. Corner auto-peek & head-sheltered Blind-Fire
// ---------------------------------------------------------------------------

void testCornerAutoPeekAndBlindFire() {
  // Wall on the left (-X) ending at x = 0.0; open corner on the right (+X).
  std::vector<Triangle> tris;
  addSolidBox(tris, {-2.5, 0.0, -1.2}, {0.0, 2.65, -0.96}, 8100);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  CoverApertureController controller;
  CharacterProxyState ch{};
  ch.entity_id = 1;
  ch.position = {-0.35, 0.0, 0.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.alive = true;

  const Vec3 base_eye{-0.35, 1.62, 0.0};
  const Vec3 aim_dir{0.0, 0.0, -1.0};

  // ADS auto-peeks right around the corner.
  for (int i = 0; i < 25; ++i) {
    controller.step(kDt, ch, base_eye, aim_dir, 1, true, false, bvh);
  }
  CoverApertureCombatState st = controller.state();
  assert(st.in_cover);
  assert(st.cover_type == CoverApertureType::CornerRight);
  assert(st.recommended_lean > 0.5);
  assert(st.auto_peeking);
  assert(st.peek_eye_offset.x > 0.30);
  assert(st.peek_lean_roll_rad < -0.05);
  assert(st.cover_braced);

  // Blind-fire forces head back behind wall while muzzle extends around corner.
  for (int i = 0; i < 25; ++i) {
    controller.step(kDt, ch, base_eye, aim_dir, 1, true, true, bvh);
  }
  st = controller.state();
  assert(st.in_cover);
  assert(st.cover_type == CoverApertureType::CornerRight);
  assert(st.blind_fire_active);
  assert(!st.auto_peeking);
  assert(st.peek_alpha < 0.05);
  assert(std::fabs(st.peek_eye_offset.x) < 0.02);
  assert(st.blind_fire_side > 0.5);
  assert(st.blind_fire_spread_mult >= 2.5);

  const Vec3 active_eye = base_eye + st.peek_eye_offset;
  const Vec3 right_dir{1.0, 0.0, 0.0};
  const Vec3 muzzle = controller.effectiveMuzzleOrigin(active_eye, aim_dir, right_dir);
  assert(muzzle.x > active_eye.x + 0.45);
  assert(muzzle.z < active_eye.z - 0.15);
}

// ---------------------------------------------------------------------------
// 6. Close-wall weapon tuck: Bolt Rifle vs Pistol
// ---------------------------------------------------------------------------

void testCloseWallWeaponTuck() {
  std::vector<Triangle> tris;
  // Wide solid wall at z = -0.40.
  addSolidBox(tris, {-3.0, 0.0, -0.60}, {3.0, 3.0, -0.40}, 8200);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  CharacterProxyState ch{};
  ch.entity_id = 1;
  ch.position = {0.0, 0.0, 0.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.alive = true;

  const Vec3 base_eye{0.0, 1.62, 0.0};
  const Vec3 aim_dir{0.0, 0.0, -1.0};

  // Bolt Rifle (1.04 m) must tuck substantially at 0.40 m from wall.
  CoverApertureController bolt_ctrl;
  for (int i = 0; i < 20; ++i) {
    bolt_ctrl.step(kDt, ch, base_eye, aim_dir, 4, false, false, bvh);
  }
  assert(bolt_ctrl.state().weapon_tuck_alpha > 0.5);

  // Compact Pistol 9mm (0.36 m) stays virtually un-tucked at 0.40 m.
  CoverApertureController pistol_ctrl;
  for (int i = 0; i < 20; ++i) {
    pistol_ctrl.step(kDt, ch, base_eye, aim_dir, 2, false, false, bvh);
  }
  assert(pistol_ctrl.state().weapon_tuck_alpha < 0.1);
}

// ---------------------------------------------------------------------------
// 7. AI cover peek evaluation
// ---------------------------------------------------------------------------

void testAiCoverPeek() {
  // Window frame ahead along -Z.
  TacticalWindowProp win{};
  win.center = {0.0, 0.0, -1.2};
  win.yaw_rad = 0.0;
  win.sill_height_m = 1.05;
  win.aperture_height_m = 1.05;

  std::vector<Triangle> tris;
  appendTacticalWindowTriangles(tris, win, 9404);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  const AiCoverPeekSuggestion sill_sugg =
      evaluateAiCoverPeek({0.0, 0.0, 0.0}, 0.0, Stance::Crouching, bvh);
  assert(sill_sugg.has_cover);
  assert(sill_sugg.type == CoverApertureType::WindowSill);
  assert(near(sill_sugg.lean_direction, 0.0, 1e-6));
  assert(sill_sugg.peek_offset.y > 0.05);

  // Corner wall on left ending at x = 0.0.
  std::vector<Triangle> corner_tris;
  addSolidBox(corner_tris, {-2.5, 0.0, -1.2}, {0.0, 2.65, -0.96}, 8201);
  Bvh3D corner_bvh;
  corner_bvh.build(std::move(corner_tris));

  const AiCoverPeekSuggestion right_corner =
      evaluateAiCoverPeek({-0.35, 0.0, 0.0}, 0.0, Stance::Standing, corner_bvh);
  assert(right_corner.has_cover);
  assert(right_corner.type == CoverApertureType::CornerRight);
  assert(right_corner.lean_direction > 0.5);
  assert(right_corner.peek_offset.x > 0.30);

  // Corner wall on right starting at x = 0.0 -> CornerLeft.
  std::vector<Triangle> left_corner_tris;
  addSolidBox(left_corner_tris, {0.0, 0.0, -1.2}, {2.5, 2.65, -0.96}, 8202);
  Bvh3D left_bvh;
  left_bvh.build(std::move(left_corner_tris));

  const AiCoverPeekSuggestion left_corner =
      evaluateAiCoverPeek({0.35, 0.0, 0.0}, 0.0, Stance::Standing, left_bvh);
  assert(left_corner.has_cover);
  assert(left_corner.type == CoverApertureType::CornerLeft);
  assert(left_corner.lean_direction < -0.5);
  assert(left_corner.peek_offset.x < -0.30);
}

}  // namespace

int main() {
  testNamesAndWeaponBarrelLengths();
  testTacticalWindowGeometry();
  testDefaultTacticalWindowsAndGlassSync();
  testWindowSillAutoPeekAndBoreClearance();
  testCornerAutoPeekAndBlindFire();
  testCloseWallWeaponTuck();
  testAiCoverPeek();
  std::printf("cover_and_aperture_test: all tests passed\n");
  return 0;
}
