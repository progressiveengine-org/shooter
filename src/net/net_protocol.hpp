// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"
#include "net/bitstream.hpp"
#include "net/sim_loopback.hpp"

namespace shooter::net {

inline constexpr std::uint16_t kPacketMagic = 0x5348u;  // "SH"
inline constexpr std::uint8_t kProtocolVersion = 1;
inline constexpr std::size_t kMaxDatagramBytes = 1400;

enum class PacketType : std::uint8_t {
  ClientHello = 1,
  ServerWelcome = 2,
  ClientInput = 3,
  ServerSnapshotDelta = 4,
  ServerCombatEvents = 5,
  Ping = 6,
  Pong = 7,
  Disconnect = 8,
  ServerWorldEvents = 9,
  ClientWorldAction = 10,
  ChatMessage = 11,
};

struct PacketHeader {
  std::uint16_t magic = kPacketMagic;
  std::uint8_t version = kProtocolVersion;
  PacketType type = PacketType::ClientHello;
  std::uint16_t client_id = 0;
};

struct ClientHelloPacket {
  std::uint32_t client_nonce = 0;
  std::uint8_t requested_team = 0;
};

struct ServerWelcomePacket {
  std::uint16_t assigned_client_id = 0;
  EntityId assigned_entity_id = kInvalidEntityId;
  std::uint32_t tick_hz = kDefaultTickHz;
  Vec3 spawn_position{};
};

struct ClientInputPacket {
  InputCmd cmd{};
  Tick acked_snapshot_tick = 0;
};

struct ShotFiredNetEvent {
  EntityId shooter_id = kInvalidEntityId;
  std::uint16_t weapon_id = 1;
  Vec3 muzzle_pos{};
  Vec3 dir{0.0, 0.0, -1.0};
};

struct ServerCombatEventsPacket {
  Tick server_tick = 0;
  std::vector<ShotFiredNetEvent> shots;
  std::vector<combat::TracerSegment> tracers;
  std::vector<combat::ProjectileImpactEvent> impacts;
  std::vector<combat::GrenadeDetonationEvent> detonations;
};

struct PingPongPacket {
  std::uint32_t token = 0;
  std::uint64_t timestamp_us = 0;
};

enum class WorldSyncEventKind : std::uint8_t {
  CrateSearched = 1,
  BarrelDetonated = 2,
  RallyBeaconDeployed = 3,
  RespawnRequested = 4,
  DoorToggled = 5,
  BreakerToggled = 6,
  SquadInvite = 7,
  PlayerTradeOffer = 8,
  WindowShattered = 9,
  LightShattered = 10,
  GadgetPlaced = 11,
  DoorBreached = 12,
  TacticalRadioPing = 13,
  ModeChanged = 14,
  DroneTelemetry = 15,
};

struct WorldSyncEvent {
  WorldSyncEventKind kind = WorldSyncEventKind::CrateSearched;
  std::uint32_t target_id = 0;
  EntityId actor_id = kInvalidEntityId;
  Vec3 position{};
  std::uint8_t team_id = 0;
};

struct ServerWorldEventsPacket {
  Tick server_tick = 0;
  std::vector<WorldSyncEvent> events;
};

enum class ChatChannel : std::uint8_t {
  All = 0,
  Squad = 1,
  Trade = 2,
};

struct ChatMessagePacket {
  ChatChannel channel = ChatChannel::All;
  EntityId sender_entity_id = kInvalidEntityId;
  std::uint8_t sender_team_id = 0;
  std::string sender_callsign;
  std::string text;
};

void writePacketHeader(const PacketHeader& hdr, BitWriter& out);
[[nodiscard]] bool readPacketHeader(BitReader& in, PacketHeader& out) noexcept;

void encodeClientHello(const ClientHelloPacket& p, BitWriter& out);
[[nodiscard]] bool decodeClientHello(BitReader& in, ClientHelloPacket& out) noexcept;

void encodeServerWelcome(const ServerWelcomePacket& p, BitWriter& out);
[[nodiscard]] bool decodeServerWelcome(BitReader& in, ServerWelcomePacket& out) noexcept;

void encodeClientInputPacket(const ClientInputPacket& p, BitWriter& out);
[[nodiscard]] bool decodeClientInputPacket(BitReader& in, ClientInputPacket& out) noexcept;

/**
 * Delta-compressed snapshot encoding against an optional `baseline` snapshot.
 * When `baseline != nullptr` and `baseline->server_tick != 0`, unchanged entity
 * fields are omitted via a compact per-entity field bitmask.
 */
void encodeDeltaSnapshot(const WorldSnapshotPacket& current,
                         const WorldSnapshotPacket* baseline,
                         BitWriter& out);

[[nodiscard]] bool decodeDeltaSnapshot(BitReader& in,
                                       const WorldSnapshotPacket* baseline,
                                       WorldSnapshotPacket& out,
                                       Tick* out_baseline_tick = nullptr);

void encodeCombatEvents(const ServerCombatEventsPacket& p, BitWriter& out);
[[nodiscard]] bool decodeCombatEvents(BitReader& in, ServerCombatEventsPacket& out);

void encodePingPong(const PingPongPacket& p, BitWriter& out);
[[nodiscard]] bool decodePingPong(BitReader& in, PingPongPacket& out) noexcept;

void encodeWorldEvents(const ServerWorldEventsPacket& p, BitWriter& out);
[[nodiscard]] bool decodeWorldEvents(BitReader& in, ServerWorldEventsPacket& out);

void encodeChatMessage(const ChatMessagePacket& p, BitWriter& out);
[[nodiscard]] bool decodeChatMessage(BitReader& in, ChatMessagePacket& out);

}  // namespace shooter::net
