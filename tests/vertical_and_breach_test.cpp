// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-15 coverage: industrial ladders & sagged tactical ziplines (backed by
// `pe_spatial/vertical_traversal`), one-handed zipline fire, the Optiwand /
// snake-cam peek under doors and around corners with persistent BVH-checked
// target tagging, violent Door Kick Breaching, and the ALPHA-2
// `BREACH & FLASH` Commo-Rose order.

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/cover_and_aperture.hpp"
#include "gameplay/gadgets_and_recon.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "gameplay/squad_ai_and_contracts.hpp"
#include "gameplay/vertical_and_breach.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::spatial;

constexpr double kDt = 1.0 / 60.0;

[[nodiscard]] bool near(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps;
}

[[nodiscard]] bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

/** Large walkable concrete floor whose top surface sits at y = 0. */
void appendFloor(std::vector<Triangle>& tris) {
  appendBoxTriangles(tris, Vec3{0.0, -0.25, 0.0}, Vec3{40.0, 0.25, 40.0}, 9000,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
}

/** Appends a solid concrete slab between two min/max corners. */
void appendSolid(std::vector<Triangle>& tris,
                 const Vec3& min_pt,
                 const Vec3& max_pt,
                 EntityId object_id) {
  const Vec3 center = (min_pt + max_pt) * 0.5;
  const Vec3 half = (max_pt - min_pt) * 0.5;
  appendBoxTriangles(tris, center, half, object_id, CollisionLayer::kWorldStatic,
                     MaterialSurfaceId::Concrete, (max_pt.z - min_pt.z));
}

[[nodiscard]] const OptiwandMarkedTarget* findTag(const OptiwandState& wand,
                                                  std::uint64_t tag_id) {
  for (const OptiwandMarkedTarget& tag : wand.marked_targets) {
    if (tag.tag_id == tag_id) {
      return &tag;
    }
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// 1. One-handed zipline weapon whitelist
// ---------------------------------------------------------------------------

void testOneHandedZiplineWeapons() {
  // Pistol 9mm (2) and SMG 9mm (6) can be fired while hanging from the cable.
  assert(isOneHandedZiplineWeapon(2));
  assert(isOneHandedZiplineWeapon(6));

  // Carbine (1), DMR (3), bolt-action (4), shotgun (5) and the 40 mm (7) cannot.
  assert(!isOneHandedZiplineWeapon(1));
  assert(!isOneHandedZiplineWeapon(3));
  assert(!isOneHandedZiplineWeapon(4));
  assert(!isOneHandedZiplineWeapon(5));
  assert(!isOneHandedZiplineWeapon(7));
  assert(!isOneHandedZiplineWeapon(0));

  std::printf("[PASS] isOneHandedZiplineWeapon whitelists Pistol 9mm and SMG 9mm only\n");
}

// ---------------------------------------------------------------------------
// 2. Default vertical rig: 2 steel ladders + 2 tactical ziplines
// ---------------------------------------------------------------------------

void testDefaultVerticalRig() {
  VerticalAndBreachController rig;
  const Vec3 spawn{10.0, 0.0, 6.0};
  const std::vector<double> floors{0.0, 3.6, 7.2};
  rig.spawnDefaultVerticalRig(spawn, floors);

  assert(rig.ladders().size() == 2u);
  assert(rig.ziplines().size() == 2u);
  assert(rig.state().mode == VerticalMoveMode::None);

  const double y0 = floors.front();
  const double y1 = floors[1];
  for (const LadderProp& ladder : rig.ladders()) {
    assert(ladder.id != 0u);
    assert(!ladder.label.empty());
    assert(near(ladder.bottom_pos.y, y0, 1e-9));
    assert(near(ladder.height_m, y1 - y0, 1e-9));
    assert(ladder.height_m > 0.0);
  }

  // Placed near the playable sightlines on either side of the spawn point.
  assert(near(rig.ladders()[0].bottom_pos.x, spawn.x - 6.5, 1e-9));
  assert(near(rig.ladders()[0].bottom_pos.z, spawn.z - 9.0, 1e-9));
  assert(near(rig.ladders()[1].bottom_pos.x, spawn.x + 7.5, 1e-9));
  assert(near(rig.ladders()[1].bottom_pos.z, spawn.z - 14.0, 1e-9));

  // Both ladders lean against a wall facing back toward the courtyard.
  for (const LadderProp& ladder : rig.ladders()) {
    const Vec3 to_center = normalized(
        Vec3{spawn.x - ladder.bottom_pos.x, 0.0, spawn.z - ladder.bottom_pos.z});
    assert(dot(ladder.facing_normal, to_center) > 0.95);
  }

  // Zipline 1 descends from the upper deck down into the courtyard.
  const ZiplineProp& descent = rig.ziplines()[0];
  assert(near(descent.start_pos.y, y1 + 2.4, 1e-9));
  assert(near(descent.end_pos.y, y0 + 2.4, 1e-9));
  assert(descent.end_pos.y < descent.start_pos.y);
  assert(descent.speed_mps > 10.0);
  assert(descent.sag_m > 0.0);

  // Zipline 2 spans the upper corridor at a matching height.
  const ZiplineProp& corridor = rig.ziplines()[1];
  assert(near(corridor.start_pos.y, y1 + 2.4, 1e-9));
  assert(corridor.end_pos.y > y1);
  assert(distance(corridor.start_pos, corridor.end_pos) > 8.0);

  // Single-floor arenas fall back to a 4 m upper deck.
  VerticalAndBreachController flat;
  flat.spawnDefaultVerticalRig(Vec3{0.0, 1.0, 0.0}, {1.0});
  assert(flat.ladders().size() == 2u);
  for (const LadderProp& ladder : flat.ladders()) {
    assert(near(ladder.bottom_pos.y, 1.0, 1e-9));
    assert(near(ladder.height_m, 4.0, 1e-9));
  }
  assert(near(flat.ziplines()[0].start_pos.y, 1.0 + 4.0 + 2.4, 1e-9));

  std::printf("[PASS] spawnDefaultVerticalRig places 2 ladders and 2 ziplines\n");
}

// ---------------------------------------------------------------------------
// 3. Ladder climb to the top lip, automatic dismount, and space-bar bail-out
// ---------------------------------------------------------------------------

void testLadderClimbAndDismount() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  VerticalAndBreachController rig;
  const Vec3 spawn{0.0, 0.0, 0.0};
  rig.spawnDefaultVerticalRig(spawn, {0.0, 4.0});
  const LadderProp ladder = rig.ladders()[0];
  assert(near(ladder.height_m, 4.0, 1e-9));

  // Stand right in front of the rungs at the bottom of the ladder.
  const Vec3 at_bottom{ladder.bottom_pos.x + ladder.facing_normal.x * 0.42, ladder.bottom_pos.y,
                       ladder.bottom_pos.z + ladder.facing_normal.z * 0.42};

  // Contextual prompt appears before attaching.
  rig.step(kDt, at_bottom, 0.0, 0.0, 0.0, false, 1, CoverApertureCombatState{}, bvh);
  assert(rig.state().interact_prompt == "[E] CLIMB LADDER");

  std::string log;
  assert(rig.tryAttachOrDismount(at_bottom, 1, &log));
  assert(rig.state().mode == VerticalMoveMode::ClimbingLadder);
  assert(rig.state().active_id == ladder.id);
  assert(near(rig.state().progress_t, 0.0, 1e-9));
  assert(contains(log, "CLIMBING"));
  assert(!rig.state().one_handed_fire_allowed);

  double max_progress = 0.0;
  for (int i = 0; i < 240 && rig.state().mode == VerticalMoveMode::ClimbingLadder; ++i) {
    rig.step(kDt, at_bottom, 0.0, 0.0, 1.0, false, 1, CoverApertureCombatState{}, bvh);
    max_progress = std::max(max_progress, rig.state().progress_t);
    if (rig.state().mode == VerticalMoveMode::ClimbingLadder) {
      assert(rig.state().interact_prompt == "[E]/[SPACE] DISMOUNT LADDER");
    }
  }
  assert(near(max_progress, 1.0, 0.1));
  assert(rig.state().mode == VerticalMoveMode::None);
  // The climber steps cleanly onto the upper deck, clear of the rails.
  assert(near(rig.state().override_position.y, ladder.bottom_pos.y + ladder.height_m, 1e-9));
  assert(near(rig.state().override_velocity.y, 0.0, 1e-9));

  // Climbing back down dismounts at the ground floor.
  assert(rig.tryAttachOrDismount(at_bottom, 1, nullptr));
  for (int i = 0; i < 20; ++i) {
    rig.step(kDt, at_bottom, 0.0, 0.0, 1.0, false, 1, CoverApertureCombatState{}, bvh);
  }
  const double climb_peak = rig.state().override_position.y;
  assert(climb_peak > ladder.bottom_pos.y + 0.5);
  for (int i = 0; i < 240 && rig.state().mode == VerticalMoveMode::ClimbingLadder; ++i) {
    rig.step(kDt, at_bottom, 0.0, 0.0, -1.0, false, 1, CoverApertureCombatState{}, bvh);
  }
  assert(rig.state().mode == VerticalMoveMode::None);
  assert(near(rig.state().override_position.y, ladder.bottom_pos.y, 1e-9));

  // Space bar bails out of the climb immediately at the current rung height.
  assert(rig.tryAttachOrDismount(at_bottom, 1, nullptr));
  for (int i = 0; i < 10; ++i) {
    rig.step(kDt, at_bottom, 0.0, 0.0, 1.0, false, 1, CoverApertureCombatState{}, bvh);
  }
  const Vec3 mid_climb = rig.state().override_position;
  assert(mid_climb.y > ladder.bottom_pos.y + 0.2);
  rig.step(kDt, at_bottom, 0.0, 0.0, 1.0, true, 1, CoverApertureCombatState{}, bvh);
  assert(rig.state().mode == VerticalMoveMode::None);
  assert(near(rig.state().override_position.y, mid_climb.y, 0.2));

  // Pressing `[E]` while attached dismounts instead of re-attaching.
  assert(rig.tryAttachOrDismount(at_bottom, 1, nullptr));
  assert(rig.state().mode != VerticalMoveMode::None);
  assert(rig.tryAttachOrDismount(at_bottom, 1, &log));
  assert(rig.state().mode == VerticalMoveMode::None);
  assert(log == "DISMOUNTED");

  std::printf("[PASS] ladder climb reaches the top lip, dismounts, and bails out on jump\n");
}

// ---------------------------------------------------------------------------
// 4. Zipline descent, catenary sag, and one-handed fire while riding
// ---------------------------------------------------------------------------

void testZiplineRideAndOneHandedFire() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  VerticalAndBreachController rig;
  const Vec3 spawn{0.0, 0.0, 0.0};
  rig.spawnDefaultVerticalRig(spawn, {0.0, 4.0});
  const ZiplineProp zip = rig.ziplines()[0];

  const Vec3 anchor = zip.start_pos;
  rig.step(kDt, anchor, 0.0, 0.0, 0.0, false, 1, CoverApertureCombatState{}, bvh);
  assert(rig.state().interact_prompt == "[E] RIDE ZIPLINE");

  // Pistol 9mm keeps the off-hand free: one-handed fire is allowed.
  assert(rig.tryAttachOrDismount(anchor, 2, nullptr));
  assert(rig.state().mode == VerticalMoveMode::RidingZipline);
  assert(rig.state().one_handed_fire_allowed);
  assert(rig.state().interact_prompt == "[SPACE] DROP FROM ZIPLINE");
  // Hanging rider starts one hang offset below the cable anchor.
  assert(near(rig.state().override_position.y, zip.start_pos.y - 1.68, 1e-6));

  double lowest_y = rig.state().override_position.y;
  for (int i = 0; i < 200 && rig.state().mode == VerticalMoveMode::RidingZipline; ++i) {
    rig.step(kDt, anchor, 0.0, 0.0, 1.0, false, 6, CoverApertureCombatState{}, bvh);
    lowest_y = std::min(lowest_y, rig.state().override_position.y);
    if (rig.state().mode == VerticalMoveMode::RidingZipline) {
      // SMG 9mm is also one-handed.
      assert(rig.state().one_handed_fire_allowed);
    }
  }
  assert(rig.state().mode == VerticalMoveMode::None);
  assert(lowest_y < zip.start_pos.y - 1.68 - 0.5);
  // Finished the ride at the courtyard landing anchor.
  assert(near(rig.state().override_position.y, zip.end_pos.y - 1.68, 1e-6));
  assert(distance(rig.state().override_position, zip.end_pos) < zip.sag_m + 1.9);

  // A carbine is a two-handed weapon: the rider loses one-handed fire.
  assert(rig.tryAttachOrDismount(anchor, 1, nullptr));
  assert(rig.state().mode == VerticalMoveMode::RidingZipline);
  assert(!rig.state().one_handed_fire_allowed);
  rig.step(kDt, anchor, 0.0, 0.0, 1.0, false, 1, CoverApertureCombatState{}, bvh);
  assert(!rig.state().one_handed_fire_allowed);

  // Bolt-action rifle also stays slung.
  rig.forceDismount();
  assert(rig.tryAttachOrDismount(anchor, 4, nullptr));
  assert(!rig.state().one_handed_fire_allowed);

  // Space bar drops off the cable mid-span.
  for (int i = 0; i < 5; ++i) {
    rig.step(kDt, anchor, 0.0, 0.0, 1.0, false, 6, CoverApertureCombatState{}, bvh);
  }
  const double mid_y = rig.state().override_position.y;
  rig.step(kDt, anchor, 0.0, 0.0, 1.0, true, 6, CoverApertureCombatState{}, bvh);
  assert(rig.state().mode == VerticalMoveMode::None);
  assert(near(rig.state().override_position.y, mid_y, 0.25));
  assert(!rig.state().one_handed_fire_allowed);

  // The prompt never leaks once the rider walks away from every anchor.
  rig.step(kDt, Vec3{0.0, 0.0, 30.0}, 0.0, 0.0, 0.0, false, 1, CoverApertureCombatState{},
           bvh);
  assert(rig.state().interact_prompt.empty());

  std::printf("[PASS] zipline descent, sag, drop-off, and one-handed fire gating\n");
}

// ---------------------------------------------------------------------------
// 5. Optiwand: snake cam under a closed door + BVH-checked target tagging
// ---------------------------------------------------------------------------

void testOptiwandUnderDoorTagging() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  // Solid concrete pillar occluding everything to the right of x = 1.2.
  appendSolid(tris, Vec3{1.2, 0.0, -6.6}, Vec3{7.0, 3.0, -6.3}, 9100);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  InteractiveWorldSystem iw;
  InteractiveDoor door{};
  door.label = "BREACH DOOR";
  door.hinge_pos = Vec3{0.0, 0.0, -3.0};
  door.is_open = false;
  const std::uint32_t door_id = iw.addDoor(door);
  assert(door_id != 0u);

  net::AuthoritativeCellWorld world;
  const EntityId visible_bot = world.spawnPatrolBot(Vec3{0.0, 0.0, -9.0}, Vec3{0.0, 0.0, -9.0},
                                                    0.0, 1);
  const EntityId hidden_bot = world.spawnPatrolBot(Vec3{3.5, 0.0, -9.5}, Vec3{3.5, 0.0, -9.5},
                                                   0.0, 1);
  const EntityId friendly = world.spawnPlayer(Vec3{-2.0, 0.0, -8.0}, /*team_id=*/0);

  SecurityAndEventsSystem sec;
  AutoTurret turret{};
  turret.base_pos = Vec3{-2.0, 0.6, -11.0};
  turret.range_m = 24.0;
  const std::uint32_t turret_id = sec.addTurret(turret);
  assert(turret_id != 0u);

  VerticalAndBreachController rig;
  const Vec3 player_pos{0.0, 0.0, -2.0};
  const Vec3 eye_pos{0.0, 1.62, -2.0};
  std::string log;
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, CoverApertureCombatState{}, &iw, bvh,
                            &log));
  assert(rig.state().optiwand.mode == OptiwandMode::UnderDoor);
  assert(rig.state().optiwand.door_id == door_id);
  assert(contains(log, "SNAKE CAM"));
  // Eye sits low and just past the door leaf, along the approach direction.
  assert(near(rig.state().optiwand.camera_eye.y, door.hinge_pos.y + 0.24, 1e-9));
  assert(near(rig.state().optiwand.camera_eye.z, door.hinge_pos.z - 0.78, 1e-6));
  assert(rig.state().optiwand.marked_targets.empty());

  rig.step(kDt, player_pos, 0.0, 0.0, 0.0, false, 1, CoverApertureCombatState{}, bvh, &iw,
           &world, &sec, nullptr, 555u);

  const OptiwandMarkedTarget* hostile_tag = findTag(rig.state().optiwand, visible_bot);
  assert(hostile_tag != nullptr);
  assert(hostile_tag->label == "HOSTILE");
  assert(!hostile_tag->is_gadget);
  assert(near(hostile_tag->remaining_s, 12.0, 1e-6));
  assert(near(hostile_tag->position.y, 1.25, 1e-9));

  // Turret tagged as a gadget; hidden bot and friendlies never are.
  const std::uint64_t turret_tag_id = 2000000ull + turret_id;
  const OptiwandMarkedTarget* turret_tag = findTag(rig.state().optiwand, turret_tag_id);
  assert(turret_tag != nullptr);
  assert(turret_tag->label == "TURRET");
  assert(turret_tag->is_gadget);
  assert(findTag(rig.state().optiwand, hidden_bot) == nullptr);
  assert(findTag(rig.state().optiwand, friendly) == nullptr);

  // Re-scanning refreshes instead of duplicating.
  const std::size_t tag_count = rig.state().optiwand.marked_targets.size();
  rig.step(kDt, player_pos, 0.0, 0.0, 0.0, false, 1, CoverApertureCombatState{}, bvh, &iw,
           &world, &sec, nullptr, 555u);
  assert(rig.state().optiwand.marked_targets.size() == tag_count);

  // Aiming away from the room clears the cone: nothing new is tagged.
  rig.closeOptiwand();
  assert(rig.state().optiwand.mode == OptiwandMode::Inactive);
  assert(rig.state().optiwand.marked_targets.size() == tag_count);
  assert(rig.toggleOptiwand(player_pos, eye_pos, 3.14159265358979323846,
                            CoverApertureCombatState{}, &iw, bvh, nullptr));
  rig.step(kDt, player_pos, 3.14159265358979323846, 0.0, 0.0, false, 1,
           CoverApertureCombatState{}, bvh, &iw, &world, &sec, nullptr, 555u);
  assert(rig.state().optiwand.marked_targets.size() == tag_count);

  // Tag timers decay and the entries expire after 12 s of stowing.
  rig.closeOptiwand();
  for (int i = 0; i < 70; ++i) {
    rig.step(0.2, player_pos, 0.0, 0.0, 0.0, false, 1, CoverApertureCombatState{}, bvh,
             nullptr, nullptr, nullptr, nullptr, 555u);
  }
  assert(rig.state().optiwand.mode == OptiwandMode::Inactive);
  assert(rig.state().optiwand.marked_targets.empty());

  std::printf("[PASS] Optiwand snake cam tags visible hostiles/turrets through BVH LOS\n");
}

// ---------------------------------------------------------------------------
// 6. Optiwand around cover corners and wall faces
// ---------------------------------------------------------------------------

void testOptiwandAroundCorner() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  VerticalAndBreachController rig;
  const Vec3 player_pos{0.0, 0.0, 5.0};
  const Vec3 eye_pos{0.0, 1.62, 5.0};

  // No cover, no wall, no door: the wand stays stowed.
  assert(!rig.toggleOptiwand(player_pos, eye_pos, 0.0, CoverApertureCombatState{}, nullptr,
                             bvh, nullptr));
  assert(rig.state().optiwand.mode == OptiwandMode::Inactive);

  CoverApertureCombatState left_cover{};
  left_cover.in_cover = true;
  left_cover.cover_type = CoverApertureType::CornerLeft;
  std::string log;
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, left_cover, nullptr, bvh, &log));
  assert(rig.state().optiwand.mode == OptiwandMode::AroundCorner);
  assert(contains(log, "CORNER"));
  // CornerLeft shifts the camera to the operator's left (-right when yaw = 0).
  assert(near(rig.state().optiwand.camera_eye.x, eye_pos.x - 0.72, 1e-9));
  assert(near(rig.state().optiwand.camera_eye.y, eye_pos.y, 1e-9));
  assert(near(rig.state().optiwand.camera_eye.z, eye_pos.z, 1e-9));

  // Toggling again stows it.
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, left_cover, nullptr, bvh, &log));
  assert(rig.state().optiwand.mode == OptiwandMode::Inactive);
  assert(log == "OPTIWAND STOWED");

  CoverApertureCombatState right_cover{};
  right_cover.in_cover = true;
  right_cover.cover_type = CoverApertureType::CornerRight;
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, right_cover, nullptr, bvh, nullptr));
  assert(near(rig.state().optiwand.camera_eye.x, eye_pos.x + 0.72, 1e-9));
  rig.closeOptiwand();

  // Over-cover peek raises the eye and pushes it forward.
  CoverApertureCombatState low_cover{};
  low_cover.in_cover = true;
  low_cover.cover_type = CoverApertureType::LowCover;
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, low_cover, nullptr, bvh, nullptr));
  assert(near(rig.state().optiwand.camera_eye.y, eye_pos.y + 0.35, 1e-9));
  assert(rig.state().optiwand.camera_eye.z < eye_pos.z - 0.5);
  rig.closeOptiwand();

  // A closed door within reach always wins over a plain wall.
  std::vector<Triangle> wall_tris;
  appendFloor(wall_tris);
  appendSolid(wall_tris, Vec3{-6.0, 0.0, 3.9}, Vec3{6.0, 3.0, 4.2}, 9200);
  Bvh3D wall_bvh;
  wall_bvh.build(std::move(wall_tris));
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, CoverApertureCombatState{}, nullptr,
                            wall_bvh, nullptr));
  assert(rig.state().optiwand.mode == OptiwandMode::AroundCorner);
  rig.closeOptiwand();

  // Without cover the wall probe still allows a forward peek.
  InteractiveWorldSystem empty_iw;
  assert(rig.toggleOptiwand(player_pos, eye_pos, 0.0, CoverApertureCombatState{}, &empty_iw,
                            wall_bvh, nullptr));
  assert(rig.state().optiwand.mode == OptiwandMode::AroundCorner);

  std::printf("[PASS] Optiwand around-corner left/right, over-cover, and wall peek\n");
}

// ---------------------------------------------------------------------------
// 7. Door Kick Breach staggers hostiles behind the door
// ---------------------------------------------------------------------------

void testDoorKickBreach() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  InteractiveWorldSystem iw;
  InteractiveDoor door{};
  door.label = "KICK DOOR";
  door.hinge_pos = Vec3{0.0, 0.0, -4.0};
  const std::uint32_t door_id = iw.addDoor(door);

  net::AuthoritativeCellWorld world;
  const EntityId near_bot = world.spawnPatrolBot(Vec3{0.5, 0.0, -6.0}, Vec3{0.5, 0.0, -6.0});
  const EntityId far_bot = world.spawnPatrolBot(Vec3{0.0, 0.0, -14.0}, Vec3{0.0, 0.0, -14.0});
  const EntityId friendly = world.spawnPlayer(Vec3{0.0, 0.0, -5.0}, /*team_id=*/0);

  VerticalAndBreachController rig;
  const EntityId actor = 4242u;

  // Out of reach: nothing breaks.
  const DoorBreachOutcome missed =
      rig.executeDoorBreach(Vec3{0.0, 0.0, 6.0}, 0.0, iw, &world, actor);
  assert(!missed.breached);
  assert(missed.staggered_entities.empty());
  assert(!iw.doors()[0].is_open);

  const DoorBreachOutcome outcome =
      rig.executeDoorBreach(Vec3{0.0, 0.0, -2.5}, 0.0, iw, &world, actor);
  assert(outcome.breached);
  assert(outcome.door_id == door_id);
  assert(near(outcome.door_pos.z, -4.0, 1e-9));
  assert(outcome.log_message == "DOOR BREACHED! Hostiles staggered.");
  assert(iw.doors()[0].is_open);
  assert(iw.doors()[0].breached);

  bool staggered_near = false;
  bool staggered_far = false;
  bool staggered_friendly = false;
  for (const EntityId id : outcome.staggered_entities) {
    if (id == near_bot) {
      staggered_near = true;
    }
    if (id == far_bot) {
      staggered_far = true;
    }
    if (id == friendly) {
      staggered_friendly = true;
    }
  }
  assert(staggered_near);
  assert(!staggered_far);
  assert(!staggered_friendly);
  assert(outcome.staggered_entities.size() == 1u);

  // A locked door is still kicked open by the breach.
  InteractiveWorldSystem locked_iw;
  InteractiveDoor locked{};
  locked.hinge_pos = Vec3{3.0, 0.0, -4.0};
  locked.locked = true;
  locked.required_keycard_id = 101;
  const std::uint32_t locked_id = locked_iw.addDoor(locked);
  const DoorBreachOutcome kicked =
      rig.executeDoorBreach(Vec3{3.0, 0.0, -2.0}, 0.0, locked_iw, nullptr, actor);
  assert(kicked.breached);
  assert(kicked.door_id == locked_id);
  assert(kicked.staggered_entities.empty());
  assert(locked_iw.doors()[0].is_open);
  assert(!locked_iw.doors()[0].locked);

  std::printf("[PASS] Door Kick Breach opens closed/locked doors and staggers hostiles\n");
}

// ---------------------------------------------------------------------------
// 8. ALPHA-2 `BREACH & FLASH` squad order
// ---------------------------------------------------------------------------

void testAlpha2BreachAndFlashOrder() {
  assert(std::string(squadOrderName(SquadOrderKind::BreachAndFlash)) == "BREACH & FLASH");

  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  InteractiveWorldSystem iw;
  InteractiveDoor door{};
  door.label = "ROOM DOOR";
  door.hinge_pos = Vec3{0.0, 0.0, -8.0};
  const std::uint32_t door_id = iw.addDoor(door);

  SquadAiAndContractsSystem sys;
  const Vec3 spawn{0.0, 0.0, 0.0};
  sys.initForArena(spawn, Vec3{0.0, 3.2, -14.0}, Vec3{0.0, 6.4, -26.0});
  assert(sys.squadmate().order == SquadOrderKind::Follow);

  const std::string reply =
      sys.issueSquadOrder(SquadOrderKind::BreachAndFlash, spawn, door.hinge_pos);
  assert(contains(reply, "ALPHA-2: Moving to breach and flash!"));
  assert(sys.squadmate().order == SquadOrderKind::BreachAndFlash);
  assert(near(distance(sys.squadmate().order_anchor, door.hinge_pos), 0.0, 1e-9));

  bool breached = false;
  bool threw_flash = false;
  std::uint32_t breached_id = 0;
  Vec3 flash_pos{};
  bool flash_log_seen = false;
  std::size_t breach_ticks = 0;

  for (int i = 0; i < 240; ++i) {
    const SquadContractTickOutput out =
        sys.step(kDt, spawn, true, false, bvh, &iw, nullptr);
    if (out.squadmate_breached_door) {
      breached = true;
      breached_id = out.breached_door_id;
      ++breach_ticks;
    }
    if (out.squadmate_threw_flash) {
      threw_flash = true;
      flash_pos = out.flash_target_pos;
      for (const std::string& msg : out.log_messages) {
        if (contains(msg, "FLASH OUT! BREACHING!")) {
          flash_log_seen = true;
        }
      }
    }
    if (breached && threw_flash) {
      break;
    }
  }

  assert(breached);
  assert(threw_flash);
  assert(breach_ticks == 1u);
  assert(breached_id == door_id);
  assert(flash_log_seen);
  assert(iw.doors()[0].is_open);

  // The flash lands 2.5 m in front of ALPHA-2, next to the breached door.
  assert(near(distance(flash_pos, iw.doors()[0].hinge_pos), 2.5, 0.35));
  // ALPHA-2 rolls straight into the assault so the push never stalls.
  assert(sys.squadmate().order == SquadOrderKind::Assault);
  assert(near(distance(sys.squadmate().order_anchor, iw.doors()[0].hinge_pos), 0.0, 1e-9));

  // A repeat tick cannot breach the same (now open) door again.
  const SquadContractTickOutput after =
      sys.step(kDt, spawn, true, false, bvh, &iw, nullptr);
  assert(!after.squadmate_breached_door);
  assert(!after.squadmate_threw_flash);

  std::printf("[PASS] ALPHA-2 BREACH & FLASH order breaches the door and throws a flash\n");
}

}  // namespace

int main() {
  testOneHandedZiplineWeapons();
  testDefaultVerticalRig();
  testLadderClimbAndDismount();
  testZiplineRideAndOneHandedFire();
  testOptiwandUnderDoorTagging();
  testOptiwandAroundCorner();
  testDoorKickBreach();
  testAlpha2BreachAndFlashOrder();
  std::printf("ALL vertical_and_breach tests PASSED.\n");
  return 0;
}
