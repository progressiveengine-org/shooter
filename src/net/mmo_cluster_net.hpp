// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"
#include "net/cell_cluster.hpp"
#include "net/match_replay.hpp"
#include "net/net_protocol.hpp"
#include "net/sim_loopback.hpp"
#include "net/udp_transport.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::net {

inline constexpr std::uint16_t kClusterMagic = 0x434Cu;  // "CL"
inline constexpr std::uint8_t kClusterVersion = 1;

enum class ClusterPacketType : std::uint8_t {
  CellRegister = 1,
  CellTopologyUpdate = 2,
  RouterSpawnPlayer = 3,
  RouterForwardInput = 4,
  CellSnapshotPush = 5,
  CellCombatEventsPush = 6,
  CellGhostSync = 7,
  CellEntityHandoff = 8,
  CellEntityHandoffAck = 9,
  CellProjectileTransfer = 10,
  CellLoadReport = 11,
  RouterRemoveEntity = 12,
  CellWorldEventsPush = 13,
  CellWorldEventsSync = 14,
  CellChatRelay = 15,
};

struct CellDescriptor {
  CellId cell_id = kInvalidCellId;
  CellBounds2D bounds{};
  UdpEndpoint cluster_ep{};
  std::uint32_t real_entity_count = 0;
  float avg_tick_ms = 0.0f;
};

struct ClusterNetMetrics {
  std::uint64_t packets_sent = 0;
  std::uint64_t packets_received = 0;
  std::uint64_t bytes_sent = 0;
  std::uint64_t bytes_received = 0;
  std::uint64_t ghost_syncs_sent = 0;
  std::uint64_t ghost_syncs_received = 0;
  std::uint64_t handoffs_initiated = 0;
  std::uint64_t handoffs_completed = 0;
  std::uint64_t projectiles_transferred_out = 0;
  std::uint64_t projectiles_received_in = 0;
  std::uint64_t snapshots_pushed = 0;
  std::uint64_t boundary_rebalances = 0;
  std::uint64_t world_events_replicated = 0;
};

/**
 * Standalone networked CellApp node (clean-room BigWorld CellApp pattern).
 *
 * Owns one spatial partition (`CellBounds2D`) running a headless 60 Hz
 * `AuthoritativeCellWorld`. Communicates exclusively over real IPv4 UDP sockets
 * with its `BaseAppRouter` and neighboring `CellAppNode` peers to support:
 * - Boundary ghost mirroring (`CellGhostSync`)
 * - Hysteresis-guarded live entity migration (`CellEntityHandoff`)
 * - Cross-cell ballistic projectile handoff (`CellProjectileTransfer`)
 * - Dynamic boundary rebalancing (`CellLoadReport` / `CellTopologyUpdate`)
 */
class CellAppNode {
 public:
  CellAppNode() = default;
  ~CellAppNode();

  CellAppNode(const CellAppNode&) = delete;
  CellAppNode& operator=(const CellAppNode&) = delete;

  bool start(CellId cell_id,
             const CellBounds2D& initial_bounds,
             std::uint16_t cluster_port,
             const UdpEndpoint& router_ep,
             bool loopback_only = true,
             std::string* why = nullptr);
  void stop();

  [[nodiscard]] bool isRunning() const noexcept { return socket_.isOpen(); }
  [[nodiscard]] std::uint16_t boundPort() const noexcept { return socket_.localPort(); }
  [[nodiscard]] CellId cellId() const noexcept { return cell_id_; }
  [[nodiscard]] const CellBounds2D& bounds() const noexcept { return bounds_; }

  void setWorldBvh(const spatial::Bvh3D* bvh) noexcept { world_.setWorldBvh(bvh); }
  void setImpactBallistics(const IImpactBallistics* ballistics) noexcept {
    world_.setImpactBallistics(ballistics);
  }
  void setCharacterProxy(const ICharacterProxy* proxy) noexcept {
    world_.setCharacterProxy(proxy);
  }
  void setAoiRadiusMeters(double radius_m) noexcept {
    aoi_radius_m_ = radius_m;
    world_.setAoiRadiusMeters(radius_m);
  }
  void setGhostMarginMeters(double margin_m) noexcept { ghost_margin_m_ = margin_m; }
  void setHandoffHysteresisMeters(double hysteresis_m) noexcept {
    handoff_hysteresis_m_ = hysteresis_m;
  }

  EntityId spawnPatrolBot(EntityId explicit_id,
                          const Vec3& patrol_a,
                          const Vec3& patrol_b,
                          double speed_mps = 4.5,
                          std::uint8_t team_id = 1);

  void pollNetwork(double now_s);
  void stepTick(double now_s);

  /** Enqueues an authoritative world-state event (crate search, barrel blast, rally beacon) for cross-cell & client replication. */
  void publishWorldEvent(const WorldSyncEvent& ev);
  [[nodiscard]] const std::vector<WorldSyncEvent>& replicatedWorldEvents() const noexcept {
    return replicated_world_events_;
  }
  void clearReplicatedWorldEvents() { replicated_world_events_.clear(); }

  [[nodiscard]] const AuthoritativeCellWorld& world() const noexcept { return world_; }
  [[nodiscard]] AuthoritativeCellWorld& worldMut() noexcept { return world_; }
  [[nodiscard]] const std::vector<GhostEntity>& ghosts() const noexcept { return ghosts_; }
  [[nodiscard]] const std::vector<CellDescriptor>& peers() const noexcept { return peers_; }
  [[nodiscard]] const ClusterNetMetrics& metrics() const noexcept { return metrics_; }

 private:
  CellId cell_id_ = kInvalidCellId;
  CellBounds2D bounds_{};
  UdpEndpoint router_ep_{};
  UdpSocket socket_{};
  AuthoritativeCellWorld world_{};

  double aoi_radius_m_ = 120.0;
  double ghost_margin_m_ = 25.0;
  double handoff_hysteresis_m_ = 1.5;
  double last_register_s_ = -10.0;
  double last_load_report_s_ = -10.0;
  bool registered_ = false;

  std::vector<CellDescriptor> peers_;
  std::unordered_map<CellId, std::vector<GhostEntity>> ghosts_by_cell_;
  std::vector<GhostEntity> ghosts_;
  std::unordered_map<EntityId, std::uint16_t> entity_to_client_id_;
  std::vector<WorldSyncEvent> pending_world_events_;
  std::vector<WorldSyncEvent> replicated_world_events_;
  ClusterNetMetrics metrics_{};

  void sendClusterPacket(const UdpEndpoint& dst,
                         ClusterPacketType type,
                         const BitWriter& body);
  void sendRegister(double now_s);
  void sendLoadReport(double now_s, float tick_ms);
  void rebuildFlatGhostList();
  void broadcastGhostsToPeers();
  void transferOutOfBoundsProjectiles();
  void handoffCrossingEntities();
  void pushSnapshotsAndEventsToRouter();
  [[nodiscard]] const CellDescriptor* findCellContainingXZ(const Vec3& p) const noexcept;
  [[nodiscard]] WorldSnapshotPacket buildSeamlessSnapshotFor(EntityId viewer_id) const;
};

/**
 * Client-facing BaseApp / Router gateway (clean-room BigWorld BaseApp + CellAppMgr
 * pattern). Clients (`UdpShooterClient`) stay connected to one stable UDP port while
 * `BaseAppRouter` routes inputs to each entity's owning `CellAppNode`, tracks seamless
 * cell-to-cell handoffs without disconnecting clients, relays delta-compressed snapshots
 * and combat events, and coordinates dynamic X-boundary load rebalancing across cells.
 */
class BaseAppRouter {
 public:
  BaseAppRouter() = default;
  ~BaseAppRouter();

  BaseAppRouter(const BaseAppRouter&) = delete;
  BaseAppRouter& operator=(const BaseAppRouter&) = delete;

  bool start(std::uint16_t client_port,
             std::uint16_t cluster_port,
             bool loopback_only = true,
             std::string* why = nullptr,
             std::uint16_t ws_port = 0);
  void stop();

  [[nodiscard]] bool isRunning() const noexcept {
    return client_socket_.isOpen() && cluster_socket_.isOpen();
  }
  [[nodiscard]] std::uint16_t clientPort() const noexcept { return client_socket_.localPort(); }
  [[nodiscard]] std::uint16_t clusterPort() const noexcept { return cluster_socket_.localPort(); }
  [[nodiscard]] bool isWsRunning() const noexcept { return ws_listen_fd_ >= 0; }
  [[nodiscard]] std::uint16_t wsPort() const noexcept { return ws_local_port_; }

  void setDefaultSpawnPositions(std::vector<Vec3> spawns) { spawn_positions_ = std::move(spawns); }
  [[nodiscard]] PlayerStashStore& stashStore() noexcept { return stash_store_; }
  [[nodiscard]] const PlayerStashStore& stashStore() const noexcept { return stash_store_; }

  void pollAndTick(double now_s);

  /**
   * Computes a balanced internal X-split between registered cells ordered by min_x
   * and pushes `CellTopologyUpdate` packets over UDP to every CellAppNode.
   */
  bool rebalanceBoundariesX(double max_shift_m = 10.0, double min_cell_width_m = 20.0);

  /**
   * Performs 2D boundary load rebalancing across both X and Z internal borders
   * (supporting 2x1, 1x2, and 2x2 cell grids) and pushes updated topology over UDP.
   */
  bool rebalanceBoundaries2D(double max_shift_m = 10.0, double min_cell_extent_m = 20.0);

  [[nodiscard]] const std::vector<CellDescriptor>& cells() const noexcept { return cells_; }
  [[nodiscard]] CellId ownerCellOf(EntityId entity_id) const noexcept;
  [[nodiscard]] std::size_t connectedClientCount() const noexcept {
    return clients_.size() + ws_clients_.size();
  }
  [[nodiscard]] std::size_t connectedWsClientCount() const noexcept;
  [[nodiscard]] const ClusterNetMetrics& metrics() const noexcept { return metrics_; }

 private:
  struct ClientProxy {
    std::uint16_t client_id = 0;
    EntityId entity_id = kInvalidEntityId;
    CellId owner_cell = kInvalidCellId;
    UdpEndpoint endpoint{};
    std::uint8_t team_id = 0;
    double last_heard_s = 0.0;
    Tick acked_snapshot_tick = 0;
    std::deque<WorldSnapshotPacket> sent_snapshots;
  };

  struct WsClientProxy {
    int fd = -1;
    bool handshake_done = false;
    std::uint16_t client_id = 0;
    EntityId entity_id = kInvalidEntityId;
    CellId owner_cell = kInvalidCellId;
    std::uint8_t team_id = 0;
    double last_heard_s = 0.0;
    Tick acked_snapshot_tick = 0;
    std::vector<std::uint8_t> rx_buf;
    std::deque<WorldSnapshotPacket> sent_snapshots;
  };

  UdpSocket client_socket_{};
  UdpSocket cluster_socket_{};
  int ws_listen_fd_ = -1;
  std::uint16_t ws_local_port_ = 0;
  std::uint16_t next_client_id_ = 1;
  EntityId next_entity_id_ = 1;

  std::vector<Vec3> spawn_positions_{
      Vec3{-5.0, 0.0, 0.0},
      Vec3{5.0, 0.0, 0.0},
      Vec3{-8.0, 0.0, 6.0},
      Vec3{8.0, 0.0, 6.0},
  };
  std::size_t next_spawn_idx_ = 0;

  std::vector<CellDescriptor> cells_;
  std::unordered_map<std::uint16_t, ClientProxy> clients_;
  std::vector<WsClientProxy> ws_clients_;
  std::unordered_map<UdpEndpoint, std::uint16_t, UdpEndpointHash> ep_to_client_;
  std::unordered_map<EntityId, std::uint16_t> entity_to_client_;
  std::unordered_map<EntityId, CellId> entity_owner_;
  PlayerStashStore stash_store_{};
  ClusterNetMetrics metrics_{};

  void sendClientPacket(const UdpEndpoint& dst,
                        std::uint16_t client_id,
                        PacketType type,
                        const BitWriter& body);
  void sendWsClientPacket(WsClientProxy& c, PacketType type, const BitWriter& body);
  void sendClusterPacket(const UdpEndpoint& dst,
                         ClusterPacketType type,
                         const BitWriter& body);
  void broadcastTopology();
  void broadcastWorldEventsToClientsAndCells(const ServerWorldEventsPacket& pkt,
                                             CellId exclude_cell = kInvalidCellId);
  void broadcastChatMessage(const ChatMessagePacket& msg);
  void pollClientSocket(double now_s);
  void pollWsSocket(double now_s);
  void pollClusterSocket(double now_s);
  void handleWsHandshake(WsClientProxy& c);
  bool parseWsFrames(WsClientProxy& c, double now_s);
  void handleWsBinaryPayload(WsClientProxy& c,
                             const std::vector<std::uint8_t>& payload,
                             double now_s);
  [[nodiscard]] const CellDescriptor* findCellById(CellId id) const noexcept;
  [[nodiscard]] const CellDescriptor* findCellContainingXZ(const Vec3& p) const noexcept;
  [[nodiscard]] const WorldSnapshotPacket* findBaseline(
      const std::deque<WorldSnapshotPacket>& sent, Tick tick) const noexcept;
};

}  // namespace shooter::net
