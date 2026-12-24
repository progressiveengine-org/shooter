// SPDX-License-Identifier: AGPL-3.0-only
#include "combat/ballistics_and_grenades.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace shooter::combat {
namespace {

constexpr double kRadToDeg = 57.2957795130823208768;
constexpr double kRicochetSpeedRatio = 0.55;

struct SurfaceProfile {
  double crit_obliquity_deg = 72.0;
  double resistance_per_m = 12000.0;
  double max_residual_speed_ratio = 0.45;
};

[[nodiscard]] SurfaceProfile profileForMaterial(MaterialSurfaceId mat) noexcept {
  switch (mat) {
    case MaterialSurfaceId::Concrete:
      return {.crit_obliquity_deg = 68.0, .resistance_per_m = 14000.0, .max_residual_speed_ratio = 0.35};
    case MaterialSurfaceId::BrickMasonry:
      return {.crit_obliquity_deg = 75.0, .resistance_per_m = 11000.0, .max_residual_speed_ratio = 0.45};
    case MaterialSurfaceId::SteelRha:
      return {.crit_obliquity_deg = 68.0, .resistance_per_m = 60000.0, .max_residual_speed_ratio = 0.22};
    case MaterialSurfaceId::WoodTimber:
      return {.crit_obliquity_deg = 78.0, .resistance_per_m = 3500.0, .max_residual_speed_ratio = 0.65};
    case MaterialSurfaceId::GlassSodaLime:
      return {.crit_obliquity_deg = 82.0, .resistance_per_m = 400.0, .max_residual_speed_ratio = 0.90};
    case MaterialSurfaceId::SoilAsphalt:
      return {.crit_obliquity_deg = 75.0, .resistance_per_m = 8000.0, .max_residual_speed_ratio = 0.40};
    case MaterialSurfaceId::ArmorCeramic:
      return {.crit_obliquity_deg = 68.0, .resistance_per_m = 90000.0, .max_residual_speed_ratio = 0.18};
    case MaterialSurfaceId::SoftTissue:
      return {.crit_obliquity_deg = 89.0, .resistance_per_m = 300.0, .max_residual_speed_ratio = 0.80};
    case MaterialSurfaceId::Generic:
    default:
      return {.crit_obliquity_deg = 72.0, .resistance_per_m = 12000.0, .max_residual_speed_ratio = 0.45};
  }
}

}  // namespace

BallisticImpactOutcome StubImpactBallistics::evaluateImpact(
    const BallisticImpactQuery& query) const noexcept {
  BallisticImpactOutcome out{};

  const double mass = std::max(1e-6, query.projectile_mass_kg);
  const double v_in = std::max(0.0, query.impact_speed_mps);
  const double ke_in = 0.5 * mass * v_in * v_in;

  const Vec3 dir = normalized(query.incoming_dir, {0.0, 0.0, -1.0});
  Vec3 normal = normalized(query.surface_normal, {0.0, 1.0, 0.0});
  double nd = dot(dir, normal);
  if (nd > 0.0) {
    normal = -normal;
    nd = -nd;
  }

  const double cos_obliquity = std::clamp(-nd, 0.0, 1.0);
  const double obliquity_deg = std::acos(cos_obliquity) * kRadToDeg;
  const Vec3 reflected = normalized(dir - normal * (2.0 * nd), -dir);
  const SurfaceProfile profile = profileForMaterial(query.surface_material);

  // Grazing impacts ricochet with reflected trajectory and ~55% residual speed.
  if (obliquity_deg > profile.crit_obliquity_deg) {
    const double v_out = v_in * kRicochetSpeedRatio;
    out.ricocheted = true;
    out.penetrated = false;
    out.residual_speed_mps = v_out;
    out.outgoing_dir = reflected;
    out.energy_deposited_j = std::max(0.0, ke_in - 0.5 * mass * v_out * v_out);
    return out;
  }

  out.outgoing_dir = reflected;
  if (v_in <= 1e-6 || ke_in <= 0.0) {
    out.residual_speed_mps = 0.0;
    out.energy_deposited_j = 0.0;
    return out;
  }

  // Penetration energy cost scales with thickness and oblique path length.
  const double thickness = std::max(0.0, query.estimated_thickness_m);
  const double path_scale = 1.0 / std::max(0.25, cos_obliquity);
  const double energy_cost = profile.resistance_per_m * thickness * path_scale;

  if (energy_cost < ke_in) {
    const double ke_out = ke_in - energy_cost;
    const double speed_ratio = std::min(std::sqrt(std::max(0.0, ke_out / ke_in)),
                                        profile.max_residual_speed_ratio);
    const double v_out = v_in * speed_ratio;
    if (v_out > 0.0) {
      out.penetrated = true;
      out.ricocheted = false;
      out.residual_speed_mps = v_out;
      out.outgoing_dir = dir;
      out.energy_deposited_j = std::max(0.0, ke_in - 0.5 * mass * v_out * v_out);
      return out;
    }
  }

  // Stopped by surface.
  out.penetrated = false;
  out.ricocheted = false;
  out.residual_speed_mps = 0.0;
  out.energy_deposited_j = ke_in;
  return out;
}

std::uint32_t ProjectilePool::spawn(const ProjectileSpawnParams& params) {
  ActiveProjectile p{};
  p.id = next_id_++;
  p.owner_id = params.owner_id;
  p.weapon_id = params.weapon_id;
  p.caliber_id = params.caliber_id;
  p.position = params.origin;
  p.prev_position = params.origin;
  p.velocity = params.velocity;
  p.mass_kg = params.mass_kg;
  p.drag_coeff = params.drag_coeff;
  p.base_damage = params.base_damage;
  p.initial_speed_mps = length(params.velocity);
  p.age_s = 0.0;
  p.max_lifetime_s = 4.0;
  p.penetrations_left = 2;
  p.ricochets_left = 1;
  p.spawn_tick = params.spawn_tick;
  p.shooter_rtt_ms = params.shooter_rtt_ms;
  active_.push_back(p);
  return p.id;
}

void ProjectilePool::clear() noexcept {
  active_.clear();
  next_id_ = 1;
}

void ProjectilePool::stepWorldOnly(const spatial::Bvh3D& world,
                                   const IImpactBallistics& ballistics,
                                   double dt_s,
                                   std::vector<ProjectileImpactEvent>& out_impacts,
                                   std::vector<TracerSegment>& out_tracers) {
  step(world, ballistics, dt_s, out_impacts, out_tracers,
       [](const ActiveProjectile&, const Vec3&, const Vec3&) -> RayHit {
         return RayHit{};
       });
}

bool ProjectilePool::stepSingleAgainstWorld(ActiveProjectile& p,
                                            const spatial::Bvh3D& world,
                                            const IImpactBallistics& ballistics,
                                            const Vec3& seg_start,
                                            const Vec3& seg_end,
                                            std::vector<ProjectileImpactEvent>& out_impacts,
                                            std::vector<TracerSegment>& out_tracers) {
  if (world.empty()) {
    p.position = seg_end;
    return true;
  }

  constexpr std::uint32_t kWorldMask = CollisionLayer::kWorldStatic |
                                       CollisionLayer::kPenetrableCover |
                                       CollisionLayer::kDrivable;
  constexpr int kMaxEventsPerTick = 6;

  Vec3 cur_start = seg_start;
  Vec3 cur_end = seg_end;
  bool just_penetrated = false;
  EntityId last_pen_object = kInvalidEntityId;
  Vec3 last_pen_normal{0.0, 1.0, 0.0};

  std::vector<RayHit> hits;

  for (int iter = 0; iter < kMaxEventsPerTick; ++iter) {
    const Vec3 seg = cur_end - cur_start;
    const double seg_len = length(seg);
    if (seg_len < 1e-9) {
      p.position = cur_end;
      return true;
    }

    const double cur_speed = length(p.velocity);
    if (cur_speed < 1e-6) {
      p.position = cur_start;
      p.velocity = Vec3{0.0, 0.0, 0.0};
      return false;
    }

    hits.clear();
    RayQuery rq{};
    rq.origin = cur_start;
    rq.dir = seg * (1.0 / seg_len);
    rq.t_min = 1e-6;
    rq.t_max = seg_len;
    rq.layer_mask = kWorldMask;
    world.raycastAll(rq, hits);

    if (hits.empty()) {
      p.position = cur_end;
      return true;
    }

    std::sort(hits.begin(), hits.end(), [](const RayHit& a, const RayHit& b) {
      return a.t < b.t;
    });

    const RayHit* chosen = nullptr;
    for (const RayHit& h : hits) {
      if (just_penetrated && h.object_id == last_pen_object &&
          dot(h.normal, last_pen_normal) < -0.5) {
        continue;
      }
      chosen = &h;
      break;
    }

    if (chosen == nullptr) {
      p.position = cur_end;
      return true;
    }

    const RayHit hit = *chosen;
    const double thickness = (hit.tri_index < world.triangles().size())
                                 ? world.triangles()[hit.tri_index].thickness_hint_m
                                 : 0.15;

    BallisticImpactQuery query{};
    query.caliber_id = p.caliber_id;
    query.projectile_mass_kg = p.mass_kg;
    query.impact_speed_mps = cur_speed;
    query.incoming_dir = normalized(p.velocity, {0.0, 0.0, -1.0});
    query.surface_normal = normalized(hit.normal, {0.0, 1.0, 0.0});
    query.surface_material = hit.material;
    query.estimated_thickness_m = thickness;

    const BallisticImpactOutcome outcome = ballistics.evaluateImpact(query);
    const double rem_time = (seg_len > hit.t && cur_speed > 1e-6)
                                ? (seg_len - hit.t) / cur_speed
                                : 0.0;

    ProjectileImpactEvent ev{};
    ev.projectile_id = p.id;
    ev.owner_id = p.owner_id;
    ev.hit_entity_id = hit.object_id;
    ev.point = hit.point;
    ev.normal = hit.normal;
    ev.material = hit.material;
    ev.hit_zone = HitZone::None;
    ev.impact_speed_mps = cur_speed;
    ev.damage = 0.0;
    ev.hit_character = false;

    if (outcome.ricocheted && p.ricochets_left > 0) {
      ev.ricocheted = true;
      ev.penetrated = false;
      out_impacts.push_back(ev);
      out_tracers.push_back({cur_start, hit.point, p.id, cur_speed});

      --p.ricochets_left;
      const Vec3 n = normalized(hit.normal, {0.0, 1.0, 0.0});
      const Vec3 nudge = hit.point + n * 1e-3;
      const double new_speed = std::max(0.0, outcome.residual_speed_mps);
      const Vec3 out_dir = normalized(outcome.outgoing_dir, {0.0, 0.0, -1.0});
      p.position = nudge;
      p.velocity = out_dir * new_speed;
      cur_start = nudge;
      cur_end = nudge + p.velocity * rem_time;
      just_penetrated = false;
      last_pen_object = kInvalidEntityId;
      continue;
    }

    if (outcome.penetrated && p.penetrations_left > 0 && outcome.residual_speed_mps > 30.0) {
      ev.penetrated = true;
      ev.ricocheted = false;
      out_impacts.push_back(ev);
      out_tracers.push_back({cur_start, hit.point, p.id, cur_speed});

      --p.penetrations_left;
      const Vec3 out_dir = normalized(outcome.outgoing_dir, query.incoming_dir);
      const Vec3 n = normalized(hit.normal, {0.0, 1.0, 0.0});
      const double advance = std::max(1e-3, std::clamp(thickness, 0.0, 1.0) + 1e-3);
      const Vec3 nudge = hit.point + out_dir * advance;
      const double new_speed = outcome.residual_speed_mps;
      p.position = nudge;
      p.velocity = out_dir * new_speed;
      cur_start = nudge;
      const double rem_dist = std::max(0.0, new_speed * rem_time - advance);
      cur_end = nudge + out_dir * rem_dist;
      just_penetrated = true;
      last_pen_object = hit.object_id;
      last_pen_normal = n;
      continue;
    }

    // Stopped by surface.
    ev.penetrated = false;
    ev.ricocheted = false;
    out_impacts.push_back(ev);
    out_tracers.push_back({cur_start, hit.point, p.id, cur_speed});
    p.position = hit.point;
    p.velocity = Vec3{0.0, 0.0, 0.0};
    return false;
  }

  p.position = cur_end;
  return true;
}

std::uint32_t GrenadeSim::spawn(EntityId owner_id,
                                GrenadeKind kind,
                                const Vec3& origin,
                                const Vec3& initial_velocity,
                                double fuse_s,
                                bool detonate_on_impact,
                                double blast_radius_m,
                                double max_damage) {
  GrenadeState g{};
  g.id = next_id_++;
  g.owner_id = owner_id;
  g.kind = kind;
  g.position = origin;
  g.velocity = initial_velocity;
  g.radius_m = 0.045;
  g.fuse_remaining_s = fuse_s;
  g.restitution = 0.42;
  g.friction = 0.72;
  g.blast_radius_m = blast_radius_m;
  g.max_damage = max_damage;
  g.bounce_count = 0;
  g.detonate_on_impact = detonate_on_impact;
  g.detonated = false;
  active_.push_back(g);
  return g.id;
}

void GrenadeSim::clear() noexcept {
  active_.clear();
  next_id_ = 1;
}

void GrenadeSim::step(const spatial::Bvh3D& world,
                      double dt_s,
                      std::vector<GrenadeDetonationEvent>& out_detonations) {
  constexpr std::uint32_t kMask = CollisionLayer::kWorldStatic |
                                  CollisionLayer::kPenetrableCover |
                                  CollisionLayer::kDrivable;
  const double dt = std::max(0.0, dt_s);
  const double drag = std::exp(-0.12 * dt);

  std::size_t i = 0;
  while (i < active_.size()) {
    GrenadeState& g = active_[i];
    g.fuse_remaining_s -= dt;

    g.velocity *= drag;
    g.velocity.y -= kGravityMps2 * dt;

    bool detonated_on_impact = false;
    Vec3 disp = g.velocity * dt;
    if (world.empty()) {
      g.position += disp;
    } else {
      for (int bounce = 0; bounce < 3; ++bounce) {
        if (lengthSq(disp) < 1e-14) {
          break;
        }
        const spatial::SphereSweepHit hit = world.sweepSphere(g.position, disp, g.radius_m, kMask);
        if (!hit.hit) {
          g.position += disp;
          break;
        }

        const Vec3 n = normalized(hit.normal, {0.0, 1.0, 0.0});
        if (g.detonate_on_impact) {
          g.position = hit.point + n * 0.05;
          g.detonated = true;
          GrenadeDetonationEvent det{};
          det.grenade_id = g.id;
          det.owner_id = g.owner_id;
          det.kind = g.kind;
          det.position = g.position;
          det.blast_radius_m = g.blast_radius_m;
          det.max_damage = g.max_damage;
          out_detonations.push_back(det);
          active_.erase(active_.begin() + static_cast<std::ptrdiff_t>(i));
          detonated_on_impact = true;
          break;
        }

        g.position = hit.center;
        const double vn = dot(g.velocity, n);
        const double rem_dt = dt * std::clamp(1.0 - hit.t, 0.0, 1.0);

        if (vn < 0.0) {
          const Vec3 v_tangent = g.velocity - n * vn;
          if (-vn > 0.2) {
            const Vec3 v_normal = n * (-vn * g.restitution);
            g.velocity = v_tangent * g.friction + v_normal;
            ++g.bounce_count;
          } else {
            // Resting or sliding contact suppresses micro-bounce jitter.
            g.velocity = v_tangent * g.friction;
          }
          g.position += n * 1e-4;
          disp = g.velocity * rem_dt;
        } else {
          g.position += g.velocity * rem_dt;
          break;
        }
      }
    }

    if (detonated_on_impact) {
      continue;
    }

    if (g.fuse_remaining_s <= 0.0) {
      g.detonated = true;
      GrenadeDetonationEvent det{};
      det.grenade_id = g.id;
      det.owner_id = g.owner_id;
      det.kind = g.kind;
      det.position = g.position;
      det.blast_radius_m = g.blast_radius_m;
      det.max_damage = g.max_damage;
      out_detonations.push_back(det);
      active_.erase(active_.begin() + static_cast<std::ptrdiff_t>(i));
      continue;
    }
    ++i;
  }
}

GrenadeDamageResult GrenadeSim::evaluateBlastDamage(
    const GrenadeDetonationEvent& blast,
    const Vec3& target_point,
    const spatial::Bvh3D& world) noexcept {
  GrenadeDamageResult result{};
  const Vec3 blast_origin = blast.position + Vec3{0.0, 0.05, 0.0};
  const double d = distance(blast_origin, target_point);
  result.distance_m = d;

  if (d > blast.blast_radius_m) {
    result.occluded = false;
    result.damage = 0.0;
    return result;
  }

  if (d <= 1e-6) {
    result.occluded = false;
    result.damage = blast.max_damage;
    return result;
  }

  if (!world.empty()) {
    const Vec3 delta = target_point - blast_origin;
    const double dist = length(delta);
    if (dist > 1e-6) {
      RayQuery rq{};
      rq.origin = blast_origin;
      rq.dir = delta * (1.0 / dist);
      rq.t_min = 1e-5;
      rq.t_max = std::max(0.0, dist - 1e-4);
      rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
      if (world.anyHit(rq)) {
        result.occluded = true;
        result.damage = 0.0;
        return result;
      }
    }
  }

  result.occluded = false;
  const double falloff = std::clamp(1.0 - d / std::max(1e-6, blast.blast_radius_m), 0.0, 1.0);
  result.damage = blast.max_damage * std::pow(falloff, 1.5);
  return result;
}

}  // namespace shooter::combat
