// SPDX-License-Identifier: AGPL-3.0-only
#include "net/cluster_dashboard.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#ifndef __EMSCRIPTEN__
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#endif  // !__EMSCRIPTEN__

namespace shooter::net {

namespace {

#ifndef __EMSCRIPTEN__
#ifdef _WIN32
using DashSockLen = int;
constexpr int kDashSendFlags = 0;
#else
using DashSockLen = socklen_t;
#if defined(MSG_NOSIGNAL)
constexpr int kDashSendFlags = MSG_NOSIGNAL;
#else
constexpr int kDashSendFlags = 0;
#endif
#endif

void closeFd(int fd) noexcept {
  if (fd < 0) {
    return;
  }
#ifdef _WIN32
  (void)::closesocket(static_cast<SOCKET>(fd));
#else
  (void)::close(fd);
#endif
}

bool setNonBlocking(int fd) noexcept {
#ifdef _WIN32
  u_long flag = 1u;
  return ::ioctlsocket(static_cast<SOCKET>(fd), FIONBIO, &flag) == 0;
#else
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    return false;
  }
  const int fd_flags = ::fcntl(fd, F_GETFD, 0);
  if (fd_flags >= 0) {
    (void)::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
  }
  return true;
#endif
}

bool waitReadable(int fd, int timeout_ms) noexcept {
#ifdef _WIN32
  fd_set read_set;
  FD_ZERO(&read_set);
  FD_SET(static_cast<SOCKET>(fd), &read_set);
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  return ::select(0, &read_set, nullptr, nullptr, &tv) > 0;
#else
  pollfd pfd{fd, POLLIN, 0};
  const int rc = ::poll(&pfd, 1, timeout_ms);
  return rc > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
#endif
}

bool waitWritable(int fd, int timeout_ms) noexcept {
#ifdef _WIN32
  fd_set write_set;
  FD_ZERO(&write_set);
  FD_SET(static_cast<SOCKET>(fd), &write_set);
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  return ::select(0, nullptr, &write_set, nullptr, &tv) > 0;
#else
  pollfd pfd{fd, POLLOUT, 0};
  const int rc = ::poll(&pfd, 1, timeout_ms);
  return rc > 0 && (pfd.revents & (POLLOUT | POLLERR)) != 0;
#endif
}

bool sendAllTcp(int fd, const char* data, std::size_t size) noexcept {
  if (fd < 0 || (data == nullptr && size > 0u)) {
    return false;
  }
  std::size_t sent_total = 0u;
  while (sent_total < size) {
    const std::size_t remaining = size - sent_total;
#ifdef _WIN32
    const int n = ::send(static_cast<SOCKET>(fd),
                         data + sent_total,
                         static_cast<int>(remaining), kDashSendFlags);
#else
    const ssize_t n =
        ::send(fd, data + sent_total, remaining, kDashSendFlags);
#endif
    if (n > 0) {
      sent_total += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0) {
#ifdef _WIN32
      const int err = WSAGetLastError();
      if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
        if (waitWritable(fd, 20)) {
          continue;
        }
      }
#else
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (waitWritable(fd, 20)) {
          continue;
        }
      }
#endif
      return false;
    }
    return false;
  }
  return true;
}

// Returns > 0 bytes read, 0 if EAGAIN/WOULDBLOCK, -1 on EOF/error.
int recvNonBlocking(int fd, char* buf, std::size_t cap) noexcept {
#ifdef _WIN32
  const int n = ::recv(static_cast<SOCKET>(fd),
                       buf,
                       static_cast<int>(cap), 0);
  if (n > 0) {
    return n;
  }
  if (n == 0) {
    return -1;
  }
  const int err = WSAGetLastError();
  if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
    return 0;
  }
  return -1;
#else
  const ssize_t n = ::recv(fd, buf, cap, 0);
  if (n > 0) {
    return static_cast<int>(n);
  }
  if (n == 0) {
    return -1;
  }
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
    return 0;
  }
  return -1;
#endif
}

std::string formatDouble(double value, int precision) {
  if (!std::isfinite(value)) {
    value = 0.0;
  }
  char buf[64]{};
  std::snprintf(buf, sizeof(buf), "%.*f", precision, value);
  return std::string(buf);
}
#endif  // !__EMSCRIPTEN__

}  // namespace

#ifdef __EMSCRIPTEN__

ClusterDashboardServer::~ClusterDashboardServer() = default;

bool ClusterDashboardServer::start(std::uint16_t, bool, std::string* why) {
  if (why != nullptr) {
    *why = "ClusterDashboardServer is unavailable in WebAssembly builds";
  }
  return false;
}

void ClusterDashboardServer::stop() {
  listen_fd_ = -1;
  local_port_ = 0u;
}

void ClusterDashboardServer::poll(const BaseAppRouter&, double) {}

#else

ClusterDashboardServer::~ClusterDashboardServer() { stop(); }

bool ClusterDashboardServer::start(std::uint16_t port,
                                   bool loopback_only,
                                   std::string* why) {
  stop();
  requests_served_ = 0u;

#ifdef _WIN32
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    if (why != nullptr) {
      *why = "WSAStartup failed";
    }
    return false;
  }
#endif

  const int sock =
      static_cast<int>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (sock < 0) {
    if (why != nullptr) {
      *why = "socket failed";
    }
    return false;
  }

  if (!setNonBlocking(sock)) {
    if (why != nullptr) {
      *why = "failed to set O_NONBLOCK";
    }
    closeFd(sock);
    return false;
  }

  const int reuse = 1;
  if (::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&reuse),
                   static_cast<DashSockLen>(sizeof(reuse))) != 0) {
    if (why != nullptr) {
      *why = "setsockopt SO_REUSEADDR failed";
    }
    closeFd(sock);
    return false;
  }

#ifdef SO_NOSIGPIPE
  const int no_sigpipe = 1;
  (void)::setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE,
                     reinterpret_cast<const char*>(&no_sigpipe),
                     static_cast<DashSockLen>(sizeof(no_sigpipe)));
#endif

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);

  if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr),
             static_cast<DashSockLen>(sizeof(addr))) != 0) {
    if (why != nullptr) {
      *why = "bind failed";
    }
    closeFd(sock);
    return false;
  }

  if (::listen(sock, 32) != 0) {
    if (why != nullptr) {
      *why = "listen failed";
    }
    closeFd(sock);
    return false;
  }

  sockaddr_in bound{};
  DashSockLen bound_len = static_cast<DashSockLen>(sizeof(bound));
  if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) !=
      0) {
    if (why != nullptr) {
      *why = "getsockname failed";
    }
    closeFd(sock);
    return false;
  }

  listen_fd_ = sock;
  local_port_ = ntohs(bound.sin_port);
  return true;
}

void ClusterDashboardServer::stop() {
  if (listen_fd_ >= 0) {
    closeFd(listen_fd_);
    listen_fd_ = -1;
  }
  local_port_ = 0u;
}

void ClusterDashboardServer::poll(const BaseAppRouter& router, double now_s) {
  if (listen_fd_ < 0) {
    return;
  }

  for (int accepted = 0; accepted < 16; ++accepted) {
    sockaddr_in peer{};
    DashSockLen peer_len = static_cast<DashSockLen>(sizeof(peer));
    const int cfd = static_cast<int>(
        ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len));
    if (cfd < 0) {
      break;
    }

    (void)setNonBlocking(cfd);

#ifdef SO_NOSIGPIPE
    const int no_sigpipe = 1;
    (void)::setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE,
                       reinterpret_cast<const char*>(&no_sigpipe),
                       static_cast<DashSockLen>(sizeof(no_sigpipe)));
#endif

    constexpr std::size_t kMaxRequestBytes = 2048u;
    char req_buf[kMaxRequestBytes + 1u]{};
    std::size_t req_len = 0u;
    bool got_eof = false;

    for (int attempt = 0; attempt < 10 && req_len < kMaxRequestBytes;
         ++attempt) {
      if (attempt > 0 && !waitReadable(cfd, 5)) {
        continue;
      }
      const int n =
          recvNonBlocking(cfd, req_buf + req_len, kMaxRequestBytes - req_len);
      if (n > 0) {
        req_len += static_cast<std::size_t>(n);
        req_buf[req_len] = '\0';
        if (std::strstr(req_buf, "\r\n\r\n") != nullptr ||
            std::strstr(req_buf, "\n\n") != nullptr) {
          break;
        }
        continue;
      }
      if (n == 0) {
        continue;
      }
      got_eof = true;
      break;
    }

    if (req_len == 0u && !got_eof) {
      closeFd(cfd);
      continue;
    }

    const std::string_view req_view(req_buf, req_len);
    const std::size_t line_end = req_view.find_first_of("\r\n");
    const std::string_view first_line =
        (line_end == std::string_view::npos) ? req_view
                                             : req_view.substr(0u, line_end);

    std::string_view method;
    std::string_view target;
    {
      const std::size_t sp1 = first_line.find(' ');
      if (sp1 != std::string_view::npos) {
        method = first_line.substr(0u, sp1);
        const std::size_t sp2 = first_line.find(' ', sp1 + 1u);
        if (sp2 != std::string_view::npos) {
          target = first_line.substr(sp1 + 1u, sp2 - (sp1 + 1u));
        } else {
          target = first_line.substr(sp1 + 1u);
        }
      }
    }

    std::string_view path = target;
    const std::size_t qpos = path.find('?');
    if (qpos != std::string_view::npos) {
      path = path.substr(0u, qpos);
    }
    // Allow reverse-proxy mounting under /ops (Caddy handle_path strips it,
    // but also accept direct /ops/ requests defensively).
    if (path == "/ops") {
      path = "/";
    } else if (path.size() > 5u && path.compare(0u, 5u, "/ops/") == 0) {
      path.remove_prefix(4u);
      if (path.empty()) {
        path = "/";
      }
    }

    std::string_view status_line = "HTTP/1.1 404 Not Found";
    std::string_view content_type = "text/plain; charset=utf-8";
    bool is_json = false;
    std::string body;

    if (method == "GET" && path == "/api/state") {
      status_line = "HTTP/1.1 200 OK";
      content_type = "application/json";
      is_json = true;
      body = buildStateJson(router, now_s);
    } else if (method == "GET" &&
               (path == "/" || path == "/index.html")) {
      status_line = "HTTP/1.1 200 OK";
      content_type = "text/html; charset=utf-8";
      body = buildDashboardHtml();
    } else {
      status_line = "HTTP/1.1 404 Not Found";
      content_type = "text/plain; charset=utf-8";
      body = "Not Found\n";
    }

    std::string resp;
    resp.reserve(256u + body.size());
    resp += status_line;
    resp += "\r\nContent-Type: ";
    resp += content_type;
    resp += "\r\nContent-Length: ";
    resp += std::to_string(body.size());
    resp += "\r\nConnection: close\r\n";
    if (is_json) {
      resp += "Access-Control-Allow-Origin: *\r\n";
    }
    resp += "Cache-Control: no-store\r\n\r\n";
    resp += body;

    (void)sendAllTcp(cfd, resp.data(), resp.size());
    closeFd(cfd);
    requests_served_ += 1u;
  }
}

#endif  // __EMSCRIPTEN__

std::string ClusterDashboardServer::buildStateJson(const BaseAppRouter& router,
                                                   double now_s) {
  std::string out;
  out.reserve(768u + router.cells().size() * 160u);

  const ClusterNetMetrics& m = router.metrics();

  out += "{\"time_s\":";
  out += formatDouble(now_s, 3);
  out += ",\"client_port\":";
  out += std::to_string(static_cast<unsigned int>(router.clientPort()));
  out += ",\"cluster_port\":";
  out += std::to_string(static_cast<unsigned int>(router.clusterPort()));
  out += ",\"ws_port\":";
  out += std::to_string(static_cast<unsigned int>(router.wsPort()));
  out += ",\"connected_clients\":";
  out += std::to_string(router.connectedClientCount());
  out += ",\"ws_clients\":";
  out += std::to_string(router.connectedWsClientCount());

  out += ",\"metrics\":{\"packets_sent\":";
  out += std::to_string(m.packets_sent);
  out += ",\"packets_received\":";
  out += std::to_string(m.packets_received);
  out += ",\"bytes_sent\":";
  out += std::to_string(m.bytes_sent);
  out += ",\"bytes_received\":";
  out += std::to_string(m.bytes_received);
  out += ",\"handoffs_initiated\":";
  out += std::to_string(m.handoffs_initiated);
  out += ",\"handoffs_completed\":";
  out += std::to_string(m.handoffs_completed);
  out += ",\"ghost_syncs_sent\":";
  out += std::to_string(m.ghost_syncs_sent);
  out += ",\"ghost_syncs_received\":";
  out += std::to_string(m.ghost_syncs_received);
  out += ",\"projectiles_transferred_out\":";
  out += std::to_string(m.projectiles_transferred_out);
  out += ",\"projectiles_received_in\":";
  out += std::to_string(m.projectiles_received_in);
  out += ",\"snapshots_pushed\":";
  out += std::to_string(m.snapshots_pushed);
  out += ",\"boundary_rebalances\":";
  out += std::to_string(m.boundary_rebalances);
  out += "}";

  out += ",\"cells\":[";
  const auto& cells = router.cells();
  for (std::size_t i = 0u; i < cells.size(); ++i) {
    const CellDescriptor& c = cells[i];
    if (i > 0u) {
      out += ",";
    }
    out += "{\"id\":";
    out += std::to_string(static_cast<unsigned int>(c.cell_id));
    out += ",\"min_x\":";
    out += formatDouble(c.bounds.min_x, 2);
    out += ",\"max_x\":";
    out += formatDouble(c.bounds.max_x, 2);
    out += ",\"min_z\":";
    out += formatDouble(c.bounds.min_z, 2);
    out += ",\"max_z\":";
    out += formatDouble(c.bounds.max_z, 2);
    out += ",\"entities\":";
    out += std::to_string(c.real_entity_count);
    out += ",\"avg_tick_ms\":";
    out += formatDouble(static_cast<double>(c.avg_tick_ms), 3);
    out += ",\"port\":";
    out += std::to_string(static_cast<unsigned int>(c.cluster_ep.port));
    out += "}";
  }
  out += "]}";
  return out;
}

std::string ClusterDashboardServer::buildDashboardHtml() {
  return R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Progressive Engine MMO ClusterOps</title>
<style>
  :root {
    --bg: #080c11;
    --panel: #101722;
    --panel-2: #0c121b;
    --border: #223247;
    --border-bright: #334d6e;
    --text: #e6edf3;
    --muted: #8b9bb4;
    --cyan: #22d3ee;
    --green: #4ade80;
    --amber: #facc15;
    --red: #f87171;
    --magenta: #e879f9;
  }
  * { box-sizing: border-box; }
  html, body {
    margin: 0;
    padding: 0;
    background: var(--bg);
    color: var(--text);
    font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, "Liberation Mono", monospace;
    min-height: 100%;
  }
  .wrap {
    max-width: 1240px;
    margin: 0 auto;
    padding: 18px 16px 36px;
  }
  header.banner {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    justify-content: space-between;
    gap: 12px;
    padding: 14px 18px;
    background: linear-gradient(90deg, #0d1622 0%, #111d2e 55%, #0d1622 100%);
    border: 1px solid var(--border);
    border-left: 4px solid var(--cyan);
    border-radius: 6px;
  }
  header.banner h1 {
    margin: 0;
    font-size: 17px;
    letter-spacing: 0.12em;
    color: #f0f6fc;
    font-weight: 700;
  }
  .live-pill {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    font-size: 12px;
    color: var(--muted);
    padding: 4px 10px;
    border: 1px solid var(--border);
    border-radius: 999px;
    background: var(--panel-2);
  }
  .dot {
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--green);
    box-shadow: 0 0 8px var(--green);
  }
  .dot.err { background: var(--red); box-shadow: 0 0 8px var(--red); }
  .kpis {
    display: grid;
    grid-template-columns: repeat(6, minmax(0, 1fr));
    gap: 10px;
    margin-top: 14px;
  }
  @media (max-width: 900px) {
    .kpis { grid-template-columns: repeat(3, minmax(0, 1fr)); }
  }
  @media (max-width: 520px) {
    .kpis { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  }
  .kpi {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 10px 12px;
  }
  .kpi .label {
    font-size: 10px;
    letter-spacing: 0.1em;
    text-transform: uppercase;
    color: var(--muted);
  }
  .kpi .val {
    margin-top: 4px;
    font-size: 21px;
    font-weight: 700;
    color: var(--cyan);
  }
  .kpi.amber .val { color: var(--amber); }
  .kpi.green .val { color: var(--green); }
  .kpi.magenta .val { color: var(--magenta); }
  .panel {
    margin-top: 14px;
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 6px;
    padding: 14px;
  }
  .panel-head {
    display: flex;
    align-items: center;
    justify-content: space-between;
    margin-bottom: 10px;
    font-size: 12px;
    letter-spacing: 0.08em;
    color: var(--muted);
    text-transform: uppercase;
  }
  .canvas-box {
    position: relative;
    width: 100%;
    height: 460px;
    background: #070b10;
    border: 1px solid var(--border);
    border-radius: 4px;
    overflow: hidden;
  }
  @media (max-width: 700px) {
    .canvas-box { height: 320px; }
  }
  #cluster-map {
    width: 100%;
    height: 100%;
    display: block;
  }
  table {
    width: 100%;
    border-collapse: collapse;
    font-size: 12px;
  }
  th, td {
    padding: 8px 10px;
    text-align: left;
    border-bottom: 1px solid var(--border);
  }
  th {
    color: var(--muted);
    font-weight: 600;
    text-transform: uppercase;
    font-size: 11px;
    letter-spacing: 0.06em;
  }
  tbody tr:hover { background: rgba(34, 211, 238, 0.06); }
  .num { text-align: right; font-variant-numeric: tabular-nums; }
  .badge {
    display: inline-block;
    padding: 2px 7px;
    border-radius: 3px;
    font-size: 11px;
    font-weight: 700;
    border: 1px solid transparent;
  }
  .badge.ok { color: var(--green); border-color: rgba(74, 222, 128, 0.4); background: rgba(74, 222, 128, 0.1); }
  .badge.warn { color: var(--amber); border-color: rgba(250, 204, 21, 0.4); background: rgba(250, 204, 21, 0.1); }
  .badge.hot { color: var(--red); border-color: rgba(248, 113, 113, 0.45); background: rgba(248, 113, 113, 0.12); }
  .footer-note {
    margin-top: 10px;
    display: flex;
    flex-wrap: wrap;
    gap: 14px;
    font-size: 11px;
    color: var(--muted);
  }
</style>
</head>
<body>
<div class="wrap">
  <header class="banner">
    <h1>PROGRESSIVE ENGINE MMO CLUSTEROPS</h1>
    <div class="live-pill"><span id="status-dot" class="dot"></span><span id="status-text">CONNECTING</span></div>
  </header>

  <section class="kpis" aria-label="Live cluster metrics">
    <div class="kpi"><div class="label">Cells</div><div id="kpi-cells" class="val">0</div></div>
    <div class="kpi green"><div class="label">Clients</div><div id="kpi-clients" class="val">0</div></div>
    <div class="kpi green"><div class="label">WS Clients</div><div id="kpi-ws-clients" class="val">0</div></div>
    <div class="kpi amber"><div class="label">Handoffs</div><div id="kpi-handoffs" class="val">0</div></div>
    <div class="kpi"><div class="label">Ghost Syncs</div><div id="kpi-ghosts" class="val">0</div></div>
    <div class="kpi magenta"><div class="label">Rebalances</div><div id="kpi-rebalances" class="val">0</div></div>
  </section>

  <section class="panel">
    <div class="panel-head">
      <span>LIVE 2D CELL PARTITION MAP (X / Z METERS)</span>
      <span id="map-meta">AWAITING TELEMETRY</span>
    </div>
    <div class="canvas-box">
      <canvas id="cluster-map" width="1180" height="460"></canvas>
    </div>
    <div class="footer-note">
      <span id="meta-ports">UDP: - | CLUSTER: - | WS: -</span>
      <span id="meta-packets">PKT OUT: 0 | PKT IN: 0</span>
      <span id="meta-shift">BORDER SHIFTS: 0</span>
    </div>
  </section>

  <section class="panel">
    <div class="panel-head">
      <span>REGISTERED CELLAPPS</span>
      <span id="table-meta">0 CELLS</span>
    </div>
    <div style="overflow-x:auto">
      <table>
        <thead>
          <tr>
            <th>Cell ID</th>
            <th class="num">UDP Port</th>
            <th class="num">Min X</th>
            <th class="num">Max X</th>
            <th class="num">Min Z</th>
            <th class="num">Max Z</th>
            <th class="num">Entities</th>
            <th class="num">Avg Tick (ms)</th>
            <th>State</th>
          </tr>
        </thead>
        <tbody id="cell-rows">
          <tr><td colspan="9" style="color:var(--muted)">Waiting for CellApp registrations...</td></tr>
        </tbody>
      </table>
    </div>
  </section>
</div>

<script>
(function () {
  'use strict';
  const canvas = document.getElementById('cluster-map');
  const ctx = canvas.getContext('2d');
  const statusDot = document.getElementById('status-dot');
  const statusText = document.getElementById('status-text');
  const elCells = document.getElementById('kpi-cells');
  const elClients = document.getElementById('kpi-clients');
  const elWsClients = document.getElementById('kpi-ws-clients');
  const elHandoffs = document.getElementById('kpi-handoffs');
  const elGhosts = document.getElementById('kpi-ghosts');
  const elRebalances = document.getElementById('kpi-rebalances');
  const elMapMeta = document.getElementById('map-meta');
  const elPorts = document.getElementById('meta-ports');
  const elPackets = document.getElementById('meta-packets');
  const elShift = document.getElementById('meta-shift');
  const elTableMeta = document.getElementById('table-meta');
  const elRows = document.getElementById('cell-rows');

  let latestState = null;
  const prevBounds = new Map();
  let shiftCount = 0;

  function resizeCanvas() {
    const rect = canvas.getBoundingClientRect();
    const dpr = window.devicePixelRatio || 1;
    const w = Math.max(320, Math.floor(rect.width * dpr));
    const h = Math.max(220, Math.floor(rect.height * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
  }

  function heatRgb(avgTickMs) {
    const stops = [
      [0.0, 34, 211, 238],
      [4.0, 74, 222, 128],
      [9.0, 250, 204, 21],
      [16.6, 239, 68, 68]
    ];
    const ms = Math.max(0, Number(avgTickMs) || 0);
    if (ms <= stops[0][0]) return [stops[0][1], stops[0][2], stops[0][3]];
    for (let i = 0; i < stops.length - 1; i++) {
      const a = stops[i];
      const b = stops[i + 1];
      if (ms <= b[0]) {
        const t = (ms - a[0]) / Math.max(1e-6, b[0] - a[0]);
        return [
          Math.round(a[1] + (b[1] - a[1]) * t),
          Math.round(a[2] + (b[2] - a[2]) * t),
          Math.round(a[3] + (b[3] - a[3]) * t)
        ];
      }
    }
    const last = stops[stops.length - 1];
    return [last[1], last[2], last[3]];
  }

  function niceStep(span) {
    const raw = span / 8.0;
    const steps = [5, 10, 20, 25, 50, 100, 200];
    for (let i = 0; i < steps.length; i++) {
      if (steps[i] >= raw) return steps[i];
    }
    return 250;
  }

  function drawMap() {
    resizeCanvas();
    const W = canvas.width;
    const H = canvas.height;
    const padL = 48;
    const padR = 22;
    const padT = 26;
    const padB = 34;

    ctx.clearRect(0, 0, W, H);
    ctx.fillStyle = '#070b10';
    ctx.fillRect(0, 0, W, H);

    const cells = (latestState && Array.isArray(latestState.cells)) ? latestState.cells : [];
    let minX = -100, maxX = 100, minZ = -100, maxZ = 100;
    if (cells.length > 0) {
      minX = Infinity; maxX = -Infinity;
      minZ = Infinity; maxZ = -Infinity;
      for (const c of cells) {
        minX = Math.min(minX, Number(c.min_x));
        maxX = Math.max(maxX, Number(c.max_x));
        minZ = Math.min(minZ, Number(c.min_z));
        maxZ = Math.max(maxZ, Number(c.max_z));
      }
      const spanX = Math.max(10, maxX - minX);
      const spanZ = Math.max(10, maxZ - minZ);
      minX -= spanX * 0.08;
      maxX += spanX * 0.08;
      minZ -= spanZ * 0.08;
      maxZ += spanZ * 0.08;
    }

    const plotW = W - padL - padR;
    const plotH = H - padT - padB;
    const scale = Math.min(plotW / (maxX - minX), plotH / (maxZ - minZ));
    const usedW = (maxX - minX) * scale;
    const usedH = (maxZ - minZ) * scale;
    const ox = padL + (plotW - usedW) * 0.5;
    const oy = padT + (plotH - usedH) * 0.5;

    function mapX(x) { return ox + (x - minX) * scale; }
    function mapY(z) { return oy + (maxZ - z) * scale; }

    // Plot border
    ctx.strokeStyle = '#1c2b3d';
    ctx.lineWidth = 1;
    ctx.strokeRect(ox, oy, usedW, usedH);

    // Coordinate grid
    const stepX = niceStep(maxX - minX);
    const stepZ = niceStep(maxZ - minZ);
    ctx.font = '11px ui-monospace, Menlo, Consolas, monospace';
    ctx.fillStyle = '#7488a3';
    ctx.strokeStyle = 'rgba(50, 74, 102, 0.45)';
    ctx.lineWidth = 1;

    const startGx = Math.ceil(minX / stepX) * stepX;
    for (let gx = startGx; gx <= maxX; gx += stepX) {
      const px = Math.round(mapX(gx)) + 0.5;
      ctx.beginPath();
      ctx.moveTo(px, oy);
      ctx.lineTo(px, oy + usedH);
      ctx.stroke();
      const label = Math.abs(gx) < 1e-6 ? '0' : String(Math.round(gx));
      ctx.fillText(label, px - 10, oy + usedH + 16);
    }
    const startGz = Math.ceil(minZ / stepZ) * stepZ;
    for (let gz = startGz; gz <= maxZ; gz += stepZ) {
      const py = Math.round(mapY(gz)) + 0.5;
      ctx.beginPath();
      ctx.moveTo(ox, py);
      ctx.lineTo(ox + usedW, py);
      ctx.stroke();
      const label = Math.abs(gz) < 1e-6 ? '0' : String(Math.round(gz));
      ctx.fillText(label, 8, py + 4);
    }

    // Axis captions
    ctx.fillStyle = '#93a7c4';
    ctx.fillText('X (m)', ox + usedW - 42, H - 8);
    ctx.fillText('Z+', 14, oy - 8);

    // Cells
    const nowMs = performance.now();
    for (const c of cells) {
      const x0 = mapX(Number(c.min_x));
      const x1 = mapX(Number(c.max_x));
      const y0 = mapY(Number(c.max_z));
      const y1 = mapY(Number(c.min_z));
      const rw = Math.max(2, x1 - x0);
      const rh = Math.max(2, y1 - y0);
      const rgb = heatRgb(c.avg_tick_ms);

      ctx.fillStyle = 'rgba(' + rgb[0] + ',' + rgb[1] + ',' + rgb[2] + ',0.17)';
      ctx.fillRect(x0, y0, rw, rh);

      const prev = prevBounds.get(c.id);
      const shifted = prev && (
        Math.abs(prev.min_x - c.min_x) > 0.01 ||
        Math.abs(prev.max_x - c.max_x) > 0.01 ||
        Math.abs(prev.min_z - c.min_z) > 0.01 ||
        Math.abs(prev.max_z - c.max_z) > 0.01
      );
      if (shifted) {
        // Draw previous partition outline briefly to visualize dynamic boundary shift.
        const px0 = mapX(prev.min_x);
        const px1 = mapX(prev.max_x);
        const py0 = mapY(prev.max_z);
        const py1 = mapY(prev.min_z);
        ctx.save();
        ctx.setLineDash([6, 4]);
        ctx.strokeStyle = 'rgba(232, 121, 249, 0.85)';
        ctx.lineWidth = 1.5;
        ctx.strokeRect(px0, py0, Math.max(2, px1 - px0), Math.max(2, py1 - py0));
        ctx.restore();
      }

      ctx.strokeStyle = 'rgb(' + rgb[0] + ',' + rgb[1] + ',' + rgb[2] + ')';
      ctx.lineWidth = 2;
      ctx.strokeRect(x0 + 0.5, y0 + 0.5, rw - 1, rh - 1);

      // Cell label block
      const label = 'CELL ' + c.id + '  ENT:' + c.entities + '  ' + Number(c.avg_tick_ms).toFixed(2) + 'ms';
      ctx.font = 'bold 12px ui-monospace, Menlo, Consolas, monospace';
      const tw = ctx.measureText(label).width;
      const lx = x0 + 8;
      const ly = y0 + 8;
      const boxW = Math.min(rw - 16, tw + 12);
      if (boxW > 30) {
        ctx.fillStyle = 'rgba(7, 11, 16, 0.76)';
        ctx.fillRect(lx, ly, boxW, 22);
        ctx.fillStyle = '#eaf2fb';
        ctx.fillText(label, lx + 6, ly + 15);
        ctx.font = '10px ui-monospace, Menlo, Consolas, monospace';
        ctx.fillStyle = '#9db1cc';
        ctx.fillText(
          'X[' + Number(c.min_x).toFixed(0) + ',' + Number(c.max_x).toFixed(0) + '] Z[' +
          Number(c.min_z).toFixed(0) + ',' + Number(c.max_z).toFixed(0) + ']',
          lx + 6, ly + 36
        );
      }
    }

    // Highlight active shifts for 1.5s window
    for (const c of cells) {
      const prev = prevBounds.get(c.id);
      if (prev && prev.highlight_until > nowMs) {
        const px0 = mapX(c.min_x + (prev.min_x - c.min_x));
        const py0 = mapY(c.max_z + (prev.max_z - c.max_z));
        const pw = (prev.max_x - prev.min_x) * scale;
        const ph = (prev.max_z - prev.min_z) * scale;
        if (Math.abs(prev.min_x - c.min_x) > 0.01 || Math.abs(prev.max_x - c.max_x) > 0.01 ||
            Math.abs(prev.min_z - c.min_z) > 0.01 || Math.abs(prev.max_z - c.max_z) > 0.01) {
          ctx.save();
          ctx.setLineDash([6, 4]);
          ctx.strokeStyle = 'rgba(232, 121, 249, 0.85)';
          ctx.lineWidth = 1.5;
          ctx.strokeRect(px0, py0, Math.max(2, pw), Math.max(2, ph));
          ctx.restore();
        }
      }
    }

    if (cells.length === 0) {
      ctx.fillStyle = '#8b9bb4';
      ctx.font = '14px ui-monospace, Menlo, Consolas, monospace';
      ctx.fillText('NO CELLAPP NODES REGISTERED YET', ox + 24, oy + usedH * 0.5);
    }
  }

  function updateTable(state) {
    const cells = Array.isArray(state.cells) ? state.cells : [];
    elTableMeta.textContent = cells.length + ' CELL' + (cells.length === 1 ? '' : 'S');
    if (cells.length === 0) {
      elRows.innerHTML = '<tr><td colspan="9" style="color:var(--muted)">No CellApps registered</td></tr>';
      return;
    }
    const sorted = cells.slice().sort(function (a, b) { return Number(a.id) - Number(b.id); });
    let html = '';
    for (const c of sorted) {
      const ms = Number(c.avg_tick_ms) || 0;
      let badgeClass = 'ok';
      let badgeText = 'NOMINAL';
      if (ms >= 12.0) { badgeClass = 'hot'; badgeText = 'HOT'; }
      else if (ms >= 6.0) { badgeClass = 'warn'; badgeText = 'BUSY'; }
      html += '<tr>' +
        '<td><strong>#' + c.id + '</strong></td>' +
        '<td class="num">' + c.port + '</td>' +
        '<td class="num">' + Number(c.min_x).toFixed(2) + '</td>' +
        '<td class="num">' + Number(c.max_x).toFixed(2) + '</td>' +
        '<td class="num">' + Number(c.min_z).toFixed(2) + '</td>' +
        '<td class="num">' + Number(c.max_z).toFixed(2) + '</td>' +
        '<td class="num">' + c.entities + '</td>' +
        '<td class="num">' + ms.toFixed(3) + '</td>' +
        '<td><span class="badge ' + badgeClass + '">' + badgeText + '</span></td>' +
        '</tr>';
    }
    elRows.innerHTML = html;
  }

  function applyState(state) {
    latestState = state;
    const cells = Array.isArray(state.cells) ? state.cells : [];
    const metrics = state.metrics || {};

    // Detect dynamic boundary shifts.
    const nowMs = performance.now();
    for (const c of cells) {
      const prev = prevBounds.get(c.id);
      if (prev) {
        const moved =
          Math.abs(prev.min_x - c.min_x) > 0.01 ||
          Math.abs(prev.max_x - c.max_x) > 0.01 ||
          Math.abs(prev.min_z - c.min_z) > 0.01 ||
          Math.abs(prev.max_z - c.max_z) > 0.01;
        if (moved) {
          shiftCount += 1;
          prev.highlight_until = nowMs + 1500;
        }
      }
      prevBounds.set(c.id, {
        min_x: Number(c.min_x),
        max_x: Number(c.max_x),
        min_z: Number(c.min_z),
        max_z: Number(c.max_z),
        highlight_until: prev ? prev.highlight_until : 0
      });
    }

    elCells.textContent = String(cells.length);
    elClients.textContent = String(state.connected_clients || 0);
    elWsClients.textContent = String(state.ws_clients || 0);
    elHandoffs.textContent = String(metrics.handoffs_completed || 0);
    elGhosts.textContent = String(metrics.ghost_syncs_sent || 0);
    elRebalances.textContent = String(metrics.boundary_rebalances || 0);

    elMapMeta.textContent = 'T=' + Number(state.time_s || 0).toFixed(1) + 's | ' + cells.length + ' CELLS';
    elPorts.textContent = 'UDP: ' + state.client_port + ' | CLUSTER: ' + state.cluster_port + ' | WS: ' + state.ws_port;
    elPackets.textContent = 'PKT OUT: ' + (metrics.packets_sent || 0) + ' | PKT IN: ' + (metrics.packets_received || 0);
    elShift.textContent = 'BORDER SHIFTS: ' + shiftCount;

    updateTable(state);
    drawMap();
  }

  function refreshState() {
    fetch('/api/state')
      .then(function (resp) {
        if (!resp.ok) throw new Error('HTTP ' + resp.status);
        return resp.json();
      })
      .then(function (data) {
        statusDot.classList.remove('err');
        statusText.textContent = 'LIVE / 500MS POLL';
        applyState(data);
      })
      .catch(function () {
        statusDot.classList.add('err');
        statusText.textContent = 'TELEMETRY OFFLINE';
        drawMap();
      });
  }

  window.addEventListener('resize', drawMap);
  drawMap();
  refreshState();
  setInterval(refreshState, 500);
})();
</script>
</body>
</html>
)HTML";
}

}  // namespace shooter::net
