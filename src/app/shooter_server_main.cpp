// SPDX-License-Identifier: AGPL-3.0-only
#include "net/dedicated_server.hpp"
#include "net/ws_bridge.hpp"
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handleStopSignal(int) {
  g_stop_requested = 1;
}

void printUsage() {
  std::printf(
      "Usage: sh_server [--port <N>] [--ws-port <N>] [--no-ws] "
      "[--bots <N>] [--aoi <meters>] [--max-ticks <N>] [--loopback]\n"
      "  --port <N>        UDP listen port (default 27015; 0 for ephemeral)\n"
      "  --ws-port <N>     WebSocket TCP listen port (default 27016 when --port is 27015; 0 disables)\n"
      "  --no-ws           Disable the binary WebSocket bridge\n"
      "  --bots <N>        Number of patrolling bots to spawn (default 3)\n"
      "  --aoi <meters>    Area-of-interest radius in meters (default 120)\n"
      "  --max-ticks <N>   Stop after N ticks (default 0 = run until SIGINT)\n"
      "  --loopback        Bind to 127.0.0.1 only\n");
}

}  // namespace

int main(int argc, char** argv) {
  std::uint16_t port = 27015u;
  std::uint16_t ws_port = 0u;
  bool ws_port_explicit = false;
  bool no_ws = false;
  int bot_count = 3;
  double aoi_radius_m = 120.0;
  std::uint64_t max_ticks = 0u;
  bool loopback_only = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--port" && i + 1 < argc) {
      const long value = std::atol(argv[++i]);
      if (value < 0 || value > 65535) {
        std::fprintf(stderr, "[sh_server] invalid --port value: %s\n", argv[i]);
        return 1;
      }
      port = static_cast<std::uint16_t>(value);
    } else if (arg == "--ws-port" && i + 1 < argc) {
      const long value = std::atol(argv[++i]);
      if (value < 0 || value > 65535) {
        std::fprintf(stderr, "[sh_server] invalid --ws-port value: %s\n",
                     argv[i]);
        return 1;
      }
      ws_port = static_cast<std::uint16_t>(value);
      ws_port_explicit = true;
    } else if (arg == "--no-ws") {
      no_ws = true;
    } else if (arg == "--bots" && i + 1 < argc) {
      const int value = std::atoi(argv[++i]);
      bot_count = std::max(0, value);
    } else if (arg == "--aoi" && i + 1 < argc) {
      const double value = std::strtod(argv[++i], nullptr);
      if (value > 0.0) {
        aoi_radius_m = value;
      }
    } else if (arg == "--max-ticks" && i + 1 < argc) {
      const unsigned long long value =
          std::strtoull(argv[++i], nullptr, 10);
      max_ticks = static_cast<std::uint64_t>(value);
    } else if (arg == "--loopback") {
      loopback_only = true;
    } else if (arg == "--help" || arg == "-h") {
      printUsage();
      return 0;
    } else {
      std::fprintf(stderr, "[sh_server] unknown or incomplete argument: %s\n",
                   arg.c_str());
      printUsage();
      return 1;
    }
  }

  if (no_ws) {
    ws_port = 0u;
  } else if (!ws_port_explicit && port == 27015u) {
    ws_port = 27016u;
  }

  std::signal(SIGINT, handleStopSignal);
  std::signal(SIGTERM, handleStopSignal);

  // Build the multi-story range arena collision BVH without any graphics layer.
  shooter::spatial::Bvh3D arena_bvh;
  const shooter::ArenaGeometrySpec spec =
      shooter::buildMultiStoryRangeArena(arena_bvh, nullptr);
  std::printf(
      "[sh_server] arena ready: bvh_tris=%zu cover_columns=%zu\n",
      spec.bvh_triangle_count,
      spec.cover_column_count);
  std::fflush(stdout);

  shooter::net::DedicatedServerConfig cfg{};
  cfg.port = port;
  cfg.loopback_only = loopback_only;
  cfg.tick_hz = shooter::kDefaultTickHz;
  cfg.aoi_radius_m = aoi_radius_m;
  cfg.lag_comp_enabled = true;

  shooter::net::DedicatedShooterServer server;
  std::string why;
  if (!server.start(cfg, &arena_bvh, &why)) {
    std::fprintf(stderr, "[sh_server] failed to bind UDP port %u: %s\n",
                 static_cast<unsigned int>(port), why.c_str());
    return 1;
  }

  std::printf(
      "[sh_server] listening on %s port %u (aoi=%.1fm, bots=%d)\n",
      loopback_only ? "127.0.0.1" : "0.0.0.0",
      static_cast<unsigned int>(server.boundPort()),
      aoi_radius_m,
      bot_count);
  std::fflush(stdout);

  shooter::net::WsServerBridge ws_bridge;
  if (ws_port > 0u) {
    std::string ws_why;
    if (!ws_bridge.start(ws_port, loopback_only, &ws_why)) {
      std::fprintf(stderr,
                   "[sh_server] failed to bind WebSocket port %u: %s\n",
                   static_cast<unsigned int>(ws_port), ws_why.c_str());
      server.stop();
      return 1;
    }
    std::printf(
        "[sh_server] websocket bridge listening on %s port %u\n",
        loopback_only ? "127.0.0.1" : "0.0.0.0",
        static_cast<unsigned int>(ws_bridge.boundPort()));
    std::fflush(stdout);
  }

  // Spawn the standard arena patrol bots plus any extra requested patrol lanes.
  for (int i = 0; i < bot_count; ++i) {
    if (i == 0) {
      server.world().spawnPatrolBot(
          spec.bot_patrol_20m_a, spec.bot_patrol_20m_b, 3.2, 1);
    } else if (i == 1) {
      server.world().spawnPatrolBot(
          spec.bot_patrol_40m_a, spec.bot_patrol_40m_b, 4.0, 1);
    } else if (i == 2) {
      server.world().spawnPatrolBot(
          spec.bot_patrol_65m_a, spec.bot_patrol_65m_b, 4.8, 1);
    } else {
      const int extra = i - 3;
      const int col = extra % 8;
      const int row = extra / 8;
      const double base_x = -14.0 + static_cast<double>(col) * 4.0;
      const double base_z = 8.0 - static_cast<double>(row % 8) * 6.0;
      const shooter::Vec3 patrol_a{base_x - 1.2, 0.0, base_z};
      const shooter::Vec3 patrol_b{base_x + 1.2, 0.0, base_z};
      const double speed_mps = 3.0 + 0.25 * static_cast<double>(extra % 5);
      server.world().spawnPatrolBot(patrol_a, patrol_b, speed_mps, 1);
    }
  }

  using Clock = std::chrono::steady_clock;
  const auto start_tp = Clock::now();
  const auto tick_period = std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(shooter::kFixedDt));
  auto next_tick = start_tp;
  auto last_log_tp = start_tp;

  std::uint64_t total_ticks = 0u;
  double total_tick_ms_sum = 0.0;
  std::uint64_t last_bytes_in = 0u;
  std::uint64_t last_bytes_out = 0u;

  while (g_stop_requested == 0) {
    if (max_ticks > 0u && total_ticks >= max_ticks) {
      break;
    }

    const auto now_tp = Clock::now();
    const double now_s =
        std::chrono::duration<double>(now_tp - start_tp).count();

    server.pollNetwork(now_s);
    if (ws_bridge.isRunning()) {
      ws_bridge.poll(now_s, server.world());
    }
    server.stepAndBroadcast(now_s);
    if (ws_bridge.isRunning()) {
      ws_bridge.broadcastTick(now_s, server.world());
    }

    total_ticks += 1u;
    total_tick_ms_sum += server.stats().last_tick_ms;

    const auto log_now = Clock::now();
    const double log_elapsed_s =
        std::chrono::duration<double>(log_now - last_log_tp).count();
    if (log_elapsed_s >= 2.0) {
      const double dt_s = std::max(1e-6, log_elapsed_s);
      const double avg_tick_ms =
          (total_ticks > 0u)
              ? (total_tick_ms_sum / static_cast<double>(total_ticks))
              : 0.0;
      const double kb_in_s =
          static_cast<double>(server.stats().bytes_in - last_bytes_in) /
          (1024.0 * dt_s);
      const double kb_out_s =
          static_cast<double>(server.stats().bytes_out - last_bytes_out) /
          (1024.0 * dt_s);

      if (ws_bridge.isRunning()) {
        std::printf(
            "[sh_server] clients=%zu ws_clients=%zu ticks=%u "
            "avg_tick=%.3fms max_tick=%.3fms in=%.2fKB/s out=%.2fKB/s\n",
            server.stats().connected_clients,
            ws_bridge.connectedClientCount(),
            static_cast<unsigned int>(server.stats().ticks_run),
            avg_tick_ms,
            server.stats().max_tick_ms,
            kb_in_s,
            kb_out_s);
      } else {
        std::printf(
            "[sh_server] clients=%zu ticks=%u avg_tick=%.3fms "
            "max_tick=%.3fms in=%.2fKB/s out=%.2fKB/s\n",
            server.stats().connected_clients,
            static_cast<unsigned int>(server.stats().ticks_run),
            avg_tick_ms,
            server.stats().max_tick_ms,
            kb_in_s,
            kb_out_s);
      }
      std::fflush(stdout);

      last_log_tp = log_now;
      last_bytes_in = server.stats().bytes_in;
      last_bytes_out = server.stats().bytes_out;
    }

    next_tick += tick_period;
    const auto after_tick = Clock::now();
    if (after_tick < next_tick) {
      std::this_thread::sleep_until(next_tick);
    } else if (after_tick - next_tick > std::chrono::milliseconds(100)) {
      next_tick = after_tick;
    }
  }

  const double avg_tick_ms =
      (total_ticks > 0u)
          ? (total_tick_ms_sum / static_cast<double>(total_ticks))
          : 0.0;
  std::printf(
      "[sh_server] shutdown: ticks=%u clients=%zu avg_tick=%.3fms "
      "max_tick=%.3fms packets_in=%llu packets_out=%llu "
      "bytes_in=%llu bytes_out=%llu\n",
      static_cast<unsigned int>(server.stats().ticks_run),
      server.stats().connected_clients,
      avg_tick_ms,
      server.stats().max_tick_ms,
      static_cast<unsigned long long>(server.stats().packets_in),
      static_cast<unsigned long long>(server.stats().packets_out),
      static_cast<unsigned long long>(server.stats().bytes_in),
      static_cast<unsigned long long>(server.stats().bytes_out));
  std::fflush(stdout);

  ws_bridge.stop();
  server.stop();
  return 0;
}
