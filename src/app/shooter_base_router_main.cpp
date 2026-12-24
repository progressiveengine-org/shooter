// SPDX-License-Identifier: AGPL-3.0-only
#include "net/cluster_dashboard.hpp"
#include "net/mmo_cluster_net.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void handleStopSignal(int) { g_stop_requested = 1; }

void printUsage() {
  std::printf(
      "Usage: sh_base_router [--client-port <N>] [--cluster-port <N>] "
      "[--ws-port <N>] [--dashboard-port <N>] [--stash-file <path>] "
      "[--rebalance-2d] [--rebalance-interval <sec>] [--max-ticks <N>] "
      "[--loopback]\n"
      "  --client-port <N>         Client-facing UDP port (default 27015)\n"
      "  --cluster-port <N>        CellApp cluster UDP port (default 27020)\n"
      "  --ws-port <N>             Optional binary WebSocket port (default 0 = disabled)\n"
      "  --dashboard-port <N>      Optional HTTP ClusterOps dashboard port (default 0 = disabled)\n"
      "  --stash-file <path>       Persistent player stash file loaded/saved on start/shutdown\n"
      "  --rebalance-2d            Use 2D X+Z boundary rebalancing instead of 1D X-only\n"
      "  --rebalance-interval <sec> Seconds between boundary rebalances (default 2.0)\n"
      "  --max-ticks <N>           Stop after N ticks (default 0 = run until SIGINT)\n"
      "  --loopback                Bind to 127.0.0.1 only\n");
}

}  // namespace

int main(int argc, char** argv) {
  std::uint16_t client_port = 27015u;
  std::uint16_t cluster_port = 27020u;
  std::uint16_t ws_port = 0u;
  std::uint16_t dashboard_port = 0u;
  std::string stash_file;
  bool rebalance_2d = false;
  double rebalance_interval_s = 2.0;
  std::uint64_t max_ticks = 0u;
  bool loopback_only = false;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--client-port" && i + 1 < argc) {
      const long v = std::atol(argv[++i]);
      if (v < 0 || v > 65535) {
        std::fprintf(stderr, "[sh_base_router] invalid --client-port: %s\n",
                     argv[i]);
        return 1;
      }
      client_port = static_cast<std::uint16_t>(v);
    } else if (arg == "--cluster-port" && i + 1 < argc) {
      const long v = std::atol(argv[++i]);
      if (v < 0 || v > 65535) {
        std::fprintf(stderr, "[sh_base_router] invalid --cluster-port: %s\n",
                     argv[i]);
        return 1;
      }
      cluster_port = static_cast<std::uint16_t>(v);
    } else if (arg == "--ws-port" && i + 1 < argc) {
      const long v = std::atol(argv[++i]);
      if (v < 0 || v > 65535) {
        std::fprintf(stderr, "[sh_base_router] invalid --ws-port: %s\n",
                     argv[i]);
        return 1;
      }
      ws_port = static_cast<std::uint16_t>(v);
    } else if (arg == "--dashboard-port" && i + 1 < argc) {
      const long v = std::atol(argv[++i]);
      if (v < 0 || v > 65535) {
        std::fprintf(stderr, "[sh_base_router] invalid --dashboard-port: %s\n",
                     argv[i]);
        return 1;
      }
      dashboard_port = static_cast<std::uint16_t>(v);
    } else if (arg == "--stash-file" && i + 1 < argc) {
      stash_file = argv[++i];
    } else if (arg == "--rebalance-2d") {
      rebalance_2d = true;
    } else if (arg == "--rebalance-interval" && i + 1 < argc) {
      rebalance_interval_s = std::max(0.0, std::strtod(argv[++i], nullptr));
    } else if (arg == "--max-ticks" && i + 1 < argc) {
      max_ticks = std::strtoull(argv[++i], nullptr, 10);
    } else if (arg == "--loopback") {
      loopback_only = true;
    } else if (arg == "--help" || arg == "-h") {
      printUsage();
      return 0;
    } else {
      std::fprintf(stderr,
                   "[sh_base_router] unknown or incomplete argument: %s\n",
                   arg.c_str());
      printUsage();
      return 1;
    }
  }

  std::signal(SIGINT, handleStopSignal);
  std::signal(SIGTERM, handleStopSignal);

  shooter::net::BaseAppRouter router;
  std::string why;
  if (!router.start(client_port, cluster_port, loopback_only, &why, ws_port)) {
    std::fprintf(stderr, "[sh_base_router] failed to start: %s\n",
                 why.c_str());
    return 1;
  }

  shooter::net::ClusterDashboardServer dashboard;
  if (dashboard_port > 0u) {
    std::string dash_why;
    if (!dashboard.start(dashboard_port, loopback_only, &dash_why)) {
      std::fprintf(stderr,
                   "[sh_base_router] failed to bind dashboard port %u: %s\n",
                   static_cast<unsigned int>(dashboard_port), dash_why.c_str());
      router.stop();
      return 1;
    }
    std::printf(
        "[sh_base_router] clusterops dashboard listening on http://%s:%u/\n",
        loopback_only ? "127.0.0.1" : "0.0.0.0",
        static_cast<unsigned int>(dashboard.boundPort()));
    std::fflush(stdout);
  }

  if (!stash_file.empty()) {
    std::string stash_why;
    if (router.stashStore().loadFromFile(stash_file, &stash_why)) {
      std::printf("[sh_base_router] loaded stash file=%s profiles=%zu\n",
                  stash_file.c_str(), router.stashStore().profileCount());
    }
  }

  std::printf(
      "[sh_base_router] listening on %s client_port=%u cluster_port=%u "
      "ws_port=%u rebalance_2d=%s rebalance_interval=%.2fs\n",
      loopback_only ? "127.0.0.1" : "0.0.0.0",
      static_cast<unsigned int>(router.clientPort()),
      static_cast<unsigned int>(router.clusterPort()),
      static_cast<unsigned int>(router.wsPort()),
      rebalance_2d ? "true" : "false", rebalance_interval_s);
  std::fflush(stdout);

  using Clock = std::chrono::steady_clock;
  const auto start_tp = Clock::now();
  const auto tick_period = std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(shooter::kFixedDt));
  auto next_tick = start_tp;
  double last_rebalance_s = 0.0;

  std::uint64_t total_ticks = 0u;
  while (g_stop_requested == 0) {
    if (max_ticks > 0u && total_ticks >= max_ticks) {
      break;
    }

    const auto now_tp = Clock::now();
    const double now_s =
        std::chrono::duration<double>(now_tp - start_tp).count();

    router.pollAndTick(now_s);
    if (dashboard.isRunning()) {
      dashboard.poll(router, now_s);
    }
    if (rebalance_interval_s > 0.0 &&
        (now_s - last_rebalance_s) >= rebalance_interval_s) {
      if (rebalance_2d) {
        (void)router.rebalanceBoundaries2D(10.0, 20.0);
      } else {
        (void)router.rebalanceBoundariesX(10.0, 20.0);
      }
      last_rebalance_s = now_s;
    }
    total_ticks += 1u;

    next_tick += tick_period;
    const auto after_tick = Clock::now();
    if (after_tick < next_tick) {
      std::this_thread::sleep_until(next_tick);
    } else if (after_tick - next_tick > std::chrono::milliseconds(100)) {
      next_tick = after_tick;
    }
  }

  if (!stash_file.empty()) {
    std::string stash_why;
    if (!router.stashStore().saveToFile(stash_file, &stash_why)) {
      std::fprintf(stderr, "[sh_base_router] failed to save stash file=%s: %s\n",
                   stash_file.c_str(), stash_why.c_str());
    }
  }

  std::printf(
      "[sh_base_router] shutdown: ticks=%llu cells=%zu clients=%zu "
      "ws_clients=%zu packets_in=%llu packets_out=%llu snapshots_pushed=%llu "
      "handoffs=%llu rebalances=%llu\n",
      static_cast<unsigned long long>(total_ticks), router.cells().size(),
      router.connectedClientCount(), router.connectedWsClientCount(),
      static_cast<unsigned long long>(router.metrics().packets_received),
      static_cast<unsigned long long>(router.metrics().packets_sent),
      static_cast<unsigned long long>(router.metrics().snapshots_pushed),
      static_cast<unsigned long long>(router.metrics().handoffs_completed),
      static_cast<unsigned long long>(router.metrics().boundary_rebalances));
  std::fflush(stdout);

  dashboard.stop();
  router.stop();
  return 0;
}
