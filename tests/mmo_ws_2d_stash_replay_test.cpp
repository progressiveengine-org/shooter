// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "net/match_replay.hpp"
#include "net/mmo_cluster_net.hpp"
#include "net/ws_bridge.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/native/native.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::net;

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;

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

// ---------------------------------------------------------------------------
// Test 1: WS Browser Client Cross-Cell Migration in BaseAppRouter
// ---------------------------------------------------------------------------
void test1WsClientCrossCellMigration() {
#if !SH_HAS_PROGRESSIVE_ENGINE
  std::printf("[mmo_ws_2d_stash_replay_test] Test 1 SKIPPED (no PE)\n");
#else
  spatial::Bvh3D empty_bvh;
  BaseAppRouter router;
  std::uint16_t bound_ws_port = 0u;
  bool started = false;
  for (std::uint16_t candidate = 29400u; candidate <= 29420u; ++candidate) {
    if (router.start(0u, 0u, true, nullptr, candidate)) {
      bound_ws_port = candidate;
      started = true;
      break;
    }
  }
  assert(started);
  assert(bound_ws_port != 0u);
  assert(router.isWsRunning());
  assert(router.wsPort() == bound_ws_port);

  const UdpEndpoint router_cluster{0x7F000001u, router.clusterPort()};
  CellAppNode cell0;
  CellAppNode cell1;
  const CellBounds2D c0_bounds{-100.0, 0.0, -100.0, 100.0};
  const CellBounds2D c1_bounds{0.0, 100.0, -100.0, 100.0};

  assert(cell0.start(0u, c0_bounds, 0u, router_cluster, true, nullptr));
  assert(cell1.start(1u, c1_bounds, 0u, router_cluster, true, nullptr));
  cell0.setWorldBvh(&empty_bvh);
  cell1.setWorldBvh(&empty_bvh);

  router.setDefaultSpawnPositions({
      Vec3{-8.0, 0.0, 0.0},
      Vec3{-3.0, 0.0, 0.0},
  });

  double now_s = 0.0;
  auto pump_core = [&]() {
    now_s += kFixedDt;
    router.pollAndTick(now_s);
    cell0.pollNetwork(now_s);
    cell1.pollNetwork(now_s);
    cell0.stepTick(now_s);
    cell1.stepTick(now_s);
  };
  auto pump_native = [](int wait_ms) {
    if (fs::plat::native::pump() == 0 && wait_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
      (void)fs::plat::native::pump();
    }
  };

  for (int i = 0; i < 6; ++i) {
    pump_core();
  }
  assert(router.cells().size() == 2u);
  assert(cell0.peers().size() == 1u);
  assert(cell1.peers().size() == 1u);

  const UdpEndpoint router_client_ep{0x7F000001u, router.clientPort()};
  UdpShooterClient udp_client;
  WsShooterClient ws_client;
  assert(udp_client.connect(router_client_ep, 0u, nullptr));
  const std::string ws_url =
      "ws://127.0.0.1:" + std::to_string(router.wsPort());
  assert(ws_client.connect(ws_url, 1u));

  std::vector<ServerCombatEventsPacket> udp_events;
  std::vector<ServerCombatEventsPacket> ws_events;

  for (int i = 0;
       i < 200 && (!udp_client.isConnected() || !ws_client.isConnected());
       ++i) {
    pump_core();
    pump_native(1);
    udp_client.poll(now_s, empty_bvh, udp_events);
    ws_client.poll(now_s, empty_bvh, ws_events);
    udp_events.clear();
    ws_events.clear();
  }
  assert(udp_client.isConnected());
  assert(ws_client.isConnected());
  assert(udp_client.localEntityId() != kInvalidEntityId);
  assert(ws_client.localEntityId() != kInvalidEntityId);
  assert(router.connectedClientCount() == 2u);
  assert(router.connectedWsClientCount() == 1u);

  const EntityId udp_id = udp_client.localEntityId();
  const EntityId ws_id = ws_client.localEntityId();
  assert(router.ownerCellOf(udp_id) == 0u);
  assert(router.ownerCellOf(ws_id) == 0u);

  InputCmd idle{};
  for (int i = 0; i < 14; ++i) {
    (void)udp_client.sendInputTick(idle, empty_bvh, kFixedDt, now_s);
    (void)ws_client.sendInputTick(idle, empty_bvh, kFixedDt, now_s);
    pump_core();
    pump_native(1);
    udp_client.poll(now_s, empty_bvh, udp_events);
    ws_client.poll(now_s, empty_bvh, ws_events);
    udp_events.clear();
    ws_events.clear();
  }

  // Verify boundary ghost sync works across cell borders for both clients.
  assert(ghostsContain(cell1.ghosts(), udp_id, 0u));
  assert(ghostsContain(cell1.ghosts(), ws_id, 0u));
  assert(remoteContains(udp_client.predicted().remoteEntities(), ws_id));
  assert(remoteContains(ws_client.predicted().remoteEntities(), udp_id));

  // Sprint WS client east (+X) across x=0 with hysteresis into Cell 1.
  InputCmd sprint{};
  sprint.move_forward = 1.0f;
  sprint.yaw_rad = static_cast<float>(-kHalfPi);
  sprint.pitch_rad = 0.0f;
  sprint.buttons = InputButton::kSprint;

  bool migrated = false;
  for (int i = 0; i < 140; ++i) {
    (void)udp_client.sendInputTick(idle, empty_bvh, kFixedDt, now_s);
    (void)ws_client.sendInputTick(sprint, empty_bvh, kFixedDt, now_s);
    pump_core();
    pump_native(1);
    udp_client.poll(now_s, empty_bvh, udp_events);
    ws_client.poll(now_s, empty_bvh, ws_events);
    udp_events.clear();
    ws_events.clear();
    if (router.ownerCellOf(ws_id) == 1u &&
        router.metrics().handoffs_completed >= 1u) {
      migrated = true;
      break;
    }
  }
  assert(migrated);
  assert(cell0.metrics().handoffs_initiated >= 1u);
  assert(cell1.metrics().handoffs_completed >= 1u);
  assert(cell0.world().findPlayer(ws_id) == nullptr);
  const auto* ws_slot_after = cell1.world().findPlayer(ws_id);
  assert(ws_slot_after != nullptr);
  assert(ws_slot_after->character.position.x > 1.5);

  // Continue driving inputs over the SAME WebSocket; snapshots keep flowing
  // and gameplay continues seamlessly in Cell 1.
  const double x_at_handoff = ws_slot_after->character.position.x;
  const std::uint64_t ws_rx_before = ws_client.bytesReceived();
  for (int i = 0; i < 14; ++i) {
    (void)udp_client.sendInputTick(idle, empty_bvh, kFixedDt, now_s);
    (void)ws_client.sendInputTick(sprint, empty_bvh, kFixedDt, now_s);
    pump_core();
    pump_native(1);
    udp_client.poll(now_s, empty_bvh, udp_events);
    ws_client.poll(now_s, empty_bvh, ws_events);
    udp_events.clear();
    ws_events.clear();
  }
  const auto* ws_slot_post = cell1.world().findPlayer(ws_id);
  assert(ws_slot_post != nullptr);
  assert(ws_slot_post->character.position.x > x_at_handoff + 0.5);
  assert(ws_client.isConnected());
  assert(ws_client.bytesReceived() > ws_rx_before);
  assert(remoteContains(ws_client.predicted().remoteEntities(), udp_id));
  assert(remoteContains(udp_client.predicted().remoteEntities(), ws_id));
  assert(ghostsContain(cell0.ghosts(), ws_id, 1u));

  std::printf(
      "[mmo_ws_2d_stash_replay_test] Test 1 passed: ws_port=%u owner=%u "
      "handoffs=%llu ws_x=%.2f\n",
      static_cast<unsigned int>(router.wsPort()),
      static_cast<unsigned int>(router.ownerCellOf(ws_id)),
      static_cast<unsigned long long>(router.metrics().handoffs_completed),
      ws_slot_post->character.position.x);

  ws_client.disconnect();
  udp_client.disconnect();
  cell0.stop();
  cell1.stop();
  router.stop();
#endif
}

// ---------------------------------------------------------------------------
// Test 2: 2D 2x2 Cell Grid Rebalancing over Real UDP Sockets
// ---------------------------------------------------------------------------
void test2Grid2DRebalance() {
  spatial::Bvh3D empty_bvh;
  BaseAppRouter router;
  assert(router.start(0u, 0u, true, nullptr, 0u));
  for (int attempt = 0;
       attempt < 8 && router.clientPort() == router.clusterPort(); ++attempt) {
    router.stop();
    assert(router.start(0u, 0u, true, nullptr, 0u));
  }
  assert(router.clientPort() != router.clusterPort());

  const UdpEndpoint router_cluster{0x7F000001u, router.clusterPort()};

  // 2x2 grid over [-100, 100] x [-100, 100]:
  // Cell 0 = NW, Cell 1 = NE, Cell 2 = SW, Cell 3 = SE.
  CellAppNode cell_nw;
  CellAppNode cell_ne;
  CellAppNode cell_sw;
  CellAppNode cell_se;

  assert(cell_nw.start(0u, CellBounds2D{-100.0, 0.0, 0.0, 100.0}, 0u,
                       router_cluster, true, nullptr));
  assert(cell_ne.start(1u, CellBounds2D{0.0, 100.0, 0.0, 100.0}, 0u,
                       router_cluster, true, nullptr));
  assert(cell_sw.start(2u, CellBounds2D{-100.0, 0.0, -100.0, 0.0}, 0u,
                       router_cluster, true, nullptr));
  assert(cell_se.start(3u, CellBounds2D{0.0, 100.0, -100.0, 0.0}, 0u,
                       router_cluster, true, nullptr));

  cell_nw.setWorldBvh(&empty_bvh);
  cell_ne.setWorldBvh(&empty_bvh);
  cell_sw.setWorldBvh(&empty_bvh);
  cell_se.setWorldBvh(&empty_bvh);

  double now_s = 0.0;
  auto pump = [&](int ticks) {
    for (int i = 0; i < ticks; ++i) {
      now_s += kFixedDt;
      router.pollAndTick(now_s);
      cell_nw.pollNetwork(now_s);
      cell_ne.pollNetwork(now_s);
      cell_sw.pollNetwork(now_s);
      cell_se.pollNetwork(now_s);
      cell_nw.stepTick(now_s);
      cell_ne.stepTick(now_s);
      cell_sw.stepTick(now_s);
      cell_se.stepTick(now_s);
    }
  };

  pump(8);
  assert(router.cells().size() == 4u);

  EntityId next_id = 1000u;
  // 36 stationary bots clustered heavily in SW: x in [-50, -5], z in [-50, -5].
  for (int i = 0; i < 36; ++i) {
    const int gx = i % 6;
    const int gz = i / 6;
    const double x = -50.0 + static_cast<double>(gx) * 9.0;
    const double z = -50.0 + static_cast<double>(gz) * 9.0;
    (void)cell_sw.spawnPatrolBot(next_id++, {x, 0.0, z}, {x, 0.0, z}, 0.0, 1u);
  }
  // 4 stationary bots in each of the other 3 cells.
  for (int i = 0; i < 4; ++i) {
    const double dx = 20.0 + static_cast<double>(i) * 15.0;
    const double dz = 20.0 + static_cast<double>(i) * 15.0;
    (void)cell_nw.spawnPatrolBot(next_id++, {-dx, 0.0, dz}, {-dx, 0.0, dz},
                                 0.0, 1u);
    (void)cell_ne.spawnPatrolBot(next_id++, {dx, 0.0, dz}, {dx, 0.0, dz}, 0.0,
                                 1u);
    (void)cell_se.spawnPatrolBot(next_id++, {dx, 0.0, -dz}, {dx, 0.0, -dz},
                                 0.0, 1u);
  }

  // Let CellLoadReport messages arrive at the router.
  pump(12);

  const auto find_cell = [&](CellId id) -> const CellDescriptor* {
    for (const auto& c : router.cells()) {
      if (c.cell_id == id) {
        return &c;
      }
    }
    return nullptr;
  };
  const CellDescriptor* sw_desc = find_cell(2u);
  assert(sw_desc != nullptr);
  assert(sw_desc->real_entity_count == 36u);

  for (int cycle = 0; cycle < 16; ++cycle) {
    (void)router.rebalanceBoundaries2D(12.0, 20.0);
    pump(8);
  }

  // Verify coherent 2D topology with no gaps.
  assert(router.metrics().boundary_rebalances > 0u);
  assert(cell_sw.bounds().max_x < -2.0);
  assert(cell_sw.bounds().max_z < -2.0);
  assert(std::abs(cell_nw.bounds().max_x - cell_ne.bounds().min_x) < 1e-3);
  assert(std::abs(cell_sw.bounds().max_x - cell_se.bounds().min_x) < 1e-3);
  assert(std::abs(cell_nw.bounds().min_z - cell_sw.bounds().max_z) < 1e-3);
  assert(std::abs(cell_ne.bounds().min_z - cell_se.bounds().max_z) < 1e-3);

  const std::size_t nw_count = cell_nw.world().players().size();
  const std::size_t ne_count = cell_ne.world().players().size();
  const std::size_t sw_count = cell_sw.world().players().size();
  const std::size_t se_count = cell_se.world().players().size();
  assert(nw_count + ne_count + sw_count + se_count == 48u);
  assert(sw_count < 30u);
  const std::size_t max_quad =
      std::max({nw_count, ne_count, sw_count, se_count});
  assert(max_quad < 24u);
  assert(nw_count > 4u || ne_count > 4u || se_count > 4u);

  std::printf(
      "[mmo_ws_2d_stash_replay_test] Test 2 passed: x_split=%.2f z_split=%.2f "
      "quads=(nw=%zu,ne=%zu,sw=%zu,se=%zu) rebalances=%llu\n",
      cell_sw.bounds().max_x, cell_sw.bounds().max_z, nw_count, ne_count,
      sw_count, se_count,
      static_cast<unsigned long long>(
          router.metrics().boundary_rebalances));

  cell_nw.stop();
  cell_ne.stop();
  cell_sw.stop();
  cell_se.stop();
  router.stop();
}

// ---------------------------------------------------------------------------
// Test 3: BaseApp Persistent Stash Round-Trip
// ---------------------------------------------------------------------------
void test3PersistentStashRoundTrip() {
  PlayerStashStore store;

  gameplay::PlayerInventory inv1;
  gameplay::LootItem intel1{};
  intel1.item_id = 101u;
  intel1.kind = gameplay::LootItemKind::ValuableIntel;
  intel1.subtype = 0u;
  intel1.quantity = 1u;
  intel1.value_credits = 450u;
  intel1.label = "Encrypted Drive";
  inv1.backpack.push_back(intel1);

  gameplay::LootItem intel2{};
  intel2.item_id = 102u;
  intel2.kind = gameplay::LootItemKind::ValuableIntel;
  intel2.subtype = 0u;
  intel2.quantity = 1u;
  intel2.value_credits = 1200u;
  intel2.label = "Command Keycard";
  inv1.backpack.push_back(intel2);

  inv1.primary_attachments = {
      gameplay::AttachmentKind::Suppressor,
      gameplay::AttachmentKind::RedDotOptic,
      gameplay::AttachmentKind::Scope4x,
  };

  store.commitExtraction("acct_alpha", inv1, 350u);

  // Second extraction with overlapping attachment to test deduplication.
  gameplay::PlayerInventory inv2;
  gameplay::LootItem intel3{};
  intel3.item_id = 103u;
  intel3.kind = gameplay::LootItemKind::ValuableIntel;
  intel3.subtype = 0u;
  intel3.quantity = 1u;
  intel3.value_credits = 500u;
  intel3.label = "Rare Battery";
  inv2.backpack.push_back(intel3);
  inv2.primary_attachments = {
      gameplay::AttachmentKind::RedDotOptic,
      gameplay::AttachmentKind::ExtendedMag,
  };
  store.commitExtraction("acct_alpha", inv2, 100u);

  const std::string stash_path = "/tmp/sh_test_stash.bin";
  std::string why;
  assert(store.saveToFile(stash_path, &why));

  PlayerStashStore loaded;
  assert(loaded.loadFromFile(stash_path, &why));
  assert(loaded.profileCount() == 1u);

  const PersistentPlayerProfile* prof = loaded.find("acct_alpha");
  assert(prof != nullptr);
  assert(prof->account_id == "acct_alpha");
  assert(prof->stash_credits == 450u + 1200u + 350u + 500u + 100u);
  assert(prof->raids_extracted == 2u);
  assert(prof->unlocked_attachments.size() == 4u);
  assert(std::find(prof->unlocked_attachments.begin(),
                   prof->unlocked_attachments.end(),
                   gameplay::AttachmentKind::Suppressor) !=
         prof->unlocked_attachments.end());
  assert(std::find(prof->unlocked_attachments.begin(),
                   prof->unlocked_attachments.end(),
                   gameplay::AttachmentKind::ExtendedMag) !=
         prof->unlocked_attachments.end());
  assert(prof->stash_items.size() == 3u);
  assert(prof->stash_items[0].item_id == 101u);
  assert(prof->stash_items[0].label == "Encrypted Drive");
  assert(prof->stash_items[1].value_credits == 1200u);
  assert(prof->stash_items[2].item_id == 103u);
  assert(prof->stash_items[2].label == "Rare Battery");

  (void)std::remove(stash_path.c_str());

  std::printf(
      "[mmo_ws_2d_stash_replay_test] Test 3 passed: credits=%u raids=%u "
      "attachments=%zu items=%zu\n",
      prof->stash_credits, prof->raids_extracted,
      prof->unlocked_attachments.size(), prof->stash_items.size());
}

// ---------------------------------------------------------------------------
// Test 4: Binary Match Replay & Killcam Extraction
// ---------------------------------------------------------------------------
void test4MatchReplayAndKillcam() {
  MatchReplayRecorder recorder;
  recorder.setMaxFrames(120u);

  for (Tick tick = 1u; tick <= 90u; ++tick) {
    WorldSnapshotPacket snap{};
    snap.server_tick = tick;
    snap.server_time_s = static_cast<double>(tick) * kFixedDt;
    snap.last_processed_input_seq = tick;

    ReplicatedEntityState e1{};
    e1.entity_id = 7u;
    e1.position = Vec3{-40.0 + static_cast<double>(tick) * 0.5, 0.0,
                       static_cast<double>(tick % 10) * 0.25};
    e1.velocity = Vec3{0.5, 0.0, 0.0};
    e1.yaw_rad = 0.25f;
    e1.health = 100.0f;
    e1.armor = 50.0f;
    e1.alive = true;
    e1.team_id = 0u;
    e1.ammo_in_mag = static_cast<std::uint16_t>(30u - (tick % 15u));
    snap.entities.push_back(e1);

    ReplicatedEntityState e2{};
    e2.entity_id = 8u;
    e2.position = Vec3{10.0 - static_cast<double>(tick) * 0.25, 0.0, 3.0};
    e2.velocity = Vec3{-0.25, 0.0, 0.0};
    e2.yaw_rad = -0.5f;
    e2.health = 100.0f;
    e2.armor = 0.0f;
    e2.alive = true;
    e2.team_id = 1u;
    e2.ammo_in_mag = 24u;
    snap.entities.push_back(e2);

    ServerCombatEventsPacket events{};
    events.server_tick = tick;
    if (tick % 10u == 0u) {
      ShotFiredNetEvent shot{};
      shot.shooter_id = 7u;
      shot.weapon_id = 1u;
      shot.muzzle_pos = e1.position + Vec3{0.0, 1.62, 0.0};
      shot.dir = Vec3{1.0, 0.0, 0.0};
      events.shots.push_back(shot);
    }
    if (tick == 80u) {
      combat::ProjectileImpactEvent imp{};
      imp.projectile_id = 501u;
      imp.owner_id = 7u;
      imp.hit_entity_id = 8u;
      imp.point = e2.position + Vec3{0.0, 1.3, 0.0};
      imp.normal = Vec3{-1.0, 0.0, 0.0};
      imp.impact_speed_mps = 450.0;
      imp.damage = 64.0;
      imp.hit_character = true;
      events.impacts.push_back(imp);
    }

    recorder.recordFrame(snap, events);
  }

  assert(recorder.frameCount() == 90u);
  const std::vector<std::uint8_t> blob = recorder.serialize();
  assert(!blob.empty());

  MatchReplayPlayer player;
  assert(player.deserialize(blob.data(), blob.size()));
  assert(player.frameCount() == 90u);
  assert(player.frameAt(0) != nullptr);
  assert(player.frameAt(0)->tick == 1u);
  assert(player.frameAt(89) != nullptr);
  assert(player.frameAt(89)->tick == 90u);
  assert(player.frameAt(90) == nullptr);

  const ReplayFrame* f45 = player.findByTick(45u);
  assert(f45 != nullptr);
  assert(f45->tick == 45u);
  assert(f45->snapshot.entities.size() == 2u);
  const double expected_x = -40.0 + 45.0 * 0.5;
  assert(std::abs(f45->snapshot.entities[0].position.x - expected_x) < 0.01);
  assert(f45->combat_events.server_tick == 45u);
  assert(f45->combat_events.shots.empty());
  assert(player.findByTick(999u) == nullptr);

  const ReplayFrame* f80 = player.findByTick(80u);
  assert(f80 != nullptr);
  assert(f80->combat_events.shots.size() == 1u);
  assert(f80->combat_events.impacts.size() == 1u);
  assert(f80->combat_events.impacts[0].hit_entity_id == 8u);

  const std::vector<ReplayFrame> killcam = player.extractKillcamWindow(80u, 30u);
  assert(killcam.size() == 30u);
  assert(killcam.front().tick == 51u);
  assert(killcam.back().tick == 80u);
  for (std::size_t i = 0u; i < killcam.size(); ++i) {
    assert(killcam[i].tick == 51u + static_cast<Tick>(i));
  }
  assert(killcam.back().combat_events.impacts.size() == 1u);

  const std::string replay_path = "/tmp/sh_test_replay.bin";
  std::string why;
  assert(recorder.saveToFile(replay_path, &why));
  MatchReplayPlayer file_player;
  assert(file_player.loadFromFile(replay_path, &why));
  assert(file_player.frameCount() == 90u);
  (void)std::remove(replay_path.c_str());

  std::printf(
      "[mmo_ws_2d_stash_replay_test] Test 4 passed: frames=%zu bytes=%zu "
      "killcam=(%u..%u count=%zu)\n",
      player.frameCount(), blob.size(), killcam.front().tick,
      killcam.back().tick, killcam.size());
}

}  // namespace

int main() {
  test1WsClientCrossCellMigration();
  test2Grid2DRebalance();
  test3PersistentStashRoundTrip();
  test4MatchReplayAndKillcam();
  std::printf("mmo_ws_2d_stash_replay_test: ALL PASSED\n");
  return 0;
}
