// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "net/dedicated_server.hpp"
#include "net/net_protocol.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/websocket.h"
#endif

namespace shooter::net {

/**
 * Clean-room non-blocking RFC 6455 binary WebSocket server bridge allowing browser
 * WebAssembly clients to join the exact same live `DedicatedShooterServer` match
 * alongside native UDP clients using identical `net_protocol` binary payloads.
 */
class WsServerBridge {
 public:
  WsServerBridge() = default;
  ~WsServerBridge();

  WsServerBridge(const WsServerBridge&) = delete;
  WsServerBridge& operator=(const WsServerBridge&) = delete;

  bool start(std::uint16_t port, bool loopback_only = false, std::string* why = nullptr);
  void stop();

  [[nodiscard]] bool isRunning() const noexcept { return listen_fd_ >= 0; }
  [[nodiscard]] std::uint16_t boundPort() const noexcept { return local_port_; }
  [[nodiscard]] std::size_t connectedClientCount() const noexcept;

  /**
   * Accepts new WS connections, performs RFC 6455 SHA-1 handshake, decodes binary
   * `ClientHello`/`ClientInput`/`Ping`/`Disconnect` frames directly into `world`,
   * and tracks client entity bindings.
   */
  void poll(double now_s, AuthoritativeCellWorld& world);

  /**
   * Broadcasts AoI delta snapshots and combat events from `world` as binary RFC 6455
   * opcode 0x2 frames to all connected WebSocket clients.
   */
  void broadcastTick(double now_s, const AuthoritativeCellWorld& world);

 private:
  struct WsClient {
    int fd = -1;
    bool handshake_done = false;
    std::uint16_t client_id = 0;
    EntityId entity_id = kInvalidEntityId;
    double last_heard_s = 0.0;
    Tick acked_snapshot_tick = 0;
    std::vector<std::uint8_t> rx_buf;
    std::deque<WorldSnapshotPacket> sent_snapshots;
  };

  int listen_fd_ = -1;
  std::uint16_t local_port_ = 0;
  std::uint16_t next_ws_client_id_ = 10001;
  std::vector<WsClient> clients_;

  void handleHandshake(WsClient& c);
  bool parseFrames(WsClient& c, double now_s, AuthoritativeCellWorld& world);
  void handleBinaryPayload(WsClient& c,
                           const std::vector<std::uint8_t>& payload,
                           double now_s,
                           AuthoritativeCellWorld& world);
  static bool sendBinaryFrame(int fd, const std::uint8_t* data, std::size_t size);
  void sendPacket(WsClient& c, PacketType type, const BitWriter& body);
  [[nodiscard]] const WorldSnapshotPacket* findBaseline(const WsClient& c, Tick tick) const noexcept;
};

#if SH_HAS_PROGRESSIVE_ENGINE
/**
 * Cross-platform binary WebSocket game client built on Progressive Engine's
 * `fs::plat::openWebSocket` + `sendBinary`/`onbinary` (runs identically on
 * native Linux/macOS/Windows/Android and browser WebAssembly!).
 */
class WsShooterClient {
 public:
  bool connect(const std::string& ws_url, std::uint8_t team_id = 0);
  void disconnect();

  [[nodiscard]] bool isConnected() const noexcept { return welcomed_; }
  [[nodiscard]] bool isSocketOpen() const noexcept;
  [[nodiscard]] EntityId localEntityId() const noexcept { return local_entity_id_; }
  [[nodiscard]] std::uint16_t clientId() const noexcept { return client_id_; }
  [[nodiscard]] double measuredRttMs() const noexcept { return rtt_ms_; }

  void poll(double now_s,
            const spatial::Bvh3D& world,
            std::vector<ServerCombatEventsPacket>& out_events);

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
  std::shared_ptr<fs::plat::WebSocket> ws_;
  bool welcomed_ = false;
  std::uint16_t client_id_ = 0;
  EntityId local_entity_id_ = kInvalidEntityId;
  std::uint8_t team_id_ = 0;
  std::uint32_t nonce_ = 1;
  double last_hello_s_ = -10.0;
  double rtt_ms_ = 0.0;
  std::uint32_t ping_token_ = 1;
  Tick last_received_snap_tick_ = 0;
  std::deque<std::vector<std::uint8_t>> rx_queue_;
  std::deque<WorldSnapshotPacket> received_snapshots_;
  std::vector<ServerWorldEventsPacket> pending_world_events_;
  std::vector<ChatMessagePacket> pending_chat_messages_;
  PredictedClient predicted_{};
  std::uint64_t bytes_sent_ = 0;
  std::uint64_t bytes_received_ = 0;

  void sendHello(double now_s);
  void sendPacket(PacketType type, const BitWriter& body);
  [[nodiscard]] const WorldSnapshotPacket* findReceivedSnapshot(Tick tick) const noexcept;
};
#endif

}  // namespace shooter::net
