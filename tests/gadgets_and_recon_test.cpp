// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/gadgets_and_recon.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::net;
using namespace shooter::spatial;

constexpr double kPi = 3.14159265358979323846;
constexpr double kPlayerEyeHeightM = 1.45;

[[nodiscard]] bool near(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps;
}

[[nodiscard]] Bvh3D buildBoxBvh(const Vec3& center, const Vec3& half_extents) {
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, center, half_extents, 1001,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete);
  Bvh3D bvh;
  bvh.build(std::move(tris));
  return bvh;
}

[[nodiscard]] bool hasLogContaining(const std::vector<std::string>& logs,
                                    const std::string& needle) {
  for (const std::string& msg : logs) {
    if (msg.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// 1. FPV drone: launch, BVH wall clamping, auto-spotting, battery drain/recharge
// ---------------------------------------------------------------------------

void testDroneLaunchCollisionSpottingAndBattery() {
  // --- Launch pose ---------------------------------------------------------
  GadgetsAndReconSystem gadgets;
  assert(!gadgets.drone().active);
  assert(gadgets.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  const FpvReconDrone& drone = gadgets.drone();
  assert(drone.active);
  assert(near(drone.position.x, 0.0));
  assert(near(drone.position.y, 1.7));
  assert(near(drone.position.z, -1.2));
  assert(near(drone.pitch_rad, -0.15));
  assert(near(drone.yaw_rad, 0.0));
  assert(near(drone.battery_ratio, 1.0));

  // Toggling again recalls instead of relaunching.
  assert(!gadgets.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  assert(!gadgets.drone().active);

  // --- BVH wall clamping ---------------------------------------------------
  GadgetsAndReconSystem wall_flier;
  const Bvh3D wall = buildBoxBvh(Vec3{0.0, 1.5, -4.0}, Vec3{6.0, 1.5, 0.25});
  assert(wall_flier.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  // Level out the launch pitch so the scout flies straight at the wall.
  wall_flier.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.15, wall,
                       nullptr, nullptr);
  double max_z_penetration = 0.0;
  for (int i = 0; i < 40; ++i) {
    wall_flier.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 1.0, 0.0, 0.0, 0.0, 0.0, wall,
                         nullptr, nullptr);
    const Vec3 pos = wall_flier.drone().position;
    assert(pos.z > -3.75);  // Never enters the wall slab.
    assert(pos.y > -0.1);   // Never falls through the parking deck floor.
    max_z_penetration = std::min(max_z_penetration, pos.z);
  }
  assert(max_z_penetration > -3.75);
  assert(wall_flier.drone().position.z < -3.0);  // Did reach the wall face.

  // --- Auto-spotting of hostile targets ------------------------------------
  AuthoritativeCellWorld world;
  const EntityId hostile =
      world.spawnPatrolBot(Vec3{0.0, 0.0, -20.0}, Vec3{0.0, 0.0, -20.0}, 0.0, 1);
  (void)world.spawnPlayer(Vec3{40.0, 0.0, -40.0}, 0);
  (void)hostile;

  GadgetsAndReconSystem spotter;
  const Bvh3D empty_bvh;
  GadgetTickOutput spot_out{};
  assert(spotter.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  spotter.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.15, empty_bvh,
                    &world, &spot_out);
  assert(spotter.drone().spotted_entities.size() == 1);
  assert(spotter.drone().spotted_entities[0] == hostile);
  assert(spot_out.newly_spotted_count == 1);
  assert(hasLogContaining(spot_out.log_messages, "[DRONE] SPOTTED HOSTILE TARGET"));

  // Already known targets do not report again.
  GadgetTickOutput re_spot{};
  spotter.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.0, empty_bvh,
                    &world, &re_spot);
  assert(re_spot.newly_spotted_count == 0);
  assert(re_spot.log_messages.empty());
  assert(spotter.drone().spotted_entities.size() == 1);

  // A concrete wall blocks spotting entirely.
  GadgetsAndReconSystem occluded;
  const Bvh3D blocking = buildBoxBvh(Vec3{0.0, 1.5, -10.0}, Vec3{6.0, 1.5, 0.25});
  GadgetTickOutput blocked_out{};
  assert(occluded.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  occluded.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.15, blocking,
                     &world, &blocked_out);
  assert(occluded.drone().spotted_entities.empty());
  assert(blocked_out.newly_spotted_count == 0);

  // --- Battery drain, auto-recharge and low-battery lockout ---------------
  GadgetsAndReconSystem battery;
  const Bvh3D no_world_bvh;
  assert(battery.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  for (int i = 0; i < 10; ++i) {
    battery.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.0, no_world_bvh,
                      nullptr, nullptr);
  }
  assert(near(battery.drone().battery_ratio, 1.0 - 0.022 * 1.0, 1e-9));

  battery.recallDrone();
  assert(!battery.drone().active);
  const double drained = battery.drone().battery_ratio;
  battery.stepWorld(0.25, no_world_bvh, nullptr);
  assert(near(battery.drone().battery_ratio, drained + 0.08 * 0.25, 1e-9));
  battery.stepWorld(60.0, no_world_bvh, nullptr);  // Clamped internally, still recharges.
  assert(battery.drone().battery_ratio <= 1.0);
  assert(battery.drone().battery_ratio > drained);

  // Drain below the launch threshold: relaunch is refused until recharged.
  GadgetsAndReconSystem low_battery;
  assert(low_battery.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  for (int i = 0; i < 419; ++i) {
    low_battery.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.0,
                          no_world_bvh, nullptr, nullptr);
  }
  assert(low_battery.drone().battery_ratio < 0.08);
  assert(low_battery.drone().battery_ratio > 0.0);
  assert(!low_battery.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));  // Recall.
  assert(!low_battery.drone().active);
  assert(!low_battery.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));  // Too flat.
  assert(!low_battery.drone().active);
  low_battery.stepWorld(0.25, no_world_bvh, nullptr);
  assert(low_battery.drone().battery_ratio >= 0.08);
  assert(low_battery.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  assert(low_battery.drone().active);

  // --- Range leash ---------------------------------------------------------
  GadgetsAndReconSystem leash;
  assert(leash.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  leash.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, 0.0, 0.0, 0.15, no_world_bvh,
                  nullptr, nullptr);
  for (int i = 0; i < 200; ++i) {
    leash.stepDrone(0.1, Vec3{0.0, 0.0, 0.0}, 1.0, 0.0, 0.0, 0.0, 0.0, no_world_bvh,
                    nullptr, nullptr);
    if (!leash.drone().active) {
      break;
    }
    assert(distance(leash.drone().position, Vec3{0.0, 0.0, 0.0}) <=
           leash.drone().max_range_m + 1e-6);
  }

  std::printf("[PASS] Test 1: FPV drone launch, wall clamp, spotting, battery\n");
}

// ---------------------------------------------------------------------------
// 2. Binoculars: rangefinder distance/zeroing, zoom cycling, thermal toggle
// ---------------------------------------------------------------------------

void testBinocularRangefinderZoomAndThermal() {
  GadgetsAndReconSystem gadgets;
  const Bvh3D empty_bvh;
  const Vec3 eye{0.0, 1.6, 0.0};
  const Vec3 look{0.0, 0.0, -1.0};

  // Hostile at ~95 m -> 100 m zeroing.
  AuthoritativeCellWorld hostile_world;
  (void)hostile_world.spawnPatrolBot(Vec3{0.0, 0.0, -95.0}, Vec3{0.0, 0.0, -95.0}, 0.0, 1);
  gadgets.updateBinocularsRangefinder(eye, look, empty_bvh, &hostile_world);
  assert(gadgets.binoculars().target_label == "HOSTILE");
  assert(near(gadgets.binoculars().measured_distance_m, 95.0, 1e-6));
  assert(near(gadgets.binoculars().recommended_zeroing_m, 100.0));
  assert(near(gadgets.binoculars().aim_point.z, -95.0, 1e-6));

  // Allied character at ~40 m -> ALLY + 50 m zeroing.
  AuthoritativeCellWorld ally_world;
  (void)ally_world.spawnPlayer(Vec3{0.0, 0.0, -40.0}, 0);
  gadgets.updateBinocularsRangefinder(eye, look, empty_bvh, &ally_world);
  assert(gadgets.binoculars().target_label == "ALLY");
  assert(near(gadgets.binoculars().measured_distance_m, 40.0, 1e-6));
  assert(near(gadgets.binoculars().recommended_zeroing_m, 50.0));

  // Character far off the laser axis is ignored (0.55 m tolerance).
  AuthoritativeCellWorld offset_world;
  (void)offset_world.spawnPatrolBot(Vec3{0.9, 0.0, -60.0}, Vec3{0.9, 0.0, -60.0}, 0.0, 1);
  gadgets.updateBinocularsRangefinder(eye, look, empty_bvh, &offset_world);
  assert(gadgets.binoculars().target_label.empty());
  assert(near(gadgets.binoculars().measured_distance_m, 0.0));
  assert(near(gadgets.binoculars().recommended_zeroing_m, 100.0));

  // Structure at ~205 m -> STRUCTURE + 200 m zeroing.
  const Bvh3D far_wall = buildBoxBvh(Vec3{0.0, 1.6, -205.4}, Vec3{10.0, 3.0, 0.4});
  gadgets.updateBinocularsRangefinder(eye, look, far_wall, nullptr);
  assert(gadgets.binoculars().target_label == "STRUCTURE");
  assert(near(gadgets.binoculars().measured_distance_m, 205.0, 1e-6));
  assert(near(gadgets.binoculars().recommended_zeroing_m, 200.0));

  // Nothing in front: no label, aim point sits at max range.
  gadgets.updateBinocularsRangefinder(eye, look, empty_bvh, nullptr);
  assert(gadgets.binoculars().target_label.empty());
  assert(near(gadgets.binoculars().aim_point.z, -300.0, 1e-6));
  assert(near(gadgets.binoculars().recommended_zeroing_m, 100.0));

  // Zoom cycle 2x -> 4x -> 8x.
  GadgetsAndReconSystem zoom;
  assert(near(zoom.binoculars().zoom_level, 4.0));
  zoom.cycleBinocularsZoom();
  assert(near(zoom.binoculars().zoom_level, 8.0));
  zoom.cycleBinocularsZoom();
  assert(near(zoom.binoculars().zoom_level, 2.0));
  zoom.cycleBinocularsZoom();
  assert(near(zoom.binoculars().zoom_level, 4.0));

  // Thermal overlay toggle.
  assert(!zoom.binoculars().thermal_active);
  zoom.toggleThermal();
  assert(zoom.binoculars().thermal_active);
  zoom.toggleThermal();
  assert(!zoom.binoculars().thermal_active);

  // Activating binoculars recalls an airborne drone; deactivating keeps zoom.
  GadgetsAndReconSystem swap;
  assert(swap.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  swap.toggleBinoculars();
  assert(swap.binoculars().active);
  assert(!swap.drone().active);
  swap.toggleBinoculars();
  assert(!swap.binoculars().active);

  std::printf("[PASS] Test 2: Rangefinder, zeroing ladder, zoom cycle, thermal\n");
}

// ---------------------------------------------------------------------------
// 3. Tripwire mines: placement, hostile crossing, friendly safety, shooting
// ---------------------------------------------------------------------------

void testTripwireDetonationAndShooting() {
  const Bvh3D empty_bvh;

  // --- Placement -----------------------------------------------------------
  GadgetsAndReconSystem gadgets;
  assert(gadgets.tripwireAmmo() == 2);
  std::string log;
  const std::uint32_t mine_id =
      gadgets.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, &log);
  assert(mine_id == 1);
  assert(log == "[GADGET] LASER TRIPWIRE ARMED");
  assert(gadgets.tripwireAmmo() == 1);
  assert(gadgets.tripwires().size() == 1);
  assert(near(gadgets.tripwires()[0].anchor_pos.x, 0.0));
  assert(near(gadgets.tripwires()[0].anchor_pos.y, 0.35));
  assert(near(gadgets.tripwires()[0].anchor_pos.z, -1.1));
  assert(near(gadgets.tripwires()[0].beam_end_pos.x, 3.6));
  assert(near(gadgets.tripwires()[0].beam_end_pos.z, -1.1));
  assert(gadgets.tripwires()[0].armed);
  assert(!gadgets.tripwires()[0].detonated);

  // A side wall shortens the beam.
  GadgetsAndReconSystem wall_beam;
  const Bvh3D side_wall = buildBoxBvh(Vec3{2.0, 0.35, -1.1}, Vec3{0.2, 1.0, 2.0});
  wall_beam.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, side_wall, 0, nullptr);
  assert(near(wall_beam.tripwires()[0].beam_end_pos.x, 1.8, 1e-6));

  // --- Hostile crossing the beam triggers the blast -----------------------
  AuthoritativeCellWorld world;
  const EntityId hostile =
      world.spawnPatrolBot(Vec3{1.8, 0.0, -1.1}, Vec3{1.8, 0.0, -1.1}, 0.0, 1);
  GadgetTickOutput tick = gadgets.stepWorld(1.0 / 60.0, empty_bvh, &world);
  assert(gadgets.tripwires()[0].detonated);
  assert(!gadgets.tripwires()[0].armed);
  assert(tick.detonations.size() == 1);
  assert(!tick.detonations[0].is_c4);
  assert(near(tick.detonations[0].position.y, 0.35));
  assert(hasLogContaining(tick.log_messages, "[TRIPWIRE] DETONATED ON HOSTILE"));

  const auto* hurt = world.findPlayer(hostile);
  assert(hurt != nullptr);
  assert(hurt->character.alive);
  assert(hurt->character.health < 100.0f);
  assert(near(hurt->character.armor, 0.0, 1e-3));

  // A detonated mine never fires twice.
  const float health_after = hurt->character.health;
  const GadgetTickOutput second = gadgets.stepWorld(1.0 / 60.0, empty_bvh, &world);
  assert(second.detonations.empty());
  assert(near(world.findPlayer(hostile)->character.health, health_after, 1e-6));

  // --- Friendly characters and distant hostiles never trip the beam -------
  GadgetsAndReconSystem friendly_safe;
  AuthoritativeCellWorld friendly_world;
  (void)friendly_world.spawnPlayer(Vec3{1.8, 0.0, -1.1}, 0);
  friendly_safe.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, nullptr);
  const GadgetTickOutput friendly_tick =
      friendly_safe.stepWorld(1.0 / 60.0, empty_bvh, &friendly_world);
  assert(friendly_tick.detonations.empty());
  assert(friendly_safe.tripwires()[0].armed);

  GadgetsAndReconSystem far_safe;
  AuthoritativeCellWorld far_world;
  (void)far_world.spawnPatrolBot(Vec3{1.8, 0.0, -6.0}, Vec3{1.8, 0.0, -6.0}, 0.0, 1);
  far_safe.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, nullptr);
  const GadgetTickOutput far_tick = far_safe.stepWorld(1.0 / 60.0, empty_bvh, &far_world);
  assert(far_tick.detonations.empty());
  assert(far_safe.tripwires()[0].armed);

  // --- Shooting a tripwire detonates it immediately -----------------------
  GadgetsAndReconSystem shootable;
  shootable.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, nullptr);
  GadgetTickOutput shot{};
  assert(shootable.applyBulletHit(Vec3{1.8, 0.35, 0.0}, Vec3{0.0, 0.0, -1.0}, 5.0, 10.0,
                                 empty_bvh, nullptr, &shot));
  assert(shootable.tripwires()[0].detonated);
  assert(!shootable.tripwires()[0].armed);
  assert(shot.detonations.size() == 1);
  assert(!shot.detonations[0].is_c4);
  assert(hasLogContaining(shot.log_messages, "[TRIPWIRE]"));

  // Firing at empty air does not consume the mine.
  GadgetsAndReconSystem miss;
  miss.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, nullptr);
  assert(!miss.applyBulletHit(Vec3{1.8, 0.35, 0.0}, Vec3{0.0, 1.0, 0.0}, 5.0, 10.0,
                              empty_bvh, nullptr, nullptr));
  assert(miss.tripwires()[0].armed);

  std::printf("[PASS] Test 3: Tripwire placement, crossing blast, friendly safety, shooting\n");
}

// ---------------------------------------------------------------------------
// 4. Remote C4 breaches a keycard-locked door and wrecks nearby security
// ---------------------------------------------------------------------------

void testC4BreachesLockedDoorAndDestroysSecurity() {
  GadgetsAndReconSystem gadgets;
  InteractiveWorldSystem iw;
  SecurityAndEventsSystem sec;
  AuthoritativeCellWorld world;

  InteractiveDoor locked_door{};
  locked_door.label = "LOCKED ARMORY DOOR";
  locked_door.hinge_pos = Vec3{0.0, 0.0, -3.0};
  locked_door.locked = true;
  locked_door.required_keycard_id = 101;
  const std::uint32_t door_id = iw.addDoor(locked_door);
  assert(!iw.hasKeycard(101));

  AutoTurret turret{};
  turret.base_pos = Vec3{2.0, 0.0, -2.6};
  turret.hp = 120.0;
  sec.addTurret(turret);
  SecurityCamera camera{};
  camera.mount_pos = Vec3{2.0, 2.2, -2.6};
  camera.hp = 35.0;
  sec.addCamera(camera);

  const EntityId bot =
      world.spawnPatrolBot(Vec3{1.0, 0.0, -2.0}, Vec3{1.0, 0.0, -2.0}, 0.0, 1);

  const Bvh3D wall = buildBoxBvh(Vec3{0.62, 1.4, -3.2}, Vec3{1.2, 1.4, 0.2});

  // --- Planting on the locked door ----------------------------------------
  assert(gadgets.c4Ammo() == 2);
  std::string log;
  const Vec3 eye{0.62, 1.4, 0.0};
  const std::uint32_t charge_id =
      gadgets.plantC4Charge(eye, Vec3{0.0, 0.0, -1.0}, wall, &iw, 0, &log);
  assert(charge_id == 1);
  assert(log == "[C4] BREACH CHARGE PLANTED (PRESS [=] TO DETONATE)");
  assert(gadgets.c4Ammo() == 1);
  assert(gadgets.c4Charges().size() == 1);
  assert(gadgets.c4Charges()[0].attached_door_id == door_id);
  assert(near(gadgets.c4Charges()[0].position.z, -2.95, 1e-6));
  assert(near(gadgets.c4Charges()[0].surface_normal.z, 1.0, 1e-6));
  assert(gadgets.hasArmedC4());

  // Air planting falls back to a 1.4 m offset and no door attachment.
  GadgetsAndReconSystem air_plant;
  const std::uint32_t air_id =
      air_plant.plantC4Charge(Vec3{0.0, 1.0, 0.0}, Vec3{0.0, 0.0, -1.0}, Bvh3D{}, nullptr, 0,
                              nullptr);
  assert(air_id == 1);
  assert(near(air_plant.c4Charges()[0].position.z, -1.4, 1e-6));
  assert(air_plant.c4Charges()[0].attached_door_id == 0);

  // --- Detonation ----------------------------------------------------------
  const GadgetTickOutput blast = gadgets.detonateArmedC4(wall, &iw, &sec, &world);
  assert(blast.detonations.size() == 1);
  assert(blast.detonations[0].is_c4);
  assert(gadgets.c4Charges()[0].detonated);
  assert(!gadgets.hasArmedC4());

  const InteractiveDoor& breached = iw.doors()[0];
  assert(breached.door_id == door_id);
  assert(breached.breached);
  assert(breached.is_open);
  assert(!breached.locked);
  assert(breached.target_angle_rad > 1.5);

  // The hinge swings fully open once the interactive world is stepped.
  iw.step(1.0);
  assert(iw.doors()[0].open_angle_rad > 1.5);

  assert(sec.turrets()[0].destroyed);
  assert(sec.cameras()[0].destroyed);
  assert(hasLogContaining(blast.log_messages, "AUTO TURRET #1 DESTROYED"));
  assert(hasLogContaining(blast.log_messages, "CCTV CAM #1 DESTROYED"));

  const auto* hurt_bot = world.findPlayer(bot);
  assert(hurt_bot != nullptr);
  assert(hurt_bot->character.alive);
  assert(hurt_bot->character.health < 100.0f);

  // Second detonation has nothing left to fire.
  const GadgetTickOutput repeat = gadgets.detonateArmedC4(wall, &iw, &sec, &world);
  assert(repeat.detonations.empty());

  // Empty inventory refuses new charges.
  GadgetsAndReconSystem spent;
  assert(spent.plantC4Charge(eye, Vec3{0.0, 0.0, -1.0}, wall, &iw, 0, nullptr) != 0);
  assert(spent.plantC4Charge(eye, Vec3{0.0, 0.0, -1.0}, wall, &iw, 0, nullptr) != 0);
  assert(spent.plantC4Charge(eye, Vec3{0.0, 0.0, -1.0}, wall, &iw, 0, nullptr) == 0);
  assert(spent.c4Ammo() == 0);

  std::printf("[PASS] Test 4: C4 breaches keycard door, kills turret/camera, hurts bot\n");
}

// ---------------------------------------------------------------------------
// 5. Destructible ceiling lights and the darkness stealth bonus
// ---------------------------------------------------------------------------

void testDestructibleLightsAndDarkness() {
  GadgetsAndReconSystem gadgets;
  const Bvh3D empty_bvh;
  const std::vector<double> floors{0.0, 3.85};

  gadgets.spawnDefaultLights(Vec3{0.0, 0.0, 0.0}, floors);
  assert(gadgets.lights().size() == 4);
  assert(gadgets.intactLightCount() == 4);
  assert(near(gadgets.lights()[0].position.y, 2.8));
  assert(near(gadgets.lights()[2].position.y, 3.85 + 2.8));
  assert(gadgets.lights()[0].floor_index == 0);
  assert(gadgets.lights()[3].floor_index == 1);
  assert(gadgets.lights()[0].light_id == 1);

  // A single floor band still gets at least four fixtures.
  GadgetsAndReconSystem single_floor;
  single_floor.spawnDefaultLights(Vec3{0.0, 0.0, 0.0}, {0.0});
  assert(single_floor.lights().size() >= 4);
  GadgetsAndReconSystem no_floors;
  no_floors.spawnDefaultLights(Vec3{0.0, 0.0, 0.0}, {});
  assert(no_floors.lights().size() >= 4);

  // --- Partial damage keeps the lamp burning -------------------------------
  const Vec3 lamp = gadgets.lights()[0].position;
  const Vec3 origin{0.0, lamp.y, 0.0};
  const Vec3 to_lamp = normalized(lamp - origin, {0.0, 0.0, -1.0});
  GadgetTickOutput out{};
  assert(gadgets.applyBulletHit(origin, to_lamp, 30.0, 10.0, empty_bvh, nullptr, &out));
  assert(!gadgets.lights()[0].destroyed);
  assert(near(gadgets.lights()[0].hp, 5.0));
  assert(!out.light_shattered);
  assert(near(gadgets.brokenLightDarknessBonus(Vec3{0.0, 1.45, 0.0}), 0.0));

  // --- Finishing the lamp shatters it --------------------------------------
  GadgetTickOutput shatter{};
  assert(gadgets.applyBulletHit(origin, to_lamp, 30.0, 10.0, empty_bvh, nullptr, &shatter));
  assert(gadgets.lights()[0].destroyed);
  assert(near(gadgets.lights()[0].hp, 0.0));
  assert(gadgets.intactLightCount() == 3);
  assert(shatter.light_shattered);
  assert(near(shatter.shattered_light_pos.x, lamp.x));
  assert(near(shatter.shattered_light_pos.z, lamp.z));
  assert(hasLogContaining(shatter.log_messages, "CEILING LAMP SHATTERED"));

  // Already-broken fixtures no longer register hits.
  assert(!gadgets.applyBulletHit(origin, to_lamp, 30.0, 10.0, empty_bvh, nullptr, &out));

  // --- Darkness bonus ------------------------------------------------------
  const Vec3 under_lamp{lamp.x, 1.45, lamp.z};
  assert(gadgets.brokenLightDarknessBonus(under_lamp) > 0.25);
  assert(near(gadgets.brokenLightDarknessBonus(under_lamp), 0.34, 1e-9));
  assert(near(gadgets.brokenLightDarknessBonus(Vec3{lamp.x + 30.0, 1.45, lamp.z}), 0.0));
  // Same footprint but one deck higher: no bonus.
  assert(near(gadgets.brokenLightDarknessBonus(Vec3{lamp.x, 3.85 + 1.45, lamp.z}), 0.0));

  // --- Walls stop bullets before they reach the fixture -------------------
  GadgetsAndReconSystem shielded;
  shielded.spawnDefaultLights(Vec3{0.0, 0.0, 0.0}, floors);
  const Vec3 target = shielded.lights()[0].position;
  const Vec3 shoot_from{0.0, target.y, 0.0};
  const Vec3 aim = normalized(target - shoot_from, {0.0, 0.0, -1.0});
  const Bvh3D blocker = buildBoxBvh(Vec3{(shoot_from.x + target.x) * 0.5, target.y,
                                         (shoot_from.z + target.z) * 0.5},
                                    Vec3{1.6, 0.6, 0.12});
  assert(!shielded.applyBulletHit(shoot_from, aim, 30.0, 100.0, blocker, nullptr, &out));
  assert(shielded.intactLightCount() == 4);

  std::printf("[PASS] Test 5: Lamp shatter, darkness bonus, and wall shielding\n");
}

// ---------------------------------------------------------------------------
// 6. clear() and inventory top-ups
// ---------------------------------------------------------------------------

void testClearAndInventory() {
  GadgetsAndReconSystem gadgets;
  const Bvh3D empty_bvh;
  gadgets.spawnDefaultLights(Vec3{0.0, 0.0, 0.0}, {0.0, 3.85});
  assert(gadgets.toggleDrone(Vec3{0.0, 0.0, 0.0}, 0.0));
  gadgets.toggleBinoculars();
  gadgets.toggleThermal();
  gadgets.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, nullptr);
  gadgets.plantC4Charge(Vec3{0.0, 1.0, 0.0}, Vec3{0.0, 0.0, -1.0}, empty_bvh, nullptr, 0,
                        nullptr);
  GadgetTickOutput out{};
  gadgets.applyBulletHit(Vec3{0.0, 2.8, 0.0}, Vec3{0.95, 0.0, 0.31}, 20.0, 100.0,
                         empty_bvh, nullptr, &out);

  gadgets.clear();
  assert(gadgets.lights().empty());
  assert(gadgets.tripwires().empty());
  assert(gadgets.c4Charges().empty());
  assert(!gadgets.drone().active);
  assert(near(gadgets.drone().battery_ratio, 1.0));
  assert(!gadgets.binoculars().active);
  assert(!gadgets.binoculars().thermal_active);
  assert(near(gadgets.binoculars().zoom_level, 4.0));
  assert(gadgets.tripwireAmmo() == 2);
  assert(gadgets.c4Ammo() == 2);
  assert(gadgets.intactLightCount() == 0);
  assert(!gadgets.hasArmedC4());
  assert(near(gadgets.brokenLightDarknessBonus(Vec3{}), 0.0));

  // ID counters restart from 1 after clear().
  assert(gadgets.addLightFixture(DestructibleLightFixture{}) == 1);
  assert(gadgets.placeTripwireMine(Vec3{0.0, 0.0, 0.0}, 0.0, empty_bvh, 0, nullptr) == 1);
  assert(gadgets.plantC4Charge(Vec3{0.0, 1.0, 0.0}, Vec3{0.0, 0.0, -1.0}, empty_bvh,
                               nullptr, 0, nullptr) == 1);

  // Inventory top-ups, clamping at zero.
  GadgetsAndReconSystem stock;
  stock.addInventoryCharges(3, 1);
  assert(stock.tripwireAmmo() == 5);
  assert(stock.c4Ammo() == 3);
  stock.addInventoryCharges(-10, -10);
  assert(stock.tripwireAmmo() == 0);
  assert(stock.c4Ammo() == 0);
  // A non-zero operator yaw offsets the launch pose along that heading.
  assert(stock.toggleDrone(Vec3{0.0, 0.0, 0.0}, kPi * 0.5));
  assert(stock.drone().active);
  assert(near(stock.drone().position.x, -1.2, 1e-6));
  assert(near(stock.drone().position.y, 1.7, 1e-6));
  assert(near(stock.drone().position.z, 0.0, 1e-6));
  assert(near(stock.drone().yaw_rad, kPi * 0.5, 1e-9));

  std::printf("[PASS] Test 6: clear() resets state/IDs and inventory top-ups\n");
}

}  // namespace

int main() {
  testDroneLaunchCollisionSpottingAndBattery();
  testBinocularRangefinderZoomAndThermal();
  testTripwireDetonationAndShooting();
  testC4BreachesLockedDoorAndDestroysSecurity();
  testDestructibleLightsAndDarkness();
  testClearAndInventory();
  std::printf("gadgets_and_recon_test passed\n");
  return 0;
}
