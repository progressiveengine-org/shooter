// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/bitstream.hpp"
#include "net/dedicated_server.hpp"
#include "net/net_protocol.hpp"
#include "net/sim_loopback.hpp"
#include "net/udp_transport.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::net;

void testLiveTwoClientUdpMatch() {
  spatial::Bvh3D arena_bvh;
  (void)buildMultiStoryRangeArena(arena_bvh, nullptr);

  DedicatedShooterServer server;
  DedicatedServerConfig cfg{};
  cfg.port = 0u;
  cfg.loopback_only = true;
  cfg.tick_hz = kDefaultTickHz;
  cfg.aoi_radius_m = 120.0;
  cfg.lag_comp_enabled = true;

  std::string why;
  assert(server.start(cfg, &arena_bvh, &why));
  assert(server.isRunning());
  assert(server.boundPort() != 0u);

  const UdpEndpoint ep{0x7F000001u, server.boundPort()};
  UdpShooterClient client_a;
  UdpShooterClient client_b;
  assert(client_a.connect(ep, 0u, &why));
  assert(client_b.connect(ep, 1u, &why));

  double now_s = 0.0;
  std::vector<ServerCombatEventsPacket> events_a;
  std::vector<ServerCombatEventsPacket> events_b;

  // Handshake loop until both clients receive ServerWelcome over UDP.
  for (int i = 0; i < 100 && (!client_a.isConnected() || !client_b.isConnected());
       ++i) {
    server.pollNetwork(now_s);
    client_a.poll(now_s, arena_bvh, events_a);
    client_b.poll(now_s, arena_bvh, events_b);
    now_s += 0.016;
  }

  assert(client_a.isConnected());
  assert(client_b.isConnected());
  assert(client_a.localEntityId() != kInvalidEntityId);
  assert(client_b.localEntityId() != kInvalidEntityId);
  assert(client_a.localEntityId() != client_b.localEntityId());
  assert(server.stats().connected_clients == 2u);

  auto step_tick = [&](bool send_a, const InputCmd& cmd_a,
                       bool send_b, const InputCmd& cmd_b) {
    if (send_a) {
      (void)client_a.sendInputTick(cmd_a, arena_bvh, kFixedDt, now_s);
    }
    if (send_b) {
      (void)client_b.sendInputTick(cmd_b, arena_bvh, kFixedDt, now_s);
    }
    server.pollNetwork(now_s);
    server.stepAndBroadcast(now_s);
    client_a.poll(now_s, arena_bvh, events_a);
    client_b.poll(now_s, arena_bvh, events_b);
    now_s += kFixedDt;
  };

  // Phase 1: Move B directly in front of A over real UDP ClientInput packets.
  // Client A spawns at x = -6.0, z = 14.0; B spawns 1.5 m to the right (+x).
  const auto* slot_a0 = server.world().findPlayer(client_a.localEntityId());
  const auto* slot_b0 = server.world().findPlayer(client_b.localEntityId());
  assert(slot_a0 != nullptr && slot_b0 != nullptr);
  const double target_x = slot_a0->character.position.x;
  const double dx_to_align = target_x - slot_b0->character.position.x;

  InputCmd idle{};
  InputCmd move_b{};
  move_b.move_right = (dx_to_align >= 0.0) ? 1.0f : -1.0f;
  const int align_ticks = std::max(
      1, static_cast<int>(std::ceil(std::abs(dx_to_align) / (4.5 * kFixedDt))));
  for (int t = 0; t < align_ticks + 4; ++t) {
    const InputCmd b_cmd = (t < align_ticks) ? move_b : idle;
    step_tick(true, idle, true, b_cmd);
  }

  // Move B forward (-Z) so B stands clearly in front of A.
  InputCmd forward_b{};
  forward_b.move_forward = 1.0f;
  for (int t = 0; t < 24; ++t) {
    step_tick(true, idle, true, forward_b);
  }
  // Settle B to a stop.
  for (int t = 0; t < 4; ++t) {
    step_tick(true, idle, true, idle);
  }

  const auto* slot_a = server.world().findPlayer(client_a.localEntityId());
  const auto* slot_b = server.world().findPlayer(client_b.localEntityId());
  assert(slot_a != nullptr && slot_b != nullptr);
  assert(std::abs(slot_a->character.position.x - slot_b->character.position.x) <
         0.15);
  assert(slot_b->character.position.z < slot_a->character.position.z - 1.0);

  // Aim A directly at B's upper torso and fire over UDP ClientInput packets.
  const DefaultCharacterProxy proxy{};
  const Vec3 eye = proxy.eyePosition(slot_a->character);
  const Vec3 b_torso{
      slot_b->character.position.x,
      slot_b->character.position.y + 1.32,
      slot_b->character.position.z,
  };
  const Vec3 aim_vec = b_torso - eye;
  const double horiz = std::hypot(aim_vec.x, aim_vec.z);
  const float aim_yaw =
      static_cast<float>(std::atan2(-aim_vec.x, -aim_vec.z));
  const float aim_pitch = static_cast<float>(std::atan2(aim_vec.y, horiz));

  InputCmd fire_cmd{};
  fire_cmd.yaw_rad = aim_yaw;
  fire_cmd.pitch_rad = aim_pitch;
  fire_cmd.buttons = InputButton::kFire | InputButton::kAds;

  bool saw_combat_events = false;
  bool saw_character_hit = false;
  bool saw_b_damage_in_snapshot = false;

  for (int t = 0; t < 45; ++t) {
    const InputCmd a_cmd = (t < 12) ? fire_cmd : idle;
    step_tick(true, a_cmd, true, idle);

    for (const auto& ev : events_a) {
      if (!ev.shots.empty() || !ev.impacts.empty()) {
        saw_combat_events = true;
      }
      for (const auto& imp : ev.impacts) {
        if (imp.hit_character &&
            imp.hit_entity_id == client_b.localEntityId() && imp.damage > 0.0) {
          saw_character_hit = true;
        }
      }
    }
    for (const auto& ev : events_b) {
      if (!ev.shots.empty() || !ev.impacts.empty()) {
        saw_combat_events = true;
      }
      for (const auto& imp : ev.impacts) {
        if (imp.hit_character &&
            imp.hit_entity_id == client_b.localEntityId() && imp.damage > 0.0) {
          saw_character_hit = true;
        }
      }
    }

    // Verify B's replicated health reflects damage on client snapshots.
    for (const auto& ent : client_a.predicted().remoteEntities()) {
      if (ent.entity_id == client_b.localEntityId() && ent.health < 99.5f) {
        saw_b_damage_in_snapshot = true;
      }
    }

    events_a.clear();
    events_b.clear();
  }

  const auto* b_after = server.world().findPlayer(client_b.localEntityId());
  assert(b_after != nullptr);
  assert(b_after->character.health < 100.0f);
  assert(saw_combat_events);
  assert(saw_character_hit);
  assert(saw_b_damage_in_snapshot);
  assert(client_a.bytesReceived() > 0u);
  assert(client_b.bytesReceived() > 0u);
  assert(client_a.predicted().remoteEntities().size() == 1u);
  assert(client_b.predicted().remoteEntities().size() == 1u);

  // Verify delta snapshot encoding is strictly smaller than full snapshot.
  const WorldSnapshotPacket snap_prev =
      server.world().buildSnapshotFor(client_a.localEntityId());
  step_tick(true, idle, true, idle);
  const WorldSnapshotPacket snap_curr =
      server.world().buildSnapshotFor(client_a.localEntityId());

  BitWriter full_writer;
  encodeDeltaSnapshot(snap_curr, nullptr, full_writer);
  BitWriter delta_writer;
  encodeDeltaSnapshot(snap_curr, &snap_prev, delta_writer);
  const std::size_t full_bytes = full_writer.byteLength();
  const std::size_t delta_bytes = delta_writer.byteLength();

  std::printf(
      "[udp_server_test] match: hp_b=%.2f full_bytes=%zu delta_bytes=%zu "
      "rx_a=%llu rx_b=%llu\n",
      b_after->character.health,
      full_bytes,
      delta_bytes,
      static_cast<unsigned long long>(client_a.bytesReceived()),
      static_cast<unsigned long long>(client_b.bytesReceived()));
  assert(delta_bytes < full_bytes);

  // Verify Ping/Pong RTT measurement over real UDP.
  client_a.sendPing(now_s);
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
  server.pollNetwork(now_s);
  client_a.poll(now_s, arena_bvh, events_a);
  assert(std::isfinite(client_a.measuredRttMs()));
  assert(client_a.measuredRttMs() >= 0.0);
  assert(client_a.measuredRttMs() < 1000.0);
  std::printf("[udp_server_test] rtt_ms=%.3f\n", client_a.measuredRttMs());

  // Clean disconnect removes client from the authoritative world.
  const EntityId player_a_id = client_a.localEntityId();
  client_a.disconnect();
  server.pollNetwork(now_s);
  assert(server.stats().connected_clients == 1u);
  assert(server.world().findPlayer(player_a_id) == nullptr);

  client_b.disconnect();
  server.stop();
}

void testMmo200EntityStressBenchmark() {
  spatial::Bvh3D arena_bvh;
  (void)buildMultiStoryRangeArena(arena_bvh, nullptr);

  AuthoritativeCellWorld world;
  world.setWorldBvh(&arena_bvh);
  world.setAoiRadiusMeters(45.0);
  world.setLagCompensationEnabled(true);

  const EntityId player_id = world.spawnPlayer({0.0, 0.0, 14.0}, 0u);

  constexpr int kBotCount = 200;
  for (int i = 0; i < kBotCount; ++i) {
    const int col = i % 20;
    const int row = i / 20;
    const double base_x = -100.0 + static_cast<double>(col) * 10.5;
    const double base_z = -40.0 + static_cast<double>(row) * 12.0;
    world.spawnPatrolBot({base_x - 1.8, 0.0, base_z},
                         {base_x + 1.8, 0.0, base_z},
                         3.5,
                         1u);
  }

  constexpr int kTicks = 60;
  double total_tick_ms = 0.0;
  double max_tick_ms = 0.0;
  std::size_t aoi_entities = 0u;
  std::size_t full_bytes = 0u;
  std::size_t delta_bytes = 0u;

  WorldSnapshotPacket prev_snap{};
  bool has_prev = false;

  for (int tick = 0; tick < kTicks; ++tick) {
    InputCmd cmd{};
    cmd.tick = world.currentTick();
    cmd.sequence = static_cast<std::uint32_t>(tick + 1);
    cmd.yaw_rad = 0.0f;
    cmd.pitch_rad = 0.0f;
    cmd.buttons = InputButton::kFire | InputButton::kAds;
    world.submitInput(player_id, cmd);

    const auto t0 = std::chrono::steady_clock::now();
    world.stepTick();
    const WorldSnapshotPacket snap = world.buildSnapshotFor(player_id);

    BitWriter delta_writer;
    if (has_prev) {
      encodeDeltaSnapshot(snap, &prev_snap, delta_writer);
    } else {
      encodeDeltaSnapshot(snap, nullptr, delta_writer);
    }
    BitWriter full_writer;
    encodeDeltaSnapshot(snap, nullptr, full_writer);
    const auto t1 = std::chrono::steady_clock::now();

    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    total_tick_ms += ms;
    max_tick_ms = std::max(max_tick_ms, ms);
    aoi_entities = snap.entities.size();
    full_bytes = full_writer.byteLength();
    delta_bytes = delta_writer.byteLength();
    prev_snap = snap;
    has_prev = true;
  }

  const double avg_tick_ms = total_tick_ms / static_cast<double>(kTicks);
  std::printf(
      "[mmo_stress] ticks=%d total_entities=%d entities_in_aoi=%zu "
      "avg_tick=%.3fms max_tick=%.3fms full_bytes=%zu delta_bytes=%zu\n",
      kTicks,
      kBotCount + 1,
      aoi_entities,
      avg_tick_ms,
      max_tick_ms,
      full_bytes,
      delta_bytes);

  assert(avg_tick_ms < 16.6);
  assert(aoi_entities > 1u);
  assert(aoi_entities < static_cast<std::size_t>(kBotCount + 1));
  assert(delta_bytes < full_bytes);
}

}  // namespace

int main() {
  testLiveTwoClientUdpMatch();
  testMmo200EntityStressBenchmark();
  std::printf("net_udp_server_test: ALL PASSED\n");
  return 0;
}
