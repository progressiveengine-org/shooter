// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::net {

using CellId = std::uint32_t;
inline constexpr CellId kInvalidCellId = 0xFFFFFFFFu;

struct CellBounds2D {
  double min_x = -100.0;
  double max_x = 100.0;
  double min_z = -100.0;
  double max_z = 100.0;

  [[nodiscard]] bool containsXZ(const Vec3& p) const noexcept {
    return p.x >= min_x && p.x <= max_x && p.z >= min_z && p.z <= max_z;
  }

  [[nodiscard]] bool withinMarginXZ(const Vec3& p, double margin_m) const noexcept {
    return p.x >= (min_x - margin_m) && p.x <= (max_x + margin_m) &&
           p.z >= (min_z - margin_m) && p.z <= (max_z + margin_m);
  }
};

struct GhostEntity {
  EntityId entity_id = kInvalidEntityId;
  CellId owner_cell = kInvalidCellId;
  CharacterProxyState state{};
};

struct CrossCellProjectileTransfer {
  CellId from_cell = kInvalidCellId;
  CellId to_cell = kInvalidCellId;
  combat::ProjectileSpawnParams params{};
  std::uint8_t penetrations_left = 2;
  std::uint8_t ricochets_left = 1;
};

struct CellClusterMetrics {
  Tick tick = 0;
  std::size_t cell_count = 0;
  std::size_t total_real_entities = 0;
  std::size_t total_ghost_entities = 0;
  std::uint64_t player_handoffs = 0;
  std::uint64_t projectile_transfers = 0;
  std::uint64_t cross_cell_hits = 0;
  std::uint64_t boundary_rebalances = 0;
};

/**
 * Clean-room MMO multi-cell spatial sharding coordinator inspired by published
 * distributed cell architectures (BigWorld CellAppMgr / CellApp / Boundary Ghosting):
 * - Partitions a seamless world into N authoritative cells with a configurable ghost margin
 * - Mirrors entities near cell borders as read-only GhostEntities in adjacent cells
 * - Seamlessly hands off players crossing cell borders (with hysteresis to prevent thrashing)
 * - Transfers ballistic projectiles across cell boundaries with zero hit-registration seams
 * - Supports dynamic 1D/BSP boundary load-rebalancing when entities cluster in one cell
 */
class CellClusterCoordinator {
 public:
  struct CellNode {
    CellId id = 0;
    CellBounds2D bounds{};
    AuthoritativeCellWorld world{};
    std::vector<GhostEntity> ghosts;
  };

  void configureGrid(int cells_x,
                     int cells_z,
                     double world_min_x,
                     double world_max_x,
                     double world_min_z,
                     double world_max_z,
                     double ghost_margin_m = 25.0,
                     double handoff_hysteresis_m = 1.5);

  void setSharedWorldBvh(const spatial::Bvh3D* bvh);
  void setAoiRadiusMeters(double radius_m);

  EntityId spawnPlayer(const Vec3& pos, std::uint8_t team_id = 0);
  EntityId spawnPatrolBot(const Vec3& patrol_a,
                          const Vec3& patrol_b,
                          double speed_mps = 4.5,
                          std::uint8_t team_id = 1);

  void submitInput(EntityId player_id, const InputCmd& cmd);

  /**
   * Advances all cells by one fixed tick, transfers cross-boundary projectiles,
   * performs hysteresis-guarded entity handoffs, and refreshes boundary ghosts.
   */
  void stepClusterTick();

  /**
   * Dynamically shifts the internal X-split boundary between adjacent X columns
   * toward the heavier-loaded side to equalize real entity counts across cells.
   * Returns true if any boundary moved.
   */
  bool rebalanceBoundariesX(double max_shift_m = 8.0, double min_cell_width_m = 20.0);

  /**
   * Builds a seamless AoI snapshot for `viewer_id`, merging entities from its owning
   * cell and boundary ghosts visible across cell borders.
   */
  [[nodiscard]] WorldSnapshotPacket buildSeamlessSnapshotFor(EntityId viewer_id) const;

  [[nodiscard]] CellId ownerCellOf(EntityId entity_id) const noexcept;
  [[nodiscard]] CellId cellContainingXZ(const Vec3& pos) const noexcept;
  [[nodiscard]] const CellNode* cell(CellId id) const noexcept;
  [[nodiscard]] const std::vector<CellNode>& cells() const noexcept { return cells_; }
  [[nodiscard]] const CharacterProxyState* findEntityState(EntityId entity_id) const noexcept;
  [[nodiscard]] const CellClusterMetrics& metrics() const noexcept { return metrics_; }

 private:
  int cells_x_ = 1;
  int cells_z_ = 1;
  double ghost_margin_m_ = 25.0;
  double handoff_hysteresis_m_ = 1.5;
  double aoi_radius_m_ = 120.0;
  const spatial::Bvh3D* world_bvh_ = nullptr;
  EntityId next_global_entity_id_ = 1;

  std::vector<CellNode> cells_;
  std::unordered_map<EntityId, CellId> entity_owner_;
  CellClusterMetrics metrics_{};

  void transferCrossCellProjectiles();
  void migrateCrossingEntities();
  void rebuildBoundaryGhosts();
};

}  // namespace shooter::net
