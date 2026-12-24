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
#include "net/dedicated_server.hpp"
#include "net/sim_loopback.hpp"
#include "net/ws_bridge.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/native/native.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::net;

void testCrossTransportMatchUdpAndWebSocket() {
#if !SH_HAS_PROGRESSIVE_ENGINE
  std::printf(
      "[ws_bridge_crossplay_test] SKIPPED: SH_HAS_PROGRESSIVE_ENGINE=0\n");
#else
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

  WsServerBridge ws_bridge;
  assert(ws_bridge.start(0u, true, &why));
  assert(ws_bridge.isRunning());
  assert(ws_bridge.boundPort() != 0u);

  // Connect native UDP client and cross-platform binary WebSocket client
  // to the exact same live AuthoritativeCellWorld.
  const UdpEndpoint udp_ep{0x7F000001u, server.boundPort()};
  UdpShooterClient udp_client;
  WsShooterClient ws_client;
  assert(udp_client.connect(udp_ep, 0u, &why));

  const std::string ws_url =
      "ws://127.0.0.1:" + std::to_string(ws_bridge.boundPort());
  assert(ws_client.connect(ws_url, 1u));

  auto pump_native = [](int wait_ms) {
    if (fs::plat::native::pump() == 0 && wait_ms > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
      (void)fs::plat::native::pump();
    }
  };

  double now_s = 0.0;
  std::vector<ServerCombatEventsPacket> udp_events;
  std::vector<ServerCombatEventsPacket> ws_events;

  // 1) Handshake loop until both UDP and WebSocket clients are welcomed.
  for (int i = 0; i < 300 && (!udp_client.isConnected() || !ws_client.isConnected());
       ++i) {
    server.pollNetwork(now_s);
    ws_bridge.poll(now_s, server.world());
    server.stepAndBroadcast(now_s);
    ws_bridge.broadcastTick(now_s, server.world());

    pump_native(1);
    udp_client.poll(now_s, arena_bvh, udp_events);
    ws_client.poll(now_s, arena_bvh, ws_events);
    now_s += kFixedDt;
  }

  assert(udp_client.isConnected());
  assert(ws_client.isConnected());
  assert(udp_client.isSocketOpen());
  assert(ws_client.isSocketOpen());
  assert(udp_client.localEntityId() != kInvalidEntityId);
  assert(ws_client.localEntityId() != kInvalidEntityId);
  assert(udp_client.localEntityId() != ws_client.localEntityId());
  assert(server.stats().connected_clients == 1u);
  assert(ws_bridge.connectedClientCount() == 1u);

  // Confirm both entities exist in the single authoritative world.
  const auto* slot_udp0 = server.world().findPlayer(udp_client.localEntityId());
  const auto* slot_ws0 = server.world().findPlayer(ws_client.localEntityId());
  assert(slot_udp0 != nullptr);
  assert(slot_ws0 != nullptr);

  auto step_tick = [&](const InputCmd& udp_cmd, const InputCmd& ws_cmd) {
    (void)udp_client.sendInputTick(udp_cmd, arena_bvh, kFixedDt, now_s);
    (void)ws_client.sendInputTick(ws_cmd, arena_bvh, kFixedDt, now_s);

    server.pollNetwork(now_s);
    ws_bridge.poll(now_s, server.world());
    server.stepAndBroadcast(now_s);
    ws_bridge.broadcastTick(now_s, server.world());

    pump_native(1);
    udp_client.poll(now_s, arena_bvh, udp_events);
    ws_client.poll(now_s, arena_bvh, ws_events);
    now_s += kFixedDt;
  };

  const InputCmd idle{};
  for (int t = 0; t < 4; ++t) {
    step_tick(idle, idle);
  }

  // 2) Verify mutual visibility across transports in remoteEntities().
  auto has_remote = [](const PredictedClient& pred, EntityId id) {
    for (const auto& ent : pred.remoteEntities()) {
      if (ent.entity_id == id) {
        return true;
      }
    }
    return false;
  };
  assert(has_remote(udp_client.predicted(), ws_client.localEntityId()));
  assert(has_remote(ws_client.predicted(), udp_client.localEntityId()));

  // 3) Align ws_client in front of udp_client so udp_client has clear line of sight.
  const auto* slot_u = server.world().findPlayer(udp_client.localEntityId());
  const auto* slot_w = server.world().findPlayer(ws_client.localEntityId());
  assert(slot_u != nullptr && slot_w != nullptr);

  // First shift both to a clear lane at x = -9.5 (away from center cover) using
  // closed-loop steering so async WS socket delivery jitter never causes drift.
  const double target_x = -9.5;
  for (int t = 0; t < 240; ++t) {
    const auto* su = server.world().findPlayer(udp_client.localEntityId());
    const auto* sw = server.world().findPlayer(ws_client.localEntityId());
    assert(su != nullptr && sw != nullptr);
    const double u_err = target_x - su->character.position.x;
    const double w_err = target_x - sw->character.position.x;
    if (std::abs(u_err) < 0.08 && std::abs(w_err) < 0.08) {
      break;
    }
    InputCmd u_cmd{};
    if (std::abs(u_err) >= 0.08) {
      u_cmd.move_right = (u_err > 0.0) ? 1.0f : -1.0f;
    }
    InputCmd w_cmd{};
    if (std::abs(w_err) >= 0.08) {
      w_cmd.move_right = (w_err > 0.0) ? 1.0f : -1.0f;
    }
    step_tick(u_cmd, w_cmd);
  }
  for (int t = 0; t < 4; ++t) {
    step_tick(idle, idle);
  }

  // Move ws_client forward (-Z) until it stands cleanly in front of udp_client.
  InputCmd forward_cmd{};
  forward_cmd.move_forward = 1.0f;
  for (int t = 0; t < 120; ++t) {
    const auto* su = server.world().findPlayer(udp_client.localEntityId());
    const auto* sw = server.world().findPlayer(ws_client.localEntityId());
    assert(su != nullptr && sw != nullptr);
    if (sw->character.position.z < su->character.position.z - 2.2) {
      break;
    }
    step_tick(idle, forward_cmd);
  }
  for (int t = 0; t < 4; ++t) {
    step_tick(idle, idle);
  }

  const auto* slot_u_aim = server.world().findPlayer(udp_client.localEntityId());
  const auto* slot_w_tgt = server.world().findPlayer(ws_client.localEntityId());
  assert(slot_u_aim != nullptr && slot_w_tgt != nullptr);
  assert(std::abs(slot_u_aim->character.position.x - slot_w_tgt->character.position.x) <
         0.35);
  assert(slot_w_tgt->character.position.z <
         slot_u_aim->character.position.z - 1.5);

  // 4) Have udp_client aim at ws_client and fire.
  //    Verify ws_client takes damage AND receives ServerCombatEvents over binary WebSocket.
  const DefaultCharacterProxy proxy{};
  const Vec3 eye = proxy.eyePosition(slot_u_aim->character);
  const Vec3 target_torso{
      slot_w_tgt->character.position.x,
      slot_w_tgt->character.position.y + 1.32,
      slot_w_tgt->character.position.z,
  };
  const Vec3 aim_vec = target_torso - eye;
  const double horiz = std::hypot(aim_vec.x, aim_vec.z);
  const float aim_yaw =
      static_cast<float>(std::atan2(-aim_vec.x, -aim_vec.z));
  const float aim_pitch = static_cast<float>(std::atan2(aim_vec.y, horiz));

  InputCmd fire_cmd{};
  fire_cmd.yaw_rad = aim_yaw;
  fire_cmd.pitch_rad = aim_pitch;
  fire_cmd.buttons = InputButton::kFire | InputButton::kAds;

  bool ws_saw_combat_events = false;
  bool ws_saw_character_hit = false;
  bool ws_saw_self_damage_in_snapshot = false;

  for (int t = 0; t < 45; ++t) {
    const InputCmd u_cmd = (t < 12) ? fire_cmd : idle;
    step_tick(u_cmd, idle);

    for (const auto& ev : ws_events) {
      if (!ev.shots.empty() || !ev.impacts.empty()) {
        ws_saw_combat_events = true;
      }
      for (const auto& imp : ev.impacts) {
        if (imp.hit_character &&
            imp.hit_entity_id == ws_client.localEntityId() &&
            imp.damage > 0.0) {
          ws_saw_character_hit = true;
        }
      }
    }
    if (ws_client.predicted().localPredictedState().health < 99.5f) {
      ws_saw_self_damage_in_snapshot = true;
    }

    ws_events.clear();
    udp_events.clear();
  }

  const auto* ws_after = server.world().findPlayer(ws_client.localEntityId());
  assert(ws_after != nullptr);
  assert(ws_after->character.health < 100.0f);
  assert(ws_saw_combat_events);
  assert(ws_saw_character_hit);
  assert(ws_saw_self_damage_in_snapshot);

  // Verify both clients still see each other after the firefight.
  assert(has_remote(udp_client.predicted(), ws_client.localEntityId()));
  assert(has_remote(ws_client.predicted(), udp_client.localEntityId()));

  // 5) Ping/Pong RTT measurement over binary WebSocket.
  ws_client.sendPing(now_s);
  for (int i = 0; i < 100 && ws_client.measuredRttMs() <= 0.0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ws_bridge.poll(now_s, server.world());
    pump_native(2);
    ws_client.poll(now_s, arena_bvh, ws_events);
  }

  assert(std::isfinite(ws_client.measuredRttMs()));
  assert(ws_client.measuredRttMs() > 0.0);
  assert(ws_client.measuredRttMs() < 1000.0);
  assert(ws_client.bytesSent() > 0u);
  assert(ws_client.bytesReceived() > 0u);

  std::printf(
      "[ws_bridge_crossplay_test] match: ws_hp=%.2f ws_rtt_ms=%.3f "
      "ws_tx=%llu ws_rx=%llu udp_rx=%llu\n",
      ws_after->character.health,
      ws_client.measuredRttMs(),
      static_cast<unsigned long long>(ws_client.bytesSent()),
      static_cast<unsigned long long>(ws_client.bytesReceived()),
      static_cast<unsigned long long>(udp_client.bytesReceived()));

  // 6) Clean disconnects remove each client from the shared world.
  const EntityId ws_entity = ws_client.localEntityId();
  ws_client.disconnect();
  for (int i = 0; i < 100 && ws_bridge.connectedClientCount() > 0u; ++i) {
    pump_native(2);
    ws_bridge.poll(now_s, server.world());
  }
  assert(ws_bridge.connectedClientCount() == 0u);
  assert(server.world().findPlayer(ws_entity) == nullptr);

  const EntityId udp_entity = udp_client.localEntityId();
  udp_client.disconnect();
  server.pollNetwork(now_s);
  assert(server.stats().connected_clients == 0u);
  assert(server.world().findPlayer(udp_entity) == nullptr);

  ws_bridge.stop();
  server.stop();
#endif
}

}  // namespace

int main() {
  testCrossTransportMatchUdpAndWebSocket();
  std::printf("ws_bridge_crossplay_test: ALL PASSED\n");
  return 0;
}
