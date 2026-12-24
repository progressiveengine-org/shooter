// SPDX-License-Identifier: AGPL-3.0-only
#include "net/client_interp.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace shooter::net {

namespace {

constexpr double kTwoPi = 6.283185307179586476925286766559;
constexpr double kPi = 3.1415926535897932384626433832795;
constexpr double kClockSmoothOldWeight = 0.85;
constexpr double kClockSmoothSampleWeight = 0.15;
constexpr double kClockSnapDriftThresholdS = 0.5;

[[nodiscard]] float lerpAngleRad(float a, float b, double alpha) noexcept {
  const double da = std::remainder(static_cast<double>(a), kTwoPi);
  const double db = std::remainder(static_cast<double>(b), kTwoPi);
  double delta = db - da;
  if (delta > kPi) {
    delta -= kTwoPi;
  } else if (delta < -kPi) {
    delta += kTwoPi;
  }
  double out = da + delta * alpha;
  if (out > kPi) {
    out -= kTwoPi;
  } else if (out < -kPi) {
    out += kTwoPi;
  }
  return static_cast<float>(out);
}

[[nodiscard]] InterpEntityView makeDirectView(const ReplicatedEntityState& e) noexcept {
  InterpEntityView view{};
  view.entity_id = e.entity_id;
  view.position = e.position;
  view.velocity = e.velocity;
  view.yaw_rad = e.yaw_rad;
  view.pitch_rad = e.pitch_rad;
  view.stance = e.stance;
  view.health = e.health;
  view.armor = e.armor;
  view.alive = e.alive;
  view.team_id = e.team_id;
  view.extrapolated = false;
  return view;
}

}  // namespace

void SnapshotInterpolator::clear() noexcept {
  history_.clear();
  clock_synced_ = false;
  clock_offset_s_ = 0.0;
}

void SnapshotInterpolator::pushSnapshot(const WorldSnapshotPacket& snap,
                                        double local_recv_time_s) {
  if (!history_.empty() && snap.server_time_s < history_.back().server_time_s) {
    return;
  }

  const double sample_offset = snap.server_time_s - local_recv_time_s;
  if (!clock_synced_) {
    clock_synced_ = true;
    clock_offset_s_ = sample_offset;
  } else if (std::abs(sample_offset - clock_offset_s_) > kClockSnapDriftThresholdS) {
    clock_offset_s_ = sample_offset;
  } else {
    clock_offset_s_ = kClockSmoothOldWeight * clock_offset_s_ +
                      kClockSmoothSampleWeight * sample_offset;
  }

  TimedSnapshot entry{};
  entry.server_time_s = snap.server_time_s;
  entry.local_recv_s = local_recv_time_s;
  entry.packet = snap;
  history_.push_back(std::move(entry));

  if (cfg_.max_buffered_snapshots == 0) {
    history_.clear();
    return;
  }
  while (history_.size() > cfg_.max_buffered_snapshots) {
    history_.pop_front();
  }
}

double SnapshotInterpolator::estimatedServerTime(double local_now_s) const noexcept {
  return clock_synced_ ? (local_now_s + clock_offset_s_) : 0.0;
}

void SnapshotInterpolator::sample(double local_now_s,
                                  EntityId local_entity_id,
                                  std::vector<InterpEntityView>& out_views) const {
  out_views.clear();
  if (history_.empty()) {
    return;
  }

  const double target_t = estimatedServerTime(local_now_s) - cfg_.interp_delay_s;
  const TimedSnapshot& front = history_.front();
  const TimedSnapshot& back = history_.back();

  if (target_t > back.server_time_s) {
    const double dt_extra =
        std::clamp(target_t - back.server_time_s, 0.0, cfg_.max_extrapolation_s);
    out_views.reserve(back.packet.entities.size());
    for (const ReplicatedEntityState& e : back.packet.entities) {
      if (e.entity_id == local_entity_id) {
        continue;
      }
      InterpEntityView view = makeDirectView(e);
      if (e.alive) {
        view.position = e.position + e.velocity * dt_extra;
      }
      view.extrapolated = (dt_extra > 1e-6);
      out_views.push_back(view);
    }
    return;
  }

  if (target_t <= front.server_time_s || history_.size() < 2) {
    out_views.reserve(front.packet.entities.size());
    for (const ReplicatedEntityState& e : front.packet.entities) {
      if (e.entity_id == local_entity_id) {
        continue;
      }
      out_views.push_back(makeDirectView(e));
    }
    return;
  }

  const TimedSnapshot* prev = &front;
  const TimedSnapshot* next = &front;
  bool found_bracket = false;
  for (std::size_t i = 0; i + 1 < history_.size(); ++i) {
    if (history_[i].server_time_s <= target_t &&
        target_t <= history_[i + 1].server_time_s) {
      prev = &history_[i];
      next = &history_[i + 1];
      found_bracket = true;
      break;
    }
  }
  if (!found_bracket) {
    prev = &history_[history_.size() - 2];
    next = &back;
  }

  const double span = next->server_time_s - prev->server_time_s;
  const double alpha =
      (span > 1e-12)
          ? std::clamp((target_t - prev->server_time_s) / span, 0.0, 1.0)
          : 1.0;

  std::unordered_map<EntityId, const ReplicatedEntityState*> prev_by_id;
  prev_by_id.reserve(prev->packet.entities.size());
  for (const ReplicatedEntityState& e : prev->packet.entities) {
    prev_by_id[e.entity_id] = &e;
  }

  out_views.reserve(next->packet.entities.size());
  for (const ReplicatedEntityState& next_e : next->packet.entities) {
    if (next_e.entity_id == local_entity_id) {
      continue;
    }
    const auto it = prev_by_id.find(next_e.entity_id);
    if (it != prev_by_id.end()) {
      const ReplicatedEntityState& prev_e = *it->second;
      if (distance(prev_e.position, next_e.position) <= cfg_.snap_distance_m) {
        InterpEntityView view = makeDirectView(next_e);
        view.position = lerp(prev_e.position, next_e.position, alpha);
        view.velocity = lerp(prev_e.velocity, next_e.velocity, alpha);
        view.yaw_rad = lerpAngleRad(prev_e.yaw_rad, next_e.yaw_rad, alpha);
        view.pitch_rad = lerpAngleRad(prev_e.pitch_rad, next_e.pitch_rad, alpha);
        view.extrapolated = false;
        out_views.push_back(view);
        continue;
      }
    }
    out_views.push_back(makeDirectView(next_e));
  }
}

}  // namespace shooter::net
