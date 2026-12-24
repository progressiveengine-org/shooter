// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::combat {

/**
 * Lightweight clean-room ballistics adapter used until material-simulator's
 * pe_materials / pe_physics_mat solver is linked upstream.
 */
class StubImpactBallistics final : public IImpactBallistics {
 public:
  [[nodiscard]] BallisticImpactOutcome evaluateImpact(
      const BallisticImpactQuery& query) const noexcept override;
};

struct ProjectileSpawnParams {
  EntityId owner_id = kInvalidEntityId;
  std::uint16_t weapon_id = 1;
  std::uint16_t caliber_id = 1;
  Vec3 origin{};
  Vec3 velocity{};
  double mass_kg = 0.004;
  double drag_coeff = 0.28;
  double base_damage = 34.0;
  Tick spawn_tick = 0;
  std::uint16_t shooter_rtt_ms = 0;
};

struct ProjectileImpactEvent {
  std::uint32_t projectile_id = 0;
  EntityId owner_id = kInvalidEntityId;
  EntityId hit_entity_id = kInvalidEntityId;
  Vec3 point{};
  Vec3 normal{0.0, 1.0, 0.0};
  MaterialSurfaceId material = MaterialSurfaceId::Generic;
  HitZone hit_zone = HitZone::None;
  double impact_speed_mps = 0.0;
  double damage = 0.0;
  bool penetrated = false;
  bool ricocheted = false;
  bool hit_character = false;
};

struct TracerSegment {
  Vec3 start{};
  Vec3 end{};
  std::uint32_t projectile_id = 0;
  double speed_mps = 0.0;
};

/**
 * SoA pool of active ballistic projectiles stepped deterministically per fixed tick.
 */
class ProjectilePool {
 public:
  struct ActiveProjectile {
    std::uint32_t id = 0;
    EntityId owner_id = kInvalidEntityId;
    std::uint16_t weapon_id = 1;
    std::uint16_t caliber_id = 1;
    Vec3 position{};
    Vec3 prev_position{};
    Vec3 velocity{};
    double mass_kg = 0.004;
    double drag_coeff = 0.28;
    double base_damage = 34.0;
    double initial_speed_mps = 880.0;
    double age_s = 0.0;
    double max_lifetime_s = 4.0;
    std::uint8_t penetrations_left = 2;
    std::uint8_t ricochets_left = 1;
    Tick spawn_tick = 0;
    std::uint16_t shooter_rtt_ms = 0;
  };

  std::uint32_t spawn(const ProjectileSpawnParams& params);
  void clear() noexcept;

  [[nodiscard]] std::size_t activeCount() const noexcept { return active_.size(); }
  [[nodiscard]] const std::vector<ActiveProjectile>& active() const noexcept { return active_; }

  /**
   * Advances all projectiles against the static/cover world BVH.
   * Character hit detection is decoupled via optional callback so the server
   * can inject lag-compensated hitbox queries cleanly.
   */
  template <typename CharHitFn>
  void step(const spatial::Bvh3D& world,
            const IImpactBallistics& ballistics,
            double dt_s,
            std::vector<ProjectileImpactEvent>& out_impacts,
            std::vector<TracerSegment>& out_tracers,
            CharHitFn&& check_character_segment);

  void stepWorldOnly(const spatial::Bvh3D& world,
                     const IImpactBallistics& ballistics,
                     double dt_s,
                     std::vector<ProjectileImpactEvent>& out_impacts,
                     std::vector<TracerSegment>& out_tracers);

 private:
  std::uint32_t next_id_ = 1;
  std::vector<ActiveProjectile> active_;

  bool stepSingleAgainstWorld(ActiveProjectile& p,
                              const spatial::Bvh3D& world,
                              const IImpactBallistics& ballistics,
                              const Vec3& seg_start,
                              const Vec3& seg_end,
                              std::vector<ProjectileImpactEvent>& out_impacts,
                              std::vector<TracerSegment>& out_tracers);
};

// Inline template wrapper delegating world resolution to the compiled implementation.
template <typename CharHitFn>
void ProjectilePool::step(const spatial::Bvh3D& world,
                          const IImpactBallistics& ballistics,
                          double dt_s,
                          std::vector<ProjectileImpactEvent>& out_impacts,
                          std::vector<TracerSegment>& out_tracers,
                          CharHitFn&& check_character_segment) {
  std::size_t i = 0;
  while (i < active_.size()) {
    auto& p = active_[i];
    p.age_s += dt_s;
    if (p.age_s > p.max_lifetime_s) {
      active_[i] = active_.back();
      active_.pop_back();
      continue;
    }

    p.prev_position = p.position;
    const double speed = length(p.velocity);
    if (speed < 20.0) {
      active_[i] = active_.back();
      active_.pop_back();
      continue;
    }

    // Semi-implicit Euler with aerodynamic quadratic drag + gravity.
    constexpr double kAirDensity = 1.225;
    constexpr double kRefArea = 2.5e-5;
    const double drag_acc = 0.5 * kAirDensity * speed * speed * p.drag_coeff * kRefArea / p.mass_kg;
    const Vec3 dir = p.velocity * (1.0 / speed);
    p.velocity -= dir * (drag_acc * dt_s);
    p.velocity.y -= kGravityMps2 * dt_s;

    const Vec3 next_pos = p.position + p.velocity * dt_s;
    const Vec3 seg = next_pos - p.prev_position;
    const double seg_len = length(seg);

    // First find nearest world obstacle to clamp character segment checks.
    double world_t_max = seg_len;
    if (seg_len > 1e-9 && !world.empty()) {
      RayQuery rq{};
      rq.origin = p.prev_position;
      rq.dir = seg * (1.0 / seg_len);
      rq.t_min = 0.0;
      rq.t_max = seg_len;
      rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover | CollisionLayer::kDrivable;
      const RayHit wh = world.raycast(rq);
      if (wh.hit) {
        world_t_max = wh.t;
      }
    }

    // Check lag-compensated characters up to the first world obstacle.
    RayHit char_hit = check_character_segment(p, p.prev_position, p.prev_position + seg * (seg_len > 1e-9 ? world_t_max / seg_len : 0.0));
    if (char_hit.hit) {
      const double cur_speed = length(p.velocity);
      const double speed_ratio = std::clamp(cur_speed / std::max(1.0, p.initial_speed_mps), 0.1, 1.5);
      ProjectileImpactEvent ev{};
      ev.projectile_id = p.id;
      ev.owner_id = p.owner_id;
      ev.hit_entity_id = char_hit.object_id;
      ev.point = char_hit.point;
      ev.normal = char_hit.normal;
      ev.material = MaterialSurfaceId::SoftTissue;
      ev.hit_zone = char_hit.hit_zone;
      ev.impact_speed_mps = cur_speed;
      ev.damage = p.base_damage * speed_ratio;
      ev.hit_character = true;
      out_impacts.push_back(ev);
      out_tracers.push_back({p.prev_position, char_hit.point, p.id, cur_speed});

      active_[i] = active_.back();
      active_.pop_back();
      continue;
    }

    const bool alive = stepSingleAgainstWorld(
        p, world, ballistics, p.prev_position, next_pos, out_impacts, out_tracers);
    if (!alive) {
      active_[i] = active_.back();
      active_.pop_back();
      continue;
    }
    ++i;
  }
}

enum class GrenadeKind : std::uint8_t {
  Frag = 0,
  Smoke = 1,
  Flash = 2,
};

struct GrenadeState {
  std::uint32_t id = 0;
  EntityId owner_id = kInvalidEntityId;
  GrenadeKind kind = GrenadeKind::Frag;
  Vec3 position{};
  Vec3 velocity{};
  double radius_m = 0.045;
  double fuse_remaining_s = 3.5;
  double restitution = 0.42;
  double friction = 0.72;
  double blast_radius_m = 8.0;
  double max_damage = 140.0;
  std::uint32_t bounce_count = 0;
  bool detonate_on_impact = false;
  bool detonated = false;
};

struct GrenadeDetonationEvent {
  std::uint32_t grenade_id = 0;
  EntityId owner_id = kInvalidEntityId;
  GrenadeKind kind = GrenadeKind::Frag;
  Vec3 position{};
  double blast_radius_m = 8.0;
  double max_damage = 140.0;
};

struct GrenadeDamageResult {
  bool occluded = true;
  double distance_m = 0.0;
  double damage = 0.0;
};

class GrenadeSim {
 public:
  std::uint32_t spawn(EntityId owner_id,
                      GrenadeKind kind,
                      const Vec3& origin,
                      const Vec3& initial_velocity,
                      double fuse_s = 3.5,
                      bool detonate_on_impact = false,
                      double blast_radius_m = 8.0,
                      double max_damage = 140.0);
  void clear() noexcept;

  void step(const spatial::Bvh3D& world,
            double dt_s,
            std::vector<GrenadeDetonationEvent>& out_detonations);

  /**
   * Evaluates explosion damage at `target_point` with 3D cover line-of-sight
   * occlusion via `Bvh3D::anyHit`.
   */
  [[nodiscard]] static GrenadeDamageResult evaluateBlastDamage(
      const GrenadeDetonationEvent& blast,
      const Vec3& target_point,
      const spatial::Bvh3D& world) noexcept;

  [[nodiscard]] const std::vector<GrenadeState>& active() const noexcept { return active_; }

 private:
  std::uint32_t next_id_ = 1;
  std::vector<GrenadeState> active_;
};

}  // namespace shooter::combat
