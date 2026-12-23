// SPDX-License-Identifier: AGPL-3.0-only
#include "net/cell_cluster.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

namespace shooter::net {

namespace {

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

}  // namespace

void CellClusterCoordinator::configureGrid(int cells_x,
                                           int cells_z,
                                           double world_min_x,
                                           double world_max_x,
                                           double world_min_z,
                                           double world_max_z,
                                           double ghost_margin_m,
                                           double handoff_hysteresis_m) {
  cells_x_ = std::max(1, cells_x);
  cells_z_ = std::max(1, cells_z);
  ghost_margin_m_ = std::max(0.0, ghost_margin_m);
  handoff_hysteresis_m_ = std::max(0.0, handoff_hysteresis_m);

  if (world_max_x < world_min_x) {
    std::swap(world_min_x, world_max_x);
  }
  if (world_max_z < world_min_z) {
    std::swap(world_min_z, world_max_z);
  }

  cells_.clear();
  const std::size_t total_cells =
      static_cast<std::size_t>(cells_x_) * static_cast<std::size_t>(cells_z_);
  cells_.resize(total_cells);
  entity_owner_.clear();
  metrics_ = CellClusterMetrics{};
  next_global_entity_id_ = 1;

  const double span_x = world_max_x - world_min_x;
  const double span_z = world_max_z - world_min_z;
  const double step_x = span_x / static_cast<double>(cells_x_);
  const double step_z = span_z / static_cast<double>(cells_z_);

  std::size_t idx = 0;
  for (int cz = 0; cz < cells_z_; ++cz) {
    const double min_z = world_min_z + static_cast<double>(cz) * step_z;
    const double max_z = (cz + 1 == cells_z_)
                             ? world_max_z
                             : (world_min_z + static_cast<double>(cz + 1) * step_z);
    for (int cx = 0; cx < cells_x_; ++cx) {
      const double min_x = world_min_x + static_cast<double>(cx) * step_x;
      const double max_x = (cx + 1 == cells_x_)
                               ? world_max_x
                               : (world_min_x + static_cast<double>(cx + 1) * step_x);
      CellNode& node = cells_[idx];
      node.id = static_cast<CellId>(idx);
      node.bounds = CellBounds2D{
          .min_x = min_x,
          .max_x = max_x,
          .min_z = min_z,
          .max_z = max_z,
      };
      node.ghosts.clear();
      node.world.setWorldBvh(world_bvh_);
      node.world.setAoiRadiusMeters(aoi_radius_m_);
      ++idx;
    }
  }

  metrics_.cell_count = cells_.size();
}

void CellClusterCoordinator::setSharedWorldBvh(const spatial::Bvh3D* bvh) {
  world_bvh_ = bvh;
  for (auto& node : cells_) {
    node.world.setWorldBvh(bvh);
  }
}

void CellClusterCoordinator::setAoiRadiusMeters(double radius_m) {
  aoi_radius_m_ = radius_m;
  for (auto& node : cells_) {
    node.world.setAoiRadiusMeters(radius_m);
  }
}

EntityId CellClusterCoordinator::spawnPlayer(const Vec3& pos, std::uint8_t team_id) {
  const CellId cid = cellContainingXZ(pos);
  if (cid == kInvalidCellId || cid >= cells_.size()) {
    return kInvalidEntityId;
  }

  const EntityId id = next_global_entity_id_++;
  CellNode& node = cells_[cid];
  node.world.spawnPlayerWithId(id, pos, team_id);
  entity_owner_[id] = cid;
  rebuildBoundaryGhosts();
  metrics_.total_real_entities += 1;
  return id;
}

EntityId CellClusterCoordinator::spawnPatrolBot(const Vec3& patrol_a,
                                                const Vec3& patrol_b,
                                                double speed_mps,
                                                std::uint8_t team_id) {
  const CellId cid = cellContainingXZ(patrol_a);
  if (cid == kInvalidCellId || cid >= cells_.size()) {
    return kInvalidEntityId;
  }

  const EntityId id = next_global_entity_id_++;
  CellNode& node = cells_[cid];
  node.world.spawnPatrolBotWithId(id, patrol_a, patrol_b, speed_mps, team_id);
  entity_owner_[id] = cid;
  rebuildBoundaryGhosts();
  metrics_.total_real_entities += 1;
  return id;
}

void CellClusterCoordinator::submitInput(EntityId player_id, const InputCmd& cmd) {
  const auto it = entity_owner_.find(player_id);
  if (it == entity_owner_.end()) {
    return;
  }
  const CellId cid = it->second;
  if (cid >= cells_.size()) {
    return;
  }
  cells_[cid].world.submitInput(player_id, cmd);
}

void CellClusterCoordinator::stepClusterTick() {
  if (cells_.empty()) {
    return;
  }

  for (auto& node : cells_) {
    node.world.stepTick();

    const auto owner_it = [&](EntityId owner_id) -> CellId {
      const auto found = entity_owner_.find(owner_id);
      return (found != entity_owner_.end()) ? found->second : kInvalidCellId;
    };
    for (const auto& impact : node.world.lastTickImpacts()) {
      if (!impact.hit_character) {
        continue;
      }
      if (owner_it(impact.owner_id) != node.id) {
        ++metrics_.cross_cell_hits;
      }
    }
  }

  transferCrossCellProjectiles();
  migrateCrossingEntities();
  rebuildBoundaryGhosts();

  metrics_.tick = cells_[0].world.currentTick();
  metrics_.cell_count = cells_.size();
  std::size_t real_count = 0;
  for (const auto& node : cells_) {
    real_count += node.world.players().size();
  }
  metrics_.total_real_entities = real_count;
  metrics_.total_ghost_entities = 0;
  for (const auto& node : cells_) {
    metrics_.total_ghost_entities += node.ghosts.size();
  }
}

bool CellClusterCoordinator::rebalanceBoundariesX(double max_shift_m,
                                                  double min_cell_width_m) {
  if (cells_.empty() || cells_x_ < 2 || max_shift_m <= 0.0) {
    return false;
  }

  const double min_width = std::max(0.0, min_cell_width_m);
  auto columnEntityCount = [&](int col) -> std::size_t {
    std::size_t total = 0;
    for (int cz = 0; cz < cells_z_; ++cz) {
      const std::size_t idx = static_cast<std::size_t>(cz) * static_cast<std::size_t>(cells_x_) +
                              static_cast<std::size_t>(col);
      if (idx < cells_.size()) {
        total += cells_[idx].world.players().size();
      }
    }
    return total;
  };

  bool moved = false;
  for (int cx = 0; cx + 1 < cells_x_; ++cx) {
    const std::size_t left_rep_idx =
        static_cast<std::size_t>(cx);
    const std::size_t right_rep_idx =
        static_cast<std::size_t>(cx + 1);
    if (right_rep_idx >= cells_.size()) {
      break;
    }

    const std::size_t left_count = columnEntityCount(cx);
    const std::size_t right_count = columnEntityCount(cx + 1);
    const std::int64_t diff =
        static_cast<std::int64_t>(left_count) - static_cast<std::int64_t>(right_count);
    if (std::abs(diff) < 2) {
      continue;
    }

    const double cur_boundary_x = cells_[left_rep_idx].bounds.max_x;
    const double left_col_min_x = cells_[left_rep_idx].bounds.min_x;
    const double right_col_max_x = cells_[right_rep_idx].bounds.max_x;
    const double min_allowed_x = left_col_min_x + min_width;
    const double max_allowed_x = right_col_max_x - min_width;
    if (min_allowed_x > max_allowed_x) {
      continue;
    }

    double new_boundary_x = cur_boundary_x;
    if (diff > 0) {
      const double desired_step =
          std::min(max_shift_m, static_cast<double>(diff) * 0.25);
      const double room = std::max(0.0, cur_boundary_x - min_allowed_x);
      const double step = std::min(desired_step, room);
      if (step > 1e-6) {
        new_boundary_x = cur_boundary_x - step;
      }
    } else {
      const double desired_step =
          std::min(max_shift_m, static_cast<double>(-diff) * 0.25);
      const double room = std::max(0.0, max_allowed_x - cur_boundary_x);
      const double step = std::min(desired_step, room);
      if (step > 1e-6) {
        new_boundary_x = cur_boundary_x + step;
      }
    }

    if (std::abs(new_boundary_x - cur_boundary_x) <= 1e-9) {
      continue;
    }

    for (int cz = 0; cz < cells_z_; ++cz) {
      const std::size_t l_idx = static_cast<std::size_t>(cz) * static_cast<std::size_t>(cells_x_) +
                                static_cast<std::size_t>(cx);
      const std::size_t r_idx = l_idx + 1;
      if (l_idx < cells_.size() && r_idx < cells_.size()) {
        cells_[l_idx].bounds.max_x = new_boundary_x;
        cells_[r_idx].bounds.min_x = new_boundary_x;
      }
    }
    moved = true;
    ++metrics_.boundary_rebalances;
  }

  if (moved) {
    migrateCrossingEntities();
    rebuildBoundaryGhosts();
    metrics_.total_ghost_entities = 0;
    for (const auto& node : cells_) {
      metrics_.total_ghost_entities += node.ghosts.size();
    }
  }
  return moved;
}

WorldSnapshotPacket CellClusterCoordinator::buildSeamlessSnapshotFor(
    EntityId viewer_id) const {
  WorldSnapshotPacket snap{};
  const auto owner_it = entity_owner_.find(viewer_id);
  if (owner_it == entity_owner_.end() || owner_it->second >= cells_.size()) {
    return snap;
  }

  const CellNode& owner_cell = cells_[owner_it->second];
  snap = owner_cell.world.buildSnapshotFor(viewer_id);

  const CharacterProxyState* viewer_state = findEntityState(viewer_id);
  const Vec3 viewer_pos = (viewer_state != nullptr) ? viewer_state->position : Vec3{};
  const bool filter_aoi = (viewer_state != nullptr && aoi_radius_m_ > 0.0);
  const double aoi_sq = aoi_radius_m_ * aoi_radius_m_;

  std::unordered_set<EntityId> seen;
  seen.reserve(snap.entities.size() + owner_cell.ghosts.size());
  for (const auto& e : snap.entities) {
    seen.insert(e.entity_id);
  }

  for (const auto& ghost : owner_cell.ghosts) {
    if (seen.find(ghost.entity_id) != seen.end()) {
      continue;
    }
    if (filter_aoi && lengthSq(ghost.state.position - viewer_pos) > aoi_sq) {
      continue;
    }
    snap.entities.push_back(replicateFromProxyState(ghost.state));
    seen.insert(ghost.entity_id);
  }

  return snap;
}

CellId CellClusterCoordinator::ownerCellOf(EntityId entity_id) const noexcept {
  const auto it = entity_owner_.find(entity_id);
  if (it == entity_owner_.end()) {
    return kInvalidCellId;
  }
  return it->second;
}

CellId CellClusterCoordinator::cellContainingXZ(const Vec3& pos) const noexcept {
  for (const auto& node : cells_) {
    if (node.bounds.containsXZ(pos)) {
      return node.id;
    }
  }
  return kInvalidCellId;
}

const CellClusterCoordinator::CellNode* CellClusterCoordinator::cell(
    CellId id) const noexcept {
  if (id >= cells_.size()) {
    return nullptr;
  }
  return &cells_[id];
}

const CharacterProxyState* CellClusterCoordinator::findEntityState(
    EntityId entity_id) const noexcept {
  const auto it = entity_owner_.find(entity_id);
  if (it == entity_owner_.end() || it->second >= cells_.size()) {
    return nullptr;
  }
  const AuthoritativeCellWorld::PlayerSlot* slot =
      cells_[it->second].world.findPlayer(entity_id);
  return (slot != nullptr) ? &slot->character : nullptr;
}

void CellClusterCoordinator::transferCrossCellProjectiles() {
  std::vector<CrossCellProjectileTransfer> transfers;

  for (auto& node : cells_) {
    const auto& active = node.world.projectilesMut().active();
    if (active.empty()) {
      continue;
    }

    std::vector<combat::ProjectilePool::ActiveProjectile> kept;
    kept.reserve(active.size());
    bool any_transferred = false;

    for (const auto& p : active) {
      const CellId target = cellContainingXZ(p.position);
      if (target != kInvalidCellId && target != node.id) {
        any_transferred = true;
        CrossCellProjectileTransfer tr{};
        tr.from_cell = node.id;
        tr.to_cell = target;
        tr.params = makeSpawnParamsFromActive(p);
        tr.penetrations_left = p.penetrations_left;
        tr.ricochets_left = p.ricochets_left;
        transfers.push_back(tr);
      } else {
        kept.push_back(p);
      }
    }

    if (any_transferred) {
      node.world.projectilesMut().clear();
      for (const auto& k : kept) {
        node.world.projectilesMut().spawn(makeSpawnParamsFromActive(k));
      }
    }
  }

  for (const auto& tr : transfers) {
    if (tr.to_cell < cells_.size()) {
      cells_[tr.to_cell].world.projectilesMut().spawn(tr.params);
      ++metrics_.projectile_transfers;
    }
  }
}

void CellClusterCoordinator::migrateCrossingEntities() {
  struct PendingMigration {
    CellId from_cell = kInvalidCellId;
    CellId to_cell = kInvalidCellId;
    EntityId entity_id = kInvalidEntityId;
  };

  std::vector<PendingMigration> migrations;

  for (const auto& node : cells_) {
    for (const auto& slot : node.world.players()) {
      const EntityId id = slot.character.entity_id;
      const Vec3 pos = slot.character.position;
      if (node.bounds.containsXZ(pos)) {
        continue;
      }
      if (node.bounds.withinMarginXZ(pos, handoff_hysteresis_m_)) {
        continue;
      }
      const CellId target = cellContainingXZ(pos);
      if (target != kInvalidCellId && target != node.id) {
        migrations.push_back(PendingMigration{
            .from_cell = node.id,
            .to_cell = target,
            .entity_id = id,
        });
      }
    }
  }

  for (const auto& mig : migrations) {
    if (mig.from_cell >= cells_.size() || mig.to_cell >= cells_.size()) {
      continue;
    }
    AuthoritativeCellWorld::PlayerSlot extracted{};
    if (!cells_[mig.from_cell].world.extractPlayerSlot(mig.entity_id, extracted)) {
      continue;
    }
    cells_[mig.to_cell].world.insertPlayerSlot(extracted);
    entity_owner_[mig.entity_id] = mig.to_cell;
    ++metrics_.player_handoffs;
  }
}

void CellClusterCoordinator::rebuildBoundaryGhosts() {
  for (auto& node : cells_) {
    node.ghosts.clear();
  }

  for (const auto& src : cells_) {
    for (const auto& slot : src.world.players()) {
      const CharacterProxyState& ch = slot.character;
      for (auto& dst : cells_) {
        if (dst.id == src.id) {
          continue;
        }
        if (dst.bounds.withinMarginXZ(ch.position, ghost_margin_m_)) {
          GhostEntity ghost{};
          ghost.entity_id = ch.entity_id;
          ghost.owner_cell = src.id;
          ghost.state = ch;
          dst.ghosts.push_back(ghost);
        }
      }
    }
  }
}

}  // namespace shooter::net
