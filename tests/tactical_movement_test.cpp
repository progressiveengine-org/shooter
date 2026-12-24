// SPDX-License-Identifier: AGPL-3.0-only

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/tactical_movement.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::spatial;

inline constexpr double kPi = 3.14159265358979323846;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (0)

[[nodiscard]] bool approx(double a, double b, double eps = 1e-6) noexcept {
  return std::abs(a - b) <= eps;
}

[[nodiscard]] bool approxVec(const Vec3& a, const Vec3& b, double eps = 1e-6) noexcept {
  return approx(a.x, b.x, eps) && approx(a.y, b.y, eps) && approx(a.z, b.z, eps);
}

/** Large walkable concrete floor with its top surface at y = 0. */
void appendFloor(std::vector<Triangle>& tris) {
  appendBoxTriangles(tris, Vec3{0.0, -0.25, 0.0}, Vec3{24.0, 0.25, 24.0}, 9000,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
}

void appendBox(std::vector<Triangle>& tris,
               const Vec3& center,
               const Vec3& half_extents,
               EntityId id) {
  appendBoxTriangles(tris, center, half_extents, id, CollisionLayer::kWorldStatic,
                     MaterialSurfaceId::Concrete, half_extents.z * 2.0);
}

[[nodiscard]] RayHit castRay(const Bvh3D& bvh, const Vec3& origin, const Vec3& dir, double reach) {
  RayQuery q{};
  q.origin = origin;
  q.dir = dir;
  q.t_min = 0.0;
  q.t_max = reach;
  q.layer_mask = CollisionLayer::kAll;
  return bvh.raycast(q);
}

// ---------------------------------------------------------------------------
// Magazine check
// ---------------------------------------------------------------------------

void testMagCheckTiers() {
  CHECK(std::string(magCheckLabel(MagCheckEstimate::Empty)) == "EMPTY");
  CHECK(std::string(magCheckLabel(MagCheckEstimate::AlmostEmpty)) == "ALMOST EMPTY");
  CHECK(std::string(magCheckLabel(MagCheckEstimate::LessThanHalf)) == "< HALF");
  CHECK(std::string(magCheckLabel(MagCheckEstimate::AboutHalf)) == "~ HALF");
  CHECK(std::string(magCheckLabel(MagCheckEstimate::MoreThanHalf)) == "> HALF");
  CHECK(std::string(magCheckLabel(MagCheckEstimate::Full)) == "FULL");

  // Empty magazine: chambered round downgrades to AlmostEmpty.
  CHECK(evaluateMagCheck(0, 30, false) == MagCheckEstimate::Empty);
  CHECK(evaluateMagCheck(0, 30, true) == MagCheckEstimate::AlmostEmpty);

  // Tier ratios on a 30 round magazine.
  CHECK(evaluateMagCheck(30, 30, false) == MagCheckEstimate::Full);
  CHECK(evaluateMagCheck(27, 30, false) == MagCheckEstimate::Full);            // 0.900
  CHECK(evaluateMagCheck(26, 30, false) == MagCheckEstimate::MoreThanHalf);    // 0.867
  CHECK(evaluateMagCheck(18, 30, false) == MagCheckEstimate::MoreThanHalf);    // 0.600
  CHECK(evaluateMagCheck(17, 30, false) == MagCheckEstimate::AboutHalf);       // 0.567
  CHECK(evaluateMagCheck(12, 30, false) == MagCheckEstimate::AboutHalf);       // 0.400
  CHECK(evaluateMagCheck(11, 30, false) == MagCheckEstimate::LessThanHalf);    // 0.367
  CHECK(evaluateMagCheck(5, 30, false) == MagCheckEstimate::LessThanHalf);     // 0.167
  CHECK(evaluateMagCheck(4, 30, false) == MagCheckEstimate::AlmostEmpty);      // 0.133
  CHECK(evaluateMagCheck(1, 30, false) == MagCheckEstimate::AlmostEmpty);

  // Zero capacity is guarded so the ratio cannot divide by zero.
  CHECK(evaluateMagCheck(1, 0, false) == MagCheckEstimate::Full);

  std::printf("[PASS] evaluateMagCheck tiers and magCheckLabel text\n");
}

void testStartCheckMag() {
  TacticalMovementController ctrl;
  ctrl.reset();
  CHECK(ctrl.state().check_mag_timer_s == 0.0);
  CHECK(ctrl.state().last_mag_label.empty());

  ctrl.startCheckMag(0, 30, false);
  CHECK(ctrl.state().check_mag_timer_s == 2.4);
  CHECK(ctrl.state().last_mag_estimate == MagCheckEstimate::Empty);
  CHECK(ctrl.state().last_mag_label == "MAG: EMPTY");

  ctrl.startCheckMag(0, 30, true);
  CHECK(ctrl.state().last_mag_label == "MAG: ALMOST EMPTY (+1)");

  ctrl.startCheckMag(4, 30, true);
  CHECK(ctrl.state().last_mag_estimate == MagCheckEstimate::AlmostEmpty);
  CHECK(ctrl.state().last_mag_label == "MAG: ALMOST EMPTY (+1)");

  ctrl.startCheckMag(8, 30, false);
  CHECK(ctrl.state().last_mag_label == "MAG: < HALF");

  ctrl.startCheckMag(13, 30, false);
  CHECK(ctrl.state().last_mag_label == "MAG: ~ HALF");

  ctrl.startCheckMag(21, 30, false);
  CHECK(ctrl.state().last_mag_label == "MAG: > HALF");

  ctrl.startCheckMag(30, 30, false);
  CHECK(ctrl.state().last_mag_estimate == MagCheckEstimate::Full);
  CHECK(ctrl.state().last_mag_label == "MAG: FULL");

  // Timer decays to zero without ever going negative.
  Bvh3D empty_bvh;
  CharacterProxyState ch{};
  for (int i = 0; i < 40; ++i) {
    ctrl.step(0.1, ch, empty_bvh);
  }
  CHECK(ctrl.state().check_mag_timer_s == 0.0);

  std::printf("[PASS] startCheckMag label formatting and timer decay\n");
}

// ---------------------------------------------------------------------------
// Q/E lean with BVH wall clearance
// ---------------------------------------------------------------------------

void testLeanSmoothRampAndRoll() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  // Concrete wall to the east: its inner face sits at x = +1.0 (y: 0..3, z: -10..10).
  appendBox(tris, Vec3{1.25, 1.5, 0.0}, Vec3{0.25, 1.5, 10.0}, 9100);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  TacticalMovementController ctrl;
  ctrl.reset();

  CharacterProxyState ch{};
  ch.position = {0.0, 0.0, 0.0};
  ch.yaw_rad = 0.0f;  // forward = {0, 0, -1}, camera right = {1, 0, 0}
  ch.stance = Stance::Standing;
  ch.grounded = true;

  // Target clamping.
  ctrl.setLeanTarget(4.0);
  CHECK(ctrl.state().lean_target == 1.0);
  ctrl.setLeanTarget(-7.5);
  CHECK(ctrl.state().lean_target == -1.0);

  // Lean right: gradual ramp, never an instant snap.
  ctrl.setLeanTarget(1.0);
  constexpr double kDt = 1.0 / 60.0;
  ctrl.step(kDt, ch, bvh);
  CHECK(ctrl.state().lean_amount > 0.10);
  CHECK(ctrl.state().lean_amount < 0.25);
  CHECK(ctrl.state().lean_eye_offset.x > 0.0);
  CHECK(ctrl.state().lean_roll_rad < 0.0);  // roll opposite to the lean side

  double prev = ctrl.state().lean_amount;
  for (int i = 0; i < 100; ++i) {
    ctrl.step(kDt, ch, bvh);
    CHECK(ctrl.state().lean_amount >= prev - 1e-12);
    CHECK(ctrl.state().lean_amount <= 1.0 + 1e-12);
    prev = ctrl.state().lean_amount;
  }
  CHECK(ctrl.state().lean_amount > 0.999);
  // Far from the wall the full 0.38 m lateral offset is available.
  CHECK(approx(ctrl.state().lean_eye_offset.x, 0.38, 1e-6));
  CHECK(approx(ctrl.state().lean_eye_offset.y, -0.06, 1e-6));
  CHECK(approx(ctrl.state().lean_roll_rad, -0.14, 1e-6));

  // Lean left mirrors the offset and flips the roll sign.
  ctrl.reset();
  ctrl.setLeanTarget(-1.0);
  for (int i = 0; i < 100; ++i) {
    ctrl.step(kDt, ch, bvh);
  }
  CHECK(approx(ctrl.state().lean_eye_offset.x, -0.38, 1e-6));
  CHECK(approx(ctrl.state().lean_eye_offset.y, -0.06, 1e-6));
  CHECK(approx(ctrl.state().lean_roll_rad, 0.14, 1e-6));

  std::printf("[PASS] lean smooth ramp, roll sign, and full lateral offset\n");
}

void testLeanWallClearanceClamp() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  appendBox(tris, Vec3{1.25, 1.5, 0.0}, Vec3{0.25, 1.5, 10.0}, 9100);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  TacticalMovementController ctrl;
  ctrl.reset();
  ctrl.setLeanTarget(1.0);

  CharacterProxyState ch{};
  ch.position = {0.62, 0.0, 0.0};  // 0.38 m from the wall face at x = 1.0
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.grounded = true;

  constexpr double kDt = 1.0 / 60.0;
  for (int i = 0; i < 200; ++i) {
    ctrl.step(kDt, ch, bvh);
  }

  const TacticalMovementState& st = ctrl.state();
  CHECK(st.lean_amount > 0.999);  // the intent itself is untouched
  CHECK(st.lean_eye_offset.x > 0.0);
  CHECK(st.lean_eye_offset.x < 0.38);  // but the offset is clamped by the wall
  CHECK(st.lean_eye_offset.x < 0.30);

  const Vec3 base_eye{ch.position.x, ch.position.y + 1.62, ch.position.z};
  const Vec3 head = base_eye + st.lean_eye_offset;
  CHECK(head.x < 1.0);                        // head stays inside the room
  CHECK(head.x <= 1.0 - 0.18 + 1e-9);         // and keeps the 0.18 m wall margin
  CHECK(st.lean_roll_rad < 0.0);
  CHECK(st.lean_roll_rad > -0.14);

  // The clamped head offset never intersects the wall geometry.
  const double offset_len = length(st.lean_eye_offset);
  CHECK(offset_len > 1e-4);
  const RayHit clip_hit = castRay(bvh, base_eye, st.lean_eye_offset * (1.0 / offset_len), offset_len);
  CHECK(!clip_hit.hit);

  // Pressed into the wall, the remaining lean budget collapses to zero.
  ch.position = {0.95, 0.0, 0.0};
  for (int i = 0; i < 60; ++i) {
    ctrl.step(kDt, ch, bvh);
  }
  CHECK(length(ctrl.state().lean_eye_offset) < 1e-9);
  CHECK(approx(ctrl.state().lean_roll_rad, 0.0, 1e-9));

  // Prone and sliding suppress the lean entirely.
  ctrl.reset();
  ctrl.setLeanTarget(1.0);
  ch.position = {0.0, 0.0, 0.0};
  ch.stance = Stance::Prone;
  for (int i = 0; i < 200; ++i) {
    ctrl.step(kDt, ch, bvh);
  }
  CHECK(ctrl.state().prone_active);
  CHECK(std::abs(ctrl.state().lean_amount) < 1e-3);
  CHECK(length(ctrl.state().lean_eye_offset) < 1e-3);

  std::printf("[PASS] lean BVH wall clearance clamp keeps head inside the room\n");
}

// ---------------------------------------------------------------------------
// Weapon mounting on parapets and prone bipods
// ---------------------------------------------------------------------------

void testProbeWeaponMountParapet() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  // Waist-high concrete parapet: x in [-1.2, 1.2], y in [0, 1.05], z in [-1.0, -0.5].
  appendBox(tris, Vec3{0.0, 0.525, -0.75}, Vec3{1.2, 0.525, 0.25}, 9200);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  const Vec3 player{0.0, 0.0, 0.0};
  const WeaponMountProbeResult probe = probeWeaponMountAhead(player, 0.0, Stance::Standing, bvh);
  CHECK(probe.can_mount);
  CHECK(approx(probe.surface_height_m, 1.05, 1e-6));
  CHECK(probe.surface_normal.y > 0.99);
  CHECK(approx(probe.rest_pos.y, 1.05, 1e-6));
  CHECK(approx(probe.rest_pos.x, 0.0, 1e-6));
  CHECK(approx(probe.rest_pos.z, -0.62, 1e-6));

  // Facing away from the parapet there is nothing to brace on.
  const WeaponMountProbeResult backward =
      probeWeaponMountAhead(player, kPi, Stance::Standing, bvh);
  CHECK(!backward.can_mount);

  // Out of reach (parapet is 5 m further away along -Z).
  CHECK(!probeWeaponMountAhead(Vec3{0.0, 0.0, 4.0}, 0.0, Stance::Standing, bvh).can_mount);

  std::printf("[PASS] probeWeaponMountAhead finds waist-high parapet lip\n");
}

void testMountRejectsTallWallAndKneeHighObstacle() {
  {
    std::vector<Triangle> tris;
    appendFloor(tris);
    // 3 m tall wall: no reachable lip inside the standing window.
    appendBox(tris, Vec3{0.0, 1.5, -0.75}, Vec3{1.2, 1.5, 0.25}, 9300);
    Bvh3D bvh;
    bvh.build(std::move(tris));
    CHECK(!probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Standing, bvh).can_mount);
  }
  {
    std::vector<Triangle> tris;
    appendFloor(tris);
    // Knee-high kerb (top at 0.40 m): too low to brace a weapon on.
    appendBox(tris, Vec3{0.0, 0.20, -0.75}, Vec3{1.2, 0.20, 0.25}, 9301);
    Bvh3D bvh;
    bvh.build(std::move(tris));
    CHECK(!probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Standing, bvh).can_mount);
    CHECK(!probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Crouching, bvh).can_mount);
  }
  {
    // Empty BVH never offers cover or ground.
    Bvh3D bvh;
    CHECK(!probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Standing, bvh).can_mount);
    CHECK(!probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Prone, bvh).can_mount);
  }

  std::printf("[PASS] weapon mount rejects tall wall, knee-high kerb, empty world\n");
}

void testMountCrouchParapetAndProneBipod() {
  {
    std::vector<Triangle> tris;
    appendFloor(tris);
    // Chest-high cover for a crouching operator: top at 0.85 m.
    appendBox(tris, Vec3{0.0, 0.425, -0.75}, Vec3{1.2, 0.425, 0.25}, 9400);
    Bvh3D bvh;
    bvh.build(std::move(tris));

    const WeaponMountProbeResult crouch =
        probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Crouching, bvh);
    CHECK(crouch.can_mount);
    CHECK(approx(crouch.surface_height_m, 0.85, 1e-6));
    CHECK(approx(crouch.rest_pos.y, 0.85, 1e-6));

    // Low cover is outside the prone window, so the prone probe falls back to a bipod.
    const WeaponMountProbeResult prone =
        probeWeaponMountAhead(Vec3{0.0, 0.0, 0.0}, 0.0, Stance::Prone, bvh);
    CHECK(prone.can_mount);
    CHECK(approx(prone.surface_height_m, 0.28, 1e-9));
    CHECK(approxVec(prone.rest_pos, Vec3{0.0, 0.28, -0.65}, 1e-9));
  }
  {
    // Prone bipod on open flat ground.
    std::vector<Triangle> tris;
    appendFloor(tris);
    Bvh3D bvh;
    bvh.build(std::move(tris));
    const WeaponMountProbeResult probe =
        probeWeaponMountAhead(Vec3{2.0, 0.0, -5.0}, 0.0, Stance::Prone, bvh);
    CHECK(probe.can_mount);
    CHECK(approxVec(probe.rest_pos, Vec3{2.0, 0.28, -5.65}, 1e-9));
    CHECK(approx(probe.surface_normal.y, 1.0, 1e-9));
    CHECK(approx(probe.surface_height_m, 0.28, 1e-9));

    // Sideways prone facing still mounts bipod in front of the body.
    const double yaw_left = 0.5 * kPi;  // forward = {-1, 0, 0}
    const WeaponMountProbeResult side =
        probeWeaponMountAhead(Vec3{2.0, 0.0, -5.0}, yaw_left, Stance::Prone, bvh);
    CHECK(side.can_mount);
    CHECK(approx(side.rest_pos.x, 2.0 - 0.65, 1e-6));
    CHECK(approx(side.rest_pos.z, -5.0, 1e-6));
  }

  std::printf("[PASS] crouch parapet mount and prone bipod deployment\n");
}

void testToggleWeaponMount() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  appendBox(tris, Vec3{0.0, 0.525, -0.75}, Vec3{1.2, 0.525, 0.25}, 9200);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  TacticalMovementController ctrl;
  ctrl.reset();
  CHECK(ctrl.state().mount_recoil_mult == 1.0);
  CHECK(ctrl.state().mount_sway_mult == 1.0);

  CharacterProxyState ch{};
  ch.position = {0.0, 0.0, 0.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.grounded = true;

  CHECK(ctrl.toggleWeaponMount(ch, bvh));
  CHECK(ctrl.state().weapon_mounted);
  CHECK(approx(ctrl.state().mount_recoil_mult, 0.35, 1e-12));
  CHECK(approx(ctrl.state().mount_sway_mult, 0.35, 1e-12));
  CHECK(approxVec(ctrl.state().mount_anchor_pos, ch.position, 1e-12));

  // Small shuffles keep the brace attached.
  ch.position = {0.10, 0.0, 0.20};
  ctrl.step(1.0 / 60.0, ch, bvh);
  CHECK(ctrl.state().weapon_mounted);

  // Walking further than 0.65 m from the anchor drops the weapon off the ledge.
  ch.position = {0.0, 0.0, 0.70};
  ctrl.step(1.0 / 60.0, ch, bvh);
  CHECK(!ctrl.state().weapon_mounted);
  CHECK(ctrl.state().mount_recoil_mult == 1.0);
  CHECK(ctrl.state().mount_sway_mult == 1.0);

  // Toggling twice with a valid ledge mounts and then deliberately unmounts.
  ch.position = {0.0, 0.0, 0.0};
  CHECK(ctrl.toggleWeaponMount(ch, bvh));
  CHECK(!ctrl.toggleWeaponMount(ch, bvh));
  CHECK(!ctrl.state().weapon_mounted);

  // No ledge ahead -> toggle reports failure and stays unmounted.
  ch.yaw_rad = static_cast<float>(kPi);
  CHECK(!ctrl.toggleWeaponMount(ch, bvh));
  CHECK(!ctrl.state().weapon_mounted);

  // A sprint-slide always strips the brace.
  ch.yaw_rad = 0.0f;
  CHECK(ctrl.toggleWeaponMount(ch, bvh));
  CHECK(ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));
  CHECK(!ctrl.state().weapon_mounted);
  CHECK(ctrl.state().sliding);

  std::printf("[PASS] toggleWeaponMount braces weapon, auto-unmounts, slide strips brace\n");
}

// ---------------------------------------------------------------------------
// Prone transitions
// ---------------------------------------------------------------------------

void testToggleProne() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  // Low crawlspace ceiling (bottom at 1.20 m) over z in [-4.5, -1.5].
  appendBox(tris, Vec3{0.0, 1.35, -3.0}, Vec3{2.0, 0.15, 1.5}, 9500);
  // Mid ceiling (bottom at 1.52 m) over z in [-8.5, -5.5].
  appendBox(tris, Vec3{0.0, 1.62, -7.0}, Vec3{2.0, 0.10, 1.5}, 9501);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  TacticalMovementController ctrl;
  ctrl.reset();

  // Dropping prone always succeeds.
  CharacterProxyState ch{};
  ch.position = {0.0, 0.0, 0.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  CHECK(ctrl.toggleProne(ch, bvh));
  CHECK(ch.stance == Stance::Prone);
  CHECK(ctrl.state().prone_active);

  // Open headroom: stand straight back up.
  CHECK(ctrl.toggleProne(ch, bvh));
  CHECK(ch.stance == Stance::Standing);
  CHECK(!ctrl.state().prone_active);

  // Blocked headroom under the crawlspace: refuse to rise, stay prone.
  ch.position = {0.0, 0.0, -3.0};
  ch.stance = Stance::Prone;
  CHECK(!ctrl.toggleProne(ch, bvh));
  CHECK(ch.stance == Stance::Prone);
  CHECK(ctrl.state().prone_active);

  // Mid ceiling only allows a crouch recovery.
  ch.position = {0.0, 0.0, -7.0};
  ch.stance = Stance::Prone;
  CHECK(ctrl.toggleProne(ch, bvh));
  CHECK(ch.stance == Stance::Crouching);
  CHECK(!ctrl.state().prone_active);

  // Rising also clears any braced weapon.
  ch.position = {0.0, 0.0, 0.0};
  ch.stance = Stance::Prone;
  CHECK(ctrl.toggleProne(ch, bvh));
  CHECK(!ctrl.state().weapon_mounted);

  // Going prone cancels an in-progress slide.
  TacticalMovementController slider;
  slider.reset();
  CharacterProxyState ch2{};
  ch2.position = {0.0, 0.0, 0.0};
  ch2.grounded = true;
  CHECK(slider.tryStartSprintSlide(ch2, 0.0, 1.0, true));
  CHECK(slider.state().sliding);
  CHECK(slider.toggleProne(ch2, bvh));
  CHECK(ch2.stance == Stance::Prone);
  CHECK(!slider.state().sliding);
  CHECK(slider.state().prone_active);

  std::printf("[PASS] toggleProne headroom gating and state transitions\n");
}

void testProneKinematicsMovement() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  constexpr double kProneSpeed = 1.65;
  constexpr double kStandingSpeed = 4.5;
  constexpr double kCrouchSpeed = 2.4;

  // Prone locomotion is slow but fully functional.
  CharacterProxyState prone{};
  prone.position = {0.0, 0.0, 0.0};
  prone.yaw_rad = 0.0f;
  prone.stance = Stance::Prone;
  prone.grounded = true;

  InputCmd cmd{};
  cmd.yaw_rad = 0.0f;
  cmd.move_forward = 1.0f;
  cmd.buttons = InputButton::kNone;

  for (int i = 0; i < 60; ++i) {
    shooter::net::stepCharacterKinematics(prone, cmd, bvh, kFixedDt);
  }
  CHECK(prone.stance == Stance::Prone);  // never silently snapped back to Standing
  const double prone_speed = std::hypot(prone.velocity.x, prone.velocity.z);
  CHECK(approx(prone_speed, kProneSpeed, 1e-6));
  CHECK(approx(prone.position.z, -kProneSpeed, 1e-3));

  // Jump stands up out of prone.
  cmd.buttons = InputButton::kJump;
  shooter::net::stepCharacterKinematics(prone, cmd, bvh, kFixedDt);
  CHECK(prone.stance == Stance::Standing);

  // Crouch also cancels prone.
  prone.stance = Stance::Prone;
  prone.grounded = true;
  cmd.buttons = InputButton::kCrouch;
  shooter::net::stepCharacterKinematics(prone, cmd, bvh, kFixedDt);
  CHECK(prone.stance == Stance::Crouching);

  // Regression: standing / crouch / sprint speeds are untouched.
  CharacterProxyState standing{};
  standing.position = {0.0, 0.0, 0.0};
  standing.grounded = true;
  cmd.buttons = InputButton::kNone;
  shooter::net::stepCharacterKinematics(standing, cmd, bvh, kFixedDt);
  CHECK(standing.stance == Stance::Standing);
  CHECK(approx(std::hypot(standing.velocity.x, standing.velocity.z), kStandingSpeed, 1e-6));

  cmd.buttons = InputButton::kCrouch;
  shooter::net::stepCharacterKinematics(standing, cmd, bvh, kFixedDt);
  CHECK(standing.stance == Stance::Crouching);
  CHECK(approx(std::hypot(standing.velocity.x, standing.velocity.z), kCrouchSpeed, 1e-6));

  cmd.buttons = InputButton::kSprint;
  shooter::net::stepCharacterKinematics(standing, cmd, bvh, kFixedDt);
  CHECK(standing.stance == Stance::Standing);
  CHECK(approx(std::hypot(standing.velocity.x, standing.velocity.z), 7.0, 1e-6));

  std::printf("[PASS] prone locomotion at 1.65 m/s and stance regression checks\n");
}

// ---------------------------------------------------------------------------
// Sprint slide
// ---------------------------------------------------------------------------

void testSprintSlideBurstAndDeceleration() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  TacticalMovementController ctrl;
  ctrl.reset();

  CharacterProxyState ch{};
  ch.position = {0.0, 0.0, 8.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.grounded = true;

  // Gating: forward input alone (no sprint) or airborne characters cannot slide.
  CHECK(!ctrl.tryStartSprintSlide(ch, 0.0, 1.0, false));
  ch.grounded = false;
  CHECK(!ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));
  ch.grounded = true;
  CHECK(!ctrl.tryStartSprintSlide(ch, 0.0, 0.1, true));
  ch.stance = Stance::Prone;
  CHECK(!ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));
  ch.stance = Stance::Standing;
  CHECK(!ctrl.state().sliding);

  CHECK(ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));
  CHECK(ctrl.state().sliding);
  CHECK(ch.stance == Stance::Crouching);
  CHECK(approx(ctrl.state().slide_speed_mps, 8.4, 1e-12));
  CHECK(approx(ctrl.state().slide_timer_s, 0.62, 1e-12));
  CHECK(approx(ctrl.state().slide_cooldown_s, 1.10, 1e-12));
  CHECK(approxVec(ctrl.state().slide_dir, Vec3{0.0, 0.0, -1.0}, 1e-12));

  // Burst displacement on the first frame equals the burst speed.
  constexpr double kDt = 1.0 / 60.0;
  const Vec3 start = ch.position;
  ctrl.step(kDt, ch, bvh);
  CHECK(approx(start.z - ch.position.z, 8.4 * kDt, 1e-9));

  double prev_speed = ctrl.state().slide_speed_mps;
  int steps = 1;
  while (ctrl.state().sliding && steps < 600) {
    ctrl.step(kDt, ch, bvh);
    if (ctrl.state().sliding) {
      CHECK(ctrl.state().slide_speed_mps <= prev_speed + 1e-12);
      CHECK(ctrl.state().slide_speed_mps >= 2.0 - 1e-12);
      prev_speed = ctrl.state().slide_speed_mps;
    }
    ++steps;
  }
  CHECK(steps > 30);
  CHECK(!ctrl.state().sliding);
  CHECK(ctrl.state().slide_timer_s == 0.0);
  CHECK(ctrl.state().slide_speed_mps == 0.0);
  CHECK(ch.stance == Stance::Crouching);

  const double travelled = start.z - ch.position.z;
  CHECK(travelled > 2.8);
  CHECK(travelled < 3.6);
  CHECK(prev_speed >= 2.0 - 1e-12);
  CHECK(prev_speed < 2.4);  // decelerated all the way down to the 2.0 m/s floor

  // Cooldown blocks an immediate re-slide, then expires.
  CHECK(ch.grounded);
  CHECK(!ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));
  for (int i = 0; i < 8; ++i) {
    ctrl.step(0.1, ch, bvh);
  }
  CHECK(ctrl.state().slide_cooldown_s == 0.0);
  CHECK(ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));

  std::printf("[PASS] sprint-slide burst, smooth deceleration, crouch finish, cooldown\n");
}

void testSprintSlideWallStopAndSpeedTrigger() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  // Wall facing +Z with its inner face at z = -1.0.
  appendBox(tris, Vec3{0.0, 1.5, -1.2}, Vec3{3.0, 1.5, 0.2}, 9600);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  TacticalMovementController ctrl;
  ctrl.reset();

  CharacterProxyState ch{};
  ch.position = {0.0, 0.0, 0.0};
  ch.yaw_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.grounded = true;
  CHECK(ctrl.tryStartSprintSlide(ch, 0.0, 1.0, true));

  constexpr double kDt = 1.0 / 60.0;
  int steps = 0;
  while (ctrl.state().sliding && steps < 600) {
    ctrl.step(kDt, ch, bvh);
    ++steps;
  }
  CHECK(!ctrl.state().sliding);
  CHECK(ctrl.state().slide_speed_mps == 0.0);
  CHECK(ch.stance == Stance::Crouching);
  // The waist probe stops the burst 0.45 m short of the wall face, within one
  // burst frame of tolerance, and never inside the wall itself.
  CHECK(ch.position.z <= -0.45);
  CHECK(ch.position.z > -1.0);
  CHECK(ch.position.z >= -0.72);
  CHECK(steps < 200);

  // High horizontal speed alone (no sprint button) also arms the slide.
  TacticalMovementController speed_ctrl;
  speed_ctrl.reset();
  CharacterProxyState runner{};
  runner.position = {0.0, 0.0, 8.0};
  runner.grounded = true;
  runner.velocity = {0.0, 0.0, -3.5};
  CHECK(speed_ctrl.tryStartSprintSlide(runner, 0.0, 0.0, false));
  CHECK(speed_ctrl.state().sliding);
  CHECK(runner.stance == Stance::Crouching);

  // Slightly slower than the threshold and no sprint input -> no slide.
  TacticalMovementController slow_ctrl;
  slow_ctrl.reset();
  CharacterProxyState walker{};
  walker.position = {0.0, 0.0, 8.0};
  walker.grounded = true;
  walker.velocity = {0.0, 0.0, -3.0};
  CHECK(!slow_ctrl.tryStartSprintSlide(walker, 0.0, 0.0, false));

  std::printf("[PASS] sprint-slide wall stop and speed-triggered activation\n");
}

}  // namespace

int main() {
  testMagCheckTiers();
  testStartCheckMag();
  testLeanSmoothRampAndRoll();
  testLeanWallClearanceClamp();
  testProbeWeaponMountParapet();
  testMountRejectsTallWallAndKneeHighObstacle();
  testMountCrouchParapetAndProneBipod();
  testToggleWeaponMount();
  testToggleProne();
  testProneKinematicsMovement();
  testSprintSlideBurstAndDeceleration();
  testSprintSlideWallStopAndSpeedTrigger();
  std::printf("tactical_movement_test passed\n");
  return 0;
}
