// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/sim_loopback.hpp"

namespace shooter::net {

struct InterpEntityView {
  EntityId entity_id = kInvalidEntityId;
  Vec3 position{};
  Vec3 velocity{};
  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;
  Stance stance = Stance::Standing;
  float health = 100.0f;
  float armor = 50.0f;
  bool alive = true;
  std::uint8_t team_id = 0;
  bool extrapolated = false;
};

struct InterpolatorConfig {
  /** Render delay behind latest server snapshot to absorb network jitter. */
  double interp_delay_s = 0.090;
  /** Maximum dead-reckoning extrapolation window when packets arrive late. */
  double max_extrapolation_s = 0.120;
  /** Distance threshold above which entity teleports instead of interpolating. */
  double snap_distance_m = 12.0;
  /** Maximum snapshots retained in ring buffer. */
  std::size_t max_buffered_snapshots = 32;
};

/**
 * Smooth client-side remote entity interpolator with shortest-arc angular
 * blending and bounded linear dead-reckoning extrapolation on jitter/loss.
 */
class SnapshotInterpolator {
 public:
  void configure(const InterpolatorConfig& cfg) noexcept { cfg_ = cfg; }
  void clear() noexcept;

  void pushSnapshot(const WorldSnapshotPacket& snap, double local_recv_time_s);

  /**
   * Evaluates smooth poses for all remote entities (excluding `local_entity_id`)
   * at `local_now_s` (using render_time = estimated_server_time - interp_delay_s).
   */
  void sample(double local_now_s,
              EntityId local_entity_id,
              std::vector<InterpEntityView>& out_views) const;

  [[nodiscard]] std::size_t bufferedCount() const noexcept { return history_.size(); }
  [[nodiscard]] double estimatedServerTime(double local_now_s) const noexcept;

 private:
  struct TimedSnapshot {
    double server_time_s = 0.0;
    double local_recv_s = 0.0;
    WorldSnapshotPacket packet{};
  };

  InterpolatorConfig cfg_{};
  std::deque<TimedSnapshot> history_;
  bool clock_synced_ = false;
  double clock_offset_s_ = 0.0;  // server_time - local_time
};

}  // namespace shooter::net
