// SPDX-License-Identifier: AGPL-3.0-only
#include "net/ws_bridge.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

[[nodiscard]] std::uint64_t steadyClockMicros() noexcept {
  const auto now = std::chrono::steady_clock::now();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          now.time_since_epoch())
          .count());
}

#ifndef __EMSCRIPTEN__
#ifdef _WIN32
using SockLen = int;
constexpr int kSendFlags = 0;
#else
using SockLen = socklen_t;
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
#endif

constexpr double kClientTimeoutS = 10.0;
constexpr std::size_t kMaxRxBufferBytes = 1u << 20;  // 1 MiB
constexpr std::size_t kMaxFramePayloadBytes = 1u << 20;  // 1 MiB

[[nodiscard]] bool equalsIgnoreCaseAscii(std::string_view a,
                                         std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0u; i < a.size(); ++i) {
    char ca = a[i];
    char cb = b[i];
    if (ca >= 'A' && ca <= 'Z') {
      ca = static_cast<char>(ca - 'A' + 'a');
    }
    if (cb >= 'A' && cb <= 'Z') {
      cb = static_cast<char>(cb - 'A' + 'a');
    }
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

// FIPS 180-4 SHA-1 for the RFC 6455 opening handshake.
[[nodiscard]] std::array<std::uint8_t, 20> sha1Digest(std::string_view text) {
  std::vector<std::uint8_t> msg(text.begin(), text.end());
  const std::uint64_t bit_len = static_cast<std::uint64_t>(msg.size()) * 8u;
  msg.push_back(0x80u);
  while ((msg.size() % 64u) != 56u) {
    msg.push_back(0u);
  }
  for (int shift = 56; shift >= 0; shift -= 8) {
    msg.push_back(static_cast<std::uint8_t>((bit_len >> shift) & 0xFFu));
  }

  std::uint32_t h[5] = {
      0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  auto rol = [](std::uint32_t v, std::uint32_t n) noexcept {
    return (v << n) | (v >> (32u - n));
  };

  for (std::size_t offset = 0u; offset < msg.size(); offset += 64u) {
    std::uint32_t w[80]{};
    for (std::size_t i = 0u; i < 16u; ++i) {
      w[i] = (static_cast<std::uint32_t>(msg[offset + i * 4u]) << 24u) |
             (static_cast<std::uint32_t>(msg[offset + i * 4u + 1u]) << 16u) |
             (static_cast<std::uint32_t>(msg[offset + i * 4u + 2u]) << 8u) |
             static_cast<std::uint32_t>(msg[offset + i * 4u + 3u]);
    }
    for (std::size_t i = 16u; i < 80u; ++i) {
      w[i] = rol(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
    }
    std::uint32_t a = h[0];
    std::uint32_t b = h[1];
    std::uint32_t c = h[2];
    std::uint32_t d = h[3];
    std::uint32_t e = h[4];
    for (std::size_t i = 0u; i < 80u; ++i) {
      std::uint32_t f = 0u;
      std::uint32_t k = 0u;
      if (i < 20u) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999u;
      } else if (i < 40u) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1u;
      } else if (i < 60u) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCu;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6u;
      }
      const std::uint32_t temp = rol(a, 5u) + f + e + k + w[i];
      e = d;
      d = c;
      c = rol(b, 30u);
      b = a;
      a = temp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }

  std::array<std::uint8_t, 20> digest{};
  for (std::size_t i = 0u; i < 20u; ++i) {
    digest[i] = static_cast<std::uint8_t>(
        (h[i / 4u] >> (24u - (i % 4u) * 8u)) & 0xFFu);
  }
  return digest;
}

[[nodiscard]] std::string base64Encode(const std::uint8_t* data,
                                       std::size_t len) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2u) / 3u) * 4u);
  for (std::size_t i = 0u; i < len; i += 3u) {
    const std::uint32_t b0 = data[i];
    const std::uint32_t b1 = (i + 1u < len) ? data[i + 1u] : 0u;
    const std::uint32_t b2 = (i + 2u < len) ? data[i + 2u] : 0u;
    const std::uint32_t triple = (b0 << 16u) | (b1 << 8u) | b2;
    out.push_back(kTable[(triple >> 18u) & 0x3Fu]);
    out.push_back(kTable[(triple >> 12u) & 0x3Fu]);
    out.push_back((i + 1u < len) ? kTable[(triple >> 6u) & 0x3Fu] : '=');
    out.push_back((i + 2u < len) ? kTable[triple & 0x3Fu] : '=');
  }
  return out;
}

[[nodiscard]] std::string computeWsAccept(std::string_view key) {
  std::string combined(key);
  combined += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  const std::array<std::uint8_t, 20> digest = sha1Digest(combined);
  return base64Encode(digest.data(), digest.size());
}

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

bool sendAllTcp(int fd, const std::uint8_t* data, std::size_t size) {
  if (fd < 0 || (data == nullptr && size > 0u)) {
    return false;
  }
  std::size_t sent_total = 0u;
  while (sent_total < size) {
    const std::size_t remaining = size - sent_total;
#ifdef _WIN32
    const int n = ::send(static_cast<SOCKET>(fd),
                         reinterpret_cast<const char*>(data + sent_total),
                         static_cast<int>(remaining), kSendFlags);
#else
    const ssize_t n =
        ::send(fd, data + sent_total, remaining, kSendFlags);
#endif
    if (n > 0) {
      sent_total += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0) {
#ifndef _WIN32
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        pollfd pfd{fd, POLLOUT, 0};
        if (::poll(&pfd, 1, 20) > 0) {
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

// Returns > 0 bytes read, 0 if nothing is available right now, -1 on EOF/error.
int recvRaw(int fd, std::uint8_t* buf, std::size_t cap) noexcept {
#ifdef _WIN32
  const int n = ::recv(static_cast<SOCKET>(fd),
                       reinterpret_cast<char*>(buf),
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

bool sendControlFrame(int fd,
                      std::uint8_t opcode,
                      const std::uint8_t* data,
                      std::size_t size) {
  if (fd < 0 || size > 125u || (data == nullptr && size > 0u)) {
    return false;
  }
  std::uint8_t frame[2u + 125u];
  frame[0] = static_cast<std::uint8_t>(0x80u | (opcode & 0x0Fu));
  frame[1] = static_cast<std::uint8_t>(size);
  for (std::size_t i = 0u; i < size; ++i) {
    frame[2u + i] = data[i];
  }
  return sendAllTcp(fd, frame, size + 2u);
}

Vec3 pickSpawnPos(const AuthoritativeCellWorld& world) noexcept {
  for (std::uint32_t slot = 0u; slot < 16u; ++slot) {
    const double spawn_x = -6.0 + static_cast<double>(slot) * 1.5;
    const Vec3 candidate{spawn_x, 0.0, 14.0};
    bool occupied = false;
    for (const auto& p : world.players()) {
      if (lengthSq(p.character.position - candidate) < 1.0) {
        occupied = true;
        break;
      }
    }
    if (!occupied) {
      return candidate;
    }
  }
  return Vec3{-6.0, 0.0, 17.0};
}
#endif  // !__EMSCRIPTEN__

}  // namespace

#ifdef __EMSCRIPTEN__

WsServerBridge::~WsServerBridge() = default;

bool WsServerBridge::start(std::uint16_t, bool, std::string* why) {
  if (why != nullptr) {
    *why = "WsServerBridge is unavailable in WebAssembly builds";
  }
  return false;
}

void WsServerBridge::stop() {
  listen_fd_ = -1;
  local_port_ = 0u;
  clients_.clear();
}

std::size_t WsServerBridge::connectedClientCount() const noexcept {
  return 0u;
}

void WsServerBridge::poll(double, AuthoritativeCellWorld&) {}

void WsServerBridge::broadcastTick(double, const AuthoritativeCellWorld&) {}

#else

WsServerBridge::~WsServerBridge() {
  stop();
}

bool WsServerBridge::start(std::uint16_t port,
                           bool loopback_only,
                           std::string* why) {
  stop();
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
                   static_cast<SockLen>(sizeof(reuse))) != 0) {
    if (why != nullptr) {
      *why = "setsockopt SO_REUSEADDR failed";
    }
    closeFd(sock);
    return false;
  }

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);

  if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr),
             static_cast<SockLen>(sizeof(addr))) != 0) {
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
  SockLen bound_len = static_cast<SockLen>(sizeof(bound));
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
  next_ws_client_id_ = 10001u;
  clients_.clear();
  return true;
}

void WsServerBridge::stop() {
  for (WsClient& c : clients_) {
    if (c.fd >= 0) {
      closeFd(c.fd);
      c.fd = -1;
    }
  }
  clients_.clear();
  if (listen_fd_ >= 0) {
    closeFd(listen_fd_);
    listen_fd_ = -1;
  }
  local_port_ = 0u;
}

std::size_t WsServerBridge::connectedClientCount() const noexcept {
  std::size_t count = 0u;
  for (const WsClient& c : clients_) {
    if (c.fd >= 0 && c.handshake_done && c.client_id != 0u &&
        c.entity_id != kInvalidEntityId) {
      count += 1u;
    }
  }
  return count;
}

void WsServerBridge::handleHandshake(WsClient& c) {
  if (c.fd < 0 || c.handshake_done) {
    return;
  }
  static constexpr std::uint8_t kHeaderEnd[4] = {'\r', '\n', '\r', '\n'};
  const auto it =
      std::search(c.rx_buf.begin(), c.rx_buf.end(), kHeaderEnd, kHeaderEnd + 4);
  if (it == c.rx_buf.end()) {
    if (c.rx_buf.size() > 16384u) {
      closeFd(c.fd);
      c.fd = -1;
      c.rx_buf.clear();
    }
    return;
  }

  const std::size_t header_len =
      static_cast<std::size_t>(it - c.rx_buf.begin());
  const std::string_view req(
      reinterpret_cast<const char*>(c.rx_buf.data()), header_len);
  const std::size_t first_crlf = req.find("\r\n");
  if (first_crlf == std::string_view::npos) {
    closeFd(c.fd);
    c.fd = -1;
    c.rx_buf.clear();
    return;
  }

  std::string ws_key;
  std::size_t line_start = first_crlf + 2u;
  while (line_start < req.size()) {
    const std::size_t crlf = req.find("\r\n", line_start);
    const std::string_view line =
        (crlf == std::string_view::npos)
            ? req.substr(line_start)
            : req.substr(line_start, crlf - line_start);
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos) {
      const std::string_view name = line.substr(0u, colon);
      if (equalsIgnoreCaseAscii(name, "Sec-WebSocket-Key")) {
        std::string_view val = line.substr(colon + 1u);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
          val.remove_prefix(1u);
        }
        while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) {
          val.remove_suffix(1u);
        }
        ws_key.assign(val.data(), val.size());
        break;
      }
    }
    if (crlf == std::string_view::npos) {
      break;
    }
    line_start = crlf + 2u;
  }

  if (ws_key.empty()) {
    static constexpr char kBad[] =
        "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
    (void)sendAllTcp(c.fd, reinterpret_cast<const std::uint8_t*>(kBad),
                     sizeof(kBad) - 1u);
    closeFd(c.fd);
    c.fd = -1;
    c.rx_buf.clear();
    return;
  }

  const std::string accept = computeWsAccept(ws_key);
  std::string resp;
  resp += "HTTP/1.1 101 Switching Protocols\r\n";
  resp += "Upgrade: websocket\r\n";
  resp += "Connection: Upgrade\r\n";
  resp += "Sec-WebSocket-Accept: ";
  resp += accept;
  resp += "\r\n\r\n";

  if (!sendAllTcp(c.fd, reinterpret_cast<const std::uint8_t*>(resp.data()),
                  resp.size())) {
    closeFd(c.fd);
    c.fd = -1;
    c.rx_buf.clear();
    return;
  }

  c.rx_buf.erase(c.rx_buf.begin(),
                 c.rx_buf.begin() +
                     static_cast<std::ptrdiff_t>(header_len + 4u));
  c.handshake_done = true;
  c.last_heard_s = 0.0;
}

void WsServerBridge::handleBinaryPayload(
    WsClient& c,
    const std::vector<std::uint8_t>& payload,
    double now_s,
    AuthoritativeCellWorld& world) {
  if (payload.empty()) {
    return;
  }
  BitReader in(payload.data(), payload.size());
  PacketHeader hdr{};
  if (!readPacketHeader(in, hdr)) {
    return;
  }

  switch (hdr.type) {
    case PacketType::ClientHello: {
      ClientHelloPacket hello{};
      if (!decodeClientHello(in, hello)) {
        return;
      }
      if (c.client_id != 0u && c.entity_id != kInvalidEntityId) {
        c.last_heard_s = now_s;
        Vec3 spawn_pos = pickSpawnPos(world);
        if (const auto* slot = world.findPlayer(c.entity_id)) {
          spawn_pos = slot->character.position;
        }
        BitWriter body;
        const ServerWelcomePacket welcome{
            .assigned_client_id = c.client_id,
            .assigned_entity_id = c.entity_id,
            .tick_hz = kDefaultTickHz,
            .spawn_position = spawn_pos,
        };
        encodeServerWelcome(welcome, body);
        sendPacket(c, PacketType::ServerWelcome, body);
        return;
      }

      const std::uint16_t assigned_id = next_ws_client_id_++;
      if (next_ws_client_id_ == 0u) {
        next_ws_client_id_ = 1u;
      }
      const Vec3 spawn_pos = pickSpawnPos(world);
      const EntityId entity_id =
          world.spawnPlayer(spawn_pos, hello.requested_team);

      c.client_id = assigned_id;
      c.entity_id = entity_id;
      c.last_heard_s = now_s;
      c.acked_snapshot_tick = 0u;
      c.sent_snapshots.clear();

      BitWriter body;
      const ServerWelcomePacket welcome{
          .assigned_client_id = assigned_id,
          .assigned_entity_id = entity_id,
          .tick_hz = kDefaultTickHz,
          .spawn_position = spawn_pos,
      };
      encodeServerWelcome(welcome, body);
      sendPacket(c, PacketType::ServerWelcome, body);
      break;
    }

    case PacketType::ClientInput: {
      ClientInputPacket inp{};
      if (!decodeClientInputPacket(in, inp)) {
        return;
      }
      if (hdr.client_id != c.client_id || c.entity_id == kInvalidEntityId) {
        return;
      }
      c.last_heard_s = now_s;
      if (inp.acked_snapshot_tick > c.acked_snapshot_tick) {
        c.acked_snapshot_tick = inp.acked_snapshot_tick;
      }
      world.submitInput(c.entity_id, inp.cmd);
      break;
    }

    case PacketType::Ping: {
      PingPongPacket ping{};
      if (!decodePingPong(in, ping)) {
        return;
      }
      c.last_heard_s = now_s;
      BitWriter body;
      encodePingPong(ping, body);
      sendPacket(c, PacketType::Pong, body);
      break;
    }

    case PacketType::Disconnect: {
      if (hdr.client_id == c.client_id) {
        if (c.entity_id != kInvalidEntityId) {
          world.removePlayer(c.entity_id);
          c.entity_id = kInvalidEntityId;
        }
        c.client_id = 0u;
        c.sent_snapshots.clear();
        c.rx_buf.clear();
        if (c.fd >= 0) {
          closeFd(c.fd);
          c.fd = -1;
        }
      }
      break;
    }

    default:
      break;
  }
}

bool WsServerBridge::parseFrames(WsClient& c,
                                 double now_s,
                                 AuthoritativeCellWorld& world) {
  std::size_t offset = 0u;
  while (c.fd >= 0 && c.rx_buf.size() - offset >= 2u) {
    const std::uint8_t b0 = c.rx_buf[offset];
    const std::uint8_t b1 = c.rx_buf[offset + 1u];
    const bool fin = (b0 & 0x80u) != 0u;
    const std::uint8_t opcode = static_cast<std::uint8_t>(b0 & 0x0Fu);
    const bool masked = (b1 & 0x80u) != 0u;
    std::uint64_t payload_len = static_cast<std::uint64_t>(b1 & 0x7Fu);
    std::size_t header_len = 2u;

    if (payload_len == 126u) {
      if (c.rx_buf.size() - offset < 4u) {
        break;
      }
      payload_len = (static_cast<std::uint64_t>(c.rx_buf[offset + 2u]) << 8u) |
                    static_cast<std::uint64_t>(c.rx_buf[offset + 3u]);
      header_len = 4u;
    } else if (payload_len == 127u) {
      if (c.rx_buf.size() - offset < 10u) {
        break;
      }
      payload_len = 0u;
      for (std::size_t i = 0u; i < 8u; ++i) {
        payload_len = (payload_len << 8u) |
                      static_cast<std::uint64_t>(c.rx_buf[offset + 2u + i]);
      }
      header_len = 10u;
    }

    if (payload_len > kMaxFramePayloadBytes) {
      return false;
    }

    std::size_t mask_offset = header_len;
    if (masked) {
      header_len += 4u;
    }
    const std::size_t total_len =
        header_len + static_cast<std::size_t>(payload_len);
    if (c.rx_buf.size() - offset < total_len) {
      break;
    }

    std::vector<std::uint8_t> payload(total_len - header_len);
    if (payload_len > 0u) {
      const std::uint8_t* src = c.rx_buf.data() + offset + header_len;
      if (masked) {
        const std::uint8_t* mask = c.rx_buf.data() + offset + mask_offset;
        for (std::size_t i = 0u; i < payload.size(); ++i) {
          payload[i] = static_cast<std::uint8_t>(src[i] ^ mask[i % 4u]);
        }
      } else {
        std::copy(src, src + payload.size(), payload.begin());
      }
    }

    offset += total_len;

    if (opcode == 0x8u) {
      std::uint8_t close_code[2] = {0x03u, 0xE8u};
      std::size_t close_len = 0u;
      if (payload.size() >= 2u) {
        close_code[0] = payload[0];
        close_code[1] = payload[1];
        close_len = 2u;
      }
      (void)sendControlFrame(c.fd, 0x8u, close_code, close_len);
      c.rx_buf.clear();
      return false;
    }
    if (opcode == 0x9u) {
      (void)sendControlFrame(c.fd, 0xAu, payload.data(), payload.size());
      continue;
    }
    if (opcode == 0xAu) {
      continue;
    }
    if (opcode == 0x2u && fin) {
      handleBinaryPayload(c, payload, now_s, world);
    }
  }

  if (offset > 0u && offset <= c.rx_buf.size()) {
    c.rx_buf.erase(c.rx_buf.begin(),
                   c.rx_buf.begin() + static_cast<std::ptrdiff_t>(offset));
  }
  return c.fd >= 0;
}

bool WsServerBridge::sendBinaryFrame(int fd,
                                     const std::uint8_t* data,
                                     std::size_t size) {
  if (fd < 0 || (data == nullptr && size > 0u)) {
    return false;
  }
  std::vector<std::uint8_t> frame;
  frame.reserve(size + 10u);
  frame.push_back(0x82u);  // FIN=1, opcode=0x2 (binary)
  if (size < 126u) {
    frame.push_back(static_cast<std::uint8_t>(size));
  } else if (size <= 0xFFFFu) {
    frame.push_back(126u);
    frame.push_back(static_cast<std::uint8_t>((size >> 8u) & 0xFFu));
    frame.push_back(static_cast<std::uint8_t>(size & 0xFFu));
  } else {
    frame.push_back(127u);
    const std::uint64_t n64 = static_cast<std::uint64_t>(size);
    for (int shift = 56; shift >= 0; shift -= 8) {
      frame.push_back(static_cast<std::uint8_t>((n64 >> shift) & 0xFFu));
    }
  }
  if (size > 0u) {
    frame.insert(frame.end(), data, data + size);
  }
  return sendAllTcp(fd, frame.data(), frame.size());
}

void WsServerBridge::sendPacket(WsClient& c,
                                PacketType type,
                                const BitWriter& body) {
  if (c.fd < 0 || !c.handshake_done) {
    return;
  }
  BitWriter out;
  out.clear();
  const PacketHeader hdr{
      .magic = kPacketMagic,
      .version = kProtocolVersion,
      .type = type,
      .client_id = c.client_id,
  };
  writePacketHeader(hdr, out);
  for (std::uint8_t byte : body.bytes()) {
    out.writeU8(byte);
  }
  (void)sendBinaryFrame(c.fd, out.bytes().data(), out.bytes().size());
}

const WorldSnapshotPacket* WsServerBridge::findBaseline(
    const WsClient& c, Tick tick) const noexcept {
  if (tick == 0u) {
    return nullptr;
  }
  for (auto it = c.sent_snapshots.rbegin(); it != c.sent_snapshots.rend();
       ++it) {
    if (it->server_tick == tick) {
      return &(*it);
    }
  }
  return nullptr;
}

void WsServerBridge::poll(double now_s, AuthoritativeCellWorld& world) {
  if (listen_fd_ < 0) {
    return;
  }

  auto close_client = [&](WsClient& c) {
    if (c.entity_id != kInvalidEntityId) {
      world.removePlayer(c.entity_id);
      c.entity_id = kInvalidEntityId;
    }
    c.client_id = 0u;
    c.handshake_done = false;
    c.sent_snapshots.clear();
    c.rx_buf.clear();
    if (c.fd >= 0) {
      closeFd(c.fd);
      c.fd = -1;
    }
  };

  // 1) Accept new non-blocking TCP connections.
  for (int i = 0; i < 64; ++i) {
    sockaddr_in peer{};
    SockLen peer_len = static_cast<SockLen>(sizeof(peer));
    const int fd = static_cast<int>(
        ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len));
    if (fd < 0) {
      break;
    }
    (void)setNonBlocking(fd);
    const int nodelay = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&nodelay),
                       static_cast<SockLen>(sizeof(nodelay)));
    WsClient c{};
    c.fd = fd;
    c.last_heard_s = now_s;
    clients_.push_back(std::move(c));
  }

  // 2) Drain sockets, perform handshakes, decode binary frames.
  std::uint8_t buf[4096];
  for (WsClient& c : clients_) {
    if (c.fd < 0) {
      continue;
    }

    // Drain available bytes: 1 = still open, 0 = EOF, -1 = error/overflow.
    int read_state = 1;
    for (int i = 0; i < 32; ++i) {
      const int n = recvRaw(c.fd, buf, sizeof(buf));
      if (n > 0) {
        c.rx_buf.insert(c.rx_buf.end(), buf,
                        buf + static_cast<std::size_t>(n));
        if (c.rx_buf.size() > kMaxRxBufferBytes) {
          read_state = -1;
          break;
        }
        continue;
      }
      if (n == 0) {
        break;
      }
      read_state = 0;
      break;
    }
    if (read_state < 0) {
      close_client(c);
      continue;
    }

    if (!c.handshake_done) {
      if (c.last_heard_s <= 0.0) {
        c.last_heard_s = now_s;
      }
      handleHandshake(c);
      if (c.fd < 0) {
        continue;
      }
      if (!c.handshake_done) {
        if (read_state == 0 || (now_s - c.last_heard_s) > kClientTimeoutS) {
          close_client(c);
        }
        continue;
      }
      c.last_heard_s = now_s;
    }

    if (!c.rx_buf.empty()) {
      if (!parseFrames(c, now_s, world)) {
        close_client(c);
        continue;
      }
    }

    if (c.fd >= 0 &&
        (read_state == 0 || (now_s - c.last_heard_s) > kClientTimeoutS)) {
      close_client(c);
    }
  }

  clients_.erase(
      std::remove_if(clients_.begin(), clients_.end(),
                     [](const WsClient& c) { return c.fd < 0; }),
      clients_.end());
}

void WsServerBridge::broadcastTick(double now_s,
                                   const AuthoritativeCellWorld& world) {
  (void)now_s;
  if (listen_fd_ < 0) {
    return;
  }

  ServerCombatEventsPacket combat{};
  combat.server_tick = world.currentTick();
  combat.shots.reserve(world.lastTickShots().size());
  for (const auto& shot : world.lastTickShots()) {
    ShotFiredNetEvent ev{};
    ev.shooter_id = shot.shooter_id;
    ev.weapon_id = shot.weapon_id;
    ev.muzzle_pos = shot.muzzle_pos;
    ev.dir = shot.dir;
    combat.shots.push_back(ev);
  }
  combat.tracers = world.lastTickTracers();
  combat.impacts = world.lastTickImpacts();
  combat.detonations = world.lastTickDetonations();

  const bool has_combat_events =
      !combat.shots.empty() || !combat.tracers.empty() ||
      !combat.impacts.empty() || !combat.detonations.empty();

  BitWriter combat_body;
  if (has_combat_events) {
    encodeCombatEvents(combat, combat_body);
  }

  for (WsClient& c : clients_) {
    if (c.fd < 0 || !c.handshake_done || c.entity_id == kInvalidEntityId) {
      continue;
    }
    const WorldSnapshotPacket snap = world.buildSnapshotFor(c.entity_id);
    const WorldSnapshotPacket* baseline =
        findBaseline(c, c.acked_snapshot_tick);

    BitWriter snap_body;
    encodeDeltaSnapshot(snap, baseline, snap_body);

    c.sent_snapshots.push_back(snap);
    while (c.sent_snapshots.size() > 32u) {
      c.sent_snapshots.pop_front();
    }

    sendPacket(c, PacketType::ServerSnapshotDelta, snap_body);
    if (has_combat_events) {
      sendPacket(c, PacketType::ServerCombatEvents, combat_body);
    }
  }
}

#endif  // __EMSCRIPTEN__

#if SH_HAS_PROGRESSIVE_ENGINE

bool WsShooterClient::isSocketOpen() const noexcept {
  return ws_ != nullptr && ws_->readyState() == 1;
}

bool WsShooterClient::connect(const std::string& ws_url, std::uint8_t team_id) {
  disconnect();

  ws_ = fs::plat::openWebSocket(ws_url);
  if (!ws_) {
    return false;
  }

  welcomed_ = false;
  client_id_ = 0u;
  local_entity_id_ = kInvalidEntityId;
  team_id_ = team_id;
  nonce_ = static_cast<std::uint32_t>(steadyClockMicros() & 0x7FFFFFFFu) | 1u;
  last_hello_s_ = -10.0;
  rtt_ms_ = 0.0;
  ping_token_ = 1u;
  last_received_snap_tick_ = 0u;
  rx_queue_.clear();
  received_snapshots_.clear();
  pending_world_events_.clear();
  pending_chat_messages_.clear();
  predicted_ = PredictedClient{};
  bytes_sent_ = 0u;
  bytes_received_ = 0u;

  ws_->onopen = [this]() { last_hello_s_ = -10.0; };
  ws_->onbinary = [this](const std::vector<std::uint8_t>& bytes) {
    rx_queue_.push_back(bytes);
  };
  ws_->onclose = [this](int, const std::string&) { welcomed_ = false; };
  return true;
}

void WsShooterClient::disconnect() {
  if (ws_) {
    if (isSocketOpen() && client_id_ != 0u) {
      sendPacket(PacketType::Disconnect, BitWriter{});
    }
    ws_->onopen = {};
    ws_->onbinary = {};
    ws_->onmessage = {};
    ws_->onclose = {};
    ws_->onerror = {};
    ws_->close(1000, "");
    ws_.reset();
  }
  welcomed_ = false;
  client_id_ = 0u;
  local_entity_id_ = kInvalidEntityId;
  last_received_snap_tick_ = 0u;
  rx_queue_.clear();
  received_snapshots_.clear();
  pending_world_events_.clear();
  pending_chat_messages_.clear();
}

void WsShooterClient::sendPacket(PacketType type, const BitWriter& body) {
  if (!isSocketOpen()) {
    return;
  }
  BitWriter out;
  out.clear();
  const PacketHeader hdr{
      .magic = kPacketMagic,
      .version = kProtocolVersion,
      .type = type,
      .client_id = client_id_,
  };
  writePacketHeader(hdr, out);
  for (std::uint8_t byte : body.bytes()) {
    out.writeU8(byte);
  }
  ws_->sendBinary(out.bytes().data(), out.bytes().size());
  bytes_sent_ += static_cast<std::uint64_t>(out.bytes().size());
}

void WsShooterClient::sendHello(double now_s) {
  if (!isSocketOpen()) {
    return;
  }
  BitWriter body;
  const ClientHelloPacket hello{
      .client_nonce = nonce_,
      .requested_team = team_id_,
  };
  encodeClientHello(hello, body);
  sendPacket(PacketType::ClientHello, body);
  last_hello_s_ = now_s;
}

const WorldSnapshotPacket* WsShooterClient::findReceivedSnapshot(
    Tick tick) const noexcept {
  if (tick == 0u) {
    return nullptr;
  }
  for (const auto& snap : received_snapshots_) {
    if (snap.server_tick == tick) {
      return &snap;
    }
  }
  return nullptr;
}

void WsShooterClient::poll(double now_s,
                           const spatial::Bvh3D& world,
                           std::vector<ServerCombatEventsPacket>& out_events) {
  if (!ws_) {
    return;
  }

  if (!welcomed_ &&
      (last_hello_s_ < 0.0 || (now_s - last_hello_s_) >= 0.25)) {
    sendHello(now_s);
  }

  while (!rx_queue_.empty()) {
    std::vector<std::uint8_t> payload = std::move(rx_queue_.front());
    rx_queue_.pop_front();
    if (payload.empty()) {
      continue;
    }
    bytes_received_ += static_cast<std::uint64_t>(payload.size());

    BitReader in(payload.data(), payload.size());
    PacketHeader hdr{};
    if (!readPacketHeader(in, hdr)) {
      continue;
    }

    switch (hdr.type) {
      case PacketType::ServerWelcome: {
        ServerWelcomePacket welcome{};
        if (!decodeServerWelcome(in, welcome)) {
          continue;
        }
        const bool was_welcomed = welcomed_;
        welcomed_ = true;
        client_id_ = welcome.assigned_client_id;
        if (!was_welcomed ||
            local_entity_id_ != welcome.assigned_entity_id) {
          local_entity_id_ = welcome.assigned_entity_id;
          predicted_.init(local_entity_id_, welcome.spawn_position);
        }
        break;
      }

      case PacketType::ServerSnapshotDelta: {
        BitReader peek = in;
        (void)peek.readU32();  // server_tick
        (void)peek.readU64();  // server_time_s
        (void)peek.readU32();  // last_processed_input_seq
        const bool has_baseline = peek.readBool();
        Tick baseline_tick = 0u;
        if (has_baseline) {
          baseline_tick = peek.readU32();
        }
        if (peek.overflow()) {
          continue;
        }
        const WorldSnapshotPacket* baseline =
            has_baseline ? findReceivedSnapshot(baseline_tick) : nullptr;
        if (has_baseline && baseline == nullptr) {
          continue;
        }

        WorldSnapshotPacket decoded{};
        if (!decodeDeltaSnapshot(in, baseline, decoded)) {
          continue;
        }

        last_received_snap_tick_ = decoded.server_tick;
        received_snapshots_.push_back(decoded);
        while (received_snapshots_.size() > 32u) {
          received_snapshots_.pop_front();
        }
        predicted_.applyServerSnapshot(decoded, world);
        break;
      }

      case PacketType::ServerCombatEvents: {
        ServerCombatEventsPacket ev{};
        if (decodeCombatEvents(in, ev)) {
          out_events.push_back(std::move(ev));
        }
        break;
      }

      case PacketType::ServerWorldEvents: {
        ServerWorldEventsPacket ev{};
        if (decodeWorldEvents(in, ev)) {
          pending_world_events_.push_back(std::move(ev));
        }
        break;
      }

      case PacketType::ChatMessage: {
        ChatMessagePacket msg{};
        if (decodeChatMessage(in, msg)) {
          pending_chat_messages_.push_back(std::move(msg));
        }
        break;
      }

      case PacketType::Pong: {
        PingPongPacket pong{};
        if (!decodePingPong(in, pong)) {
          continue;
        }
        const std::uint64_t now_us = steadyClockMicros();
        if (now_us >= pong.timestamp_us) {
          const double sample_ms =
              static_cast<double>(now_us - pong.timestamp_us) * 1e-3;
          if (rtt_ms_ <= 0.0) {
            rtt_ms_ = sample_ms;
          } else {
            rtt_ms_ = rtt_ms_ * 0.75 + sample_ms * 0.25;
          }
        }
        break;
      }

      default:
        break;
    }
  }
}

InputCmd WsShooterClient::sendInputTick(const InputCmd& raw_input,
                                        const spatial::Bvh3D& world,
                                        double dt_s,
                                        double now_s) {
  (void)now_s;
  InputCmd input = raw_input;
  input.client_rtt_ms =
      static_cast<std::uint16_t>(std::clamp(rtt_ms_, 0.0, 500.0));
  const InputCmd predicted_cmd =
      predicted_.sampleAndPredict(input, world, dt_s);

  if (isSocketOpen()) {
    ClientInputPacket pkt{};
    pkt.cmd = predicted_cmd;
    pkt.acked_snapshot_tick = last_received_snap_tick_;

    BitWriter body;
    encodeClientInputPacket(pkt, body);
    sendPacket(PacketType::ClientInput, body);
  }
  return predicted_cmd;
}

void WsShooterClient::sendPing(double now_s) {
  (void)now_s;
  if (!isSocketOpen()) {
    return;
  }
  const PingPongPacket ping{
      .token = ping_token_++,
      .timestamp_us = steadyClockMicros(),
  };
  BitWriter body;
  encodePingPong(ping, body);
  sendPacket(PacketType::Ping, body);
}

void WsShooterClient::sendWorldAction(const WorldSyncEvent& ev) {
  if (!isSocketOpen()) {
    return;
  }
  ServerWorldEventsPacket pkt{};
  pkt.server_tick = last_received_snap_tick_;
  pkt.events.push_back(ev);
  BitWriter body;
  encodeWorldEvents(pkt, body);
  sendPacket(PacketType::ClientWorldAction, body);
}

std::vector<ServerWorldEventsPacket> WsShooterClient::takeWorldEvents() {
  std::vector<ServerWorldEventsPacket> out;
  out.reserve(pending_world_events_.size());
  for (auto& pkt : pending_world_events_) {
    out.push_back(std::move(pkt));
  }
  pending_world_events_.clear();
  return out;
}

void WsShooterClient::sendChatMessage(ChatChannel channel,
                                      const std::string& callsign,
                                      const std::string& text) {
  if (!isSocketOpen()) {
    return;
  }
  ChatMessagePacket pkt{};
  pkt.channel = channel;
  pkt.sender_entity_id = local_entity_id_;
  pkt.sender_team_id = team_id_;
  pkt.sender_callsign = callsign;
  pkt.text = text;
  BitWriter body;
  encodeChatMessage(pkt, body);
  sendPacket(PacketType::ChatMessage, body);
}

std::vector<ChatMessagePacket> WsShooterClient::takeChatMessages() {
  std::vector<ChatMessagePacket> out;
  out.reserve(pending_chat_messages_.size());
  for (auto& msg : pending_chat_messages_) {
    out.push_back(std::move(msg));
  }
  pending_chat_messages_.clear();
  return out;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::net
