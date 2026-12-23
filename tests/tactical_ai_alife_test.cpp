// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "ai/tactical_ai_alife.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::ai;
using namespace shooter::spatial;
using namespace shooter::weapons;
using namespace shooter::net;

spatial::Bvh3D makeColumnWorld(const Vec3& column_center,
                               const Vec3& half_extents) {
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, column_center, half_extents, 1ULL,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete);
  spatial::Bvh3D bvh;
  bvh.build(std::move(tris));
  return bvh;
}

bool segmentOccluded(const spatial::Bvh3D& bvh,
                     const Vec3& from,
                     const Vec3& to) {
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (dist <= 1e-6) {
    return false;
  }
  RayQuery q{};
  q.origin = from;
  q.dir = delta * (1.0 / dist);
  q.t_min = 0.0;
  q.t_max = dist;
  q.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
  q.backface_cull = false;
  return bvh.anyHit(q);
}

void testCoverSelectionViaBvh() {
  const spatial::Bvh3D bvh = makeColumnWorld({0.0, 1.6, 0.0}, {0.9, 1.6, 0.9});
  const Vec3 agent_pos{2.0, 0.0, 5.0};
  const Vec3 threat_pos{0.0, 0.0, -10.0};

  const CoverSpot spot = TacticalCombatBrain::findBestCover(agent_pos, threat_pos, bvh, 16.0);
  assert(spot.valid);
  assert(spot.score >= 100.0);

  // Returned cover position must be occluded from the threat at crouched chest height.
  const bool occluded = segmentOccluded(
      bvh,
      spot.position + Vec3{0.0, 1.0, 0.0},
      threat_pos + Vec3{0.0, 1.5, 0.0});
  assert(occluded);

  // Peek position should be offset from cover position and remain at floor height.
  assert(distance(spot.position, spot.peek_position) > 0.1);
  assert(std::abs(spot.peek_position.y - agent_pos.y) < 1e-6);

  std::puts("testCoverSelectionViaBvh OK");
}

void testTacticalCombatTransitions() {
  const spatial::Bvh3D bvh = makeColumnWorld({0.0, 1.6, 0.0}, {0.9, 1.6, 0.9});
  const Vec3 threat_pos{0.0, 0.0, -10.0};

  CharacterProxyState self{};
  self.entity_id = 10;
  self.position = {2.0, 0.0, 5.0};
  self.team_id = 1;
  self.alive = true;
  self.health = 100.0f;

  CharacterProxyState enemy{};
  enemy.entity_id = 20;
  enemy.position = threat_pos;
  enemy.team_id = 2;
  enemy.alive = true;
  enemy.health = 100.0f;

  const std::vector<CharacterProxyState> chars{self, enemy};
  const WeaponSpec& spec = presetCarbine556();

  TacticalAgentMemory mem{};
  mem.entity_id = self.entity_id;
  mem.home_pos = self.position;
  mem.seq_counter = 1;

  // Tick 1 with full ammo: detects threat, finds cover, and enters SeekCover.
  WeaponState full_weapon = makeInitialWeaponState(spec, 120);
  const InputCmd cover_cmd = TacticalCombatBrain::thinkTick(
      mem, self, full_weapon, chars, bvh, 1, kFixedDt);
  assert(mem.state == TacticalState::SeekCover);
  assert(mem.has_threat);
  assert(mem.active_cover.valid);
  assert(cover_cmd.sequence == 1u);
  assert(cover_cmd.tick == 1u);
  assert((cover_cmd.buttons & InputButton::kSprint) != 0);

  // Advance toward cover until arriving at peek/fire stance.
  for (Tick t = 2; t <= 240; ++t) {
    const InputCmd cmd = TacticalCombatBrain::thinkTick(
        mem, self, full_weapon, chars, bvh, t, kFixedDt);
    if (mem.state == TacticalState::PeekAndFire) {
      assert(distance(self.position, mem.active_cover.position) <= 2.5);
      // Verify yaw matches lookDirection toward threat.
      const Vec3 aim = lookDirection(cmd.yaw_rad, cmd.pitch_rad);
      const Vec3 to_threat = normalized(
          (threat_pos + Vec3{0.0, 1.25, 0.0}) -
          (self.position + Vec3{0.0, 1.45, 0.0}));
      assert(dot(aim, to_threat) > 0.85);
      break;
    }
    (void)cmd;
    // Simulate simple step toward active cover for test progression.
    const Vec3 delta = mem.active_cover.position - self.position;
    const double d = length(Vec3{delta.x, 0.0, delta.z});
    if (d > 1e-6) {
      const double step = std::min(d, 4.5 * kFixedDt);
      self.position.x += (delta.x / d) * step;
      self.position.z += (delta.z / d) * step;
    }
  }
  assert(mem.state == TacticalState::PeekAndFire);

  // Now place agent directly behind cover and exhaust ammunition.
  self.position = {0.0, 0.0, 2.0};
  mem.active_cover = CoverSpot{};
  WeaponState empty_weapon = makeInitialWeaponState(spec, 120);
  empty_weapon.ammo_in_mag = 0;
  empty_weapon.round_in_chamber = false;

  const InputCmd reload_cmd = TacticalCombatBrain::thinkTick(
      mem, self, empty_weapon, chars, bvh, 241, kFixedDt);
  assert(mem.state == TacticalState::ReloadInCover);
  assert((reload_cmd.buttons & InputButton::kReload) != 0);
  assert((reload_cmd.buttons & InputButton::kCrouch) != 0);

  std::puts("testTacticalCombatTransitions OK");
}

void testALifeOfflineSkirmishesAndPersistence() {
  ALifeWorldSimulator alife;
  const std::uint32_t outpost =
      alife.addNode("Outpost", {0.0, 0.0, 0.0}, 10.0, FactionId::Stalker);
  const std::uint32_t garage =
      alife.addNode("Garage", {-20.0, 0.0, 0.0}, 10.0, FactionId::Neutral);
  const std::uint32_t crossroads =
      alife.addNode("Crossroads", {0.0, 0.0, 20.0}, 10.0, FactionId::Neutral);
  const std::uint32_t depot =
      alife.addNode("Depot", {20.0, 0.0, 0.0}, 10.0, FactionId::Raider);

  alife.connectBidirectional(outpost, garage);
  alife.connectBidirectional(garage, crossroads);
  alife.connectBidirectional(outpost, crossroads);
  alife.connectBidirectional(crossroads, depot);

  const std::uint32_t stalker_squad = alife.spawnSquad(
      FactionId::Stalker, outpost, 4, SquadGoal::AssaultNode);
  const std::uint32_t raider_squad = alife.spawnSquad(
      FactionId::Raider, depot, 3, SquadGoal::AssaultNode);
  assert(stalker_squad != raider_squad);

  const Vec3 player_far{500.0, 0.0, 500.0};
  const int steps = 3600;  // 60 seconds at 60 Hz.
  for (int i = 0; i < steps; ++i) {
    alife.step(kFixedDt, player_far, nullptr, nullptr);
  }

  assert(alife.offlineSkirmishesResolved() > 0u);
  assert(alife.offlineSquadCount() >= 1u);
  assert(!alife.recentEvents().empty());

  bool casualties_or_capture = false;
  bool any_moved = false;
  for (const auto& squad : alife.squads()) {
    if (squad.squad_id == stalker_squad && squad.member_count < 4) {
      casualties_or_capture = true;
    }
    if (squad.squad_id == raider_squad && squad.member_count < 3) {
      casualties_or_capture = true;
    }
    if (distance(squad.world_pos, {0.0, 0.0, 0.0}) > 1.0) {
      any_moved = true;
    }
  }
  for (const auto& node : alife.nodes()) {
    if (node.owner_faction != FactionId::Neutral) {
      casualties_or_capture = true;
    }
  }
  assert(any_moved);
  assert(casualties_or_capture);

  std::puts("testALifeOfflineSkirmishesAndPersistence OK");
}

void testSeamlessOfflineOnlineOfflineHysteresis() {
  ALifeWorldSimulator alife;
  alife.setOnlineSwitchDistances(60.0, 75.0);

  const std::uint32_t outpost =
      alife.addNode("Outpost", {0.0, 0.0, 0.0}, 10.0, FactionId::Stalker);
  const std::uint32_t crossroads =
      alife.addNode("Crossroads", {0.0, 0.0, 25.0}, 10.0, FactionId::Stalker);
  alife.connectBidirectional(outpost, crossroads);

  const std::uint32_t squad_id = alife.spawnSquad(
      FactionId::Stalker, outpost, 4, SquadGoal::HoldNode);

  const Vec3 player_far{500.0, 0.0, 500.0};
  alife.step(kFixedDt, player_far, nullptr, nullptr);
  assert(alife.offlineSquadCount() == 1u);
  assert(alife.onlineSquadCount() == 0u);
  assert(!alife.squads().front().is_online);

  AuthoritativeCellWorld world;
  // Move player within switch_online_m (60 m) of squad at origin.
  const Vec3 player_near{30.0, 0.0, 0.0};
  alife.step(kFixedDt, player_near, &world, nullptr);

  assert(alife.onlineSquadCount() == 1u);
  assert(alife.offlineSquadCount() == 0u);
  assert(alife.squads().front().is_online);
  assert(alife.squads().front().member_count == 4);
  assert(alife.squads().front().online_entity_ids.size() == 4u);
  assert(world.players().size() == 4u);

  // Kill 1 online member and wound another inside AuthoritativeCellWorld.
  const EntityId victim_id = alife.squads().front().online_entity_ids.back();
  const EntityId wounded_id = alife.squads().front().online_entity_ids.front();
  bool killed = false;
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == victim_id) {
      slot.character.health = 0.0f;
      slot.character.alive = false;
      killed = true;
    } else if (slot.character.entity_id == wounded_id) {
      slot.character.health = 70.0f;
    }
  }
  assert(killed);

  // Step once while still near: squad should remain online with updated member count.
  alife.step(kFixedDt, player_near, &world, nullptr);
  assert(alife.squads().front().is_online);
  assert(alife.squads().front().member_count == 3);
  assert(world.players().size() == 4u);  // Dead slot remains until dematerialization.

  // Move player beyond switch_offline_m (75 m): squad dematerializes back offline.
  alife.step(kFixedDt, player_far, &world, nullptr);
  assert(!alife.squads().front().is_online);
  assert(alife.offlineSquadCount() == 1u);
  assert(alife.onlineSquadCount() == 0u);
  assert(alife.squads().front().member_count == 3);
  assert(alife.squads().front().online_entity_ids.empty());
  assert(world.players().empty());

  // Verify squad id matches and avg_health persisted from live surviving members.
  assert(alife.squads().front().squad_id == squad_id);
  assert(alife.squads().front().avg_health < 100.0);

  std::puts("testSeamlessOfflineOnlineOfflineHysteresis OK");
}

}  // namespace

int main() {
  testCoverSelectionViaBvh();
  testTacticalCombatTransitions();
  testALifeOfflineSkirmishesAndPersistence();
  testSeamlessOfflineOnlineOfflineHysteresis();
  std::puts("All tactical AI and A-Life tests passed.");
  return 0;
}
