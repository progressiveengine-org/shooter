// SPDX-License-Identifier: AGPL-3.0-only
#include "net/mmo_cluster_net.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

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

void handleStopSignal(int) { g_stop_requested = 1; }

void printUsage() {
  std::printf(
      "Usage: sh_cell_node --cell-id <id> [--router <host:port>] "
      "[--port <N>] [--min-x <val>] [--max-x <val>] "
      "[--min-z <val>] [--max-z <val>] [--bots <N>] "
      "[--max-ticks <N>] [--loopback]\n"
      "  --cell-id <id>     Unique cell identifier (default 0)\n"
      "  --router <host:port> BaseAppRouter cluster UDP endpoint (default 127.0.0.1:27020)\n"
      "  --port <N>         Cell UDP listen port (default 0 = ephemeral)\n"
      "  --min-x <val>      Cell bounds min X (default -100)\n"
      "  --max-x <val>      Cell bounds max X (default 0)\n"
      "  --min-z <val>      Cell bounds min Z (default -100)\n"
      "  --max-z <val>      Cell bounds max Z (default 100)\n"
      "  --bots <N>         Number of patrol bots to spawn (default 0)\n"
      "  --max-ticks <N>    Stop after N ticks (default 0 = run until SIGINT)\n"
      "  --loopback         Bind to 127.0.0.1 only\n");
}

}  // namespace

int main(int argc, char** argv) {
  shooter::net::CellId cell_id = 0u;
  std::string router_str = "127.0.0.1:27020";
  std::uint16_t cluster_port = 0u;
  double min_x = -100.0;
  double max_x = 0.0;
  double min_z = -100.0;
  double max_z = 100.0;
  int bot_count = 0;
  std::uint64_t max_ticks = 0u;
  bool loopback_only = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--cell-id" && i + 1 < argc) {
      cell_id = static_cast<shooter::net::CellId>(
          std::strtoul(argv[++i], nullptr, 10));
    } else if (arg == "--router" && i + 1 < argc) {
      router_str = argv[++i];
    } else if (arg == "--port" && i + 1 < argc) {
      const long v = std::atol(argv[++i]);
      if (v < 0 || v > 65535) {
        std::fprintf(stderr, "[sh_cell_node] invalid --port value: %s\n",
                     argv[i]);
        return 1;
      }
      cluster_port = static_cast<std::uint16_t>(v);
    } else if (arg == "--min-x" && i + 1 < argc) {
      min_x = std::strtod(argv[++i], nullptr);
    } else if (arg == "--max-x" && i + 1 < argc) {
      max_x = std::strtod(argv[++i], nullptr);
    } else if (arg == "--min-z" && i + 1 < argc) {
      min_z = std::strtod(argv[++i], nullptr);
    } else if (arg == "--max-z" && i + 1 < argc) {
      max_z = std::strtod(argv[++i], nullptr);
    } else if (arg == "--bots" && i + 1 < argc) {
      bot_count = std::max(0, std::atoi(argv[++i]));
    } else if (arg == "--max-ticks" && i + 1 < argc) {
      max_ticks = std::strtoull(argv[++i], nullptr, 10);
    } else if (arg == "--loopback") {
      loopback_only = true;
    } else if (arg == "--help" || arg == "-h") {
      printUsage();
      return 0;
    } else {
      std::fprintf(stderr, "[sh_cell_node] unknown or incomplete argument: %s\n",
                   arg.c_str());
      printUsage();
      return 1;
    }
  }

  shooter::net::UdpEndpoint router_ep{};
  if (!shooter::net::parseUdpEndpoint(router_str, router_ep)) {
    std::fprintf(stderr, "[sh_cell_node] invalid --router endpoint: %s\n",
                 router_str.c_str());
    return 1;
  }

  std::signal(SIGINT, handleStopSignal);
  std::signal(SIGTERM, handleStopSignal);

  shooter::spatial::Bvh3D arena_bvh;
  (void)shooter::buildMultiStoryRangeArena(arena_bvh, nullptr);

  shooter::net::CellBounds2D bounds{};
  bounds.min_x = min_x;
  bounds.max_x = max_x;
  bounds.min_z = min_z;
  bounds.max_z = max_z;

  shooter::net::CellAppNode node;
  node.setWorldBvh(&arena_bvh);
  node.setAoiRadiusMeters(120.0);

  std::string why;
  if (!node.start(cell_id, bounds, cluster_port, router_ep, loopback_only,
                  &why)) {
    std::fprintf(stderr, "[sh_cell_node] failed to start cell %u: %s\n",
                 static_cast<unsigned int>(cell_id), why.c_str());
    return 1;
  }

  std::printf(
      "[sh_cell_node] cell=%u listening on port %u (bounds=[%.1f,%.1f]x[%.1f,%.1f], router=%s)\n",
      static_cast<unsigned int>(cell_id),
      static_cast<unsigned int>(node.boundPort()), bounds.min_x, bounds.max_x,
      bounds.min_z, bounds.max_z, router_str.c_str());
  std::fflush(stdout);

  shooter::EntityId next_bot_id = 100000ULL + cell_id * 10000ULL;
  for (int i = 0; i < bot_count; ++i) {
    const double t = (bot_count > 1)
                         ? static_cast<double>(i) / static_cast<double>(bot_count - 1)
                         : 0.5;
    const double bx = bounds.min_x + 4.0 + t * std::max(1.0, (bounds.max_x - bounds.min_x) - 8.0);
    const double bz = bounds.min_z + 6.0 + static_cast<double>(i % 7) * 4.0;
    if (bx < bounds.min_x || bx > bounds.max_x) {
      continue;
    }
    node.spawnPatrolBot(next_bot_id++, {bx - 1.0, 0.0, bz},
                        {bx + 1.0, 0.0, bz}, 2.5, 1u);
  }

  using Clock = std::chrono::steady_clock;
  const auto start_tp = Clock::now();
  const auto tick_period = std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(shooter::kFixedDt));
  auto next_tick = start_tp;

  std::uint64_t total_ticks = 0u;
  double tick_ms_sum = 0.0;
  double max_tick_ms = 0.0;

  while (g_stop_requested == 0) {
    if (max_ticks > 0u && total_ticks >= max_ticks) {
      break;
    }

    const auto now_tp = Clock::now();
    const double now_s =
        std::chrono::duration<double>(now_tp - start_tp).count();

    node.pollNetwork(now_s);
    const auto t0 = Clock::now();
    node.stepTick(now_s);
    const auto t1 = Clock::now();
    const double step_ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count();
    tick_ms_sum += step_ms;
    max_tick_ms = std::max(max_tick_ms, step_ms);
    total_ticks += 1u;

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
          ? (tick_ms_sum / static_cast<double>(total_ticks))
          : 0.0;
  std::printf(
      "[sh_cell_node] shutdown: cell=%u ticks=%llu entities=%zu ghosts=%zu "
      "avg_tick=%.3fms max_tick=%.3fms packets_in=%llu packets_out=%llu "
      "ghost_tx=%llu ghost_rx=%llu handoffs_out=%llu handoffs_in=%llu "
      "proj_out=%llu proj_in=%llu\n",
      static_cast<unsigned int>(cell_id),
      static_cast<unsigned long long>(total_ticks),
      node.world().players().size(), node.ghosts().size(), avg_tick_ms,
      max_tick_ms,
      static_cast<unsigned long long>(node.metrics().packets_received),
      static_cast<unsigned long long>(node.metrics().packets_sent),
      static_cast<unsigned long long>(node.metrics().ghost_syncs_sent),
      static_cast<unsigned long long>(node.metrics().ghost_syncs_received),
      static_cast<unsigned long long>(node.metrics().handoffs_initiated),
      static_cast<unsigned long long>(node.metrics().handoffs_completed),
      static_cast<unsigned long long>(node.metrics().projectiles_transferred_out),
      static_cast<unsigned long long>(node.metrics().projectiles_received_in));
  std::fflush(stdout);

  node.stop();
  return 0;
}
