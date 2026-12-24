// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/squad_and_tactical.hpp"

#include <algorithm>
#include <cmath>

namespace shooter::gameplay {

namespace {

constexpr std::size_t kMaxActivePings = 8;
constexpr double kDefaultPingLifetimeS = 10.0;
constexpr double kSmokeInitialRadiusM = 0.6;
constexpr double kSmokeExpandDurationS = 2.0;
constexpr double kSmokeFadeDurationS = 2.0;
constexpr double kSmokeOcclusionMinRadiusM = 1.0;
constexpr double kFlashPeripheralScale = 0.25;
constexpr double kFlashFrontFacingThreshold = 0.2;
constexpr double kFlashEarRingScale = 0.9;
constexpr double kNearMissMaxSuppressionAdd = 0.45;
constexpr double kFlashDecayPerSec = 0.35;
constexpr double kSuppressionDecayPerSec = 0.55;

[[nodiscard]] const char* defaultPingLabel(PingKind kind) noexcept {
  switch (kind) {
    case PingKind::Enemy:
      return "ENEMY";
    case PingKind::Move:
      return "MOVE";
    case PingKind::Loot:
      return "LOOT";
    case PingKind::Danger:
      return "DANGER";
  }
  return "ENEMY";
}

[[nodiscard]] double smoothstep01(double u) noexcept {
  const double x = std::clamp(u, 0.0, 1.0);
  return x * x * (3.0 - 2.0 * x);
}

void updateSmokeRadius(SmokeCloud& cloud) noexcept {
  const double max_r = std::max(0.0, cloud.max_radius_m);
  const double start_r = std::min(kSmokeInitialRadiusM, max_r);
  double radius = max_r;

  if (cloud.age_s < kSmokeExpandDurationS) {
    const double expand_u = smoothstep01(cloud.age_s / kSmokeExpandDurationS);
    radius = start_r + (max_r - start_r) * expand_u;
  }

  const double fade_start = std::max(0.0, cloud.duration_s - kSmokeFadeDurationS);
  if (cloud.duration_s > 0.0 && cloud.age_s > fade_start) {
    const double fade_u =
        smoothstep01((cloud.age_s - fade_start) / kSmokeFadeDurationS);
    radius *= (1.0 - fade_u);
  }

  cloud.current_radius_m = std::max(0.0, radius);
}

}  // namespace

// ---------------------------------------------------------------------------
// SquadCoordinator
// ---------------------------------------------------------------------------

void SquadCoordinator::clear() {
  next_ping_id_ = 1;
  members_.clear();
  pings_.clear();
}

void SquadCoordinator::setMember(const SquadMemberStatus& member) {
  for (SquadMemberStatus& existing : members_) {
    if (existing.entity_id == member.entity_id) {
      existing = member;
      return;
    }
  }
  members_.push_back(member);
}

void SquadCoordinator::updateMemberFromState(const CharacterProxyState& st,
                                             const Vec3& viewer_pos) {
  for (SquadMemberStatus& member : members_) {
    if (member.entity_id == st.entity_id) {
      member.position = st.position;
      member.health = st.health;
      member.armor = st.armor;
      member.alive = st.alive;
      member.distance_m = distance(st.position, viewer_pos);
      return;
    }
  }
}

SquadPing SquadCoordinator::placePingRaycast(EntityId author_id,
                                             std::uint8_t squad_id,
                                             PingKind kind,
                                             const Vec3& eye_pos,
                                             const Vec3& look_dir,
                                             const spatial::Bvh3D& bvh,
                                             double max_range_m) {
  const double range = std::max(0.0, max_range_m);
  const Vec3 dir = normalized(look_dir);

  RayQuery query{};
  query.origin = eye_pos;
  query.dir = dir;
  query.t_min = 0.0;
  query.t_max = range;
  query.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                     CollisionLayer::kDrivable;
  query.backface_cull = false;

  const RayHit hit = bvh.raycast(query);
  const Vec3 ping_pos = hit.hit ? hit.point : (eye_pos + dir * range);

  SquadPing ping{};
  ping.ping_id = next_ping_id_++;
  ping.author_id = author_id;
  ping.squad_id = squad_id;
  ping.kind = kind;
  ping.position = ping_pos;
  ping.age_s = 0.0;
  ping.lifetime_s = kDefaultPingLifetimeS;
  ping.label = defaultPingLabel(kind);

  pings_.push_back(std::move(ping));
  while (pings_.size() > kMaxActivePings) {
    pings_.erase(pings_.begin());
  }
  return pings_.back();
}

void SquadCoordinator::step(double dt_s) {
  const double dt = std::max(0.0, dt_s);
  for (SquadPing& ping : pings_) {
    ping.age_s += dt;
  }
  pings_.erase(
      std::remove_if(pings_.begin(), pings_.end(),
                     [](const SquadPing& p) { return p.age_s >= p.lifetime_s; }),
      pings_.end());
}

// ---------------------------------------------------------------------------
// TacticalUtilitySystem
// ---------------------------------------------------------------------------

void TacticalUtilitySystem::clear() {
  next_smoke_id_ = 1;
  clouds_.clear();
  flash_alpha_ = 0.0;
  suppression_alpha_ = 0.0;
}

std::uint32_t TacticalUtilitySystem::deploySmoke(const Vec3& position,
                                                 double max_radius_m,
                                                 double duration_s) {
  SmokeCloud cloud{};
  cloud.id = next_smoke_id_++;
  cloud.center = position;
  cloud.max_radius_m = std::max(0.0, max_radius_m);
  cloud.age_s = 0.0;
  cloud.duration_s = std::max(0.0, duration_s);
  cloud.current_radius_m = std::min(kSmokeInitialRadiusM, cloud.max_radius_m);
  updateSmokeRadius(cloud);

  const std::uint32_t id = cloud.id;
  clouds_.push_back(cloud);
  return id;
}

FlashbangResult TacticalUtilitySystem::evaluateFlashbang(
    const Vec3& flash_pos,
    const Vec3& viewer_eye,
    const Vec3& viewer_forward,
    const spatial::Bvh3D& bvh,
    double max_radius_m) noexcept {
  FlashbangResult res{};
  if (max_radius_m <= 0.0) {
    return res;
  }

  const Vec3 to_flash = flash_pos - viewer_eye;
  const double dist = length(to_flash);
  if (dist > max_radius_m) {
    return res;
  }

  const double dist_factor =
      std::clamp(1.0 - dist / max_radius_m, 0.0, 1.0);
  const Vec3 fwd = normalized(viewer_forward);
  const Vec3 dir_to_flash = (dist > 1e-9) ? (to_flash / dist) : fwd;

  if (dist > 0.1) {
    RayQuery query{};
    query.origin = viewer_eye;
    query.dir = dir_to_flash;
    query.t_min = 0.0;
    query.t_max = dist - 0.1;
    query.layer_mask =
        CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover;
    query.backface_cull = false;
    if (bvh.anyHit(query)) {
      return res;
    }
  }

  const double facing = dot(fwd, dir_to_flash);
  double facing_scale = kFlashPeripheralScale;
  if (facing > kFlashFrontFacingThreshold) {
    facing_scale = 1.0;
  } else if (facing > 0.0) {
    const double blend = facing / kFlashFrontFacingThreshold;
    facing_scale =
        kFlashPeripheralScale + (1.0 - kFlashPeripheralScale) * blend;
  }

  res.blind_intensity = std::clamp(dist_factor * facing_scale, 0.0, 1.0);
  res.ear_ring_intensity =
      std::clamp(dist_factor * kFlashEarRingScale, 0.0, 1.0);
  return res;
}

bool TacticalUtilitySystem::isLineOccludedBySmoke(const Vec3& a,
                                                  const Vec3& b) const noexcept {
  const Vec3 ab = b - a;
  const double ab_len_sq = lengthSq(ab);
  for (const SmokeCloud& cloud : clouds_) {
    if (cloud.current_radius_m < kSmokeOcclusionMinRadiusM) {
      continue;
    }
    double t = 0.0;
    if (ab_len_sq > 1e-12) {
      t = std::clamp(dot(cloud.center - a, ab) / ab_len_sq, 0.0, 1.0);
    }
    const Vec3 closest = a + ab * t;
    const double dist_sq = lengthSq(cloud.center - closest);
    if (dist_sq <= cloud.current_radius_m * cloud.current_radius_m) {
      return true;
    }
  }
  return false;
}

void TacticalUtilitySystem::registerNearMiss(const Vec3& seg_a,
                                             const Vec3& seg_b,
                                             const Vec3& listener_eye,
                                             double near_miss_radius_m) noexcept {
  if (near_miss_radius_m <= 0.0) {
    return;
  }
  const Vec3 ab = seg_b - seg_a;
  const double ab_len_sq = lengthSq(ab);
  double t = 0.0;
  if (ab_len_sq > 1e-12) {
    t = std::clamp(dot(listener_eye - seg_a, ab) / ab_len_sq, 0.0, 1.0);
  }
  const Vec3 closest = seg_a + ab * t;
  const double d = distance(closest, listener_eye);
  if (d < near_miss_radius_m) {
    const double add =
        (1.0 - d / near_miss_radius_m) * kNearMissMaxSuppressionAdd;
    suppression_alpha_ = std::clamp(suppression_alpha_ + add, 0.0, 1.0);
  }
}

void TacticalUtilitySystem::applyFlash(const FlashbangResult& res) noexcept {
  flash_alpha_ =
      std::max(flash_alpha_, std::clamp(res.blind_intensity, 0.0, 1.0));
}

void TacticalUtilitySystem::step(double dt_s) noexcept {
  const double dt = std::max(0.0, dt_s);

  for (SmokeCloud& cloud : clouds_) {
    cloud.age_s += dt;
    updateSmokeRadius(cloud);
  }
  clouds_.erase(
      std::remove_if(clouds_.begin(), clouds_.end(),
                     [](const SmokeCloud& c) { return c.age_s >= c.duration_s; }),
      clouds_.end());

  flash_alpha_ = std::max(0.0, flash_alpha_ - kFlashDecayPerSec * dt);
  suppression_alpha_ =
      std::max(0.0, suppression_alpha_ - kSuppressionDecayPerSec * dt);
}

}  // namespace shooter::gameplay
