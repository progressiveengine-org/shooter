// SPDX-License-Identifier: AGPL-3.0-only
#include "net/mmo_cluster_net.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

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

namespace shooter::net {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;
constexpr double kHeavyPosMin = -4096.0;
constexpr double kHeavyPosMax = 4096.0;
constexpr int kHeavyPosBits = 28;
constexpr double kHeavyVelMin = -256.0;
constexpr double kHeavyVelMax = 256.0;
constexpr int kHeavyVelBits = 22;
constexpr std::size_t kMaxSnapshotEntities = 24u;
constexpr std::size_t kMaxGhostPerPacket = 24u;
constexpr std::size_t kMaxGhostsTotal = 512u;
constexpr std::size_t kMaxNameBytes = 512u;
constexpr std::size_t kMaxWsRxBufferBytes = 1u << 20;
constexpr std::size_t kMaxWsFramePayloadBytes = 1u << 20;
constexpr double kWsClientTimeoutS = 15.0;

#ifdef _WIN32
using WsSockLen = int;
constexpr int kWsSendFlags = 0;
#else
using WsSockLen = socklen_t;
#if defined(MSG_NOSIGNAL)
constexpr int kWsSendFlags = MSG_NOSIGNAL;
#else
constexpr int kWsSendFlags = 0;
#endif
#endif

[[nodiscard]] bool wsEqualsIgnoreCaseAscii(std::string_view a,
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

[[nodiscard]] std::array<std::uint8_t, 20> wsSha1Digest(
    std::string_view text) {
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

[[nodiscard]] std::string wsBase64Encode(const std::uint8_t* data,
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

[[nodiscard]] std::string wsComputeAccept(std::string_view key) {
  std::string combined(key);
  combined += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  const std::array<std::uint8_t, 20> digest = wsSha1Digest(combined);
  return wsBase64Encode(digest.data(), digest.size());
}

void wsCloseFd(int fd) noexcept {
  if (fd < 0) {
    return;
  }
#ifdef _WIN32
  (void)::closesocket(static_cast<SOCKET>(fd));
#else
  (void)::close(fd);
#endif
}

bool wsSetNonBlocking(int fd) noexcept {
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

bool wsSendAllTcp(int fd, const std::uint8_t* data, std::size_t size) {
  if (fd < 0 || (data == nullptr && size > 0u)) {
    return false;
  }
  std::size_t sent_total = 0u;
  while (sent_total < size) {
    const std::size_t remaining = size - sent_total;
#ifdef _WIN32
    const int n = ::send(static_cast<SOCKET>(fd),
                         reinterpret_cast<const char*>(data + sent_total),
                         static_cast<int>(remaining), kWsSendFlags);
#else
    const ssize_t n =
        ::send(fd, data + sent_total, remaining, kWsSendFlags);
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
int wsRecvRawTcp(int fd, std::uint8_t* buf, std::size_t cap) noexcept {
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

bool wsSendControlFrame(int fd,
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
  return wsSendAllTcp(fd, frame, size + 2u);
}

bool wsSendBinaryFrame(int fd, const std::uint8_t* data, std::size_t size) {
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
  return wsSendAllTcp(fd, frame.data(), frame.size());
}

struct ClusterPacketHeader {
  std::uint16_t magic = kClusterMagic;
  std::uint8_t version = kClusterVersion;
  ClusterPacketType type = ClusterPacketType::CellRegister;
};

void writeClusterHeader(const ClusterPacketHeader& hdr, BitWriter& out) {
  out.writeU16(hdr.magic);
  out.writeU8(hdr.version);
  out.writeU8(static_cast<std::uint8_t>(hdr.type));
}

bool readClusterHeader(BitReader& in, ClusterPacketHeader& out) noexcept {
  if (in.bitsRemaining() < 32u) {
    return false;
  }
  const std::uint16_t magic = in.readU16();
  const std::uint8_t version = in.readU8();
  const std::uint8_t raw_type = in.readU8();
  if (in.overflow() || magic != kClusterMagic || version != kClusterVersion) {
    return false;
  }
  if (raw_type < static_cast<std::uint8_t>(ClusterPacketType::CellRegister) ||
      raw_type > static_cast<std::uint8_t>(ClusterPacketType::CellChatRelay)) {
    return false;
  }
  out.magic = magic;
  out.version = version;
  out.type = static_cast<ClusterPacketType>(raw_type);
  return true;
}

void writeEntityId(EntityId id, BitWriter& out) {
  if (id <= 0xFFFFFFFFULL) {
    out.writeBool(true);
    out.writeU32(static_cast<std::uint32_t>(id));
  } else {
    out.writeBool(false);
    out.writeU64(id);
  }
}

EntityId readEntityId(BitReader& in) noexcept {
  const bool small = in.readBool();
  return small ? static_cast<EntityId>(in.readU32()) : in.readU64();
}

void writeVec3Pos(const Vec3& p, BitWriter& out) {
  out.writeQuantizedFloat(p.x, kHeavyPosMin, kHeavyPosMax, kHeavyPosBits);
  out.writeQuantizedFloat(p.y, kHeavyPosMin, kHeavyPosMax, kHeavyPosBits);
  out.writeQuantizedFloat(p.z, kHeavyPosMin, kHeavyPosMax, kHeavyPosBits);
}

Vec3 readVec3Pos(BitReader& in) noexcept {
  Vec3 p{};
  p.x = in.readQuantizedFloat(kHeavyPosMin, kHeavyPosMax, kHeavyPosBits);
  p.y = in.readQuantizedFloat(kHeavyPosMin, kHeavyPosMax, kHeavyPosBits);
  p.z = in.readQuantizedFloat(kHeavyPosMin, kHeavyPosMax, kHeavyPosBits);
  return p;
}

void writeVec3Vel(const Vec3& v, BitWriter& out) {
  out.writeQuantizedFloat(v.x, kHeavyVelMin, kHeavyVelMax, kHeavyVelBits);
  out.writeQuantizedFloat(v.y, kHeavyVelMin, kHeavyVelMax, kHeavyVelBits);
  out.writeQuantizedFloat(v.z, kHeavyVelMin, kHeavyVelMax, kHeavyVelBits);
}

Vec3 readVec3Vel(BitReader& in) noexcept {
  Vec3 v{};
  v.x = in.readQuantizedFloat(kHeavyVelMin, kHeavyVelMax, kHeavyVelBits);
  v.y = in.readQuantizedFloat(kHeavyVelMin, kHeavyVelMax, kHeavyVelBits);
  v.z = in.readQuantizedFloat(kHeavyVelMin, kHeavyVelMax, kHeavyVelBits);
  return v;
}

void writeBounds(const CellBounds2D& b, BitWriter& out) {
  out.writeQuantizedFloat(b.min_x, -4096.0, 4096.0, 26);
  out.writeQuantizedFloat(b.max_x, -4096.0, 4096.0, 26);
  out.writeQuantizedFloat(b.min_z, -4096.0, 4096.0, 26);
  out.writeQuantizedFloat(b.max_z, -4096.0, 4096.0, 26);
}

CellBounds2D readBounds(BitReader& in) noexcept {
  CellBounds2D b{};
  b.min_x = in.readQuantizedFloat(-4096.0, 4096.0, 26);
  b.max_x = in.readQuantizedFloat(-4096.0, 4096.0, 26);
  b.min_z = in.readQuantizedFloat(-4096.0, 4096.0, 26);
  b.max_z = in.readQuantizedFloat(-4096.0, 4096.0, 26);
  return b;
}

void writeString(const std::string& s, BitWriter& out) {
  const std::size_t len = std::min<std::size_t>(s.size(), kMaxNameBytes);
  out.writeU16(static_cast<std::uint16_t>(len));
  for (std::size_t i = 0; i < len; ++i) {
    out.writeU8(static_cast<std::uint8_t>(s[i]));
  }
}

bool readString(BitReader& in, std::string& out) {
  out.clear();
  const std::uint16_t len = in.readU16();
  if (in.overflow() || static_cast<std::size_t>(len) > kMaxNameBytes ||
      in.bitsRemaining() / 8u < static_cast<std::size_t>(len)) {
    return false;
  }
  out.resize(len);
  for (std::uint16_t i = 0; i < len; ++i) {
    out[i] = static_cast<char>(in.readU8());
  }
  return !in.overflow();
}

void writePlayerSlot(const AuthoritativeCellWorld::PlayerSlot& slot,
                     BitWriter& out) {
  const CharacterProxyState& ch = slot.character;
  writeEntityId(ch.entity_id, out);
  writeVec3Pos(ch.position, out);
  writeVec3Vel(ch.velocity, out);
  out.writeQuantizedFloat(static_cast<double>(ch.yaw_rad), -kPi, kPi, 16);
  out.writeQuantizedFloat(static_cast<double>(ch.pitch_rad), -kHalfPi, kHalfPi,
                          16);
  out.writeBits(
      std::min<std::uint64_t>(static_cast<std::uint8_t>(ch.stance), 2u), 2);
  out.writeBool(ch.grounded);
  out.writeQuantizedFloat(static_cast<double>(ch.health), 0.0, 200.0, 12);
  out.writeQuantizedFloat(static_cast<double>(ch.armor), 0.0, 200.0, 12);
  out.writeBool(ch.alive);
  out.writeU8(ch.team_id);

  auto writeWeapon = [&](const weapons::WeaponState& ws) {
    out.writeU16(ws.weapon_id);
    out.writeBits(
        std::min<std::uint64_t>(static_cast<std::uint8_t>(ws.phase), 4u), 3);
    out.writeBits(
        std::min<std::uint64_t>(static_cast<std::uint8_t>(ws.fire_mode), 2u),
        2);
    out.writeU16(ws.ammo_in_mag);
    out.writeBool(ws.round_in_chamber);
    out.writeU16(ws.reserve_ammo);
    out.writeQuantizedFloat(ws.phase_timer_s, 0.0, 16.0, 16);
    out.writeQuantizedFloat(ws.ads_alpha, 0.0, 1.0, 10);
    out.writeQuantizedFloat(ws.recoil_pitch_offset_rad, -1.0, 1.0, 16);
    out.writeQuantizedFloat(ws.recoil_yaw_offset_rad, -1.0, 1.0, 16);
    out.writeQuantizedFloat(ws.spread_bloom_rad, 0.0, 1.0, 12);
    out.writeU8(ws.burst_remaining);
    out.writeBool(ws.trigger_held_prev);
    out.writeBool(ws.toggle_mode_held_prev);
    out.writeU32(ws.shot_counter);
  };
  writeWeapon(slot.primary_weapon);
  writeWeapon(slot.secondary_weapon);

  out.writeU8(slot.active_slot);
  out.writeU32(slot.last_input_seq);
  out.writeBool(slot.is_bot);
  writeVec3Pos(slot.bot_patrol_a, out);
  writeVec3Pos(slot.bot_patrol_b, out);
  out.writeQuantizedFloat(slot.bot_speed_mps, 0.0, 64.0, 16);
  out.writeBool(slot.bot_heading_to_b);
  out.writeBool(slot.throw_held_prev);
}

bool readPlayerSlot(BitReader& in, AuthoritativeCellWorld::PlayerSlot& slot) {
  slot = AuthoritativeCellWorld::PlayerSlot{};
  CharacterProxyState& ch = slot.character;
  ch.entity_id = readEntityId(in);
  ch.position = readVec3Pos(in);
  ch.velocity = readVec3Vel(in);
  ch.yaw_rad = static_cast<float>(in.readQuantizedFloat(-kPi, kPi, 16));
  ch.pitch_rad =
      static_cast<float>(in.readQuantizedFloat(-kHalfPi, kHalfPi, 16));
  ch.stance = static_cast<Stance>(
      std::min<std::uint64_t>(in.readBits(2), 2u));
  ch.grounded = in.readBool();
  ch.health = static_cast<float>(in.readQuantizedFloat(0.0, 200.0, 12));
  ch.armor = static_cast<float>(in.readQuantizedFloat(0.0, 200.0, 12));
  ch.alive = in.readBool();
  ch.team_id = in.readU8();

  auto readWeapon = [&](weapons::WeaponState& ws) {
    ws = weapons::WeaponState{};
    ws.weapon_id = in.readU16();
    ws.phase = static_cast<weapons::WeaponPhase>(
        std::min<std::uint64_t>(in.readBits(3), 4u));
    ws.fire_mode = static_cast<weapons::FireMode>(
        std::min<std::uint64_t>(in.readBits(2), 2u));
    ws.ammo_in_mag = in.readU16();
    ws.round_in_chamber = in.readBool();
    ws.reserve_ammo = in.readU16();
    ws.phase_timer_s = in.readQuantizedFloat(0.0, 16.0, 16);
    ws.ads_alpha = in.readQuantizedFloat(0.0, 1.0, 10);
    ws.recoil_pitch_offset_rad = in.readQuantizedFloat(-1.0, 1.0, 16);
    ws.recoil_yaw_offset_rad = in.readQuantizedFloat(-1.0, 1.0, 16);
    ws.spread_bloom_rad = in.readQuantizedFloat(0.0, 1.0, 12);
    ws.burst_remaining = in.readU8();
    ws.trigger_held_prev = in.readBool();
    ws.toggle_mode_held_prev = in.readBool();
    ws.shot_counter = in.readU32();
  };
  readWeapon(slot.primary_weapon);
  readWeapon(slot.secondary_weapon);

  slot.active_slot = in.readU8();
  slot.last_input_seq = in.readU32();
  slot.is_bot = in.readBool();
  slot.bot_patrol_a = readVec3Pos(in);
  slot.bot_patrol_b = readVec3Pos(in);
  slot.bot_speed_mps = in.readQuantizedFloat(0.0, 64.0, 16);
  slot.bot_heading_to_b = in.readBool();
  slot.throw_held_prev = in.readBool();
  return !in.overflow();
}

void writeGhostEntity(const GhostEntity& g, BitWriter& out) {
  out.writeU32(g.owner_cell);
  writeEntityId(g.entity_id, out);
  writeVec3Pos(g.state.position, out);
  writeVec3Vel(g.state.velocity, out);
  out.writeQuantizedFloat(static_cast<double>(g.state.yaw_rad), -kPi, kPi, 16);
  out.writeQuantizedFloat(static_cast<double>(g.state.pitch_rad), -kHalfPi,
                          kHalfPi, 16);
  out.writeBits(
      std::min<std::uint64_t>(static_cast<std::uint8_t>(g.state.stance), 2u),
      2);
  out.writeQuantizedFloat(static_cast<double>(g.state.health), 0.0, 200.0, 12);
  out.writeQuantizedFloat(static_cast<double>(g.state.armor), 0.0, 200.0, 12);
  out.writeBool(g.state.alive);
  out.writeU8(g.state.team_id);
}

bool readGhostEntity(BitReader& in, GhostEntity& g) noexcept {
  g = GhostEntity{};
  g.owner_cell = in.readU32();
  g.entity_id = readEntityId(in);
  g.state.entity_id = g.entity_id;
  g.state.position = readVec3Pos(in);
  g.state.velocity = readVec3Vel(in);
  g.state.yaw_rad = static_cast<float>(in.readQuantizedFloat(-kPi, kPi, 16));
  g.state.pitch_rad =
      static_cast<float>(in.readQuantizedFloat(-kHalfPi, kHalfPi, 16));
  g.state.stance = static_cast<Stance>(
      std::min<std::uint64_t>(in.readBits(2), 2u));
  g.state.health = static_cast<float>(in.readQuantizedFloat(0.0, 200.0, 12));
  g.state.armor = static_cast<float>(in.readQuantizedFloat(0.0, 200.0, 12));
  g.state.alive = in.readBool();
  g.state.team_id = in.readU8();
  return !in.overflow();
}

[[nodiscard]] ReplicatedEntityState replicateFromProxyState(
    const CharacterProxyState& state) noexcept {
  ReplicatedEntityState rs{};
  rs.entity_id = state.entity_id;
  rs.position = state.position;
  rs.velocity = state.velocity;
  rs.yaw_rad = state.yaw_rad;
  rs.pitch_rad = state.pitch_rad;
  rs.stance = state.stance;
  rs.health = state.health;
  rs.armor = state.armor;
  rs.alive = state.alive;
  rs.team_id = state.team_id;
  return rs;
}

[[nodiscard]] combat::ProjectileSpawnParams makeSpawnParamsFromActive(
    const combat::ProjectilePool::ActiveProjectile& p) noexcept {
  combat::ProjectileSpawnParams params{};
  params.owner_id = p.owner_id;
  params.weapon_id = p.weapon_id;
  params.caliber_id = p.caliber_id;
  params.origin = p.position;
  params.velocity = p.velocity;
  params.mass_kg = p.mass_kg;
  params.drag_coeff = p.drag_coeff;
  params.base_damage = p.base_damage;
  params.spawn_tick = p.spawn_tick;
  params.shooter_rtt_ms = p.shooter_rtt_ms;
  return params;
}

void writeProjectileParams(const combat::ProjectileSpawnParams& p,
                           BitWriter& out) {
  writeEntityId(p.owner_id, out);
  out.writeU16(p.weapon_id);
  out.writeU16(p.caliber_id);
  writeVec3Pos(p.origin, out);
  writeVec3Vel(p.velocity, out);
  out.writeQuantizedFloat(p.mass_kg, 0.0, 2.0, 16);
  out.writeQuantizedFloat(p.drag_coeff, 0.0, 4.0, 16);
  out.writeQuantizedFloat(p.base_damage, 0.0, 512.0, 16);
  out.writeU32(p.spawn_tick);
  out.writeU16(p.shooter_rtt_ms);
}

bool readProjectileParams(BitReader& in,
                          combat::ProjectileSpawnParams& p) noexcept {
  p = combat::ProjectileSpawnParams{};
  p.owner_id = readEntityId(in);
  p.weapon_id = in.readU16();
  p.caliber_id = in.readU16();
  p.origin = readVec3Pos(in);
  p.velocity = readVec3Vel(in);
  p.mass_kg = in.readQuantizedFloat(0.0, 2.0, 16);
  p.drag_coeff = in.readQuantizedFloat(0.0, 4.0, 16);
  p.base_damage = in.readQuantizedFloat(0.0, 512.0, 16);
  p.spawn_tick = in.readU32();
  p.shooter_rtt_ms = in.readU16();
  return !in.overflow();
}

}  // namespace

// ============================================================================
// CellAppNode
// ============================================================================

CellAppNode::~CellAppNode() { stop(); }

bool CellAppNode::start(CellId cell_id,
                        const CellBounds2D& initial_bounds,
                        std::uint16_t cluster_port,
                        const UdpEndpoint& router_ep,
                        bool loopback_only,
                        std::string* why) {
  stop();
  cell_id_ = cell_id;
  bounds_ = initial_bounds;
  router_ep_ = router_ep;
  registered_ = false;
  last_register_s_ = -10.0;
  last_load_report_s_ = -10.0;
  peers_.clear();
  peers_.reserve(16);
  ghosts_by_cell_.clear();
  ghosts_.clear();
  entity_to_client_id_.clear();
  pending_world_events_.clear();
  replicated_world_events_.clear();
  metrics_ = ClusterNetMetrics{};

  if (!socket_.openAndBind(cluster_port, loopback_only, why)) {
    return false;
  }
  sendRegister(0.0);
  return true;
}

void CellAppNode::stop() {
  socket_.close();
  registered_ = false;
  peers_.clear();
}

EntityId CellAppNode::spawnPatrolBot(EntityId explicit_id,
                                     const Vec3& patrol_a,
                                     const Vec3& patrol_b,
                                     double speed_mps,
                                     std::uint8_t team_id) {
  return world_.spawnPatrolBotWithId(explicit_id, patrol_a, patrol_b,
                                     speed_mps, team_id);
}

void CellAppNode::sendClusterPacket(const UdpEndpoint& dst,
                                    ClusterPacketType type,
                                    const BitWriter& body) {
  if (!socket_.isOpen() || dst.port == 0u) {
    return;
  }
  BitWriter out;
  const ClusterPacketHeader hdr{
      .magic = kClusterMagic,
      .version = kClusterVersion,
      .type = type,
  };
  writeClusterHeader(hdr, out);
  for (std::uint8_t byte : body.bytes()) {
    out.writeU8(byte);
  }
  if (socket_.sendTo(dst, out.bytes().data(), out.bytes().size())) {
    metrics_.packets_sent += 1u;
    metrics_.bytes_sent += static_cast<std::uint64_t>(out.bytes().size());
  }
}

void CellAppNode::sendRegister(double now_s) {
  BitWriter body;
  body.writeU32(cell_id_);
  writeBounds(bounds_, body);
  body.writeU32(static_cast<std::uint32_t>(world_.players().size()));
  body.writeQuantizedFloat(0.0, 0.0, 100.0, 16);
  const std::string name =
      "cell-" + std::to_string(static_cast<unsigned long long>(cell_id_));
  writeString(name, body);
  sendClusterPacket(router_ep_, ClusterPacketType::CellRegister, body);
  last_register_s_ = now_s;
}

void CellAppNode::sendLoadReport(double now_s, float tick_ms) {
  BitWriter body;
  body.writeU32(cell_id_);
  body.writeU32(static_cast<std::uint32_t>(world_.players().size()));
  body.writeQuantizedFloat(
      std::clamp(static_cast<double>(tick_ms), 0.0, 100.0), 0.0, 100.0, 16);
  sendClusterPacket(router_ep_, ClusterPacketType::CellLoadReport, body);
  last_load_report_s_ = now_s;
}

void CellAppNode::rebuildFlatGhostList() {
  ghosts_.clear();
  std::size_t total = 0u;
  for (const auto& entry : ghosts_by_cell_) {
    total += entry.second.size();
  }
  ghosts_.reserve(std::min<std::size_t>(total, kMaxGhostsTotal));
  std::unordered_set<EntityId> seen;
  seen.reserve(std::min<std::size_t>(total, kMaxGhostsTotal));
  for (const auto& entry : ghosts_by_cell_) {
    for (const auto& g : entry.second) {
      if (ghosts_.size() >= kMaxGhostsTotal) {
        break;
      }
      if (!seen.insert(g.entity_id).second) {
        continue;
      }
      ghosts_.push_back(g);
    }
  }
}

const CellDescriptor* CellAppNode::findCellContainingXZ(
    const Vec3& p) const noexcept {
  for (const auto& peer : peers_) {
    if (peer.bounds.containsXZ(p)) {
      return &peer;
    }
  }
  return nullptr;
}

WorldSnapshotPacket CellAppNode::buildSeamlessSnapshotFor(
    EntityId viewer_id) const {
  WorldSnapshotPacket snap = world_.buildSnapshotFor(viewer_id);
  const AuthoritativeCellWorld::PlayerSlot* viewer =
      world_.findPlayer(viewer_id);
  const Vec3 viewer_pos =
      (viewer != nullptr) ? viewer->character.position : Vec3{};
  const bool filter_aoi = (viewer != nullptr && aoi_radius_m_ > 0.0);
  const double aoi_sq = aoi_radius_m_ * aoi_radius_m_;

  std::unordered_set<EntityId> seen;
  seen.reserve(snap.entities.size() + ghosts_.size());
  for (const auto& e : snap.entities) {
    seen.insert(e.entity_id);
  }
  for (const auto& g : ghosts_) {
    if (seen.find(g.entity_id) != seen.end()) {
      continue;
    }
    if (filter_aoi && lengthSq(g.state.position - viewer_pos) > aoi_sq) {
      continue;
    }
    snap.entities.push_back(replicateFromProxyState(g.state));
    seen.insert(g.entity_id);
  }

  if (snap.entities.size() > kMaxSnapshotEntities) {
    std::sort(snap.entities.begin(), snap.entities.end(),
              [&](const ReplicatedEntityState& a,
                  const ReplicatedEntityState& b) {
                if (a.entity_id == viewer_id) {
                  return true;
                }
                if (b.entity_id == viewer_id) {
                  return false;
                }
                return lengthSq(a.position - viewer_pos) <
                       lengthSq(b.position - viewer_pos);
              });
    snap.entities.resize(kMaxSnapshotEntities);
  }
  return snap;
}

void CellAppNode::pollNetwork(double now_s) {
  (void)now_s;
  if (!socket_.isOpen()) {
    return;
  }

  std::uint8_t buf[kMaxDatagramBytes];
  constexpr int kMaxPacketsPerPoll = 512;

  for (int i = 0; i < kMaxPacketsPerPoll; ++i) {
    UdpEndpoint src{};
    const int n = socket_.recvFrom(src, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    metrics_.packets_received += 1u;
    metrics_.bytes_received += static_cast<std::uint64_t>(n);
    if (static_cast<std::size_t>(n) < 4u) {
      continue;
    }

    BitReader in(buf, static_cast<std::size_t>(n));
    ClusterPacketHeader hdr{};
    if (!readClusterHeader(in, hdr)) {
      continue;
    }

    switch (hdr.type) {
      case ClusterPacketType::CellTopologyUpdate: {
        const std::uint32_t count = in.readU32();
        if (in.overflow() || count > 128u) {
          continue;
        }
        std::vector<CellDescriptor> new_peers;
        new_peers.reserve(count);
        for (std::uint32_t idx = 0; idx < count; ++idx) {
          CellDescriptor d{};
          d.cell_id = in.readU32();
          d.bounds = readBounds(in);
          d.cluster_ep.ipv4_host_order = in.readU32();
          d.cluster_ep.port = in.readU16();
          if (in.overflow()) {
            break;
          }
          if (d.cell_id == cell_id_) {
            bounds_ = d.bounds;
          } else {
            new_peers.push_back(d);
          }
        }
        if (in.overflow()) {
          continue;
        }
        std::sort(new_peers.begin(), new_peers.end(),
                  [](const CellDescriptor& a, const CellDescriptor& b) {
                    return a.cell_id < b.cell_id;
                  });
        peers_ = std::move(new_peers);
        for (auto it = ghosts_by_cell_.begin(); it != ghosts_by_cell_.end();) {
          bool found = false;
          for (const auto& p : peers_) {
            if (p.cell_id == it->first) {
              found = true;
              break;
            }
          }
          if (!found) {
            it = ghosts_by_cell_.erase(it);
          } else {
            ++it;
          }
        }
        rebuildFlatGhostList();
        registered_ = true;
        break;
      }

      case ClusterPacketType::RouterSpawnPlayer: {
        const std::uint16_t client_id = in.readU16();
        const EntityId entity_id = readEntityId(in);
        const std::uint8_t team_id = in.readU8();
        const Vec3 spawn_pos = readVec3Pos(in);
        if (in.overflow()) {
          continue;
        }
        if (world_.findPlayer(entity_id) == nullptr) {
          (void)world_.spawnPlayerWithId(entity_id, spawn_pos, team_id);
        }
        entity_to_client_id_[entity_id] = client_id;
        break;
      }

      case ClusterPacketType::RouterRemoveEntity: {
        const EntityId entity_id = readEntityId(in);
        if (in.overflow()) {
          continue;
        }
        (void)world_.removePlayer(entity_id);
        entity_to_client_id_.erase(entity_id);
        break;
      }

      case ClusterPacketType::RouterForwardInput: {
        const EntityId entity_id = readEntityId(in);
        const std::uint16_t client_id = in.readU16();
        InputCmd cmd{};
        if (!decodeInputCmd(in, cmd) || in.overflow()) {
          continue;
        }
        entity_to_client_id_[entity_id] = client_id;
        world_.submitInput(entity_id, cmd);
        break;
      }

      case ClusterPacketType::CellGhostSync: {
        const CellId from_cell_id = in.readU32();
        const bool is_first_chunk = in.readBool();
        const std::uint16_t count = in.readU16();
        if (in.overflow() || count > 128u) {
          continue;
        }
        std::vector<GhostEntity> incoming;
        incoming.reserve(count);
        bool ok = true;
        for (std::uint16_t k = 0; k < count; ++k) {
          GhostEntity g{};
          if (!readGhostEntity(in, g)) {
            ok = false;
            break;
          }
          incoming.push_back(g);
        }
        if (!ok || in.overflow() || from_cell_id == cell_id_) {
          continue;
        }
        auto& dst = ghosts_by_cell_[from_cell_id];
        if (is_first_chunk) {
          dst = std::move(incoming);
        } else {
          for (const auto& g : incoming) {
            bool exists = false;
            for (auto& existing : dst) {
              if (existing.entity_id == g.entity_id) {
                existing = g;
                exists = true;
                break;
              }
            }
            if (!exists) {
              dst.push_back(g);
            }
          }
        }
        rebuildFlatGhostList();
        metrics_.ghost_syncs_received += 1u;
        break;
      }

      case ClusterPacketType::CellEntityHandoff: {
        const CellId from_cell_id = in.readU32();
        const std::uint16_t client_id = in.readU16();
        AuthoritativeCellWorld::PlayerSlot slot{};
        if (!readPlayerSlot(in, slot) || in.overflow()) {
          continue;
        }
        const EntityId entity_id = slot.character.entity_id;
        if (world_.findPlayer(entity_id) == nullptr) {
          world_.insertPlayerSlot(slot);
        }
        if (client_id != 0u) {
          entity_to_client_id_[entity_id] = client_id;
        }
        // Remove any ghost copy of this newly locally-owned entity.
        bool ghost_changed = false;
        for (auto it = ghosts_by_cell_.begin(); it != ghosts_by_cell_.end();) {
          auto& vec = it->second;
          const auto before = vec.size();
          vec.erase(std::remove_if(vec.begin(), vec.end(),
                                   [&](const GhostEntity& g) {
                                     return g.entity_id == entity_id;
                                   }),
                    vec.end());
          if (vec.size() != before) {
            ghost_changed = true;
          }
          ++it;
        }
        if (ghost_changed) {
          rebuildFlatGhostList();
        }
        metrics_.handoffs_completed += 1u;

        BitWriter ack_body;
        writeEntityId(entity_id, ack_body);
        ack_body.writeU32(cell_id_);
        ack_body.writeU16(client_id);
        sendClusterPacket(router_ep_, ClusterPacketType::CellEntityHandoffAck,
                          ack_body);
        for (const auto& peer : peers_) {
          if (peer.cell_id == from_cell_id) {
            sendClusterPacket(peer.cluster_ep,
                              ClusterPacketType::CellEntityHandoffAck,
                              ack_body);
            break;
          }
        }
        break;
      }

      case ClusterPacketType::CellEntityHandoffAck: {
        const EntityId entity_id = readEntityId(in);
        const CellId new_cell_id = in.readU32();
        const std::uint16_t client_id = in.readU16();
        if (in.overflow()) {
          continue;
        }
        (void)entity_id;
        (void)new_cell_id;
        (void)client_id;
        break;
      }

      case ClusterPacketType::CellProjectileTransfer: {
        const CellId from_cell = in.readU32();
        const CellId to_cell = in.readU32();
        combat::ProjectileSpawnParams params{};
        if (!readProjectileParams(in, params)) {
          continue;
        }
        const std::uint8_t penetrations_left = in.readU8();
        const std::uint8_t ricochets_left = in.readU8();
        if (in.overflow()) {
          continue;
        }
        (void)penetrations_left;
        (void)ricochets_left;
        if (to_cell == cell_id_ && from_cell != cell_id_) {
          (void)world_.projectilesMut().spawn(params);
          metrics_.projectiles_received_in += 1u;
        }
        break;
      }

      case ClusterPacketType::CellWorldEventsSync: {
        const CellId from_cell = in.readU32();
        ServerWorldEventsPacket pkt{};
        if (!decodeWorldEvents(in, pkt) || in.overflow()) {
          continue;
        }
        if (from_cell != kInvalidCellId && from_cell == cell_id_) {
          continue;
        }
        replicated_world_events_.insert(replicated_world_events_.end(),
                                        pkt.events.begin(), pkt.events.end());
        metrics_.world_events_replicated +=
            static_cast<std::uint64_t>(pkt.events.size());
        break;
      }

      default:
        break;
    }
  }
}

void CellAppNode::publishWorldEvent(const WorldSyncEvent& ev) {
  pending_world_events_.push_back(ev);
  replicated_world_events_.push_back(ev);
}

void CellAppNode::stepTick(double now_s) {
  if (!socket_.isOpen()) {
    return;
  }

  if (!registered_ && (now_s - last_register_s_) >= 0.25) {
    sendRegister(now_s);
  }

  const auto t0 = std::chrono::steady_clock::now();
  world_.stepTick();
  const auto t1 = std::chrono::steady_clock::now();
  const float tick_ms =
      static_cast<float>(std::chrono::duration<double, std::milli>(t1 - t0)
                             .count());

  transferOutOfBoundsProjectiles();
  handoffCrossingEntities();
  broadcastGhostsToPeers();
  pushSnapshotsAndEventsToRouter();

  if ((now_s - last_load_report_s_) >= 0.1 || last_load_report_s_ < 0.0) {
    sendLoadReport(now_s, tick_ms);
  }
}

void CellAppNode::transferOutOfBoundsProjectiles() {
  const auto& active = world_.projectilesMut().active();
  if (active.empty() || peers_.empty()) {
    return;
  }

  struct PendingTransfer {
    UdpEndpoint dst{};
    CellId to_cell = kInvalidCellId;
    combat::ProjectileSpawnParams params{};
    std::uint8_t penetrations_left = 2;
    std::uint8_t ricochets_left = 1;
  };

  std::vector<combat::ProjectileSpawnParams> kept;
  kept.reserve(active.size());
  std::vector<PendingTransfer> transfers;
  bool any_transferred = false;

  for (const auto& p : active) {
    if (!bounds_.containsXZ(p.position)) {
      const CellDescriptor* target = findCellContainingXZ(p.position);
      if (target != nullptr && target->cell_id != cell_id_) {
        PendingTransfer pt{};
        pt.dst = target->cluster_ep;
        pt.to_cell = target->cell_id;
        pt.params = makeSpawnParamsFromActive(p);
        // Re-origin at previous tick position so the destination cell checks
        // the full boundary-crossing segment for character hits.
        pt.params.origin = p.prev_position;
        pt.penetrations_left = p.penetrations_left;
        pt.ricochets_left = p.ricochets_left;
        transfers.push_back(pt);
        any_transferred = true;
        continue;
      }
    }
    kept.push_back(makeSpawnParamsFromActive(p));
  }

  if (!any_transferred) {
    return;
  }

  world_.projectilesMut().clear();
  for (const auto& k : kept) {
    (void)world_.projectilesMut().spawn(k);
  }

  for (const auto& tr : transfers) {
    BitWriter body;
    body.writeU32(cell_id_);
    body.writeU32(tr.to_cell);
    writeProjectileParams(tr.params, body);
    body.writeU8(tr.penetrations_left);
    body.writeU8(tr.ricochets_left);
    sendClusterPacket(tr.dst, ClusterPacketType::CellProjectileTransfer, body);
    metrics_.projectiles_transferred_out += 1u;
  }
}

void CellAppNode::handoffCrossingEntities() {
  if (peers_.empty()) {
    return;
  }

  struct PendingHandoff {
    EntityId entity_id = kInvalidEntityId;
    CellId target_cell = kInvalidCellId;
    UdpEndpoint target_ep{};
  };

  std::vector<PendingHandoff> pending;
  for (const auto& slot : world_.players()) {
    const Vec3& pos = slot.character.position;
    if (bounds_.containsXZ(pos)) {
      continue;
    }
    if (bounds_.withinMarginXZ(pos, handoff_hysteresis_m_)) {
      continue;
    }
    const CellDescriptor* target = findCellContainingXZ(pos);
    if (target != nullptr && target->cell_id != cell_id_) {
      pending.push_back(PendingHandoff{
          .entity_id = slot.character.entity_id,
          .target_cell = target->cell_id,
          .target_ep = target->cluster_ep,
      });
    }
  }

  for (const auto& item : pending) {
    AuthoritativeCellWorld::PlayerSlot extracted{};
    if (!world_.extractPlayerSlot(item.entity_id, extracted)) {
      continue;
    }

    std::uint16_t client_id = 0u;
    const auto cit = entity_to_client_id_.find(item.entity_id);
    if (cit != entity_to_client_id_.end()) {
      client_id = cit->second;
      entity_to_client_id_.erase(cit);
    }

    BitWriter handoff_body;
    handoff_body.writeU32(cell_id_);
    handoff_body.writeU16(client_id);
    writePlayerSlot(extracted, handoff_body);
    sendClusterPacket(item.target_ep, ClusterPacketType::CellEntityHandoff,
                      handoff_body);

    BitWriter ack_body;
    writeEntityId(item.entity_id, ack_body);
    ack_body.writeU32(item.target_cell);
    ack_body.writeU16(client_id);
    sendClusterPacket(router_ep_, ClusterPacketType::CellEntityHandoffAck,
                      ack_body);

    metrics_.handoffs_initiated += 1u;
  }
}

void CellAppNode::broadcastGhostsToPeers() {
  if (peers_.empty()) {
    return;
  }

  const auto& players = world_.players();
  for (const auto& peer : peers_) {
    std::vector<GhostEntity> local_ghosts;
    for (const auto& slot : players) {
      if (peer.bounds.withinMarginXZ(slot.character.position, ghost_margin_m_)) {
        GhostEntity g{};
        g.entity_id = slot.character.entity_id;
        g.owner_cell = cell_id_;
        g.state = slot.character;
        local_ghosts.push_back(g);
      }
    }

    if (local_ghosts.empty()) {
      BitWriter body;
      body.writeU32(cell_id_);
      body.writeBool(true);
      body.writeU16(0u);
      sendClusterPacket(peer.cluster_ep, ClusterPacketType::CellGhostSync,
                        body);
      metrics_.ghost_syncs_sent += 1u;
      continue;
    }

    for (std::size_t offset = 0u; offset < local_ghosts.size();
         offset += kMaxGhostPerPacket) {
      const std::size_t chunk_len =
          std::min<std::size_t>(kMaxGhostPerPacket,
                                local_ghosts.size() - offset);
      BitWriter body;
      body.writeU32(cell_id_);
      body.writeBool(offset == 0u);
      body.writeU16(static_cast<std::uint16_t>(chunk_len));
      for (std::size_t k = 0u; k < chunk_len; ++k) {
        writeGhostEntity(local_ghosts[offset + k], body);
      }
      sendClusterPacket(peer.cluster_ep, ClusterPacketType::CellGhostSync,
                        body);
      metrics_.ghost_syncs_sent += 1u;
    }
  }
}

void CellAppNode::pushSnapshotsAndEventsToRouter() {
  for (const auto& entry : entity_to_client_id_) {
    const EntityId entity_id = entry.first;
    const std::uint16_t client_id = entry.second;
    if (world_.findPlayer(entity_id) == nullptr) {
      continue;
    }
    const WorldSnapshotPacket snap = buildSeamlessSnapshotFor(entity_id);
    BitWriter body;
    body.writeU16(client_id);
    writeEntityId(entity_id, body);
    encodeSnapshot(snap, body);
    sendClusterPacket(router_ep_, ClusterPacketType::CellSnapshotPush, body);
  }

  const bool has_events = !world_.lastTickShots().empty() ||
                          !world_.lastTickTracers().empty() ||
                          !world_.lastTickImpacts().empty() ||
                          !world_.lastTickDetonations().empty();
  if (has_events) {
    ServerCombatEventsPacket combat{};
    combat.server_tick = world_.currentTick();
    for (const auto& shot : world_.lastTickShots()) {
      ShotFiredNetEvent ev{};
      ev.shooter_id = shot.shooter_id;
      ev.weapon_id = shot.weapon_id;
      ev.muzzle_pos = shot.muzzle_pos;
      ev.dir = shot.dir;
      combat.shots.push_back(ev);
    }
    combat.tracers = world_.lastTickTracers();
    combat.impacts = world_.lastTickImpacts();
    combat.detonations = world_.lastTickDetonations();
    BitWriter body;
    encodeCombatEvents(combat, body);
    sendClusterPacket(router_ep_, ClusterPacketType::CellCombatEventsPush,
                      body);
  }

  if (!pending_world_events_.empty()) {
    ServerWorldEventsPacket world_pkt{};
    world_pkt.server_tick = world_.currentTick();
    world_pkt.events = std::move(pending_world_events_);
    pending_world_events_.clear();
    BitWriter body;
    encodeWorldEvents(world_pkt, body);
    sendClusterPacket(router_ep_, ClusterPacketType::CellWorldEventsPush, body);
    metrics_.world_events_replicated +=
        static_cast<std::uint64_t>(world_pkt.events.size());
  }
}

// ============================================================================
// BaseAppRouter
// ============================================================================

BaseAppRouter::~BaseAppRouter() { stop(); }

bool BaseAppRouter::start(std::uint16_t client_port,
                          std::uint16_t cluster_port,
                          bool loopback_only,
                          std::string* why,
                          std::uint16_t ws_port) {
  stop();
  next_client_id_ = 1u;
  next_entity_id_ = 1u;
  next_spawn_idx_ = 0u;
  cells_.clear();
  clients_.clear();
  ws_clients_.clear();
  ep_to_client_.clear();
  entity_to_client_.clear();
  entity_owner_.clear();
  metrics_ = ClusterNetMetrics{};

  if (!client_socket_.openAndBind(client_port, loopback_only, why)) {
    return false;
  }
  if (!cluster_socket_.openAndBind(cluster_port, loopback_only, why)) {
    client_socket_.close();
    return false;
  }

  if (ws_port != 0u) {
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      if (why != nullptr) {
        *why = "WSAStartup failed";
      }
      cluster_socket_.close();
      client_socket_.close();
      return false;
    }
#endif
    const int sock =
        static_cast<int>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (sock < 0) {
      if (why != nullptr) {
        *why = "ws socket failed";
      }
      cluster_socket_.close();
      client_socket_.close();
      return false;
    }
    if (!wsSetNonBlocking(sock)) {
      if (why != nullptr) {
        *why = "ws failed to set O_NONBLOCK";
      }
      wsCloseFd(sock);
      cluster_socket_.close();
      client_socket_.close();
      return false;
    }
    const int reuse = 1;
    (void)::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                       reinterpret_cast<const char*>(&reuse),
                       static_cast<WsSockLen>(sizeof(reuse)));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ws_port);
    addr.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
    if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr),
               static_cast<WsSockLen>(sizeof(addr))) != 0) {
      if (why != nullptr) {
        *why = "ws bind failed";
      }
      wsCloseFd(sock);
      cluster_socket_.close();
      client_socket_.close();
      return false;
    }
    if (::listen(sock, 32) != 0) {
      if (why != nullptr) {
        *why = "ws listen failed";
      }
      wsCloseFd(sock);
      cluster_socket_.close();
      client_socket_.close();
      return false;
    }
    sockaddr_in bound{};
    WsSockLen bound_len = static_cast<WsSockLen>(sizeof(bound));
    if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) !=
        0) {
      if (why != nullptr) {
        *why = "ws getsockname failed";
      }
      wsCloseFd(sock);
      cluster_socket_.close();
      client_socket_.close();
      return false;
    }
    ws_listen_fd_ = sock;
    ws_local_port_ = ntohs(bound.sin_port);
  }
  return true;
}

void BaseAppRouter::stop() {
  for (auto& c : ws_clients_) {
    if (c.fd >= 0) {
      wsCloseFd(c.fd);
      c.fd = -1;
    }
  }
  ws_clients_.clear();
  if (ws_listen_fd_ >= 0) {
    wsCloseFd(ws_listen_fd_);
    ws_listen_fd_ = -1;
  }
  ws_local_port_ = 0u;
  client_socket_.close();
  cluster_socket_.close();
  cells_.clear();
  clients_.clear();
  ep_to_client_.clear();
  entity_to_client_.clear();
  entity_owner_.clear();
}

CellId BaseAppRouter::ownerCellOf(EntityId entity_id) const noexcept {
  const auto it = entity_owner_.find(entity_id);
  if (it == entity_owner_.end()) {
    return kInvalidCellId;
  }
  return it->second;
}

std::size_t BaseAppRouter::connectedWsClientCount() const noexcept {
  std::size_t count = 0u;
  for (const auto& c : ws_clients_) {
    if (c.fd >= 0 && c.handshake_done) {
      count += 1u;
    }
  }
  return count;
}

const CellDescriptor* BaseAppRouter::findCellById(CellId id) const noexcept {
  for (const auto& c : cells_) {
    if (c.cell_id == id) {
      return &c;
    }
  }
  return nullptr;
}

const CellDescriptor* BaseAppRouter::findCellContainingXZ(
    const Vec3& p) const noexcept {
  for (const auto& c : cells_) {
    if (c.bounds.containsXZ(p)) {
      return &c;
    }
  }
  return nullptr;
}

const WorldSnapshotPacket* BaseAppRouter::findBaseline(
    const std::deque<WorldSnapshotPacket>& sent, Tick tick) const noexcept {
  if (tick == 0u) {
    return nullptr;
  }
  for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
    if (it->server_tick == tick) {
      return &(*it);
    }
  }
  return nullptr;
}

void BaseAppRouter::sendClientPacket(const UdpEndpoint& dst,
                                     std::uint16_t client_id,
                                     PacketType type,
                                     const BitWriter& body) {
  if (!client_socket_.isOpen()) {
    return;
  }
  BitWriter out;
  const PacketHeader hdr{
      .magic = kPacketMagic,
      .version = kProtocolVersion,
      .type = type,
      .client_id = client_id,
  };
  writePacketHeader(hdr, out);
  for (std::uint8_t byte : body.bytes()) {
    out.writeU8(byte);
  }
  if (client_socket_.sendTo(dst, out.bytes().data(), out.bytes().size())) {
    metrics_.packets_sent += 1u;
    metrics_.bytes_sent += static_cast<std::uint64_t>(out.bytes().size());
  }
}

void BaseAppRouter::sendWsClientPacket(WsClientProxy& c,
                                       PacketType type,
                                       const BitWriter& body) {
  if (c.fd < 0 || !c.handshake_done) {
    return;
  }
  BitWriter out;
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
  if (wsSendBinaryFrame(c.fd, out.bytes().data(), out.bytes().size())) {
    metrics_.packets_sent += 1u;
    metrics_.bytes_sent += static_cast<std::uint64_t>(out.bytes().size());
  }
}

void BaseAppRouter::sendClusterPacket(const UdpEndpoint& dst,
                                      ClusterPacketType type,
                                      const BitWriter& body) {
  if (!cluster_socket_.isOpen() || dst.port == 0u) {
    return;
  }
  BitWriter out;
  const ClusterPacketHeader hdr{
      .magic = kClusterMagic,
      .version = kClusterVersion,
      .type = type,
  };
  writeClusterHeader(hdr, out);
  for (std::uint8_t byte : body.bytes()) {
    out.writeU8(byte);
  }
  if (cluster_socket_.sendTo(dst, out.bytes().data(), out.bytes().size())) {
    metrics_.packets_sent += 1u;
    metrics_.bytes_sent += static_cast<std::uint64_t>(out.bytes().size());
  }
}

void BaseAppRouter::broadcastTopology() {
  BitWriter body;
  body.writeU32(static_cast<std::uint32_t>(cells_.size()));
  for (const auto& c : cells_) {
    body.writeU32(c.cell_id);
    writeBounds(c.bounds, body);
    body.writeU32(c.cluster_ep.ipv4_host_order);
    body.writeU16(c.cluster_ep.port);
  }
  for (const auto& c : cells_) {
    sendClusterPacket(c.cluster_ep, ClusterPacketType::CellTopologyUpdate, body);
  }
}

void BaseAppRouter::broadcastWorldEventsToClientsAndCells(
    const ServerWorldEventsPacket& pkt,
    CellId exclude_cell) {
  BitWriter ev_body;
  encodeWorldEvents(pkt, ev_body);
  for (const auto& entry : clients_) {
    const ClientProxy& proxy = entry.second;
    sendClientPacket(proxy.endpoint, proxy.client_id,
                     PacketType::ServerWorldEvents, ev_body);
  }
  for (auto& wc : ws_clients_) {
    if (wc.fd >= 0 && wc.handshake_done) {
      sendWsClientPacket(wc, PacketType::ServerWorldEvents, ev_body);
    }
  }

  BitWriter cell_body;
  cell_body.writeU32(exclude_cell);
  for (std::uint8_t byte : ev_body.bytes()) {
    cell_body.writeU8(byte);
  }
  for (const auto& c : cells_) {
    if (exclude_cell != kInvalidCellId && c.cell_id == exclude_cell) {
      continue;
    }
    sendClusterPacket(c.cluster_ep, ClusterPacketType::CellWorldEventsSync,
                      cell_body);
  }
  metrics_.world_events_replicated +=
      static_cast<std::uint64_t>(pkt.events.size());
}

void BaseAppRouter::broadcastChatMessage(const ChatMessagePacket& msg) {
  BitWriter body;
  encodeChatMessage(msg, body);
  for (const auto& entry : clients_) {
    const ClientProxy& proxy = entry.second;
    if (msg.channel == ChatChannel::Squad &&
        proxy.team_id != msg.sender_team_id) {
      continue;
    }
    sendClientPacket(proxy.endpoint, proxy.client_id, PacketType::ChatMessage,
                     body);
  }
  for (auto& wc : ws_clients_) {
    if (wc.fd < 0 || !wc.handshake_done) {
      continue;
    }
    if (msg.channel == ChatChannel::Squad &&
        wc.team_id != msg.sender_team_id) {
      continue;
    }
    sendWsClientPacket(wc, PacketType::ChatMessage, body);
  }
}

void BaseAppRouter::pollAndTick(double now_s) {
  pollClusterSocket(now_s);
  pollClientSocket(now_s);
  pollWsSocket(now_s);
}

void BaseAppRouter::pollClientSocket(double now_s) {
  if (!client_socket_.isOpen()) {
    return;
  }

  std::uint8_t buf[kMaxDatagramBytes];
  constexpr int kMaxPacketsPerPoll = 512;

  for (int i = 0; i < kMaxPacketsPerPoll; ++i) {
    UdpEndpoint src{};
    const int n = client_socket_.recvFrom(src, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    metrics_.packets_received += 1u;
    metrics_.bytes_received += static_cast<std::uint64_t>(n);

    BitReader in(buf, static_cast<std::size_t>(n));
    PacketHeader hdr{};
    if (!readPacketHeader(in, hdr)) {
      continue;
    }

    switch (hdr.type) {
      case PacketType::ClientHello: {
        ClientHelloPacket hello{};
        if (!decodeClientHello(in, hello)) {
          continue;
        }

        const auto ep_it = ep_to_client_.find(src);
        if (ep_it != ep_to_client_.end()) {
          const auto cl_it = clients_.find(ep_it->second);
          if (cl_it != clients_.end()) {
            ClientProxy& proxy = cl_it->second;
            proxy.last_heard_s = now_s;
            Vec3 spawn_pos{0.0, 0.0, 0.0};
            if (!proxy.sent_snapshots.empty()) {
              for (const auto& e : proxy.sent_snapshots.back().entities) {
                if (e.entity_id == proxy.entity_id) {
                  spawn_pos = e.position;
                  break;
                }
              }
            }
            BitWriter body;
            const ServerWelcomePacket welcome{
                .assigned_client_id = proxy.client_id,
                .assigned_entity_id = proxy.entity_id,
                .tick_hz = kDefaultTickHz,
                .spawn_position = spawn_pos,
            };
            encodeServerWelcome(welcome, body);
            sendClientPacket(src, proxy.client_id, PacketType::ServerWelcome,
                             body);
            continue;
          }
          ep_to_client_.erase(ep_it);
        }

        if (cells_.empty()) {
          // Wait until at least one cell is registered so we know where to spawn.
          continue;
        }

        const std::uint16_t assigned_id = next_client_id_++;
        if (next_client_id_ == 0u) {
          next_client_id_ = 1u;
        }
        const EntityId entity_id = next_entity_id_++;

        Vec3 spawn_pos{0.0, 0.0, 0.0};
        if (!spawn_positions_.empty()) {
          spawn_pos = spawn_positions_[next_spawn_idx_ % spawn_positions_.size()];
          ++next_spawn_idx_;
        }

        const CellDescriptor* cell = findCellContainingXZ(spawn_pos);
        if (cell == nullptr) {
          cell = &cells_[0];
        }

        ClientProxy proxy{};
        proxy.client_id = assigned_id;
        proxy.entity_id = entity_id;
        proxy.owner_cell = cell->cell_id;
        proxy.endpoint = src;
        proxy.team_id = hello.requested_team;
        proxy.last_heard_s = now_s;
        proxy.acked_snapshot_tick = 0u;

        clients_.emplace(assigned_id, proxy);
        ep_to_client_[src] = assigned_id;
        entity_to_client_[entity_id] = assigned_id;
        entity_owner_[entity_id] = cell->cell_id;

        BitWriter spawn_body;
        spawn_body.writeU16(assigned_id);
        writeEntityId(entity_id, spawn_body);
        spawn_body.writeU8(hello.requested_team);
        writeVec3Pos(spawn_pos, spawn_body);
        sendClusterPacket(cell->cluster_ep, ClusterPacketType::RouterSpawnPlayer,
                          spawn_body);

        BitWriter welcome_body;
        const ServerWelcomePacket welcome{
            .assigned_client_id = assigned_id,
            .assigned_entity_id = entity_id,
            .tick_hz = kDefaultTickHz,
            .spawn_position = spawn_pos,
        };
        encodeServerWelcome(welcome, welcome_body);
        sendClientPacket(src, assigned_id, PacketType::ServerWelcome,
                         welcome_body);
        break;
      }

      case PacketType::ClientInput: {
        ClientInputPacket inp{};
        if (!decodeClientInputPacket(in, inp)) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it == clients_.end() || it->second.endpoint != src) {
          continue;
        }
        ClientProxy& proxy = it->second;
        proxy.last_heard_s = now_s;
        proxy.acked_snapshot_tick = inp.acked_snapshot_tick;

        const auto oit = entity_owner_.find(proxy.entity_id);
        if (oit != entity_owner_.end()) {
          proxy.owner_cell = oit->second;
        }
        const CellDescriptor* cell = findCellById(proxy.owner_cell);
        if (cell != nullptr) {
          BitWriter body;
          writeEntityId(proxy.entity_id, body);
          body.writeU16(proxy.client_id);
          encodeInputCmd(inp.cmd, body);
          sendClusterPacket(cell->cluster_ep,
                            ClusterPacketType::RouterForwardInput, body);
        }
        break;
      }

      case PacketType::Ping: {
        PingPongPacket ping{};
        if (!decodePingPong(in, ping)) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it != clients_.end() && it->second.endpoint == src) {
          it->second.last_heard_s = now_s;
        }
        BitWriter body;
        encodePingPong(ping, body);
        sendClientPacket(src, hdr.client_id, PacketType::Pong, body);
        break;
      }

      case PacketType::ClientWorldAction: {
        ServerWorldEventsPacket pkt{};
        if (!decodeWorldEvents(in, pkt) || pkt.events.empty()) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it == clients_.end() || it->second.endpoint != src) {
          continue;
        }
        ClientProxy& proxy = it->second;
        proxy.last_heard_s = now_s;
        for (auto& ev : pkt.events) {
          ev.actor_id = proxy.entity_id;
          ev.team_id = proxy.team_id;
        }
        broadcastWorldEventsToClientsAndCells(pkt, kInvalidCellId);
        break;
      }

      case PacketType::ChatMessage: {
        ChatMessagePacket msg{};
        if (!decodeChatMessage(in, msg)) {
          continue;
        }
        const auto it = clients_.find(hdr.client_id);
        if (it == clients_.end() || it->second.endpoint != src) {
          continue;
        }
        ClientProxy& proxy = it->second;
        proxy.last_heard_s = now_s;
        msg.sender_entity_id = proxy.entity_id;
        msg.sender_team_id = proxy.team_id;
        broadcastChatMessage(msg);
        break;
      }

      case PacketType::Disconnect: {
        const auto it = clients_.find(hdr.client_id);
        if (it != clients_.end() && it->second.endpoint == src) {
          const EntityId entity_id = it->second.entity_id;
          CellId owner = it->second.owner_cell;
          const auto oit = entity_owner_.find(entity_id);
          if (oit != entity_owner_.end()) {
            owner = oit->second;
          }
          if (const CellDescriptor* cell = findCellById(owner)) {
            BitWriter body;
            writeEntityId(entity_id, body);
            sendClusterPacket(cell->cluster_ep,
                              ClusterPacketType::RouterRemoveEntity, body);
          }
          ep_to_client_.erase(it->second.endpoint);
          entity_to_client_.erase(entity_id);
          entity_owner_.erase(entity_id);
          clients_.erase(it);
        }
        break;
      }

      default:
        break;
    }
  }
}

void BaseAppRouter::handleWsHandshake(WsClientProxy& c) {
  if (c.fd < 0 || c.handshake_done) {
    return;
  }
  static constexpr std::uint8_t kHeaderEnd[4] = {'\r', '\n', '\r', '\n'};
  const auto it =
      std::search(c.rx_buf.begin(), c.rx_buf.end(), kHeaderEnd, kHeaderEnd + 4);
  if (it == c.rx_buf.end()) {
    if (c.rx_buf.size() > 16384u) {
      wsCloseFd(c.fd);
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
    wsCloseFd(c.fd);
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
      if (wsEqualsIgnoreCaseAscii(name, "Sec-WebSocket-Key")) {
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
    (void)wsSendAllTcp(c.fd, reinterpret_cast<const std::uint8_t*>(kBad),
                       sizeof(kBad) - 1u);
    wsCloseFd(c.fd);
    c.fd = -1;
    c.rx_buf.clear();
    return;
  }

  const std::string accept = wsComputeAccept(ws_key);
  std::string resp;
  resp += "HTTP/1.1 101 Switching Protocols\r\n";
  resp += "Upgrade: websocket\r\n";
  resp += "Connection: Upgrade\r\n";
  resp += "Sec-WebSocket-Accept: ";
  resp += accept;
  resp += "\r\n\r\n";

  if (!wsSendAllTcp(c.fd, reinterpret_cast<const std::uint8_t*>(resp.data()),
                    resp.size())) {
    wsCloseFd(c.fd);
    c.fd = -1;
    c.rx_buf.clear();
    return;
  }

  c.rx_buf.erase(c.rx_buf.begin(),
                 c.rx_buf.begin() +
                     static_cast<std::ptrdiff_t>(header_len + 4u));
  c.handshake_done = true;
}

bool BaseAppRouter::parseWsFrames(WsClientProxy& c, double now_s) {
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

    if (payload_len > kMaxWsFramePayloadBytes) {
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
      (void)wsSendControlFrame(c.fd, 0x8u, close_code, close_len);
      c.rx_buf.clear();
      return false;
    }
    if (opcode == 0x9u) {
      (void)wsSendControlFrame(c.fd, 0xAu, payload.data(), payload.size());
      continue;
    }
    if (opcode == 0xAu) {
      continue;
    }
    if (opcode == 0x2u && fin) {
      handleWsBinaryPayload(c, payload, now_s);
    }
  }

  if (offset > 0u && offset <= c.rx_buf.size()) {
    c.rx_buf.erase(c.rx_buf.begin(),
                   c.rx_buf.begin() + static_cast<std::ptrdiff_t>(offset));
  }
  return c.fd >= 0;
}

void BaseAppRouter::handleWsBinaryPayload(
    WsClientProxy& c,
    const std::vector<std::uint8_t>& payload,
    double now_s) {
  if (payload.empty()) {
    return;
  }
  metrics_.packets_received += 1u;
  metrics_.bytes_received += static_cast<std::uint64_t>(payload.size());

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
        Vec3 spawn_pos{0.0, 0.0, 0.0};
        if (!c.sent_snapshots.empty()) {
          for (const auto& e : c.sent_snapshots.back().entities) {
            if (e.entity_id == c.entity_id) {
              spawn_pos = e.position;
              break;
            }
          }
        }
        BitWriter body;
        const ServerWelcomePacket welcome{
            .assigned_client_id = c.client_id,
            .assigned_entity_id = c.entity_id,
            .tick_hz = kDefaultTickHz,
            .spawn_position = spawn_pos,
        };
        encodeServerWelcome(welcome, body);
        sendWsClientPacket(c, PacketType::ServerWelcome, body);
        return;
      }

      if (cells_.empty()) {
        return;
      }

      const std::uint16_t assigned_id = next_client_id_++;
      if (next_client_id_ == 0u) {
        next_client_id_ = 1u;
      }
      const EntityId entity_id = next_entity_id_++;

      Vec3 spawn_pos{0.0, 0.0, 0.0};
      if (!spawn_positions_.empty()) {
        spawn_pos = spawn_positions_[next_spawn_idx_ % spawn_positions_.size()];
        ++next_spawn_idx_;
      }

      const CellDescriptor* cell = findCellContainingXZ(spawn_pos);
      if (cell == nullptr) {
        cell = &cells_[0];
      }

      c.client_id = assigned_id;
      c.entity_id = entity_id;
      c.owner_cell = cell->cell_id;
      c.team_id = hello.requested_team;
      c.last_heard_s = now_s;
      c.acked_snapshot_tick = 0u;
      c.sent_snapshots.clear();

      entity_to_client_[entity_id] = assigned_id;
      entity_owner_[entity_id] = cell->cell_id;

      BitWriter spawn_body;
      spawn_body.writeU16(assigned_id);
      writeEntityId(entity_id, spawn_body);
      spawn_body.writeU8(hello.requested_team);
      writeVec3Pos(spawn_pos, spawn_body);
      sendClusterPacket(cell->cluster_ep, ClusterPacketType::RouterSpawnPlayer,
                        spawn_body);

      BitWriter welcome_body;
      const ServerWelcomePacket welcome{
          .assigned_client_id = assigned_id,
          .assigned_entity_id = entity_id,
          .tick_hz = kDefaultTickHz,
          .spawn_position = spawn_pos,
      };
      encodeServerWelcome(welcome, welcome_body);
      sendWsClientPacket(c, PacketType::ServerWelcome, welcome_body);
      break;
    }

    case PacketType::ClientInput: {
      ClientInputPacket inp{};
      if (!decodeClientInputPacket(in, inp)) {
        return;
      }
      if (c.client_id == 0u || hdr.client_id != c.client_id ||
          c.entity_id == kInvalidEntityId) {
        return;
      }
      c.last_heard_s = now_s;
      c.acked_snapshot_tick = inp.acked_snapshot_tick;

      const auto oit = entity_owner_.find(c.entity_id);
      if (oit != entity_owner_.end()) {
        c.owner_cell = oit->second;
      }
      const CellDescriptor* cell = findCellById(c.owner_cell);
      if (cell != nullptr) {
        BitWriter body;
        writeEntityId(c.entity_id, body);
        body.writeU16(c.client_id);
        encodeInputCmd(inp.cmd, body);
        sendClusterPacket(cell->cluster_ep,
                          ClusterPacketType::RouterForwardInput, body);
      }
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
      sendWsClientPacket(c, PacketType::Pong, body);
      break;
    }

    case PacketType::ClientWorldAction: {
      ServerWorldEventsPacket pkt{};
      if (!decodeWorldEvents(in, pkt) || pkt.events.empty()) {
        return;
      }
      if (c.client_id == 0u || hdr.client_id != c.client_id ||
          c.entity_id == kInvalidEntityId) {
        return;
      }
      c.last_heard_s = now_s;
      for (auto& ev : pkt.events) {
        ev.actor_id = c.entity_id;
        ev.team_id = c.team_id;
      }
      broadcastWorldEventsToClientsAndCells(pkt, kInvalidCellId);
      break;
    }

    case PacketType::ChatMessage: {
      ChatMessagePacket msg{};
      if (!decodeChatMessage(in, msg)) {
        return;
      }
      if (c.client_id == 0u || hdr.client_id != c.client_id ||
          c.entity_id == kInvalidEntityId) {
        return;
      }
      c.last_heard_s = now_s;
      msg.sender_entity_id = c.entity_id;
      msg.sender_team_id = c.team_id;
      broadcastChatMessage(msg);
      break;
    }

    case PacketType::Disconnect: {
      if (hdr.client_id == c.client_id) {
        if (c.entity_id != kInvalidEntityId) {
          CellId owner = c.owner_cell;
          const auto oit = entity_owner_.find(c.entity_id);
          if (oit != entity_owner_.end()) {
            owner = oit->second;
          }
          if (const CellDescriptor* cell = findCellById(owner)) {
            BitWriter body;
            writeEntityId(c.entity_id, body);
            sendClusterPacket(cell->cluster_ep,
                              ClusterPacketType::RouterRemoveEntity, body);
          }
          entity_to_client_.erase(c.entity_id);
          entity_owner_.erase(c.entity_id);
          c.entity_id = kInvalidEntityId;
        }
        c.client_id = 0u;
        c.sent_snapshots.clear();
        c.rx_buf.clear();
        if (c.fd >= 0) {
          wsCloseFd(c.fd);
          c.fd = -1;
        }
      }
      break;
    }

    default:
      break;
  }
}

void BaseAppRouter::pollWsSocket(double now_s) {
  if (ws_listen_fd_ < 0) {
    return;
  }

  auto cleanup_client = [&](WsClientProxy& c) {
    if (c.entity_id != kInvalidEntityId) {
      CellId owner = c.owner_cell;
      const auto oit = entity_owner_.find(c.entity_id);
      if (oit != entity_owner_.end()) {
        owner = oit->second;
      }
      if (const CellDescriptor* cell = findCellById(owner)) {
        BitWriter body;
        writeEntityId(c.entity_id, body);
        sendClusterPacket(cell->cluster_ep,
                          ClusterPacketType::RouterRemoveEntity, body);
      }
      entity_to_client_.erase(c.entity_id);
      entity_owner_.erase(c.entity_id);
      c.entity_id = kInvalidEntityId;
    }
    c.client_id = 0u;
    c.handshake_done = false;
    c.sent_snapshots.clear();
    c.rx_buf.clear();
    if (c.fd >= 0) {
      wsCloseFd(c.fd);
      c.fd = -1;
    }
  };

  for (int i = 0; i < 64; ++i) {
    sockaddr_in peer{};
    WsSockLen peer_len = static_cast<WsSockLen>(sizeof(peer));
    const int fd = static_cast<int>(
        ::accept(ws_listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len));
    if (fd < 0) {
      break;
    }
    (void)wsSetNonBlocking(fd);
    const int nodelay = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&nodelay),
                       static_cast<WsSockLen>(sizeof(nodelay)));
    WsClientProxy c{};
    c.fd = fd;
    c.last_heard_s = now_s;
    ws_clients_.push_back(std::move(c));
  }

  std::uint8_t buf[4096];
  for (WsClientProxy& c : ws_clients_) {
    if (c.fd < 0) {
      continue;
    }

    int read_state = 1;
    for (int i = 0; i < 32; ++i) {
      const int n = wsRecvRawTcp(c.fd, buf, sizeof(buf));
      if (n > 0) {
        c.rx_buf.insert(c.rx_buf.end(), buf,
                        buf + static_cast<std::size_t>(n));
        if (c.rx_buf.size() > kMaxWsRxBufferBytes) {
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
      cleanup_client(c);
      continue;
    }

    if (!c.handshake_done) {
      if (c.last_heard_s <= 0.0) {
        c.last_heard_s = now_s;
      }
      handleWsHandshake(c);
      if (c.fd < 0) {
        continue;
      }
      if (!c.handshake_done) {
        if (read_state == 0 || (now_s - c.last_heard_s) > kWsClientTimeoutS) {
          cleanup_client(c);
        }
        continue;
      }
      c.last_heard_s = now_s;
    }

    if (!c.rx_buf.empty()) {
      if (!parseWsFrames(c, now_s)) {
        cleanup_client(c);
        continue;
      }
    }

    if (c.fd >= 0 &&
        (read_state == 0 || (now_s - c.last_heard_s) > kWsClientTimeoutS)) {
      cleanup_client(c);
    }
  }

  ws_clients_.erase(
      std::remove_if(ws_clients_.begin(), ws_clients_.end(),
                     [](const WsClientProxy& c) { return c.fd < 0; }),
      ws_clients_.end());
}

void BaseAppRouter::pollClusterSocket(double now_s) {
  (void)now_s;
  if (!cluster_socket_.isOpen()) {
    return;
  }

  std::uint8_t buf[kMaxDatagramBytes];
  constexpr int kMaxPacketsPerPoll = 512;

  for (int i = 0; i < kMaxPacketsPerPoll; ++i) {
    UdpEndpoint src{};
    const int n = cluster_socket_.recvFrom(src, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    metrics_.packets_received += 1u;
    metrics_.bytes_received += static_cast<std::uint64_t>(n);
    if (static_cast<std::size_t>(n) < 4u) {
      continue;
    }

    BitReader in(buf, static_cast<std::size_t>(n));
    ClusterPacketHeader hdr{};
    if (!readClusterHeader(in, hdr)) {
      continue;
    }

    switch (hdr.type) {
      case ClusterPacketType::CellRegister: {
        CellDescriptor d{};
        d.cell_id = in.readU32();
        d.bounds = readBounds(in);
        d.real_entity_count = in.readU32();
        d.avg_tick_ms =
            static_cast<float>(in.readQuantizedFloat(0.0, 100.0, 16));
        std::string name;
        (void)readString(in, name);
        if (in.overflow()) {
          continue;
        }
        d.cluster_ep = src;

        bool updated = false;
        for (auto& existing : cells_) {
          if (existing.cell_id == d.cell_id) {
            existing.bounds = d.bounds;
            existing.cluster_ep = d.cluster_ep;
            if (d.real_entity_count > 0u) {
              existing.real_entity_count = d.real_entity_count;
            }
            updated = true;
            break;
          }
        }
        if (!updated) {
          cells_.push_back(d);
        }
        std::sort(cells_.begin(), cells_.end(),
                  [](const CellDescriptor& a, const CellDescriptor& b) {
                    return a.cell_id < b.cell_id;
                  });
        broadcastTopology();
        break;
      }

      case ClusterPacketType::CellLoadReport: {
        const CellId cell_id = in.readU32();
        const std::uint32_t real_count = in.readU32();
        const float avg_ms =
            static_cast<float>(in.readQuantizedFloat(0.0, 100.0, 16));
        if (in.overflow()) {
          continue;
        }
        for (auto& c : cells_) {
          if (c.cell_id == cell_id) {
            c.real_entity_count = real_count;
            c.avg_tick_ms = avg_ms;
            break;
          }
        }
        break;
      }

      case ClusterPacketType::CellEntityHandoffAck: {
        const EntityId entity_id = readEntityId(in);
        const CellId new_cell_id = in.readU32();
        const std::uint16_t client_id = in.readU16();
        if (in.overflow()) {
          continue;
        }
        entity_owner_[entity_id] = new_cell_id;
        if (client_id != 0u) {
          const auto cit = clients_.find(client_id);
          if (cit != clients_.end()) {
            cit->second.owner_cell = new_cell_id;
          }
          for (auto& wc : ws_clients_) {
            if (wc.fd >= 0 && wc.client_id == client_id) {
              wc.owner_cell = new_cell_id;
            }
          }
        }
        metrics_.handoffs_completed += 1u;
        break;
      }

      case ClusterPacketType::CellSnapshotPush: {
        const std::uint16_t client_id = in.readU16();
        const EntityId viewer_entity_id = readEntityId(in);
        WorldSnapshotPacket snap{};
        if (!decodeSnapshot(in, snap) || in.overflow()) {
          continue;
        }
        (void)viewer_entity_id;

        bool delivered = false;
        const auto cit = clients_.find(client_id);
        if (cit != clients_.end()) {
          ClientProxy& proxy = cit->second;
          const WorldSnapshotPacket* baseline =
              findBaseline(proxy.sent_snapshots, proxy.acked_snapshot_tick);

          BitWriter snap_body;
          encodeDeltaSnapshot(snap, baseline, snap_body);

          proxy.sent_snapshots.push_back(snap);
          while (proxy.sent_snapshots.size() > 32u) {
            proxy.sent_snapshots.pop_front();
          }

          sendClientPacket(proxy.endpoint, proxy.client_id,
                           PacketType::ServerSnapshotDelta, snap_body);
          delivered = true;
        }

        if (!delivered) {
          for (auto& wc : ws_clients_) {
            if (wc.fd < 0 || !wc.handshake_done || wc.client_id != client_id) {
              continue;
            }
            const WorldSnapshotPacket* baseline =
                findBaseline(wc.sent_snapshots, wc.acked_snapshot_tick);

            BitWriter snap_body;
            encodeDeltaSnapshot(snap, baseline, snap_body);

            wc.sent_snapshots.push_back(snap);
            while (wc.sent_snapshots.size() > 32u) {
              wc.sent_snapshots.pop_front();
            }

            sendWsClientPacket(wc, PacketType::ServerSnapshotDelta, snap_body);
            delivered = true;
            break;
          }
        }

        if (delivered) {
          metrics_.snapshots_pushed += 1u;
        }
        break;
      }

      case ClusterPacketType::CellCombatEventsPush: {
        ServerCombatEventsPacket combat{};
        if (!decodeCombatEvents(in, combat) || in.overflow()) {
          continue;
        }
        BitWriter ev_body;
        encodeCombatEvents(combat, ev_body);
        for (const auto& entry : clients_) {
          const ClientProxy& proxy = entry.second;
          sendClientPacket(proxy.endpoint, proxy.client_id,
                           PacketType::ServerCombatEvents, ev_body);
        }
        for (auto& wc : ws_clients_) {
          if (wc.fd >= 0 && wc.handshake_done) {
            sendWsClientPacket(wc, PacketType::ServerCombatEvents, ev_body);
          }
        }
        break;
      }

      case ClusterPacketType::CellWorldEventsPush: {
        ServerWorldEventsPacket pkt{};
        if (!decodeWorldEvents(in, pkt) || in.overflow()) {
          continue;
        }
        CellId sender_cell = kInvalidCellId;
        for (const auto& c : cells_) {
          if (c.cluster_ep == src) {
            sender_cell = c.cell_id;
            break;
          }
        }
        broadcastWorldEventsToClientsAndCells(pkt, sender_cell);
        break;
      }

      default:
        break;
    }
  }
}

bool BaseAppRouter::rebalanceBoundariesX(double max_shift_m,
                                         double min_cell_width_m) {
  if (cells_.size() < 2u || max_shift_m <= 0.0) {
    return false;
  }

  std::vector<std::size_t> order(cells_.size());
  for (std::size_t i = 0u; i < order.size(); ++i) {
    order[i] = i;
  }
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    return cells_[a].bounds.min_x < cells_[b].bounds.min_x;
  });

  const double min_width = std::max(0.0, min_cell_width_m);
  bool moved = false;

  for (std::size_t k = 0u; k + 1u < order.size(); ++k) {
    CellDescriptor& left = cells_[order[k]];
    CellDescriptor& right = cells_[order[k + 1u]];
    if (std::abs(left.bounds.max_x - right.bounds.min_x) >= 1e-3) {
      continue;
    }

    const std::int64_t left_count =
        static_cast<std::int64_t>(left.real_entity_count);
    const std::int64_t right_count =
        static_cast<std::int64_t>(right.real_entity_count);
    const std::int64_t diff = left_count - right_count;
    if (std::abs(diff) < 4) {
      continue;
    }

    const double cur_x = left.bounds.max_x;
    const double min_allowed_x = left.bounds.min_x + min_width;
    const double max_allowed_x = right.bounds.max_x - min_width;
    if (min_allowed_x > max_allowed_x) {
      continue;
    }

    double new_x = cur_x;
    if (diff > 0) {
      const double desired =
          std::min(max_shift_m, static_cast<double>(diff) * 0.25);
      const double room = std::max(0.0, cur_x - min_allowed_x);
      const double step = std::min(desired, room);
      if (step > 1e-6) {
        new_x = cur_x - step;
      }
    } else {
      const double desired =
          std::min(max_shift_m, static_cast<double>(-diff) * 0.25);
      const double room = std::max(0.0, max_allowed_x - cur_x);
      const double step = std::min(desired, room);
      if (step > 1e-6) {
        new_x = cur_x + step;
      }
    }

    if (std::abs(new_x - cur_x) <= 1e-9) {
      continue;
    }

    left.bounds.max_x = new_x;
    right.bounds.min_x = new_x;
    ++metrics_.boundary_rebalances;
    moved = true;
  }

  if (moved) {
    broadcastTopology();
  }
  return moved;
}

bool BaseAppRouter::rebalanceBoundaries2D(double max_shift_m,
                                          double min_cell_extent_m) {
  if (cells_.size() < 2u || max_shift_m <= 0.0) {
    return false;
  }

  const double min_extent = std::max(0.0, min_cell_extent_m);
  bool moved = false;
  constexpr double kEps = 1e-3;

  // 1) X-axis rebalancing across every global internal vertical split line so
  // 2x2 grids move the entire vertical split coherently without T-junctions.
  {
    std::vector<double> split_xs;
    for (const auto& west_cand : cells_) {
      const double sx = west_cand.bounds.max_x;
      if (west_cand.bounds.min_x >= sx - kEps) {
        continue;
      }
      bool has_east_partner = false;
      for (const auto& east_cand : cells_) {
        if (std::abs(east_cand.bounds.min_x - sx) < kEps &&
            east_cand.bounds.max_x > sx + kEps) {
          has_east_partner = true;
          break;
        }
      }
      if (!has_east_partner) {
        continue;
      }
      bool seen = false;
      for (double existing : split_xs) {
        if (std::abs(existing - sx) < kEps) {
          seen = true;
          break;
        }
      }
      if (!seen) {
        split_xs.push_back(sx);
      }
    }
    std::sort(split_xs.begin(), split_xs.end());

    for (double cur_x : split_xs) {
      std::int64_t west_count = 0;
      std::int64_t east_count = 0;
      double west_min_x = std::numeric_limits<double>::infinity();
      double east_max_x = -std::numeric_limits<double>::infinity();
      for (const auto& c : cells_) {
        if (std::abs(c.bounds.max_x - cur_x) < kEps &&
            c.bounds.min_x < cur_x - kEps) {
          west_count += static_cast<std::int64_t>(c.real_entity_count);
          west_min_x = std::min(west_min_x, c.bounds.min_x);
        } else if (std::abs(c.bounds.min_x - cur_x) < kEps &&
                   c.bounds.max_x > cur_x + kEps) {
          east_count += static_cast<std::int64_t>(c.real_entity_count);
          east_max_x = std::max(east_max_x, c.bounds.max_x);
        }
      }

      const std::int64_t diff = west_count - east_count;
      if (std::abs(diff) < 4) {
        continue;
      }
      if (!std::isfinite(west_min_x) || !std::isfinite(east_max_x)) {
        continue;
      }
      const double min_allowed_x = west_min_x + min_extent;
      const double max_allowed_x = east_max_x - min_extent;
      if (min_allowed_x > max_allowed_x) {
        continue;
      }

      double new_x = cur_x;
      const double desired =
          std::min(max_shift_m, static_cast<double>(std::abs(diff)) * 0.25);
      if (diff > 0) {
        const double room = std::max(0.0, cur_x - min_allowed_x);
        const double step = std::min(desired, room);
        if (step > 1e-6) {
          new_x = cur_x - step;
        }
      } else {
        const double room = std::max(0.0, max_allowed_x - cur_x);
        const double step = std::min(desired, room);
        if (step > 1e-6) {
          new_x = cur_x + step;
        }
      }

      if (std::abs(new_x - cur_x) <= 1e-9) {
        continue;
      }

      for (auto& c : cells_) {
        if (std::abs(c.bounds.max_x - cur_x) < kEps &&
            c.bounds.min_x < cur_x - kEps) {
          c.bounds.max_x = new_x;
        }
        if (std::abs(c.bounds.min_x - cur_x) < kEps &&
            c.bounds.max_x > cur_x + kEps) {
          c.bounds.min_x = new_x;
        }
      }
      ++metrics_.boundary_rebalances;
      moved = true;
    }
  }

  // 2) Z-axis rebalancing across every global internal horizontal split line so
  // 2x2 grids move the entire horizontal split coherently across columns.
  {
    std::vector<double> split_zs;
    for (const auto& south_cand : cells_) {
      const double sz = south_cand.bounds.max_z;
      if (south_cand.bounds.min_z >= sz - kEps) {
        continue;
      }
      bool has_north_partner = false;
      for (const auto& north_cand : cells_) {
        if (std::abs(north_cand.bounds.min_z - sz) < kEps &&
            north_cand.bounds.max_z > sz + kEps) {
          has_north_partner = true;
          break;
        }
      }
      if (!has_north_partner) {
        continue;
      }
      bool seen = false;
      for (double existing : split_zs) {
        if (std::abs(existing - sz) < kEps) {
          seen = true;
          break;
        }
      }
      if (!seen) {
        split_zs.push_back(sz);
      }
    }
    std::sort(split_zs.begin(), split_zs.end());

    for (double cur_z : split_zs) {
      std::int64_t south_count = 0;
      std::int64_t north_count = 0;
      double south_min_z = std::numeric_limits<double>::infinity();
      double north_max_z = -std::numeric_limits<double>::infinity();
      for (const auto& c : cells_) {
        if (std::abs(c.bounds.max_z - cur_z) < kEps &&
            c.bounds.min_z < cur_z - kEps) {
          south_count += static_cast<std::int64_t>(c.real_entity_count);
          south_min_z = std::min(south_min_z, c.bounds.min_z);
        } else if (std::abs(c.bounds.min_z - cur_z) < kEps &&
                   c.bounds.max_z > cur_z + kEps) {
          north_count += static_cast<std::int64_t>(c.real_entity_count);
          north_max_z = std::max(north_max_z, c.bounds.max_z);
        }
      }

      const std::int64_t diff = south_count - north_count;
      if (std::abs(diff) < 4) {
        continue;
      }
      if (!std::isfinite(south_min_z) || !std::isfinite(north_max_z)) {
        continue;
      }
      const double min_allowed_z = south_min_z + min_extent;
      const double max_allowed_z = north_max_z - min_extent;
      if (min_allowed_z > max_allowed_z) {
        continue;
      }

      double new_z = cur_z;
      const double desired =
          std::min(max_shift_m, static_cast<double>(std::abs(diff)) * 0.25);
      if (diff > 0) {
        const double room = std::max(0.0, cur_z - min_allowed_z);
        const double step = std::min(desired, room);
        if (step > 1e-6) {
          new_z = cur_z - step;
        }
      } else {
        const double room = std::max(0.0, max_allowed_z - cur_z);
        const double step = std::min(desired, room);
        if (step > 1e-6) {
          new_z = cur_z + step;
        }
      }

      if (std::abs(new_z - cur_z) <= 1e-9) {
        continue;
      }

      for (auto& c : cells_) {
        if (std::abs(c.bounds.max_z - cur_z) < kEps &&
            c.bounds.min_z < cur_z - kEps) {
          c.bounds.max_z = new_z;
        }
        if (std::abs(c.bounds.min_z - cur_z) < kEps &&
            c.bounds.max_z > cur_z + kEps) {
          c.bounds.min_z = new_z;
        }
      }
      ++metrics_.boundary_rebalances;
      moved = true;
    }
  }

  if (moved) {
    broadcastTopology();
  }
  return moved;
}

}  // namespace shooter::net
