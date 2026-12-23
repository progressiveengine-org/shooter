// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <unordered_set>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/cell_cluster.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::net;

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;

bool snapshotContains(const WorldSnapshotPacket& snap, EntityId id) {
  for (const auto& e : snap.entities) {
    if (e.entity_id == id) {
      return true;
    }
  }
  return false;
}

void testBoundaryGhostingAndSeamlessSnapshot() {
  CellClusterCoordinator cluster;
  cluster.configureGrid(2, 1, -50.0, 50.0, -50.0, 50.0, 25.0, 1.5);

  assert(cluster.cells().size() == 2);
  assert(cluster.cell(0) != nullptr);
  assert(cluster.cell(1) != nullptr);
  assert(std::abs(cluster.cell(0)->bounds.max_x - 0.0) < 1e-9);
  assert(std::abs(cluster.cell(1)->bounds.min_x - 0.0) < 1e-9);

  const EntityId player_a = cluster.spawnPlayer({-5.0, 0.0, 0.0}, 0);
  const EntityId bot_b = cluster.spawnPatrolBot(
      {5.0, 0.0, 0.0}, {5.0, 0.0, 0.0}, 0.0, 1);
  const EntityId far_bot = cluster.spawnPatrolBot(
      {-30.0, 0.0, 0.0}, {-30.0, 0.0, 0.0}, 0.0, 1);

  assert(cluster.ownerCellOf(player_a) == 0);
  assert(cluster.ownerCellOf(bot_b) == 1);
  assert(cluster.ownerCellOf(far_bot) == 0);

  const CellClusterCoordinator::CellNode* cell0 = cluster.cell(0);
  const CellClusterCoordinator::CellNode* cell1 = cluster.cell(1);
  assert(cell0 != nullptr);
  assert(cell1 != nullptr);

  bool cell0_has_bot_b = false;
  bool cell0_has_far_bot = false;
  for (const auto& g : cell0->ghosts) {
    if (g.entity_id == bot_b && g.owner_cell == 1) {
      cell0_has_bot_b = true;
    }
    if (g.entity_id == far_bot) {
      cell0_has_far_bot = true;
    }
  }
  assert(cell0_has_bot_b);
  assert(!cell0_has_far_bot);

  bool cell1_has_player_a = false;
  bool cell1_has_far_bot = false;
  for (const auto& g : cell1->ghosts) {
    if (g.entity_id == player_a && g.owner_cell == 0) {
      cell1_has_player_a = true;
    }
    if (g.entity_id == far_bot) {
      cell1_has_far_bot = true;
    }
  }
  assert(cell1_has_player_a);
  assert(!cell1_has_far_bot);

  const WorldSnapshotPacket snap_a = cluster.buildSeamlessSnapshotFor(player_a);
  assert(snapshotContains(snap_a, player_a));
  assert(snapshotContains(snap_a, bot_b));
  assert(snapshotContains(snap_a, far_bot));

  std::unordered_set<EntityId> unique_ids;
  for (const auto& e : snap_a.entities) {
    assert(unique_ids.insert(e.entity_id).second);
  }

  const WorldSnapshotPacket snap_b = cluster.buildSeamlessSnapshotFor(bot_b);
  assert(snapshotContains(snap_b, player_a));
  assert(snapshotContains(snap_b, bot_b));

  cluster.stepClusterTick();
  assert(cluster.metrics().tick >= 1);
  assert(cluster.metrics().total_real_entities == 3);
  assert(cluster.metrics().total_ghost_entities >= 2);

  std::printf("[cluster] Test 1 boundary ghosts & seamless snapshot passed\n");
}

void testCrossCellBallisticShot() {
  CellClusterCoordinator cluster;
  cluster.configureGrid(2, 1, -50.0, 50.0, -50.0, 50.0, 25.0, 1.5);

  const EntityId player_a = cluster.spawnPlayer({-10.0, 0.0, 0.0}, 0);
  const EntityId bot_b = cluster.spawnPatrolBot(
      {10.0, 0.0, 0.0}, {10.0, 0.0, 0.0}, 0.0, 1);

  assert(cluster.ownerCellOf(player_a) == 0);
  assert(cluster.ownerCellOf(bot_b) == 1);

  const float yaw = static_cast<float>(-kHalfPi);
  const Vec3 dir = lookDirection(static_cast<double>(yaw), 0.0);
  assert(dir.x > 0.99 && std::abs(dir.y) < 1e-6 && std::abs(dir.z) < 1e-6);

  InputCmd cmd{};
  cmd.tick = 1;
  cmd.sequence = 1;
  cmd.move_forward = 0.0f;
  cmd.move_right = 0.0f;
  cmd.yaw_rad = yaw;
  cmd.pitch_rad = 0.0f;
  cmd.buttons = InputButton::kFire | InputButton::kAds;
  cmd.client_rtt_ms = 0;

  float initial_health = 100.0f;
  const CharacterProxyState* bot_state = cluster.findEntityState(bot_b);
  assert(bot_state != nullptr);
  initial_health = bot_state->health;

  for (int i = 0; i < 20; ++i) {
    cmd.tick = static_cast<Tick>(i + 1);
    cmd.sequence = static_cast<std::uint32_t>(i + 1);
    cluster.submitInput(player_a, cmd);
    cluster.stepClusterTick();
  }

  bot_state = cluster.findEntityState(bot_b);
  assert(bot_state != nullptr);
  std::printf("[cluster] Test 2 transfers=%llu cross_hits=%llu bot_hp=%.1f\n",
              static_cast<unsigned long long>(cluster.metrics().projectile_transfers),
              static_cast<unsigned long long>(cluster.metrics().cross_cell_hits),
              static_cast<double>(bot_state->health));
  assert(cluster.metrics().projectile_transfers >= 1);
  assert(cluster.metrics().cross_cell_hits >= 1);
  assert(bot_state->health < initial_health);
}

void testSeamlessPlayerHandoffWithHysteresis() {
  CellClusterCoordinator cluster;
  cluster.configureGrid(2, 1, -50.0, 50.0, -50.0, 50.0, 25.0, 1.5);

  const EntityId player_a = cluster.spawnPlayer({-1.0, 0.0, 0.0}, 0);
  assert(cluster.ownerCellOf(player_a) == 0);

  // Fire once so ammo differs from initial full magazine, then verify all state survives handoff.
  InputCmd fire_cmd{};
  fire_cmd.tick = 1;
  fire_cmd.sequence = 1;
  fire_cmd.move_forward = 0.0f;
  fire_cmd.yaw_rad = 0.0f;
  fire_cmd.pitch_rad = 0.0f;
  fire_cmd.buttons = InputButton::kFire;
  cluster.submitInput(player_a, fire_cmd);
  cluster.stepClusterTick();

  // Release trigger before walking.
  InputCmd walk_cmd{};
  walk_cmd.move_forward = 1.0f;
  walk_cmd.move_right = 0.0f;
  walk_cmd.yaw_rad = static_cast<float>(-kHalfPi);
  walk_cmd.pitch_rad = 0.0f;
  walk_cmd.buttons = InputButton::kNone;
  cluster.submitInput(player_a, walk_cmd);
  cluster.stepClusterTick();

  const CellClusterCoordinator::CellNode* cell0 = cluster.cell(0);
  assert(cell0 != nullptr);
  const AuthoritativeCellWorld::PlayerSlot* slot_before = cell0->world.findPlayer(player_a);
  assert(slot_before != nullptr);
  const float hp_before = slot_before->character.health;
  const float armor_before = slot_before->character.armor;
  const std::uint16_t ammo_before = slot_before->primary_weapon.ammo_in_mag;
  assert(ammo_before < 30u);

  std::uint32_t seq = 10;
  bool verified_hysteresis_hold = false;
  for (int i = 0; i < 100; ++i) {
    walk_cmd.tick = static_cast<Tick>(i + 2);
    walk_cmd.sequence = seq++;
    cluster.submitInput(player_a, walk_cmd);
    cluster.stepClusterTick();

    const CharacterProxyState* st = cluster.findEntityState(player_a);
    assert(st != nullptr);
    if (!verified_hysteresis_hold && st->position.x > 0.3) {
      assert(st->position.x <= 1.5);
      assert(cluster.ownerCellOf(player_a) == 0);
      assert(cluster.metrics().player_handoffs == 0);
      verified_hysteresis_hold = true;
    }
    if (st->position.x >= 4.0) {
      break;
    }
  }
  assert(verified_hysteresis_hold);

  // Stop movement and chase a final input to the migrated cell.
  InputCmd stop_cmd{};
  stop_cmd.move_forward = 0.0f;
  stop_cmd.move_right = 0.0f;
  stop_cmd.yaw_rad = static_cast<float>(-kHalfPi);
  stop_cmd.pitch_rad = 0.0f;
  stop_cmd.buttons = InputButton::kNone;
  stop_cmd.sequence = seq++;
  cluster.submitInput(player_a, stop_cmd);
  cluster.stepClusterTick();

  assert(cluster.ownerCellOf(player_a) == 1);
  assert(cluster.metrics().player_handoffs >= 1);
  assert(cluster.cell(0)->world.findPlayer(player_a) == nullptr);
  assert(cluster.cell(1)->world.findPlayer(player_a) != nullptr);

  const CharacterProxyState* st_after = cluster.findEntityState(player_a);
  assert(st_after != nullptr);
  assert(st_after->position.x >= 4.0);
  assert(std::abs(st_after->health - hp_before) < 1e-4f);
  assert(std::abs(st_after->armor - armor_before) < 1e-4f);

  const AuthoritativeCellWorld::PlayerSlot* slot_after =
      cluster.cell(1)->world.findPlayer(player_a);
  assert(slot_after != nullptr);
  assert(slot_after->primary_weapon.ammo_in_mag == ammo_before);

  std::size_t total_real = 0;
  for (const auto& node : cluster.cells()) {
    total_real += node.world.players().size();
  }
  assert(total_real == 1);

  std::printf("[cluster] Test 3 handoff passed at x=%.2f\n",
              st_after->position.x);
}

void testDynamicBoundaryRebalancing() {
  CellClusterCoordinator cluster;
  cluster.configureGrid(2, 1, -50.0, 50.0, -50.0, 50.0, 25.0, 1.5);

  for (int i = 0; i < 60; ++i) {
    const double x = -40.0 + 35.0 * static_cast<double>(i) / 59.0;
    const EntityId id = cluster.spawnPatrolBot(
        {x, 0.0, 0.0}, {x, 0.0, 0.0}, 0.0, 1);
    assert(id != kInvalidEntityId);
    assert(cluster.ownerCellOf(id) == 0);
  }
  for (int i = 0; i < 4; ++i) {
    const double x = 10.0 + 30.0 * static_cast<double>(i) / 3.0;
    const EntityId id = cluster.spawnPatrolBot(
        {x, 0.0, 0.0}, {x, 0.0, 0.0}, 0.0, 1);
    assert(id != kInvalidEntityId);
    assert(cluster.ownerCellOf(id) == 1);
  }

  for (int i = 0; i < 6; ++i) {
    cluster.rebalanceBoundariesX(8.0, 20.0);
  }

  const double boundary_x = cluster.cell(0)->bounds.max_x;
  const std::size_t left_count = cluster.cell(0)->world.players().size();
  const std::size_t right_count = cluster.cell(1)->world.players().size();

  std::printf("[cluster] Test 4 boundary_x=%.2f left=%zu right=%zu rebalances=%llu\n",
              boundary_x, left_count, right_count,
              static_cast<unsigned long long>(cluster.metrics().boundary_rebalances));

  assert(cluster.metrics().boundary_rebalances > 0);
  assert(boundary_x < -1.0);
  assert(std::abs(cluster.cell(1)->bounds.min_x - boundary_x) < 1e-9);
  assert((cluster.cell(0)->bounds.max_x - cluster.cell(0)->bounds.min_x) >= 20.0 - 1e-6);
  assert((cluster.cell(1)->bounds.max_x - cluster.cell(1)->bounds.min_x) >= 20.0 - 1e-6);
  assert(left_count > 0 && right_count > 0);
  assert(left_count < 50 && right_count > 15);
}

}  // namespace

int main() {
  testBoundaryGhostingAndSeamlessSnapshot();
  testCrossCellBallisticShot();
  testSeamlessPlayerHandoffWithHysteresis();
  testDynamicBoundaryRebalancing();
  std::printf("mmo_cell_cluster_test: ALL PASSED\n");
  return 0;
}
