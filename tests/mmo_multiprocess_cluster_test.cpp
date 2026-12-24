// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/dedicated_server.hpp"
#include "net/mmo_cluster_net.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::net;

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;

struct ClusterRig {
  spatial::Bvh3D empty_bvh;
  BaseAppRouter router;
  CellAppNode cell0;
  CellAppNode cell1;
  double now_s = 0.0;

  bool start() {
    if (!router.start(0u, 0u, true, nullptr)) {
      return false;
    }
    // Guard against the unlikely case of identical ephemeral ports for both sockets.
    for (int attempt = 0; attempt < 8 &&
                          router.clientPort() == router.clusterPort();
         ++attempt) {
      router.stop();
      if (!router.start(0u, 0u, true, nullptr)) {
        return false;
      }
    }
    assert(router.clientPort() != router.clusterPort());

    const UdpEndpoint router_cluster{0x7F000001u, router.clusterPort()};
    const CellBounds2D b0{};
    CellBounds2D c0_bounds{};
    c0_bounds.min_x = -100.0;
    c0_bounds.max_x = 0.0;
    c0_bounds.min_z = -100.0;
    c0_bounds.max_z = 100.0;

    CellBounds2D c1_bounds{};
    c1_bounds.min_x = 0.0;
    c1_bounds.max_x = 100.0;
    c1_bounds.min_z = -100.0;
    c1_bounds.max_z = 100.0;

    (void)b0;
    if (!cell0.start(0u, c0_bounds, 0u, router_cluster, true, nullptr)) {
      return false;
    }
    if (!cell1.start(1u, c1_bounds, 0u, router_cluster, true, nullptr)) {
      return false;
    }
    cell0.setWorldBvh(&empty_bvh);
    cell1.setWorldBvh(&empty_bvh);
    return true;
  }

  void pump(int n = 1) {
    for (int i = 0; i < n; ++i) {
      now_s += kFixedDt;
      router.pollAndTick(now_s);
      cell0.pollNetwork(now_s);
      cell1.pollNetwork(now_s);
      cell0.stepTick(now_s);
      cell1.stepTick(now_s);
    }
  }

  void pumpWithClients(UdpShooterClient& c1,
                       const InputCmd& cmd1,
                       UdpShooterClient& c2,
                       const InputCmd& cmd2,
                       std::vector<ServerCombatEventsPacket>& ev1,
                       std::vector<ServerCombatEventsPacket>& ev2) {
    (void)c1.sendInputTick(cmd1, empty_bvh, kFixedDt, now_s);
    (void)c2.sendInputTick(cmd2, empty_bvh, kFixedDt, now_s);
    now_s += kFixedDt;
    router.pollAndTick(now_s);
    cell0.pollNetwork(now_s);
    cell1.pollNetwork(now_s);
    cell0.stepTick(now_s);
    cell1.stepTick(now_s);
    c1.poll(now_s, empty_bvh, ev1);
    c2.poll(now_s, empty_bvh, ev2);
  }

  void pumpOneClient(UdpShooterClient& c1,
                     const InputCmd& cmd1,
                     std::vector<ServerCombatEventsPacket>& ev1) {
    (void)c1.sendInputTick(cmd1, empty_bvh, kFixedDt, now_s);
    now_s += kFixedDt;
    router.pollAndTick(now_s);
    cell0.pollNetwork(now_s);
    cell1.pollNetwork(now_s);
    cell0.stepTick(now_s);
    cell1.stepTick(now_s);
    c1.poll(now_s, empty_bvh, ev1);
  }

  UdpEndpoint router_client_ep() const {
    return UdpEndpoint{0x7F000001u, router.clientPort()};
  }

  void stop() {
    cell0.stop();
    cell1.stop();
    router.stop();
  }
};

void connectClient(UdpShooterClient& client,
                   std::uint8_t team,
                   ClusterRig& rig) {
  assert(client.connect(rig.router_client_ep(), team, nullptr));
  std::vector<ServerCombatEventsPacket> ev;
  for (int i = 0; i < 120 && !client.isConnected(); ++i) {
    rig.pump();
    client.poll(rig.now_s, rig.empty_bvh, ev);
    ev.clear();
  }
  assert(client.isConnected());
  assert(client.localEntityId() != kInvalidEntityId);
}

bool remoteContains(const std::vector<ReplicatedEntityState>& remotes,
                    EntityId id) {
  for (const auto& e : remotes) {
    if (e.entity_id == id) {
      return true;
    }
  }
  return false;
}

bool ghostsContain(const std::vector<GhostEntity>& ghosts,
                   EntityId id,
                   CellId owner) {
  for (const auto& g : ghosts) {
    if (g.entity_id == id && (owner == kInvalidCellId || g.owner_cell == owner)) {
      return true;
    }
  }
  return false;
}

void test1RegistrationTopologyAndGhostSync() {
  ClusterRig rig;
  assert(rig.start());

  rig.pump(6);
  assert(rig.router.cells().size() == 2u);
  assert(rig.cell0.peers().size() == 1u);
  assert(rig.cell0.peers()[0].cell_id == 1u);
  assert(rig.cell1.peers().size() == 1u);
  assert(rig.cell1.peers()[0].cell_id == 0u);
  assert(rig.cell0.metrics().packets_sent > 0u);
  assert(rig.cell1.metrics().packets_sent > 0u);

  UdpShooterClient c1;
  UdpShooterClient c2;
  connectClient(c1, 0u, rig);
  connectClient(c2, 1u, rig);
  const EntityId p1_id = c1.localEntityId();
  const EntityId p2_id = c2.localEntityId();
  assert(rig.router.ownerCellOf(p1_id) == 0u);
  assert(rig.router.ownerCellOf(p2_id) == 1u);

  InputCmd idle{};
  std::vector<ServerCombatEventsPacket> ev1;
  std::vector<ServerCombatEventsPacket> ev2;
  for (int i = 0; i < 12; ++i) {
    rig.pumpWithClients(c1, idle, c2, idle, ev1, ev2);
    ev1.clear();
    ev2.clear();
  }

  assert(ghostsContain(rig.cell0.ghosts(), p2_id, 1u));
  assert(ghostsContain(rig.cell1.ghosts(), p1_id, 0u));
  assert(rig.cell0.metrics().ghost_syncs_sent >= 1u);
  assert(rig.cell0.metrics().ghost_syncs_received >= 1u);
  assert(rig.cell1.metrics().ghost_syncs_sent >= 1u);
  assert(rig.cell1.metrics().ghost_syncs_received >= 1u);
  assert(rig.router.metrics().snapshots_pushed >= 2u);

  assert(remoteContains(c1.predicted().remoteEntities(), p2_id));
  assert(remoteContains(c2.predicted().remoteEntities(), p1_id));

  std::printf(
      "[mmo_cluster_net] Test 1 passed: ghost_tx=(%llu,%llu) "
      "ghost_rx=(%llu,%llu)\n",
      static_cast<unsigned long long>(rig.cell0.metrics().ghost_syncs_sent),
      static_cast<unsigned long long>(rig.cell1.metrics().ghost_syncs_sent),
      static_cast<unsigned long long>(rig.cell0.metrics().ghost_syncs_received),
      static_cast<unsigned long long>(rig.cell1.metrics().ghost_syncs_received));

  c1.disconnect();
  c2.disconnect();
  rig.stop();
}

void test2CrossCellBallisticShot() {
  ClusterRig rig;
  assert(rig.start());
  rig.pump(6);

  UdpShooterClient c1;
  UdpShooterClient c2;
  connectClient(c1, 0u, rig);
  connectClient(c2, 1u, rig);
  const EntityId p1_id = c1.localEntityId();
  const EntityId p2_id = c2.localEntityId();
  assert(rig.router.ownerCellOf(p1_id) == 0u);
  assert(rig.router.ownerCellOf(p2_id) == 1u);

  InputCmd idle{};
  std::vector<ServerCombatEventsPacket> ev1;
  std::vector<ServerCombatEventsPacket> ev2;
  for (int i = 0; i < 6; ++i) {
    rig.pumpWithClients(c1, idle, c2, idle, ev1, ev2);
    ev1.clear();
    ev2.clear();
  }

  const auto* slot1 = rig.cell0.world().findPlayer(p1_id);
  const auto* slot2 = rig.cell1.world().findPlayer(p2_id);
  assert(slot1 != nullptr && slot2 != nullptr);
  const float hp_before = slot2->character.health;

  // Aim from Player 1 eye at (-5, 1.62, 0) to Player 2 torso at (+5, 1.30, 0).
  const DefaultCharacterProxy proxy{};
  const Vec3 eye = proxy.eyePosition(slot1->character);
  const Vec3 target = slot2->character.position + Vec3{0.0, 1.30, 0.0};
  const Vec3 aim_vec = target - eye;
  const double horiz = std::hypot(aim_vec.x, aim_vec.z);
  InputCmd fire_cmd{};
  fire_cmd.yaw_rad = static_cast<float>(std::atan2(-aim_vec.x, -aim_vec.z));
  fire_cmd.pitch_rad = static_cast<float>(std::atan2(aim_vec.y, horiz));
  fire_cmd.buttons = InputButton::kFire | InputButton::kAds;

  for (int i = 0; i < 36; ++i) {
    const InputCmd cmd1 = (i < 6) ? fire_cmd : idle;
    rig.pumpWithClients(c1, cmd1, c2, idle, ev1, ev2);
    ev1.clear();
    ev2.clear();
  }

  assert(rig.cell0.metrics().projectiles_transferred_out >= 1u);
  assert(rig.cell1.metrics().projectiles_received_in >= 1u);
  const auto* slot2_after = rig.cell1.world().findPlayer(p2_id);
  assert(slot2_after != nullptr);
  assert(slot2_after->character.health < hp_before);

  std::printf(
      "[mmo_cluster_net] Test 2 passed: proj_tx=%llu proj_rx=%llu "
      "p2_hp=%.2f\n",
      static_cast<unsigned long long>(
          rig.cell0.metrics().projectiles_transferred_out),
      static_cast<unsigned long long>(
          rig.cell1.metrics().projectiles_received_in),
      static_cast<double>(slot2_after->character.health));

  c1.disconnect();
  c2.disconnect();
  rig.stop();
}

void test3LiveEntityHandoff() {
  ClusterRig rig;
  assert(rig.start());
  rig.pump(6);

  UdpShooterClient c1;
  UdpShooterClient c2;
  connectClient(c1, 0u, rig);
  connectClient(c2, 1u, rig);
  const EntityId p1_id = c1.localEntityId();
  const EntityId p2_id = c2.localEntityId();
  assert(rig.router.ownerCellOf(p1_id) == 0u);

  InputCmd idle{};
  std::vector<ServerCombatEventsPacket> ev1;
  std::vector<ServerCombatEventsPacket> ev2;
  for (int i = 0; i < 4; ++i) {
    rig.pumpWithClients(c1, idle, c2, idle, ev1, ev2);
    ev1.clear();
    ev2.clear();
  }

  // Fire once before crossing so ammo differs from fresh state.
  InputCmd fire_once{};
  fire_once.yaw_rad = 0.0f;
  fire_once.buttons = InputButton::kFire;
  rig.pumpWithClients(c1, fire_once, c2, idle, ev1, ev2);
  ev1.clear();
  ev2.clear();

  const auto* slot_before = rig.cell0.world().findPlayer(p1_id);
  assert(slot_before != nullptr);
  const std::uint16_t ammo_before = slot_before->primary_weapon.ammo_in_mag;

  // Sprint east (+X) across the x=0 boundary with hysteresis.
  InputCmd sprint{};
  sprint.move_forward = 1.0f;
  sprint.yaw_rad = static_cast<float>(-kHalfPi);
  sprint.pitch_rad = 0.0f;
  sprint.buttons = InputButton::kSprint;

  bool verified_router_handoff = false;
  for (int i = 0; i < 90; ++i) {
    rig.pumpWithClients(c1, sprint, c2, idle, ev1, ev2);
    ev1.clear();
    ev2.clear();
    if (rig.router.ownerCellOf(p1_id) == 1u &&
        rig.router.metrics().handoffs_completed >= 1u) {
      verified_router_handoff = true;
      break;
    }
  }
  assert(verified_router_handoff);
  assert(rig.cell0.metrics().handoffs_initiated >= 1u);
  assert(rig.cell1.metrics().handoffs_completed >= 1u);
  assert(rig.cell0.world().findPlayer(p1_id) == nullptr);
  const auto* slot_after = rig.cell1.world().findPlayer(p1_id);
  assert(slot_after != nullptr);
  assert(slot_after->character.position.x > 1.5);
  assert(slot_after->primary_weapon.ammo_in_mag <= ammo_before);

  // Keep driving inputs to the SAME router port after handoff and verify movement continues.
  const double x_at_handoff = slot_after->character.position.x;
  const std::uint64_t rx_before = c1.bytesReceived();
  for (int i = 0; i < 12; ++i) {
    rig.pumpWithClients(c1, sprint, c2, idle, ev1, ev2);
    ev1.clear();
    ev2.clear();
  }
  const auto* slot_post = rig.cell1.world().findPlayer(p1_id);
  assert(slot_post != nullptr);
  assert(slot_post->character.position.x > x_at_handoff + 0.5);
  assert(c1.isConnected());
  assert(c1.bytesReceived() > rx_before);
  assert(remoteContains(c1.predicted().remoteEntities(), p2_id));

  std::printf(
      "[mmo_cluster_net] Test 3 passed: owner=%u handoffs_init=%llu "
      "handoffs_done=%llu x=%.2f\n",
      static_cast<unsigned int>(rig.router.ownerCellOf(p1_id)),
      static_cast<unsigned long long>(rig.cell0.metrics().handoffs_initiated),
      static_cast<unsigned long long>(rig.router.metrics().handoffs_completed),
      slot_post->character.position.x);

  c1.disconnect();
  c2.disconnect();
  rig.stop();
}

void test4DynamicBoundaryRebalance() {
  ClusterRig rig;
  assert(rig.start());
  rig.pump(6);
  assert(rig.router.cells().size() == 2u);

  // Spawn 40 stationary bots on Cell 0 (x in [-45, -2]) and 4 on Cell 1 (x in [10, 40]).
  EntityId next_id = 1000u;
  for (int i = 0; i < 40; ++i) {
    const double x = -45.0 + 43.0 * static_cast<double>(i) / 39.0;
    const double z = -20.0 + static_cast<double>(i % 8) * 5.0;
    (void)rig.cell0.spawnPatrolBot(next_id++, {x, 0.0, z}, {x, 0.0, z}, 0.0,
                                   1u);
  }
  for (int i = 0; i < 4; ++i) {
    const double x = 10.0 + 30.0 * static_cast<double>(i) / 3.0;
    const double z = -10.0 + static_cast<double>(i) * 6.0;
    (void)rig.cell1.spawnPatrolBot(next_id++, {x, 0.0, z}, {x, 0.0, z}, 0.0,
                                   1u);
  }

  // Let initial CellLoadReport reach BaseAppRouter.
  rig.pump(10);
  assert(rig.router.cells()[0].real_entity_count == 40u);
  assert(rig.router.cells()[1].real_entity_count == 4u);

  for (int cycle = 0; cycle < 12; ++cycle) {
    (void)rig.router.rebalanceBoundariesX(15.0, 20.0);
    rig.pump(10);
  }

  const std::size_t cell0_count = rig.cell0.world().players().size();
  const std::size_t cell1_count = rig.cell1.world().players().size();
  assert(rig.router.metrics().boundary_rebalances > 0u);
  assert(rig.cell0.bounds().max_x < -2.0);
  assert(std::abs(rig.cell1.bounds().min_x - rig.cell0.bounds().max_x) < 1e-3);
  assert(cell0_count + cell1_count == 44u);
  assert(cell1_count > 4u);
  assert(cell0_count < 40u);

  std::printf(
      "[mmo_cluster_net] Test 4 passed: boundary_x=%.2f cell0=%zu cell1=%zu "
      "rebalances=%llu\n",
      rig.cell0.bounds().max_x, cell0_count, cell1_count,
      static_cast<unsigned long long>(
          rig.router.metrics().boundary_rebalances));

  rig.stop();
}

void test5StressBenchmark250Entities() {
  ClusterRig rig;
  assert(rig.start());
  rig.pump(6);

  UdpShooterClient c1;
  UdpShooterClient c2;
  connectClient(c1, 0u, rig);
  connectClient(c2, 1u, rig);

  EntityId next_bot_id = 10000u;
  for (int i = 0; i < 125; ++i) {
    const double x = -95.0 + 92.0 * static_cast<double>(i % 25) / 24.0;
    const double z = -95.0 + 190.0 * static_cast<double>(i / 25) / 4.0;
    (void)rig.cell0.spawnPatrolBot(next_bot_id++,
                                   {x - 1.0, 0.0, z},
                                   {x + 1.0, 0.0, z}, 2.5, 1u);
  }
  for (int i = 0; i < 125; ++i) {
    const double x = 3.0 + 92.0 * static_cast<double>(i % 25) / 24.0;
    const double z = -95.0 + 190.0 * static_cast<double>(i / 25) / 4.0;
    (void)rig.cell1.spawnPatrolBot(next_bot_id++,
                                   {x - 1.0, 0.0, z},
                                   {x + 1.0, 0.0, z}, 2.5, 1u);
  }

  constexpr int kTicks = 60;
  double total_ms = 0.0;
  double max_ms = 0.0;
  InputCmd idle{};
  std::vector<ServerCombatEventsPacket> ev1;
  std::vector<ServerCombatEventsPacket> ev2;

  for (int t = 0; t < kTicks; ++t) {
    (void)c1.sendInputTick(idle, rig.empty_bvh, kFixedDt, rig.now_s);
    (void)c2.sendInputTick(idle, rig.empty_bvh, kFixedDt, rig.now_s);
    rig.now_s += kFixedDt;

    const auto t0 = std::chrono::steady_clock::now();
    rig.router.pollAndTick(rig.now_s);
    rig.cell0.pollNetwork(rig.now_s);
    rig.cell1.pollNetwork(rig.now_s);
    rig.cell0.stepTick(rig.now_s);
    rig.cell1.stepTick(rig.now_s);
    c1.poll(rig.now_s, rig.empty_bvh, ev1);
    c2.poll(rig.now_s, rig.empty_bvh, ev2);
    const auto t1 = std::chrono::steady_clock::now();

    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    total_ms += ms;
    max_ms = std::max(max_ms, ms);
    ev1.clear();
    ev2.clear();
  }

  const double avg_ms = total_ms / static_cast<double>(kTicks);
  const std::size_t total_entities =
      rig.cell0.world().players().size() + rig.cell1.world().players().size();
  const std::uint64_t total_packets =
      rig.router.metrics().packets_received +
      rig.cell0.metrics().packets_received +
      rig.cell1.metrics().packets_received;
  const std::uint64_t total_bytes =
      rig.router.metrics().bytes_received +
      rig.cell0.metrics().bytes_received +
      rig.cell1.metrics().bytes_received;

  std::printf(
      "[mmo_cluster_net] Test 5 stress: entities=%zu ticks=%d "
      "avg_tick=%.3fms max_tick=%.3fms packets=%llu bytes=%llu\n",
      total_entities, kTicks, avg_ms, max_ms,
      static_cast<unsigned long long>(total_packets),
      static_cast<unsigned long long>(total_bytes));

  assert(total_entities >= 250u);
  assert(avg_ms < 10.0);

  c1.disconnect();
  c2.disconnect();
  rig.stop();
}

}  // namespace

int main() {
  test1RegistrationTopologyAndGhostSync();
  test2CrossCellBallisticShot();
  test3LiveEntityHandoff();
  test4DynamicBoundaryRebalance();
  test5StressBenchmark250Entities();
  std::printf("mmo_multiprocess_cluster_test: ALL PASSED\n");
  return 0;
}
