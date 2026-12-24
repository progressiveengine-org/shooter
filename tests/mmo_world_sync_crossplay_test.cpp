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
#include "net/mmo_cluster_net.hpp"
#include "net/net_protocol.hpp"
#include "net/ws_bridge.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/native/native.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::net;

bool remoteContains(const std::vector<ReplicatedEntityState>& remotes,
                    EntityId id) {
  for (const auto& e : remotes) {
    if (e.entity_id == id) {
      return true;
    }
  }
  return false;
}

bool cellHasEvent(const CellAppNode& cell,
                  WorldSyncEventKind kind,
                  std::uint32_t target_id) {
  for (const auto& ev : cell.replicatedWorldEvents()) {
    if (ev.kind == kind && ev.target_id == target_id) {
      return true;
    }
  }
  return false;
}

bool packetsContainEvent(const std::vector<ServerWorldEventsPacket>& pkts,
                         WorldSyncEventKind kind,
                         std::uint32_t target_id,
                         const WorldSyncEvent** out_ev = nullptr) {
  for (const auto& pkt : pkts) {
    for (const auto& ev : pkt.events) {
      if (ev.kind == kind && ev.target_id == target_id) {
        if (out_ev != nullptr) {
          *out_ev = &ev;
        }
        return true;
      }
    }
  }
  return false;
}

void appendWorldEvents(std::vector<ServerWorldEventsPacket>& dst,
                       std::vector<ServerWorldEventsPacket>&& src) {
  for (auto& pkt : src) {
    dst.push_back(std::move(pkt));
  }
}

// ---------------------------------------------------------------------------
// Test 1 & 2: Live Crossplay World-State Synchronization over BaseAppRouter
//             with 2 Cells, native UdpShooterClient, and WsShooterClient.
// ---------------------------------------------------------------------------
void testLiveCrossplayWorldSync() {
  spatial::Bvh3D empty_bvh;
  BaseAppRouter router;

  std::uint16_t ws_port = 0u;
  bool started = false;
#if SH_HAS_PROGRESSIVE_ENGINE
  for (std::uint16_t candidate = 29430u; candidate <= 29460u; ++candidate) {
    if (router.start(0u, 0u, true, nullptr, candidate) &&
        router.clientPort() != router.clusterPort()) {
      ws_port = router.wsPort();
      started = true;
      break;
    }
    router.stop();
  }
#else
  started = router.start(0u, 0u, true, nullptr, 0u) &&
            router.clientPort() != router.clusterPort();
#endif
  assert(started);
  assert(router.clientPort() != router.clusterPort());
#if SH_HAS_PROGRESSIVE_ENGINE
  assert(router.isWsRunning());
  assert(router.wsPort() == ws_port);
  assert(ws_port != 0u);
#endif

  const UdpEndpoint router_cluster{0x7F000001u, router.clusterPort()};
  CellAppNode cell0;
  CellAppNode cell1;
  const CellBounds2D c0_bounds{-60.0, 0.0, -60.0, 60.0};
  const CellBounds2D c1_bounds{0.0, 60.0, -60.0, 60.0};

  assert(cell0.start(0u, c0_bounds, 0u, router_cluster, true, nullptr));
  assert(cell1.start(1u, c1_bounds, 0u, router_cluster, true, nullptr));
  cell0.setWorldBvh(&empty_bvh);
  cell1.setWorldBvh(&empty_bvh);

  // Spawn one patrol bot per cell to verify live entity replication.
  const EntityId c0_bot_id = cell0.spawnPatrolBot(
      101u, Vec3{-30.0, 0.0, 0.0}, Vec3{-20.0, 0.0, 0.0}, 2.0, 1u);
  const EntityId c1_bot_id = cell1.spawnPatrolBot(
      201u, Vec3{20.0, 0.0, 0.0}, Vec3{30.0, 0.0, 0.0}, 2.0, 1u);
  assert(c0_bot_id == 101u);
  assert(c1_bot_id == 201u);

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
#if SH_HAS_PROGRESSIVE_ENGINE
    if (fs::plat::native::pump() == 0 && wait_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
      (void)fs::plat::native::pump();
    }
#else
    if (wait_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    }
#endif
  };

  for (int i = 0; i < 12; ++i) {
    pump_core();
  }
  assert(router.cells().size() == 2u);
  assert(cell0.peers().size() == 1u);
  assert(cell1.peers().size() == 1u);

  const UdpEndpoint router_client_ep{0x7F000001u, router.clientPort()};
  UdpShooterClient udp_client;
  assert(udp_client.connect(router_client_ep, 0u, nullptr));

#if SH_HAS_PROGRESSIVE_ENGINE
  WsShooterClient ws_client;
  const std::string ws_url =
      "ws://127.0.0.1:" + std::to_string(router.wsPort());
  assert(ws_client.connect(ws_url, 1u));
#endif

  std::vector<ServerCombatEventsPacket> udp_combat_events;
  std::vector<ServerCombatEventsPacket> ws_combat_events;

  auto poll_clients = [&]() {
    udp_client.poll(now_s, empty_bvh, udp_combat_events);
    udp_combat_events.clear();
#if SH_HAS_PROGRESSIVE_ENGINE
    ws_client.poll(now_s, empty_bvh, ws_combat_events);
    ws_combat_events.clear();
#endif
  };

  auto wait_clients = [&](int max_iters, bool require_ws) -> bool {
    for (int i = 0; i < max_iters; ++i) {
      pump_core();
      pump_native(1);
      poll_clients();
      bool ready = udp_client.isConnected() &&
                   remoteContains(udp_client.predicted().remoteEntities(),
                                  c0_bot_id);
#if SH_HAS_PROGRESSIVE_ENGINE
      if (require_ws) {
        ready = ready && ws_client.isConnected() &&
                remoteContains(ws_client.predicted().remoteEntities(),
                               c0_bot_id);
      }
#else
      (void)require_ws;
#endif
      if (ready) {
        return true;
      }
    }
    return false;
  };

#if SH_HAS_PROGRESSIVE_ENGINE
  assert(wait_clients(240, true));
  assert(udp_client.isConnected());
  assert(ws_client.isConnected());
  assert(udp_client.localEntityId() != kInvalidEntityId);
  assert(ws_client.localEntityId() != kInvalidEntityId);
  assert(router.connectedClientCount() == 2u);
  assert(router.connectedWsClientCount() == 1u);
  assert(remoteContains(udp_client.predicted().remoteEntities(),
                        ws_client.localEntityId()));
  assert(remoteContains(ws_client.predicted().remoteEntities(),
                        udp_client.localEntityId()));
#else
  assert(wait_clients(160, false));
  assert(udp_client.isConnected());
  assert(udp_client.localEntityId() != kInvalidEntityId);
  assert(router.connectedClientCount() == 1u);
#endif

  // -------------------------------------------------------------------------
  // Test 1: Cell-originated world event broadcast across cells & clients.
  // -------------------------------------------------------------------------
  WorldSyncEvent barrel_ev{};
  barrel_ev.kind = WorldSyncEventKind::BarrelDetonated;
  barrel_ev.target_id = 7u;
  barrel_ev.actor_id = c0_bot_id;
  barrel_ev.position = Vec3{-12.5, 0.0, 3.25};
  barrel_ev.team_id = 1u;
  cell0.publishWorldEvent(barrel_ev);

  std::vector<ServerWorldEventsPacket> udp_world_events;
  std::vector<ServerWorldEventsPacket> ws_world_events;

  auto udp_got_barrel = false;
  bool ws_got_barrel = false;
  for (int i = 0; i < 120; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendWorldEvents(udp_world_events, udp_client.takeWorldEvents());
#if SH_HAS_PROGRESSIVE_ENGINE
    appendWorldEvents(ws_world_events, ws_client.takeWorldEvents());
#endif
    if (cellHasEvent(cell1, WorldSyncEventKind::BarrelDetonated, 7u)) {
      if (packetsContainEvent(udp_world_events,
                              WorldSyncEventKind::BarrelDetonated, 7u)) {
        udp_got_barrel = true;
#if SH_HAS_PROGRESSIVE_ENGINE
        if (packetsContainEvent(ws_world_events,
                                WorldSyncEventKind::BarrelDetonated, 7u)) {
          ws_got_barrel = true;
        }
#else
        ws_got_barrel = true;
#endif
      }
    }
    if (udp_got_barrel && ws_got_barrel) {
      break;
    }
  }
  assert(udp_got_barrel);
  assert(ws_got_barrel);
  assert(cellHasEvent(cell1, WorldSyncEventKind::BarrelDetonated, 7u));

  const WorldSyncEvent* udp_barrel = nullptr;
  assert(packetsContainEvent(udp_world_events,
                             WorldSyncEventKind::BarrelDetonated, 7u,
                             &udp_barrel));
  assert(udp_barrel != nullptr);
  assert(udp_barrel->actor_id == c0_bot_id);
  assert(udp_barrel->team_id == 1u);
  assert(std::abs(udp_barrel->position.x - (-12.5)) < 1e-4);
  assert(std::abs(udp_barrel->position.z - 3.25) < 1e-4);

#if SH_HAS_PROGRESSIVE_ENGINE
  const WorldSyncEvent* ws_barrel = nullptr;
  assert(packetsContainEvent(ws_world_events,
                             WorldSyncEventKind::BarrelDetonated, 7u,
                             &ws_barrel));
  assert(ws_barrel != nullptr);
  assert(ws_barrel->actor_id == c0_bot_id);
#endif

  // -------------------------------------------------------------------------
  // Test 2: Client-originated actions (WS -> Cluster -> UDP & Cells,
  //         and UDP -> Cluster -> WS & Cells).
  // -------------------------------------------------------------------------
#if SH_HAS_PROGRESSIVE_ENGINE
  WorldSyncEvent crate_ev{};
  crate_ev.kind = WorldSyncEventKind::CrateSearched;
  crate_ev.target_id = 3u;
  crate_ev.position = Vec3{-4.0, 0.0, 2.0};
  ws_client.sendWorldAction(crate_ev);

  WorldSyncEvent beacon_ev{};
  beacon_ev.kind = WorldSyncEventKind::RallyBeaconDeployed;
  beacon_ev.target_id = 9u;
  beacon_ev.position = Vec3{-5.0, 0.0, 4.0};
  ws_client.sendWorldAction(beacon_ev);

  std::vector<ServerWorldEventsPacket> udp_after_ws;
  std::vector<ServerWorldEventsPacket> ws_after_ws;
  bool saw_crate_cells = false;
  bool saw_beacon_cells = false;
  bool saw_crate_udp = false;
  bool saw_beacon_udp = false;

  for (int i = 0; i < 140; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendWorldEvents(udp_after_ws, udp_client.takeWorldEvents());
#if SH_HAS_PROGRESSIVE_ENGINE
    appendWorldEvents(ws_after_ws, ws_client.takeWorldEvents());
#endif
    saw_crate_cells =
        cellHasEvent(cell0, WorldSyncEventKind::CrateSearched, 3u) &&
        cellHasEvent(cell1, WorldSyncEventKind::CrateSearched, 3u);
    saw_beacon_cells =
        cellHasEvent(cell0, WorldSyncEventKind::RallyBeaconDeployed, 9u) &&
        cellHasEvent(cell1, WorldSyncEventKind::RallyBeaconDeployed, 9u);
    saw_crate_udp = packetsContainEvent(
        udp_after_ws, WorldSyncEventKind::CrateSearched, 3u);
    saw_beacon_udp = packetsContainEvent(
        udp_after_ws, WorldSyncEventKind::RallyBeaconDeployed, 9u);
    if (saw_crate_cells && saw_beacon_cells && saw_crate_udp &&
        saw_beacon_udp) {
      break;
    }
  }

  assert(saw_crate_cells);
  assert(saw_beacon_cells);
  assert(saw_crate_udp);
  assert(saw_beacon_udp);

  const WorldSyncEvent* udp_crate = nullptr;
  const WorldSyncEvent* udp_beacon = nullptr;
  assert(packetsContainEvent(udp_after_ws, WorldSyncEventKind::CrateSearched,
                             3u, &udp_crate));
  assert(packetsContainEvent(udp_after_ws,
                             WorldSyncEventKind::RallyBeaconDeployed, 9u,
                             &udp_beacon));
  assert(udp_crate != nullptr);
  assert(udp_beacon != nullptr);
  assert(udp_crate->actor_id == ws_client.localEntityId());
  assert(udp_crate->team_id == 1u);
  assert(udp_beacon->actor_id == ws_client.localEntityId());
  assert(udp_beacon->team_id == 1u);
  assert(std::abs(udp_beacon->position.x - (-5.0)) < 1e-4);
  assert(std::abs(udp_beacon->position.y - 0.0) < 1e-4);
  assert(std::abs(udp_beacon->position.z - 4.0) < 1e-4);
#endif

  // Also verify native UDP client action replicates to cells and WS client.
  WorldSyncEvent respawn_ev{};
  respawn_ev.kind = WorldSyncEventKind::RespawnRequested;
  respawn_ev.target_id = 11u;
  respawn_ev.position = Vec3{-6.0, 0.0, -2.0};
  udp_client.sendWorldAction(respawn_ev);

  std::vector<ServerWorldEventsPacket> udp_after_udp_action;
  std::vector<ServerWorldEventsPacket> ws_after_udp_action;
  bool udp_action_synced = false;
  for (int i = 0; i < 120; ++i) {
    pump_core();
    pump_native(1);
    poll_clients();
    appendWorldEvents(udp_after_udp_action, udp_client.takeWorldEvents());
#if SH_HAS_PROGRESSIVE_ENGINE
    appendWorldEvents(ws_after_udp_action, ws_client.takeWorldEvents());
#endif
    const bool cells_ok =
        cellHasEvent(cell0, WorldSyncEventKind::RespawnRequested, 11u) &&
        cellHasEvent(cell1, WorldSyncEventKind::RespawnRequested, 11u);
    const bool udp_ok = packetsContainEvent(
        udp_after_udp_action, WorldSyncEventKind::RespawnRequested, 11u);
#if SH_HAS_PROGRESSIVE_ENGINE
    const bool ws_ok = packetsContainEvent(
        ws_after_udp_action, WorldSyncEventKind::RespawnRequested, 11u);
#else
    const bool ws_ok = true;
#endif
    if (cells_ok && udp_ok && ws_ok) {
      udp_action_synced = true;
      break;
    }
  }
  assert(udp_action_synced);

  std::printf(
      "[mmo_world_sync_crossplay_test] Live crossplay sync passed: "
      "cells=%zu ws_port=%u replicated=%llu\n",
      router.cells().size(), static_cast<unsigned int>(router.wsPort()),
      static_cast<unsigned long long>(router.metrics().world_events_replicated));

#if SH_HAS_PROGRESSIVE_ENGINE
  ws_client.disconnect();
#endif
  udp_client.disconnect();
  cell0.stop();
  cell1.stop();
  router.stop();
}

// ---------------------------------------------------------------------------
// Test 3: Protocol Roundtrip and Malformed Buffer Guard
// ---------------------------------------------------------------------------
void testWorldEventsProtocolRoundtrip() {
  ServerWorldEventsPacket pkt{};
  pkt.server_tick = 123456u;

  WorldSyncEvent e1{};
  e1.kind = WorldSyncEventKind::CrateSearched;
  e1.target_id = 3u;
  e1.actor_id = 0x1122334455667788ULL;
  e1.position = Vec3{-5.25, 0.5, 4.75};
  e1.team_id = 2u;
  pkt.events.push_back(e1);

  WorldSyncEvent e2{};
  e2.kind = WorldSyncEventKind::BarrelDetonated;
  e2.target_id = 7u;
  e2.actor_id = 42u;
  e2.position = Vec3{12.5, 1.0, -8.25};
  e2.team_id = 1u;
  pkt.events.push_back(e2);

  WorldSyncEvent e3{};
  e3.kind = WorldSyncEventKind::RallyBeaconDeployed;
  e3.target_id = 9u;
  e3.actor_id = 999999u;
  e3.position = Vec3{-5.0, 0.0, 4.0};
  e3.team_id = 0u;
  pkt.events.push_back(e3);

  WorldSyncEvent e4{};
  e4.kind = WorldSyncEventKind::RespawnRequested;
  e4.target_id = 11u;
  e4.actor_id = 1001u;
  e4.position = Vec3{0.0, 2.5, -3.5};
  e4.team_id = 3u;
  pkt.events.push_back(e4);

  BitWriter writer;
  encodeWorldEvents(pkt, writer);
  assert(!writer.bytes().empty());

  BitReader reader(writer.bytes());
  ServerWorldEventsPacket decoded{};
  assert(decodeWorldEvents(reader, decoded));
  assert(!reader.overflow());
  assert(decoded.server_tick == pkt.server_tick);
  assert(decoded.events.size() == pkt.events.size());
  for (std::size_t i = 0; i < pkt.events.size(); ++i) {
    assert(decoded.events[i].kind == pkt.events[i].kind);
    assert(decoded.events[i].target_id == pkt.events[i].target_id);
    assert(decoded.events[i].actor_id == pkt.events[i].actor_id);
    assert(decoded.events[i].team_id == pkt.events[i].team_id);
    assert(std::abs(decoded.events[i].position.x - pkt.events[i].position.x) <
           1e-4);
    assert(std::abs(decoded.events[i].position.y - pkt.events[i].position.y) <
           1e-4);
    assert(std::abs(decoded.events[i].position.z - pkt.events[i].position.z) <
           1e-4);
  }

  // Truncated buffer must fail cleanly.
  {
    const std::vector<std::uint8_t> truncated(writer.bytes().begin(),
                                              writer.bytes().end() - 5);
    BitReader bad(truncated);
    ServerWorldEventsPacket out{};
    assert(!decodeWorldEvents(bad, out));
  }

  // Empty buffer must fail cleanly.
  {
    std::uint8_t empty_byte = 0u;
    BitReader bad(&empty_byte, 0u);
    ServerWorldEventsPacket out{};
    assert(!decodeWorldEvents(bad, out));
  }

  // Count > 64 must fail cleanly.
  {
    BitWriter abuse;
    abuse.writeU32(1u);
    abuse.writeU16(65u);
    BitReader bad(abuse.bytes());
    ServerWorldEventsPacket out{};
    assert(!decodeWorldEvents(bad, out));
  }

  // Invalid event kind (0, 16, and 255) must fail cleanly.
  for (std::uint8_t bad_kind : {std::uint8_t{0u}, std::uint8_t{16u},
                                std::uint8_t{255u}}) {
    BitWriter abuse;
    abuse.writeU32(1u);
    abuse.writeU16(1u);
    abuse.writeU8(bad_kind);
    abuse.writeU32(1u);
    abuse.writeU64(1u);
    abuse.writeU32(0u);
    abuse.writeU32(0u);
    abuse.writeU32(0u);
    abuse.writeU8(0u);
    BitReader bad(abuse.bytes());
    ServerWorldEventsPacket out{};
    assert(!decodeWorldEvents(bad, out));
  }

  // Verify packet header accepts ServerWorldEvents and ClientWorldAction.
  {
    BitWriter hdr_w;
    const PacketHeader h_world{
        .magic = kPacketMagic,
        .version = kProtocolVersion,
        .type = PacketType::ServerWorldEvents,
        .client_id = 5u,
    };
    writePacketHeader(h_world, hdr_w);
    BitReader hdr_r(hdr_w.bytes());
    PacketHeader parsed{};
    assert(readPacketHeader(hdr_r, parsed));
    assert(parsed.type == PacketType::ServerWorldEvents);
    assert(parsed.client_id == 5u);
  }
  {
    BitWriter hdr_w;
    const PacketHeader h_action{
        .magic = kPacketMagic,
        .version = kProtocolVersion,
        .type = PacketType::ClientWorldAction,
        .client_id = 7u,
    };
    writePacketHeader(h_action, hdr_w);
    BitReader hdr_r(hdr_w.bytes());
    PacketHeader parsed{};
    assert(readPacketHeader(hdr_r, parsed));
    assert(parsed.type == PacketType::ClientWorldAction);
    assert(parsed.client_id == 7u);
  }

  std::printf(
      "[mmo_world_sync_crossplay_test] Protocol roundtrip and corrupt guard "
      "passed: events=%zu bytes=%zu\n",
      decoded.events.size(), writer.bytes().size());
}

}  // namespace

int main() {
  testWorldEventsProtocolRoundtrip();
  testLiveCrossplayWorldSync();
  std::printf("mmo_world_sync_crossplay_test: ALL PASSED\n");
  return 0;
}
