// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "ai/tactical_ai_alife.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::ai;
using namespace shooter::spatial;

spatial::Bvh3D emptyWorld() {
  spatial::Bvh3D bvh;
  bvh.build({});
  return bvh;
}

spatial::Bvh3D makeBoxWorld(const Vec3& center, const Vec3& half_extents) {
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, center, half_extents, 1ULL,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete);
  spatial::Bvh3D bvh;
  bvh.build(std::move(tris));
  return bvh;
}

CharacterProxyState makeCombatant(EntityId id,
                                  std::uint8_t team_id,
                                  const Vec3& pos,
                                  bool alive = true) {
  CharacterProxyState c{};
  c.entity_id = id;
  c.team_id = team_id;
  c.position = pos;
  c.alive = alive;
  c.health = 100.0f;
  return c;
}

void testRoleNames() {
  assert(std::string(botTacticalRoleName(BotTacticalRole::Rifleman)) == "RIFLEMAN");
  assert(std::string(botTacticalRoleName(BotTacticalRole::Suppressor)) ==
         "SUPPRESSOR");
  assert(std::string(botTacticalRoleName(BotTacticalRole::Flanker)) == "FLANKER");
  assert(std::string(botTacticalRoleName(BotTacticalRole::Sniper)) == "SNIPER");
  std::puts("testRoleNames OK");
}

void testRoleAssignmentAcrossFourBots() {
  const spatial::Bvh3D bvh = emptyWorld();
  const Vec3 player_pos{0.0, 0.0, 0.0};
  const Vec3 player_look{0.0, 0.0, -1.0};

  // Intentionally pass bots unsorted to verify deterministic entity_id sorting.
  std::vector<CharacterProxyState> combatants{
      makeCombatant(40, 1, {0.0, 0.0, 16.0}),
      makeCombatant(10, 1, {4.0, 0.0, -10.0}),
      makeCombatant(30, 1, {-6.0, 4.0, -14.0}),
      makeCombatant(20, 1, {-5.0, 0.0, -8.0}),
      makeCombatant(99, 0, player_pos),
  };

  SquadTacticsCoordinator coord;
  coord.step(kFixedDt, player_pos, player_look,
             /*player_alive=*/true, /*player_in_cover=*/false,
             /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
             /*player_laser_on=*/false, /*dark_environment=*/false,
             combatants, bvh, /*local_player_id=*/99);

  assert(coord.directives().size() == 4u);
  const SquadBotDirective* d10 = coord.findDirective(10);
  const SquadBotDirective* d20 = coord.findDirective(20);
  const SquadBotDirective* d30 = coord.findDirective(30);
  const SquadBotDirective* d40 = coord.findDirective(40);
  assert(d10 != nullptr && d20 != nullptr && d30 != nullptr && d40 != nullptr);

  assert(d10->role == BotTacticalRole::Suppressor);
  assert(d20->role == BotTacticalRole::Flanker);
  assert(d30->role == BotTacticalRole::Sniper);
  assert(d40->role == BotTacticalRole::Rifleman);
  assert(coord.findDirective(99) == nullptr);

  const SquadBlackboard& board = coord.blackboard();
  assert(board.suppressor_id == 10);
  assert(board.flanker_id == 20);
  assert(board.sniper_id == 30);
  assert(board.has_shared_target);
  assert(std::abs(board.shared_target_pos.x - player_pos.x) < 1e-6);
  assert(std::abs(board.shared_target_pos.z - player_pos.z) < 1e-6);

  std::puts("testRoleAssignmentAcrossFourBots OK");
}

void testSafeZoneImmunity() {
  const spatial::Bvh3D bvh = emptyWorld();
  const Vec3 player_pos{0.0, 0.0, 0.0};
  const Vec3 player_look{0.0, 0.0, 1.0};

  std::vector<CharacterProxyState> combatants{
      makeCombatant(10, 1, {0.0, 0.0, -10.0}),
      makeCombatant(20, 1, {3.0, 0.0, -10.0}),
      makeCombatant(30, 1, {-3.0, 4.0, -16.0}),
      makeCombatant(99, 0, player_pos),
  };

  SquadTacticsCoordinator coord;
  for (int i = 0; i < 60; ++i) {
    coord.step(kFixedDt, player_pos, player_look,
               /*player_alive=*/true, /*player_in_cover=*/true,
               /*player_in_safe_zone=*/true, /*player_flashlight_on=*/true,
               /*player_laser_on=*/false, /*dark_environment=*/false,
               combatants, bvh, /*local_player_id=*/99);
  }

  const SquadBlackboard& board = coord.blackboard();
  assert(!board.has_shared_target);
  assert(board.suppression_pressure <= 1e-6);

  const SquadBotDirective* supp = coord.findDirective(10);
  const SquadBotDirective* flank = coord.findDirective(20);
  const SquadBotDirective* sniper = coord.findDirective(30);
  assert(supp != nullptr && flank != nullptr && sniper != nullptr);
  assert(!supp->suppress_target);
  assert(!flank->has_waypoint);
  assert(!sniper->scoping_glint);

  // Dead player must also never be targeted.
  coord.step(kFixedDt, player_pos, player_look,
             /*player_alive=*/false, /*player_in_cover=*/true,
             /*player_in_safe_zone=*/false, /*player_flashlight_on=*/true,
             /*player_laser_on=*/true, /*dark_environment=*/false,
             combatants, bvh, /*local_player_id=*/99);
  assert(!coord.blackboard().has_shared_target);
  const SquadBotDirective* sniper_dead = coord.findDirective(30);
  assert(sniper_dead != nullptr && !sniper_dead->scoping_glint);

  std::puts("testSafeZoneImmunity OK");
}

void testCoverSuppressionAndFlankWaypoint() {
  const spatial::Bvh3D bvh = emptyWorld();
  const Vec3 player_pos{0.0, 0.0, 0.0};
  const Vec3 player_look{0.0, 0.0, -1.0};

  std::vector<CharacterProxyState> combatants{
      makeCombatant(10, 1, {0.0, 0.0, -10.0}),   // Suppressor
      makeCombatant(20, 1, {6.0, 0.0, 2.0}),     // Flanker
      makeCombatant(30, 1, {-4.0, 2.5, -22.0}),  // Sniper
      makeCombatant(99, 0, player_pos),
  };

  SquadTacticsCoordinator coord;
  for (int i = 0; i < 30; ++i) {
    coord.step(kFixedDt, player_pos, player_look,
               /*player_alive=*/true, /*player_in_cover=*/true,
               /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
               /*player_laser_on=*/false, /*dark_environment=*/false,
               combatants, bvh, /*local_player_id=*/99);
  }

  const SquadBlackboard& board = coord.blackboard();
  assert(board.has_shared_target);
  assert(board.target_in_cover);
  assert(board.suppression_pressure > 0.3);
  assert(board.suppression_pressure <= 0.85 + 1e-6);

  const SquadBotDirective* supp = coord.findDirective(10);
  const SquadBotDirective* flank = coord.findDirective(20);
  const SquadBotDirective* sniper = coord.findDirective(30);
  assert(supp != nullptr && supp->role == BotTacticalRole::Suppressor);
  assert(supp->suppress_target);
  assert(flank != nullptr && flank->role == BotTacticalRole::Flanker);
  assert(flank->has_waypoint);

  // Flanker waypoint must be laterally offset ~8.5 m perpendicular to target vector.
  const double lateral_offset = std::abs(flank->move_waypoint.z - player_pos.z);
  assert(lateral_offset > 7.5 && lateral_offset < 9.5);

  assert(sniper != nullptr && sniper->role == BotTacticalRole::Sniper);
  assert(sniper->scoping_glint);

  const std::string latest = coord.latestCalloutText();
  assert(latest == "PINNING COVER! FLANK LEFT!");
  bool found_pin_callout = false;
  for (const auto& callout : coord.callouts()) {
    if (callout.text == "PINNING COVER! FLANK LEFT!" &&
        callout.speaker_id == 10 &&
        callout.speaker_role == BotTacticalRole::Suppressor) {
      found_pin_callout = true;
      break;
    }
  }
  assert(found_pin_callout);

  // When player leaves cover, suppression decays back down.
  for (int i = 0; i < 180; ++i) {
    coord.step(kFixedDt, player_pos, player_look,
               /*player_alive=*/true, /*player_in_cover=*/false,
               /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
               /*player_laser_on=*/false, /*dark_environment=*/false,
               combatants, bvh, /*local_player_id=*/99);
  }
  assert(coord.blackboard().suppression_pressure < 0.05);
  const SquadBotDirective* supp_after = coord.findDirective(10);
  assert(supp_after != nullptr && !supp_after->suppress_target);

  std::puts("testCoverSuppressionAndFlankWaypoint OK");
}

void testDarkEnvironmentBlackoutAndFlashlightHunting() {
  const spatial::Bvh3D bvh = emptyWorld();
  const Vec3 player_pos{0.0, 0.0, 0.0};
  const Vec3 player_look{0.0, 0.0, -1.0};

  std::vector<CharacterProxyState> combatants{
      makeCombatant(10, 1, {0.0, 0.0, 40.0}),
      makeCombatant(20, 1, {4.0, 0.0, 30.0}),
      makeCombatant(99, 0, player_pos),
  };

  // Dark environment turns on bot flashlights immediately.
  SquadTacticsCoordinator coord;
  coord.step(kFixedDt, player_pos, player_look,
             /*player_alive=*/true, /*player_in_cover=*/false,
             /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
             /*player_laser_on=*/false, /*dark_environment=*/true,
             combatants, bvh, /*local_player_id=*/99);

  const SquadBotDirective* d10 = coord.findDirective(10);
  const SquadBotDirective* d20 = coord.findDirective(20);
  assert(d10 != nullptr && d10->flashlight_on);
  assert(d20 != nullptr && d20->flashlight_on);
  assert(coord.latestCalloutText() == "POWER OUT! FLASHLIGHTS ON!");
  assert(!coord.blackboard().has_shared_target);

  // Player flashlight aimed toward bots reveals player even at 40 m in dark environment.
  coord.step(kFixedDt, player_pos, {0.0, 0.0, 1.0},
             /*player_alive=*/true, /*player_in_cover=*/false,
             /*player_in_safe_zone=*/false, /*player_flashlight_on=*/true,
             /*player_laser_on=*/false, /*dark_environment=*/true,
             combatants, bvh, /*local_player_id=*/99);

  assert(coord.blackboard().has_shared_target);
  assert(std::abs(coord.blackboard().shared_target_pos.x - player_pos.x) < 1e-6);
  assert(std::abs(coord.blackboard().shared_target_pos.z - player_pos.z) < 1e-6);
  assert(coord.latestCalloutText() == "LIGHT SPOTTED! CHECK SECTORS!");

  // Fresh coordinator: Blackout stimulus alone (bright environment) turns on
  // bot flashlights, alerts squad, and emits power-out callout.
  SquadTacticsCoordinator blackout_coord;
  blackout_coord.pushStimulus(AiSensoryStimulusKind::Blackout,
                              {2.0, 0.0, 31.0}, 26.0);
  blackout_coord.step(kFixedDt, player_pos, player_look,
                      /*player_alive=*/true, /*player_in_cover=*/false,
                      /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
                      /*player_laser_on=*/false, /*dark_environment=*/false,
                      combatants, bvh, /*local_player_id=*/99);

  const SquadBotDirective* bd10 = blackout_coord.findDirective(10);
  const SquadBotDirective* bd20 = blackout_coord.findDirective(20);
  assert(bd10 != nullptr && bd10->flashlight_on);
  assert(bd20 != nullptr && bd20->flashlight_on);
  assert(blackout_coord.blackboard().has_shared_target);
  assert(blackout_coord.latestCalloutText() == "POWER OUT! FLASHLIGHTS ON!");

  // Glass shatter and door breach stimuli also alert nearby bots.
  SquadTacticsCoordinator sensory_coord;
  sensory_coord.pushStimulus(AiSensoryStimulusKind::GlassShatter,
                             {5.0, 1.0, 5.0}, 26.0);
  sensory_coord.step(kFixedDt, player_pos, player_look,
                     /*player_alive=*/true, /*player_in_cover=*/false,
                     /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
                     /*player_laser_on=*/false, /*dark_environment=*/false,
                     combatants, bvh, /*local_player_id=*/99);
  assert(sensory_coord.blackboard().has_shared_target);
  assert(std::abs(sensory_coord.blackboard().shared_target_pos.x - 5.0) < 1e-6);
  assert(!sensory_coord.findDirective(10)->flashlight_on);

  std::puts("testDarkEnvironmentBlackoutAndFlashlightHunting OK");
}

void testStaggerSuppressesScopingAndFiring() {
  const spatial::Bvh3D bvh = emptyWorld();
  const Vec3 player_pos{0.0, 0.0, 0.0};
  const Vec3 player_look{0.0, 0.0, -1.0};

  std::vector<CharacterProxyState> combatants{
      makeCombatant(10, 1, {0.0, 0.0, -10.0}),
      makeCombatant(20, 1, {4.0, 0.0, -8.0}),
      makeCombatant(30, 1, {-4.0, 3.0, -18.0}),
      makeCombatant(99, 0, player_pos),
  };

  SquadTacticsCoordinator coord;
  coord.staggerEntity(10, 1.0);
  coord.staggerEntity(30, 1.0);
  // Extending with a shorter duration must keep the longer stagger timer.
  coord.staggerEntity(10, 0.25);

  coord.step(0.2, player_pos, player_look,
             /*player_alive=*/true, /*player_in_cover=*/true,
             /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
             /*player_laser_on=*/false, /*dark_environment=*/false,
             combatants, bvh, /*local_player_id=*/99);

  const SquadBotDirective* supp = coord.findDirective(10);
  const SquadBotDirective* sniper = coord.findDirective(30);
  assert(supp != nullptr);
  assert(sniper != nullptr);
  assert(supp->stagger_remaining_s > 0.7);
  assert(!supp->suppress_target);
  assert(sniper->stagger_remaining_s > 0.7);
  assert(!sniper->scoping_glint);
  assert(coord.blackboard().suppression_pressure <= 1e-6);

  // Advance past the 1.0 s stagger timer so both bots recover.
  coord.step(0.9, player_pos, player_look,
             /*player_alive=*/true, /*player_in_cover=*/true,
             /*player_in_safe_zone=*/false, /*player_flashlight_on=*/false,
             /*player_laser_on=*/false, /*dark_environment=*/false,
             combatants, bvh, /*local_player_id=*/99);

  const SquadBotDirective* supp_after = coord.findDirective(10);
  const SquadBotDirective* sniper_after = coord.findDirective(30);
  assert(supp_after != nullptr && supp_after->stagger_remaining_s <= 1e-6);
  assert(supp_after->suppress_target);
  assert(sniper_after != nullptr && sniper_after->stagger_remaining_s <= 1e-6);
  assert(sniper_after->scoping_glint);
  assert(coord.blackboard().suppression_pressure > 0.2);

  // Clear resets all state cleanly.
  coord.clear();
  assert(coord.directives().empty());
  assert(coord.callouts().empty());
  assert(coord.latestCalloutText().empty());
  assert(!coord.blackboard().has_shared_target);

  std::puts("testStaggerSuppressesScopingAndFiring OK");
}

}  // namespace

int main() {
  testRoleNames();
  testRoleAssignmentAcrossFourBots();
  testSafeZoneImmunity();
  testCoverSuppressionAndFlankWaypoint();
  testDarkEnvironmentBlackoutAndFlashlightHunting();
  testStaggerSuppressesScopingAndFiring();
  std::puts("All squad_tactics_ai2_test checks passed.");
  return 0;
}
