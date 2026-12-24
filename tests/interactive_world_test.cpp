// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "gameplay/interactive_world.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "spatial/portal_culler.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::gameplay;

constexpr double kEps = 1e-9;

[[nodiscard]] bool near(double a, double b, double eps = kEps) {
  return std::fabs(a - b) <= eps;
}

[[nodiscard]] Vec3 doorCenterOf(const InteractiveDoor& door) {
  return door.hinge_pos + Vec3{door.half_extents.x, 0.0, 0.0};
}

/** Runs `frames` fixed 60 Hz door-animation steps (optionally with a portal culler). */
void runDoorFrames(InteractiveWorldSystem& world, int frames, double dt_s
#if SH_HAS_PROGRESSIVE_ENGINE
                   ,
                   fs::spatial::PortalCuller* culler = nullptr
#endif
) {
  for (int i = 0; i < frames; ++i) {
#if SH_HAS_PROGRESSIVE_ENGINE
    world.step(dt_s, culler);
#else
    world.step(dt_s);
#endif
  }
}

// ---------------------------------------------------------------------------
// 1. Doors: keycard unlock, hinge animation, portal-gate sync, breach
// ---------------------------------------------------------------------------

void testDoorKeycardAnimationAndPortalSync() {
  InteractiveWorldSystem world;
  world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});

  assert(world.doors().size() == 2);
  const InteractiveDoor& security = world.doors()[0];
  assert(security.label == "SECURITY DOOR");
  assert(security.portal_id == 10);
  assert(!security.locked);
  assert(security.required_keycard_id == 0);
  assert(near(security.hinge_pos.x, -3.8) && near(security.hinge_pos.y, 0.0) &&
         near(security.hinge_pos.z, -6.2));

  const InteractiveDoor& armory = world.doors()[1];
  assert(armory.label == "LOCKED ARMORY DOOR");
  assert(armory.portal_id == 20);
  assert(armory.locked);
  assert(!armory.is_open);
  assert(near(armory.open_angle_rad, 0.0));
  assert(armory.required_keycard_id == 101);
  assert(near(armory.hinge_pos.x, 3.8) && near(armory.hinge_pos.y, 0.0) &&
         near(armory.hinge_pos.z, -6.2));

  const std::uint32_t armory_id = armory.door_id;
  const std::uint32_t security_id = security.door_id;
  assert(armory_id != 0);
  assert(armory_id != security_id);

  // No keycard granted yet: prompt advertises breach, toggle is refused.
  assert(!world.hasKeycard(101));
  const std::string locked_prompt =
      world.nearestInteractPrompt(doorCenterOf(world.doors()[1]), 2.8);
  assert(locked_prompt.rfind("[E] LOCKED ", 0) == 0);
  assert(locked_prompt.find("(NEED KEYCARD / BREACH)") != std::string::npos);

  assert(!world.toggleDoorById(armory_id, false));
  assert(world.doors()[1].locked);
  assert(!world.doors()[1].is_open);
  assert(near(world.doors()[1].target_angle_rad, 0.0));

  // Interaction without a keycard reports a sealed door and yields no ids.
  std::uint32_t out_door = 777;
  std::uint32_t out_breaker = 777;
  const std::string sealed_log = world.interactNearest(
      doorCenterOf(world.doors()[1]), 2.8, false, &out_door, &out_breaker);
  assert(sealed_log.find("DOOR SEALED") != std::string::npos);
  assert(out_door == armory_id);
  assert(out_breaker == 0);
  assert(world.doors()[1].locked);
  assert(!world.doors()[1].is_open);

  // Granting the matching keycard flips the prompt and unlocks + opens the door.
  world.grantKeycard(101);
  world.grantKeycard(101);  // Duplicate grants stay idempotent.
  assert(world.hasKeycard(101));
  assert(!world.hasKeycard(202));
  const std::string unlock_prompt =
      world.nearestInteractPrompt(doorCenterOf(world.doors()[1]), 2.8);
  assert(unlock_prompt == "[E] UNLOCK LOCKED ARMORY DOOR (KEYCARD)");

  std::uint32_t unlock_door = 0;
  const std::string unlock_log = world.interactNearest(
      doorCenterOf(world.doors()[1]), 2.8, false, &unlock_door, nullptr);
  assert(unlock_log.find("UNLOCKED DOOR WITH KEYCARD") != std::string::npos);
  assert(unlock_door == armory_id);
  assert(!world.doors()[1].locked);
  assert(world.doors()[1].is_open);
  assert(near(world.doors()[1].target_angle_rad, 1.52));
  assert(near(world.doors()[1].open_angle_rad, 0.0));  // Animation still at rest.

  // Unlocked door prompt becomes a plain open/close affordance.
  const std::string open_prompt =
      world.nearestInteractPrompt(doorCenterOf(world.doors()[1]), 2.8);
  assert(open_prompt == "[E] OPEN/CLOSE LOCKED ARMORY DOOR");

#if SH_HAS_PROGRESSIVE_ENGINE
  // Portal gates start sealed; step() must drive the hinge and the culler together.
  fs::spatial::PortalCuller culler;
  fs::spatial::PortalGate armory_gate{};
  armory_gate.portal_id = 20;
  armory_gate.room_a = 2;
  armory_gate.room_b = 3;
  armory_gate.open = false;
  culler.addPortal(armory_gate);
  fs::spatial::PortalGate security_gate{};
  security_gate.portal_id = 10;
  security_gate.room_a = 1;
  security_gate.room_b = 2;
  security_gate.open = false;
  culler.addPortal(security_gate);
  assert(!culler.isPortalOpen(20));
  assert(!culler.isPortalOpen(10));

  // Sync before any door moved: the closed hinges keep both gates sealed.
  world.step(0.0, &culler);
  assert(!culler.isPortalOpen(20));
  assert(!culler.isPortalOpen(10));

  constexpr double kDt = 1.0 / 60.0;
  constexpr double kStepRad = 4.2 * kDt;
  runDoorFrames(world, 1, kDt, &culler);
  assert(near(world.doors()[1].open_angle_rad, kStepRad, 1e-9));
  assert(!culler.isPortalOpen(20));  // Still below the 0.15 rad gate threshold.
  runDoorFrames(world, 1, kDt, &culler);
  assert(!culler.isPortalOpen(20));  // 0.14 rad.
  runDoorFrames(world, 1, kDt, &culler);
  assert(world.doors()[1].open_angle_rad > 0.15);
  assert(culler.isPortalOpen(20));  // Hinge passed the threshold: gate opens.
  assert(!culler.isPortalOpen(10));  // Unopened door keeps its own gate sealed.

  // Finish the 1.52 rad swing and confirm clamping at the target angle.
  runDoorFrames(world, 40, kDt, &culler);
  assert(near(world.doors()[1].open_angle_rad, 1.52, 1e-6));
  assert(culler.isPortalOpen(20));

  // Closing the door animates down and re-seals the portal gate.
  assert(world.toggleDoorById(armory_id, false));
  assert(!world.doors()[1].is_open);
  assert(near(world.doors()[1].target_angle_rad, 0.0));
  runDoorFrames(world, 5, kDt, &culler);
  assert(world.doors()[1].open_angle_rad > 0.15);
  assert(culler.isPortalOpen(20));  // Partially open doors stay visible.
  runDoorFrames(world, 30, kDt, &culler);
  assert(near(world.doors()[1].open_angle_rad, 0.0, 1e-6));
  assert(!culler.isPortalOpen(20));  // Closed door seals the gate again.

  // Security door is never locked; opening it opens portal 10 only.
  assert(world.toggleDoorById(security_id, false));
  assert(world.doors()[0].is_open);
  runDoorFrames(world, 40, kDt, &culler);
  assert(culler.isPortalOpen(10));
  assert(culler.isPortalOpen(20) == false);
  assert(world.toggleDoorById(security_id, false));
  runDoorFrames(world, 40, kDt, &culler);
  assert(!culler.isPortalOpen(10));

  // Unknown portal ids in the door are ignored (no crash, no culler mutation).
  InteractiveDoor orphan{};
  orphan.portal_id = 0;
  orphan.hinge_pos = Vec3{0.0, 0.0, 0.0};
  orphan.is_open = true;
  orphan.target_angle_rad = 1.52;
  const std::uint32_t orphan_id = world.addDoor(orphan);
  assert(orphan_id != 0);
  runDoorFrames(world, 40, kDt, &culler);
  assert(!culler.isPortalOpen(0));
#else
  (void)security_id;  // Portal-gate assertions require the engine build.
  constexpr double kDt = 1.0 / 60.0;
  runDoorFrames(world, 60, kDt);
  assert(near(world.doors()[1].open_angle_rad, 1.52, 1e-6));
#endif

  // Force-breach a still-locked door on a fresh layout.
  InteractiveWorldSystem breach_world;
  breach_world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  const std::uint32_t locked_id = breach_world.doors()[1].door_id;
  assert(breach_world.doors()[1].locked);
  assert(!breach_world.toggleDoorById(locked_id, false));
  assert(breach_world.toggleDoorById(locked_id, true));
  const InteractiveDoor& breached = breach_world.doors()[1];
  assert(!breached.locked);
  assert(breached.breached);
  assert(breached.is_open);
  assert(near(breached.target_angle_rad, 1.62));
  breach_world.step(1.0);
  assert(near(breach_world.doors()[1].open_angle_rad, 1.62, 1e-9));

  // A breached door stays open-able / close-able afterwards without a keycard.
  assert(breach_world.toggleDoorById(locked_id, false));
  assert(!breach_world.doors()[1].is_open);
  assert(breach_world.toggleDoorById(locked_id, false));
  assert(breach_world.doors()[1].is_open);

  // interactNearest can force the breach directly.
  InteractiveWorldSystem log_world;
  log_world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  std::uint32_t breach_door = 0;
  const std::string breach_log = log_world.interactNearest(
      doorCenterOf(log_world.doors()[1]), 2.8, true, &breach_door, nullptr);
  assert(breach_log.find("BREACHED DOOR") != std::string::npos);
  assert(breach_door == log_world.doors()[1].door_id);
  assert(log_world.doors()[1].breached);
  assert(log_world.doors()[1].is_open);

  // Closing an already unlocked door through interactNearest logs CLOSED DOOR.
  const std::string close_log = log_world.interactNearest(
      doorCenterOf(log_world.doors()[1]), 2.8, false, nullptr, nullptr);
  assert(close_log.find("CLOSED DOOR") != std::string::npos);
  assert(!log_world.doors()[1].is_open);

  // Out of interaction range: empty prompt and empty log.
  assert(log_world.nearestInteractPrompt(Vec3{0.0, 0.0, 40.0}, 2.8).empty());
  std::uint32_t far_door = 5;
  std::uint32_t far_breaker = 5;
  const std::string far_log = log_world.interactNearest(
      Vec3{0.0, 0.0, 40.0}, 2.8, false, &far_door, &far_breaker);
  assert(far_log.empty());
  assert(far_door == 0);
  assert(far_breaker == 0);

  // Unknown door ids are rejected.
  assert(!log_world.toggleDoorById(9999, false));
  assert(!log_world.toggleDoorById(9999, true));
}

// ---------------------------------------------------------------------------
// 2. Floor power breakers: darkness stealth bonus per floor span
// ---------------------------------------------------------------------------

void testFloorPowerBreakerDarkness() {
  InteractiveWorldSystem world;
  world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  assert(world.breakers().size() == 2);

  const PowerBreakerBox& deck = world.breakers()[0];
  assert(deck.label == "DECK 0 POWER BREAKER");
  assert(deck.floor_index == 0);
  assert(near(deck.position.x, -4.5) && near(deck.position.y, 0.0) &&
         near(deck.position.z, -1.2));
  assert(near(deck.min_y, -2.0) && near(deck.max_y, 2.8));
  assert(deck.power_on);

  const PowerBreakerBox& upper = world.breakers()[1];
  assert(upper.label == "UPPER DECK BREAKER");
  assert(upper.floor_index == 1);
  assert(near(upper.position.x, 4.5) && near(upper.position.y, 3.2) &&
         near(upper.position.z, -1.2));
  assert(near(upper.min_y, 2.8) && near(upper.max_y, 9.0));
  assert(upper.power_on);

  // Everything powered: no darkness bonus anywhere.
  assert(world.isFloorPowered(0.0));
  assert(world.isFloorPowered(5.0));
  assert(near(world.floorPowerDarknessBonus(Vec3{0.0, 0.0, 0.0}), 0.0));
  assert(near(world.floorPowerDarknessBonus(Vec3{0.0, 5.0, 0.0}), 0.0));

  // Breaker HUD prompt before and after the cut.
  const std::string cut_prompt = world.nearestInteractPrompt(deck.position, 2.8);
  assert(cut_prompt == "[E] CUT POWER: DECK 0 POWER BREAKER");

  const std::uint32_t deck_id = deck.breaker_id;
  assert(world.toggleBreakerById(deck_id));
  assert(!world.breakers()[0].power_on);

  assert(!world.isFloorPowered(0.0));
  assert(world.floorPowerDarknessBonus(Vec3{0.0, 0.0, 0.0}) >= 0.50);
  assert(near(world.floorPowerDarknessBonus(Vec3{1.5, -1.0, 2.0}), 0.58));

  // Upper deck keeps its own power and stays fully lit.
  assert(world.breakers()[1].power_on);
  assert(world.isFloorPowered(5.0));
  assert(near(world.floorPowerDarknessBonus(Vec3{0.0, 5.0, 0.0}), 0.0));

  const std::string restore_prompt =
      world.nearestInteractPrompt(deck.position, 2.8);
  assert(restore_prompt == "[E] RESTORE POWER: DECK 0 POWER BREAKER");

  // interactNearest reports the breaker id and toggles the switch back on.
  std::uint32_t out_door = 5;
  std::uint32_t out_breaker = 0;
  const std::string restore_log = world.interactNearest(
      deck.position, 2.8, false, &out_door, &out_breaker);
  assert(restore_log.find("POWER RESTORED") != std::string::npos);
  assert(out_door == 0);
  assert(out_breaker == deck_id);
  assert(world.breakers()[0].power_on);
  assert(world.isFloorPowered(0.0));

  // Cutting the upper breaker darkens only the upper span.
  const std::uint32_t upper_id = world.breakers()[1].breaker_id;
  assert(world.toggleBreakerById(upper_id));
  assert(!world.breakers()[1].power_on);
  assert(!world.isFloorPowered(5.0));
  assert(world.isFloorPowered(0.0));
  assert(world.floorPowerDarknessBonus(Vec3{0.0, 5.0, 0.0}) >= 0.50);
  assert(near(world.floorPowerDarknessBonus(Vec3{0.0, 0.0, 0.0}), 0.0));

  // Unknown breaker ids are rejected without touching existing switches.
  assert(!world.toggleBreakerById(4242));
  assert(!world.breakers()[1].power_on);

  // Both floors cut: darkness everywhere, each span keeps its own bonus.
  assert(world.toggleBreakerById(deck_id));
  assert(!world.isFloorPowered(0.0));
  assert(!world.isFloorPowered(5.0));
  assert(world.floorPowerDarknessBonus(Vec3{0.0, 0.0, 0.0}) >= 0.50);
  assert(world.floorPowerDarknessBonus(Vec3{0.0, 5.0, 0.0}) >= 0.50);

  // Spawn offset shifts the darkness spans with the layout.
  InteractiveWorldSystem lifted;
  lifted.spawnDefaultProps(Vec3{10.0, 4.0, 10.0});
  assert(near(lifted.breakers()[0].min_y, 2.0));
  assert(near(lifted.breakers()[0].max_y, 6.8));
  assert(lifted.isFloorPowered(5.0));
  assert(lifted.toggleBreakerById(lifted.breakers()[0].breaker_id));
  assert(!lifted.isFloorPowered(5.0));
  assert(lifted.floorPowerDarknessBonus(Vec3{10.0, 5.0, 10.0}) >= 0.50);
  assert(near(lifted.floorPowerDarknessBonus(Vec3{10.0, 7.5, 10.0}), 0.0));
}

// --------------------------------------------------------------------------
// 3. Hazard zones: DPS, rising detector intensity, Geiger clicks, gas mask
// ---------------------------------------------------------------------------

void testHazardZonesAndGasMask() {
  InteractiveWorldSystem world;
  world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  assert(world.hazards().size() == 2);

  const HazardZone& toxic = world.hazards()[0];
  assert(toxic.label == "TOXIC GAS POCKET");
  assert(toxic.kind == HazardKind::ToxicGas);
  assert(near(toxic.center.x, -9.0) && near(toxic.center.y, 0.0) &&
         near(toxic.center.z, -11.5));
  assert(near(toxic.radius_m, 4.2));
  assert(near(toxic.dps, 12.0));

  const HazardZone& radiation = world.hazards()[1];
  assert(radiation.label == "RADIATION HOTSPOT");
  assert(radiation.kind == HazardKind::Radiation);
  assert(near(radiation.center.x, 9.0) && near(radiation.center.z, -11.5));
  assert(near(radiation.radius_m, 4.0));
  assert(near(radiation.dps, 10.0));

  const Vec3 safe_spot{0.0, 0.0, 0.0};
  GasMaskState mask{};
  assert(mask.owned);
  assert(!mask.equipped);
  assert(near(mask.filter_ratio, 1.0));

  // Outside every hazard: no damage, no detector signal, no filter drain.
  const HazardSampleResult clean = world.sampleHazards(safe_spot, 0.5, mask);
  assert(!clean.in_hazard);
  assert(near(clean.intensity, 0.0));
  assert(near(clean.damage_this_tick, 0.0));
  assert(!clean.geiger_click_now);
  assert(clean.label.empty());
  assert(near(mask.filter_ratio, 1.0));

  // Unprotected core of the toxic pocket: full DPS for the whole tick.
  constexpr double kTick = 0.5;
  const HazardSampleResult uncovered =
      world.sampleHazards(toxic.center, kTick, mask);
  assert(uncovered.in_hazard);
  assert(uncovered.kind == HazardKind::ToxicGas);
  assert(uncovered.label == "TOXIC GAS POCKET");
  assert(near(uncovered.intensity, 1.0));
  assert(near(uncovered.damage_this_tick, 12.0 * kTick));
  assert(uncovered.geiger_click_now);  // 12 Hz core rate fires within 0.5 s.
  assert(near(mask.filter_ratio, 1.0));  // Mask not equipped: nothing is drained.

  // Proximity shell outside the core radius: detector signal, zero damage.
  const Vec3 shell = toxic.center + Vec3{toxic.radius_m * 1.2, 0.0, 0.0};
  const HazardSampleResult shell_sample = world.sampleHazards(shell, kTick, mask);
  assert(!shell_sample.in_hazard);
  assert(!shell_sample.label.empty());
  assert(near(shell_sample.damage_this_tick, 0.0));
  assert(shell_sample.intensity > 0.15 && shell_sample.intensity < 0.30);

  // Inner radius edge still reports in_hazard with partial core damage.
  const Vec3 inner_edge = toxic.center + Vec3{toxic.radius_m * 0.99, 0.0, 0.0};
  const HazardSampleResult inner_sample =
      world.sampleHazards(inner_edge, kTick, mask);
  assert(inner_sample.in_hazard);
  assert(inner_sample.damage_this_tick > 0.0);
  assert(inner_sample.damage_this_tick < 12.0 * kTick);

  // Radiation hotspot uses its own kind, label and DPS.
  const HazardSampleResult rad = world.sampleHazards(radiation.center, 0.25, mask);
  assert(rad.in_hazard);
  assert(rad.kind == HazardKind::Radiation);
  assert(rad.label == "RADIATION HOTSPOT");
  assert(near(rad.damage_this_tick, 10.0 * 0.25));

  // Custom electric anomaly hazard through addHazard().
  HazardZone electric{};
  electric.label = "ELECTRIC ANOMALY";
  electric.kind = HazardKind::ElectricAnomaly;
  electric.center = Vec3{0.0, 0.0, 6.0};
  electric.radius_m = 2.0;
  electric.dps = 20.0;
  const std::uint32_t electric_id = world.addHazard(electric);
  assert(electric_id != 0);
  assert(world.hazards().size() == 3);
  const HazardSampleResult zap = world.sampleHazards(Vec3{0.0, 0.0, 6.0}, 0.1, mask);
  assert(zap.in_hazard);
  assert(zap.kind == HazardKind::ElectricAnomaly);
  assert(zap.label == "ELECTRIC ANOMALY");
  assert(near(zap.damage_this_tick, 20.0 * 0.1));

  // Geiger click cadence: about 12 clicks per second at the core...
  InteractiveWorldSystem core_clock;
  core_clock.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  GasMaskState timing_mask{};
  timing_mask.equipped = false;
  const Vec3 core = core_clock.hazards()[0].center;
  constexpr double kFrame = 1.0 / 60.0;
  int core_clicks = 0;
  for (int i = 0; i < 60; ++i) {
    if (core_clock.sampleHazards(core, kFrame, timing_mask).geiger_click_now) {
      ++core_clicks;
    }
  }
  assert(core_clicks >= 10);
  assert(core_clicks <= 14);

  // ...and roughly 2 clicks per second at the outer proximity edge.
  InteractiveWorldSystem edge_clock;
  edge_clock.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  const HazardZone& edge_toxic = edge_clock.hazards()[0];
  const Vec3 outer_edge = edge_toxic.center +
                          Vec3{edge_toxic.radius_m * 1.6 * 0.995, 0.0, 0.0};
  int edge_clicks = 0;
  for (int i = 0; i < 60; ++i) {
    if (edge_clock.sampleHazards(outer_edge, kFrame, timing_mask).geiger_click_now) {
      ++edge_clicks;
    }
  }
  assert(edge_clicks >= 2);
  assert(edge_clicks <= 4);
  assert(core_clicks > edge_clicks);

  // Equipping a charged mask cuts damage by more than 90 percent and drains it.
  GasMaskState equipped{};
  equipped.owned = true;
  equipped.equipped = true;
  equipped.filter_ratio = 1.0;
  const HazardSampleResult filtered =
      core_clock.sampleHazards(core, 1.0, equipped);
  const double unprotected_damage = 12.0;
  assert(filtered.in_hazard);
  assert(filtered.damage_this_tick > 0.0);
  assert(filtered.damage_this_tick < unprotected_damage * 0.10);
  assert(near(filtered.damage_this_tick, unprotected_damage * 0.08));
  assert(equipped.filter_ratio < 1.0);
  assert(near(equipped.filter_ratio, 1.0 - 0.025));

  // The drain keeps progressing on later ticks and never goes below zero.
  const double ratio_before = equipped.filter_ratio;
  core_clock.sampleHazards(core, 1.0, equipped);
  assert(equipped.filter_ratio < ratio_before);
  assert(near(equipped.filter_ratio, ratio_before - 0.025));
  for (int i = 0; i < 200; ++i) {
    core_clock.sampleHazards(core, 1.0, equipped);
  }
  assert(equipped.filter_ratio >= 0.0);
  assert(equipped.filter_ratio < 0.01);

  // An exhausted filter stops protecting: damage returns to full strength.
  equipped.filter_ratio = 0.0;
  const HazardSampleResult exhausted =
      core_clock.sampleHazards(core, 1.0, equipped);
  assert(near(exhausted.damage_this_tick, unprotected_damage));
  assert(near(equipped.filter_ratio, 0.0));

  // A nearly empty filter (at the 0.01 floor) also stops protecting.
  equipped.filter_ratio = 0.005;
  const HazardSampleResult nearly_empty =
      core_clock.sampleHazards(core, 1.0, equipped);
  assert(near(nearly_empty.damage_this_tick, unprotected_damage));

  // Outside hazards the equipped mask does not drain at all.
  GasMaskState idle_mask{};
  idle_mask.equipped = true;
  idle_mask.filter_ratio = 0.75;
  const HazardSampleResult idle = core_clock.sampleHazards(safe_spot, 1.0, idle_mask);
  assert(!idle.in_hazard);
  assert(near(idle.damage_this_tick, 0.0));
  assert(near(idle_mask.filter_ratio, 0.75));

  // Mask drain scales with proximity intensity in the outer shell.
  GasMaskState shell_mask{};
  shell_mask.equipped = true;
  shell_mask.filter_ratio = 0.5;
  const HazardSampleResult shell_masked =
      core_clock.sampleHazards(shell, 1.0, shell_mask);
  assert(!shell_masked.in_hazard);
  assert(shell_mask.filter_ratio < 0.5);
  assert(shell_mask.filter_ratio > 0.5 - 0.025);
}

// ---------------------------------------------------------------------------
// 4. Bookkeeping: clear(), id allocation, layout rebuilding
// ---------------------------------------------------------------------------

void testClearAndIdAllocation() {
  InteractiveWorldSystem world;
  world.grantKeycard(101);
  world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  assert(world.doors().size() == 2);
  assert(world.breakers().size() == 2);
  assert(world.hazards().size() == 2);

  world.clear();
  assert(world.doors().empty());
  assert(world.breakers().empty());
  assert(world.hazards().empty());
  assert(!world.hasKeycard(101));
  assert(world.nearestInteractPrompt(Vec3{0.0, 0.0, 0.0}, 5.0).empty());
  assert(world.isFloorPowered(0.0));
  assert(near(world.floorPowerDarknessBonus(Vec3{0.0, 0.0, 0.0}), 0.0));

  InteractiveDoor door{};
  door.label = "TEST DOOR";
  const std::uint32_t first = world.addDoor(door);
  assert(first == 1);
  const std::uint32_t second = world.addDoor(door);
  assert(second == 2);

  PowerBreakerBox breaker{};
  breaker.label = "TEST BREAKER";
  const std::uint32_t breaker_id = world.addBreaker(breaker);
  assert(breaker_id == 1);
  assert(world.breakers()[0].power_on);

  HazardZone hazard{};
  hazard.label = "TEST HAZARD";
  hazard.radius_m = 1.0;
  hazard.dps = 5.0;
  const std::uint32_t hazard_id = world.addHazard(hazard);
  assert(hazard_id == 1);

  // Explicit ids are preserved and push the allocator past them.
  InteractiveDoor explicit_door{};
  explicit_door.door_id = 42;
  explicit_door.label = "EXPLICIT DOOR";
  assert(world.addDoor(explicit_door) == 42);
  InteractiveDoor auto_door{};
  auto_door.label = "AUTO DOOR";
  assert(world.addDoor(auto_door) == 43);

  // Re-spawning the default layout rebuilds authored props deterministically.
  world.spawnDefaultProps(Vec3{0.0, 0.0, 0.0});
  assert(world.doors().size() == 2);
  assert(world.doors()[0].door_id == 1);
  assert(world.doors()[1].door_id == 2);
  assert(world.breakers()[0].breaker_id == 1);
  assert(world.hazards()[0].hazard_id == 1);

  // A fresh system starts empty.
  InteractiveWorldSystem fresh;
  assert(fresh.doors().empty());
  assert(fresh.breakers().empty());
  assert(fresh.hazards().empty());
  assert(!fresh.hasKeycard(101));
}

}  // namespace

int main() {
  testDoorKeycardAnimationAndPortalSync();
  testFloorPowerBreakerDarkness();
  testHazardZonesAndGasMask();
  testClearAndIdAllocation();
  std::printf("interactive_world_test passed\n");
  return 0;
}
