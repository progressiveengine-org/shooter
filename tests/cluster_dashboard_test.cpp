// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "core/shooter_types.hpp"
#include "net/cluster_dashboard.hpp"
#include "net/mmo_cluster_net.hpp"

namespace {

using shooter::kFixedDt;
using shooter::net::BaseAppRouter;
using shooter::net::CellAppNode;
using shooter::net::CellBounds2D;
using shooter::net::CellId;
using shooter::net::ClusterDashboardServer;
using shooter::net::UdpEndpoint;

struct DashboardRig {
  BaseAppRouter router;
  CellAppNode cell1;
  CellAppNode cell2;
  ClusterDashboardServer dashboard;
  double now_s = 0.0;

  bool start() {
    if (!router.start(0u, 0u, true, nullptr)) {
      return false;
    }
    for (int attempt = 0;
         attempt < 8 && router.clientPort() == router.clusterPort();
         ++attempt) {
      router.stop();
      if (!router.start(0u, 0u, true, nullptr)) {
        return false;
      }
    }
    if (router.clientPort() == router.clusterPort()) {
      return false;
    }

    const UdpEndpoint router_cluster{0x7F000001u, router.clusterPort()};

    CellBounds2D b1{};
    b1.min_x = -60.0;
    b1.max_x = 0.0;
    b1.min_z = -60.0;
    b1.max_z = 60.0;

    CellBounds2D b2{};
    b2.min_x = 0.0;
    b2.max_x = 60.0;
    b2.min_z = -60.0;
    b2.max_z = 60.0;

    if (!cell1.start(1u, b1, 0u, router_cluster, true, nullptr)) {
      return false;
    }
    if (!cell2.start(2u, b2, 0u, router_cluster, true, nullptr)) {
      return false;
    }
    if (!dashboard.start(0u, true, nullptr)) {
      return false;
    }
    return true;
  }

  void pump(int n = 1) {
    for (int i = 0; i < n; ++i) {
      now_s += kFixedDt;
      router.pollAndTick(now_s);
      cell1.pollNetwork(now_s);
      cell2.pollNetwork(now_s);
      cell1.stepTick(now_s);
      cell2.stepTick(now_s);
      if (dashboard.isRunning()) {
        dashboard.poll(router, now_s);
      }
    }
  }

  void stop() {
    dashboard.stop();
    cell1.stop();
    cell2.stop();
    router.stop();
  }
};

#ifdef _WIN32
using TestSockLen = int;
void closeTestSocket(SOCKET s) { (void)::closesocket(s); }
#else
using TestSockLen = socklen_t;
void closeTestSocket(int s) { (void)::close(s); }
#endif

void setSocketTimeout(int fd, int timeout_ms) {
#ifdef _WIN32
  const DWORD tv = static_cast<DWORD>(timeout_ms);
  (void)::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&tv), sizeof(tv));
  (void)::setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_SNDTIMEO,
                     reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

std::string httpRequest(DashboardRig& rig, const std::string& raw_request) {
#ifdef _WIN32
  WSADATA wsa{};
  (void)WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

  const int sock = static_cast<int>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (sock < 0) {
    return {};
  }
  setSocketTimeout(sock, 2000);

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(rig.dashboard.boundPort());
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (::connect(sock, reinterpret_cast<const sockaddr*>(&addr),
                static_cast<TestSockLen>(sizeof(addr))) != 0) {
    closeTestSocket(sock);
    return {};
  }

  std::size_t sent_total = 0u;
  while (sent_total < raw_request.size()) {
    const int n = static_cast<int>(
        ::send(sock, raw_request.data() + sent_total,
               static_cast<int>(raw_request.size() - sent_total), 0));
    if (n <= 0) {
      closeTestSocket(sock);
      return {};
    }
    sent_total += static_cast<std::size_t>(n);
  }

  // Pump router/cells + dashboard poll until response arrives and server closes.
  std::string response;
  char buf[4096]{};
  for (int iter = 0; iter < 20; ++iter) {
    rig.pump(1);
    const int n = static_cast<int>(::recv(sock, buf, sizeof(buf), 0));
    if (n > 0) {
      response.append(buf, static_cast<std::size_t>(n));
      continue;
    }
    if (n == 0) {
      break;
    }
    const bool would_block =
#ifdef _WIN32
        (WSAGetLastError() == WSAETIMEDOUT ||
         WSAGetLastError() == WSAEWOULDBLOCK);
#else
        (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
#endif
    if (!would_block) {
      break;
    }
  }

  closeTestSocket(sock);
  return response;
}

void testDashboardHttpEndpoints() {
  DashboardRig rig;
  if (!rig.start()) {
    std::fprintf(stderr, "[cluster_dashboard_test] failed to start rig\n");
    std::exit(1);
  }

  for (int i = 0; i < 40 && rig.router.cells().size() < 2u; ++i) {
    rig.pump(1);
  }
  if (rig.router.cells().size() != 2u) {
    std::fprintf(stderr, "[cluster_dashboard_test] cells failed to register\n");
    rig.stop();
    std::exit(1);
  }

  // 1. GET /api/state -> 200 OK JSON with both cell IDs and connected_clients.
  const std::string state_resp = httpRequest(
      rig,
      "GET /api/state HTTP/1.1\r\n"
      "Host: 127.0.0.1\r\n"
      "Connection: close\r\n\r\n");
  if (state_resp.find("HTTP/1.1 200 OK") == std::string::npos ||
      state_resp.find("application/json") == std::string::npos ||
      state_resp.find("Access-Control-Allow-Origin: *") == std::string::npos ||
      state_resp.find("\"cells\"") == std::string::npos ||
      state_resp.find("\"connected_clients\"") == std::string::npos ||
      state_resp.find("\"id\":1") == std::string::npos ||
      state_resp.find("\"id\":2") == std::string::npos) {
    std::fprintf(stderr, "[cluster_dashboard_test] /api/state check failed: %s\n",
                 state_resp.c_str());
    rig.stop();
    std::exit(1);
  }

  // 2. GET / -> 200 OK HTML with canvas and /api/state poller.
  const std::string html_resp = httpRequest(
      rig,
      "GET / HTTP/1.1\r\n"
      "Host: 127.0.0.1\r\n"
      "Connection: close\r\n\r\n");
  if (html_resp.find("HTTP/1.1 200 OK") == std::string::npos ||
      html_resp.find("text/html") == std::string::npos ||
      html_resp.find("<canvas") == std::string::npos ||
      html_resp.find("/api/state") == std::string::npos) {
    std::fprintf(stderr, "[cluster_dashboard_test] / HTML check failed\n");
    rig.stop();
    std::exit(1);
  }

  // 3. GET /nope -> 404 Not Found.
  const std::string not_found_resp = httpRequest(
      rig,
      "GET /nope HTTP/1.1\r\n"
      "Host: 127.0.0.1\r\n"
      "Connection: close\r\n\r\n");
  if (not_found_resp.find("HTTP/1.1 404") == std::string::npos) {
    std::fprintf(stderr, "[cluster_dashboard_test] /nope 404 check failed: %s\n",
                 not_found_resp.c_str());
    rig.stop();
    std::exit(1);
  }

  // 4. Verify request counter tracked all 3 requests.
  if (rig.dashboard.requestsServed() < 3u) {
    std::fprintf(stderr,
                 "[cluster_dashboard_test] expected >=3 requests served, got %llu\n",
                 static_cast<unsigned long long>(rig.dashboard.requestsServed()));
    rig.stop();
    std::exit(1);
  }

  std::printf(
      "[cluster_dashboard_test] passed: cells=%zu state_bytes=%zu html_bytes=%zu "
      "requests_served=%llu port=%u\n",
      rig.router.cells().size(), state_resp.size(), html_resp.size(),
      static_cast<unsigned long long>(rig.dashboard.requestsServed()),
      static_cast<unsigned int>(rig.dashboard.boundPort()));

  rig.stop();
}

}  // namespace

int main() {
  testDashboardHttpEndpoints();
  std::printf("cluster_dashboard_test: ALL PASSED\n");
  return 0;
}
