// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "net/net_protocol.hpp"
#include "net/sim_loopback.hpp"
#include "net/udp_transport.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::net {

struct DedicatedServerConfig {
  std::uint16_t port = 27015;
  bool loopback_only = false;
  std::uint32_t tick_hz = kDefaultTickHz;
  double aoi_radius_m = 120.0;
  bool lag_comp_enabled = true;
  double client_timeout_s = 10.0;
};

struct DedicatedServerStats {
  Tick ticks_run = 0;
  std::size_t connected_clients = 0;
  std::uint64_t packets_in = 0;
  std::uint64_t packets_out = 0;
  std::uint64_t bytes_in = 0;
  std::uint64_t bytes_out = 0;
  double last_tick_ms = 0.0;
  double max_tick_ms = 0.0;
};

/**
 * Headless C++26 authoritative UDP game server (zero GL/SDL dependencies).
 */
class DedicatedShooterServer {
 public:
  bool start(const DedicatedServerConfig& cfg,
             const spatial::Bvh3D* world_bvh,
             std::string* why = nullptr);
  void stop();

  [[nodiscard]] bool isRunning() const noexcept { return socket_.isOpen(); }
  [[nodiscard]] std::uint16_t boundPort() const noexcept { return socket_.localPort(); }

  /** Pumps all pending UDP datagrams without advancing simulation ticks. */
  void pollNetwork(double now_s);

  /** Advances one authoritative fixed tick, broadcasts delta snapshots & combat events. */
  void stepAndBroadcast(double now_s);

  [[nodiscard]] AuthoritativeCellWorld& world() noexcept { return world_; }
  [[nodiscard]] const AuthoritativeCellWorld& world() const noexcept { return world_; }
  [[nodiscard]] const DedicatedServerStats& stats() const noexcept { return stats_; }

 private:
  struct ClientConn {
    std::uint16_t client_id = 0;
    EntityId entity_id = kInvalidEntityId;
    UdpEndpoint endpoint{};
    double last_heard_s = 0.0;
    Tick acked_snapshot_tick = 0;
    std::deque<WorldSnapshotPacket> sent_snapshots;  // For delta baseline lookup.
  };

  DedicatedServerConfig cfg_{};
  UdpSocket socket_{};
  AuthoritativeCellWorld world_{};
  DedicatedServerStats stats_{};
  std::uint16_t next_client_id_ = 1;
  std::unordered_map<std::uint16_t, ClientConn> clients_;
  std::unordered_map<UdpEndpoint, std::uint16_t, UdpEndpointHash> endpoint_to_client_;
  std::vector<ShotFiredNetEvent> pending_shots_;

  void sendPacket(const UdpEndpoint& dst,
                  PacketType type,
                  std::uint16_t client_id,
                  const BitWriter& body);
  [[nodiscard]] const WorldSnapshotPacket* findBaseline(const ClientConn& c, Tick tick) const noexcept;
};

/**
 * Native UDP client driving `PredictedClient` against a live `DedicatedShooterServer`.
 */
class UdpShooterClient {
 public:
  bool connect(const UdpEndpoint& server_ep,
               std::uint8_t team_id = 0,
               std::string* why = nullptr);
  void disconnect();

  [[nodiscard]] bool isConnected() const noexcept { return connected_; }
  [[nodiscard]] bool isSocketOpen() const noexcept { return socket_.isOpen(); }
  [[nodiscard]] EntityId localEntityId() const noexcept { return local_entity_id_; }
  [[nodiscard]] std::uint16_t clientId() const noexcept { return client_id_; }
  [[nodiscard]] double measuredRttMs() const noexcept { return rtt_ms_; }

  /** Polls incoming packets, applies delta snapshots to `PredictedClient`, and queues combat events. */
  void poll(double now_s,
            const spatial::Bvh3D& world,
            std::vector<ServerCombatEventsPacket>& out_events);

  /** Predicts locally and sends the tick input command to the server. */
  InputCmd sendInputTick(const InputCmd& raw_input,
                         const spatial::Bvh3D& world,
                         double dt_s,
                         double now_s);

  void sendPing(double now_s);
  void sendWorldAction(const WorldSyncEvent& ev);
  [[nodiscard]] std::vector<ServerWorldEventsPacket> takeWorldEvents();
  void sendChatMessage(ChatChannel channel,
                       const std::string& callsign,
                       const std::string& text);
  [[nodiscard]] std::vector<ChatMessagePacket> takeChatMessages();

  [[nodiscard]] const PredictedClient& predicted() const noexcept { return predicted_; }
  [[nodiscard]] std::uint64_t bytesSent() const noexcept { return bytes_sent_; }
  [[nodiscard]] std::uint64_t bytesReceived() const noexcept { return bytes_received_; }

 private:
  UdpSocket socket_{};
  UdpEndpoint server_ep_{};
  bool connected_ = false;
  std::uint16_t client_id_ = 0;
  EntityId local_entity_id_ = kInvalidEntityId;
  std::uint32_t nonce_ = 1;
  std::uint8_t team_id_ = 0;
  double last_hello_s_ = -10.0;
  double last_ping_s_ = 0.0;
  std::uint32_t ping_token_ = 1;
  double rtt_ms_ = 0.0;
  Tick last_received_snap_tick_ = 0;
  std::deque<WorldSnapshotPacket> received_snapshots_;
  std::vector<ServerWorldEventsPacket> pending_world_events_;
  std::vector<ChatMessagePacket> pending_chat_messages_;
  PredictedClient predicted_{};
  std::uint64_t bytes_sent_ = 0;
  std::uint64_t bytes_received_ = 0;

  void sendHello(double now_s);
  [[nodiscard]] const WorldSnapshotPacket* findReceivedSnapshot(Tick tick) const noexcept;
};

}  // namespace shooter::net
