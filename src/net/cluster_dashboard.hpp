// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>

#include "net/mmo_cluster_net.hpp"

namespace shooter::net {

/**
 * Lightweight non-blocking HTTP/1.1 ClusterOps dashboard server for `sh_router`.
 *
 * Exposes:
 * - `GET /api/state` -> live JSON snapshot of registered `CellAppNode` partitions,
 *   client counts, ghost/handoff counters, and router metrics.
 * - `GET /`          -> self-contained dark tactical HTML5 Canvas2D live cluster map
 *   polling `/api/state` every 500 ms.
 */
class ClusterDashboardServer {
 public:
  ClusterDashboardServer() = default;
  ~ClusterDashboardServer();

  ClusterDashboardServer(const ClusterDashboardServer&) = delete;
  ClusterDashboardServer& operator=(const ClusterDashboardServer&) = delete;

  bool start(std::uint16_t port,
             bool loopback_only = true,
             std::string* why = nullptr);
  void stop();

  [[nodiscard]] bool isRunning() const noexcept { return listen_fd_ >= 0; }
  [[nodiscard]] std::uint16_t boundPort() const noexcept { return local_port_; }
  [[nodiscard]] std::uint64_t requestsServed() const noexcept { return requests_served_; }

  /** Accepts pending HTTP requests and replies non-blockingly from live router state. */
  void poll(const BaseAppRouter& router, double now_s);

  [[nodiscard]] static std::string buildStateJson(const BaseAppRouter& router, double now_s);
  [[nodiscard]] static std::string buildDashboardHtml();

 private:
  int listen_fd_ = -1;
  std::uint16_t local_port_ = 0;
  std::uint64_t requests_served_ = 0;
};

}  // namespace shooter::net
