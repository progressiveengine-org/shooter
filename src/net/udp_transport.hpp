// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace shooter::net {

struct UdpEndpoint {
  std::uint32_t ipv4_host_order = 0x7F000001u;  // 127.0.0.1
  std::uint16_t port = 0;

  [[nodiscard]] bool operator==(const UdpEndpoint& o) const noexcept {
    return ipv4_host_order == o.ipv4_host_order && port == o.port;
  }
  [[nodiscard]] bool operator!=(const UdpEndpoint& o) const noexcept { return !(*this == o); }
};

struct UdpEndpointHash {
  [[nodiscard]] std::size_t operator()(const UdpEndpoint& e) const noexcept {
    return (static_cast<std::size_t>(e.ipv4_host_order) << 16) ^ static_cast<std::size_t>(e.port);
  }
};

[[nodiscard]] bool parseUdpEndpoint(std::string_view text, UdpEndpoint& out) noexcept;
[[nodiscard]] std::string formatUdpEndpoint(const UdpEndpoint& ep);

/**
 * Clean-room non-blocking IPv4 UDP socket wrapper for headless authoritative servers
 * and low-latency native game clients (designed to graduate upstream into `pe_net`).
 */
class UdpSocket {
 public:
  UdpSocket() = default;
  ~UdpSocket();

  UdpSocket(const UdpSocket&) = delete;
  UdpSocket& operator=(const UdpSocket&) = delete;
  UdpSocket(UdpSocket&& other) noexcept;
  UdpSocket& operator=(UdpSocket&& other) noexcept;

  /** Binds to `port` (pass 0 for an ephemeral OS-assigned port). */
  bool openAndBind(std::uint16_t port, bool loopback_only = false, std::string* why = nullptr);
  void close() noexcept;

  [[nodiscard]] bool isOpen() const noexcept;
  [[nodiscard]] std::uint16_t localPort() const noexcept { return local_port_; }

  bool sendTo(const UdpEndpoint& dst, const std::uint8_t* data, std::size_t size) noexcept;
  /** Returns bytes received (>0), 0 if EWOULDBLOCK/no packet ready, or -1 on error. */
  int recvFrom(UdpEndpoint& out_src, std::uint8_t* buf, std::size_t max_bytes) noexcept;

 private:
  int fd_ = -1;
  std::uint16_t local_port_ = 0;
};

}  // namespace shooter::net
