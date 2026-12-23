// SPDX-License-Identifier: AGPL-3.0-only
#include "net/hitbox_history.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace shooter::net {

namespace {

struct LocalBodyFrame {
  Vec3 forward{0.0, 0.0, -1.0};
  Vec3 right{1.0, 0.0, 0.0};
  Vec3 up{0.0, 1.0, 0.0};
};

[[nodiscard]] LocalBodyFrame bodyFrameFromYaw(double yaw_rad) noexcept {
  const double sy = std::sin(yaw_rad);
  const double cy = std::cos(yaw_rad);
  return {
      .forward = {-sy, 0.0, -cy},
      .right = {cy, 0.0, -sy},
      .up = {0.0, 1.0, 0.0},
  };
}

[[nodiscard]] Vec3 localToWorld(const Vec3& origin,
                                const LocalBodyFrame& frame,
                                double rx,
                                double uy,
                                double fz) noexcept {
  return origin + frame.right * rx + frame.up * uy + frame.forward * fz;
}

void addCapsule(std::vector<HitboxCapsule>& out,
                const Vec3& a,
                const Vec3& b,
                double radius,
                HitZone zone,
                double damage_multiplier) {
  HitboxCapsule hc{};
  hc.capsule.a = a;
  hc.capsule.b = b;
  hc.capsule.radius = radius;
  hc.zone = zone;
  hc.damage_multiplier = damage_multiplier;
  out.push_back(hc);
}

[[nodiscard]] bool solveSphereEntry(const Vec3& origin,
                                    const Vec3& dir,
                                    double dir_len_sq,
                                    const Vec3& center,
                                    double radius,
                                    double& out_t) noexcept {
  const Vec3 m = origin - center;
  const double c = lengthSq(m) - radius * radius;
  if (c <= 0.0) {
    out_t = 0.0;
    return true;
  }
  const double b = dot(m, dir);
  const double disc = b * b - dir_len_sq * c;
  if (disc < -1e-14) {
    return false;
  }
  const double sqrt_disc = disc > 0.0 ? std::sqrt(disc) : 0.0;
  const double t = (-b - sqrt_disc) / dir_len_sq;
  if (t >= 0.0 && t <= 1.0) {
    out_t = t;
    return true;
  }
  return false;
}

}  // namespace

void DefaultCharacterProxy::buildHitboxes(
    const CharacterProxyState& state,
    std::vector<HitboxCapsule>& out_capsules) const {
  out_capsules.clear();
  out_capsules.reserve(12);

  const LocalBodyFrame frame = bodyFrameFromYaw(static_cast<double>(state.yaw_rad));
  const Vec3& p = state.position;

  if (state.stance == Stance::Prone) {
    // Prone: body lies horizontally along forward axis near ground height.
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.0, 0.32, 0.72),
               localToWorld(p, frame, 0.0, 0.32, 0.82),
               0.105,
               HitZone::Head,
               2.5);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.0, 0.24, 0.56),
               localToWorld(p, frame, 0.0, 0.24, 0.66),
               0.060,
               HitZone::Neck,
               1.8);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.0, 0.24, 0.26),
               localToWorld(p, frame, 0.0, 0.24, 0.52),
               0.170,
               HitZone::TorsoUpper,
               1.0);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.0, 0.22, -0.04),
               localToWorld(p, frame, 0.0, 0.22, 0.22),
               0.145,
               HitZone::TorsoLower,
               0.9);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.23, 0.22, 0.45),
               localToWorld(p, frame, 0.25, 0.18, 0.18),
               0.070,
               HitZone::UpperArmL,
               0.75);
    addCapsule(out_capsules,
               localToWorld(p, frame, -0.23, 0.22, 0.45),
               localToWorld(p, frame, -0.25, 0.18, 0.18),
               0.070,
               HitZone::UpperArmR,
               0.75);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.25, 0.18, 0.16),
               localToWorld(p, frame, 0.22, 0.15, -0.12),
               0.055,
               HitZone::ForearmL,
               0.65);
    addCapsule(out_capsules,
               localToWorld(p, frame, -0.25, 0.18, 0.16),
               localToWorld(p, frame, -0.22, 0.15, -0.12),
               0.055,
               HitZone::ForearmR,
               0.65);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.11, 0.20, -0.08),
               localToWorld(p, frame, 0.11, 0.18, -0.48),
               0.095,
               HitZone::ThighL,
               0.80);
    addCapsule(out_capsules,
               localToWorld(p, frame, -0.11, 0.20, -0.08),
               localToWorld(p, frame, -0.11, 0.18, -0.48),
               0.095,
               HitZone::ThighR,
               0.80);
    addCapsule(out_capsules,
               localToWorld(p, frame, 0.11, 0.16, -0.50),
               localToWorld(p, frame, 0.11, 0.12, -0.84),
               0.065,
               HitZone::ShinL,
               0.65);
    addCapsule(out_capsules,
               localToWorld(p, frame, -0.11, 0.16, -0.50),
               localToWorld(p, frame, -0.11, 0.12, -0.84),
               0.065,
               HitZone::ShinR,
               0.65);
    return;
  }

  const bool crouching = (state.stance == Stance::Crouching);
  const double y_scale = crouching ? 0.69 : 1.0;
  const double fz_lean = crouching ? 0.08 : 0.0;
  const double r_scale = crouching ? 0.94 : 1.0;

  auto worldPoint = [&](double rx, double uy, double fz) noexcept {
    return localToWorld(p, frame, rx * r_scale, uy * y_scale,
                        fz * r_scale + fz_lean * (uy / 1.82));
  };

  addCapsule(out_capsules,
             worldPoint(0.0, 1.65, 0.0),
             worldPoint(0.0, 1.74, 0.0),
             0.105 * r_scale,
             HitZone::Head,
             2.5);
  addCapsule(out_capsules,
             worldPoint(0.0, 1.48, 0.0),
             worldPoint(0.0, 1.58, 0.0),
             0.060 * r_scale,
             HitZone::Neck,
             1.8);
  addCapsule(out_capsules,
             worldPoint(0.0, 1.18, 0.0),
             worldPoint(0.0, 1.46, 0.0),
             0.170 * r_scale,
             HitZone::TorsoUpper,
             1.0);
  addCapsule(out_capsules,
             worldPoint(0.0, 0.90, 0.0),
             worldPoint(0.0, 1.14, 0.0),
             0.145 * r_scale,
             HitZone::TorsoLower,
             0.9);
  addCapsule(out_capsules,
             worldPoint(0.24, 1.42, 0.0),
             worldPoint(0.26, 1.14, 0.0),
             0.070 * r_scale,
             HitZone::UpperArmL,
             0.75);
  addCapsule(out_capsules,
             worldPoint(-0.24, 1.42, 0.0),
             worldPoint(-0.26, 1.14, 0.0),
             0.070 * r_scale,
             HitZone::UpperArmR,
             0.75);
  addCapsule(out_capsules,
             worldPoint(0.26, 1.12, 0.0),
             worldPoint(0.27, 0.84, 0.0),
             0.055 * r_scale,
             HitZone::ForearmL,
             0.65);
  addCapsule(out_capsules,
             worldPoint(-0.26, 1.12, 0.0),
             worldPoint(-0.27, 0.84, 0.0),
             0.055 * r_scale,
             HitZone::ForearmR,
             0.65);
  addCapsule(out_capsules,
             worldPoint(0.11, 0.88, 0.0),
             worldPoint(0.11, 0.48, 0.0),
             0.095 * r_scale,
             HitZone::ThighL,
             0.80);
  addCapsule(out_capsules,
             worldPoint(-0.11, 0.88, 0.0),
             worldPoint(-0.11, 0.48, 0.0),
             0.095 * r_scale,
             HitZone::ThighR,
             0.80);
  addCapsule(out_capsules,
             worldPoint(0.11, 0.46, 0.0),
             worldPoint(0.11, 0.08, 0.0),
             0.065 * r_scale,
             HitZone::ShinL,
             0.65);
  addCapsule(out_capsules,
             worldPoint(-0.11, 0.46, 0.0),
             worldPoint(-0.11, 0.08, 0.0),
             0.065 * r_scale,
             HitZone::ShinR,
             0.65);
}

Vec3 DefaultCharacterProxy::eyePosition(const CharacterProxyState& state) const noexcept {
  double eye_offset = 1.62;
  if (state.stance == Stance::Crouching) {
    eye_offset = 1.15;
  } else if (state.stance == Stance::Prone) {
    eye_offset = 0.45;
  }
  return {state.position.x, state.position.y + eye_offset, state.position.z};
}

SegmentCapsuleHit intersectSegmentCapsule(const Vec3& seg_a,
                                          const Vec3& seg_b,
                                          const Capsule3& capsule) noexcept {
  SegmentCapsuleHit result{};
  const double radius = capsule.radius;
  if (!(radius > 0.0)) {
    return result;
  }

  const Vec3 d = seg_b - seg_a;
  const double seg_len_sq = lengthSq(d);
  const Vec3 axis = capsule.b - capsule.a;
  const double axis_len_sq = lengthSq(axis);
  const Vec3 seg_dir_fallback = normalized(d);

  if (seg_len_sq <= 1e-24) {
    // Degenerate zero-length segment: test point containment.
    const Vec3 closest_axis = capsule.a + axis * ((axis_len_sq > 1e-24)
                                                      ? std::clamp(dot(seg_a - capsule.a, axis) / axis_len_sq, 0.0, 1.0)
                                                      : 0.0);
    const Vec3 diff = seg_a - closest_axis;
    const double dist_sq = lengthSq(diff);
    if (dist_sq <= radius * radius + 1e-14) {
      result.hit = true;
      result.t = 0.0;
      result.point = seg_a;
      result.normal = normalized(diff, {0.0, 1.0, 0.0});
    }
    return result;
  }

  // Check if segment origin starts inside the capsule.
  {
    const double s0 = (axis_len_sq > 1e-24)
                          ? std::clamp(dot(seg_a - capsule.a, axis) / axis_len_sq, 0.0, 1.0)
                          : 0.0;
    const Vec3 closest_axis = capsule.a + axis * s0;
    const Vec3 diff = seg_a - closest_axis;
    if (lengthSq(diff) <= radius * radius) {
      result.hit = true;
      result.t = 0.0;
      result.point = seg_a;
      result.normal = normalized(diff, seg_dir_fallback * -1.0);
      return result;
    }
  }

  double best_t = std::numeric_limits<double>::infinity();

  // 1) Infinite cylinder lateral surface clamped to axis projection s in [0, 1].
  if (axis_len_sq > 1e-24) {
    const double axis_len = std::sqrt(axis_len_sq);
    const Vec3 u = axis / axis_len;
    const Vec3 m = seg_a - capsule.a;
    const double m_dot_u = dot(m, u);
    const double d_dot_u = dot(d, u);
    const Vec3 m_perp = m - u * m_dot_u;
    const Vec3 d_perp = d - u * d_dot_u;

    const double qa = dot(d_perp, d_perp);
    const double qb = dot(m_perp, d_perp);
    const double qc = dot(m_perp, m_perp) - radius * radius;

    if (qa > 1e-18) {
      const double disc = qb * qb - qa * qc;
      if (disc >= -1e-14) {
        const double sqrt_disc = disc > 0.0 ? std::sqrt(disc) : 0.0;
        const double t0 = (-qb - sqrt_disc) / qa;
        const double t1 = (-qb + sqrt_disc) / qa;
        const double candidates[2] = {t0, t1};
        for (double tc : candidates) {
          if (tc >= 0.0 && tc <= 1.0 && tc < best_t) {
            const double s = (m_dot_u + tc * d_dot_u) / axis_len;
            if (s >= 0.0 && s <= 1.0) {
              best_t = tc;
              break;
            }
          }
        }
      }
    }
  }

  // 2) Two endpoint spheres (endcaps).
  double t_sphere = 0.0;
  if (solveSphereEntry(seg_a, d, seg_len_sq, capsule.a, radius, t_sphere) &&
      t_sphere < best_t) {
    best_t = t_sphere;
  }
  if (solveSphereEntry(seg_a, d, seg_len_sq, capsule.b, radius, t_sphere) &&
      t_sphere < best_t) {
    best_t = t_sphere;
  }

  if (!std::isfinite(best_t)) {
    return result;
  }

  result.hit = true;
  result.t = std::clamp(best_t, 0.0, 1.0);
  result.point = seg_a + d * result.t;

  // Outward normal computed from closest point on the capsule axis segment.
  const double s_hit = (axis_len_sq > 1e-24)
                           ? std::clamp(dot(result.point - capsule.a, axis) / axis_len_sq, 0.0, 1.0)
                           : 0.0;
  const Vec3 closest_axis = capsule.a + axis * s_hit;
  result.normal = normalized(result.point - closest_axis, seg_dir_fallback * -1.0);
  return result;
}

void HitboxHistory::clear() noexcept {
  for (auto& frame : ring_) {
    frame.tick = 0;
    frame.server_time_s = 0.0;
    frame.entities.clear();
  }
  head_ = 0;
  count_ = 0;
}

void HitboxHistory::recordTick(Tick tick,
                               double server_time_s,
                               const std::vector<CharacterProxyState>& characters,
                               const ICharacterProxy& proxy) {
  TickFrame& slot = ring_[head_];
  slot.tick = tick;
  slot.server_time_s = server_time_s;
  slot.entities.clear();
  slot.entities.reserve(characters.size());

  for (const auto& ch : characters) {
    EntitySnapshot snap{};
    snap.entity_id = ch.entity_id;
    snap.alive = ch.alive;
    if (ch.alive) {
      proxy.buildHitboxes(ch, snap.capsules);
    }
    slot.entities.push_back(std::move(snap));
  }

  head_ = (head_ + 1) % kMaxHistoryTicks;
  if (count_ < kMaxHistoryTicks) {
    ++count_;
  }
}

const HitboxHistory::TickFrame* HitboxHistory::frameAtAge(
    std::size_t age_from_newest) const noexcept {
  if (count_ == 0 || age_from_newest >= count_) {
    return nullptr;
  }
  const std::size_t idx =
      (head_ + kMaxHistoryTicks - 1 - age_from_newest) % kMaxHistoryTicks;
  return &ring_[idx];
}

namespace {

struct InterpCapsule {
  Capsule3 capsule{};
  HitZone zone = HitZone::TorsoUpper;
  double damage_multiplier = 1.0;
};

void interpolateEntityCapsules(const HitboxHistory::TickFrame* f_old,
                               const HitboxHistory::TickFrame* f_new,
                               double alpha,
                               EntityId entity_id,
                               std::vector<InterpCapsule>& out) {
  out.clear();
  if (f_old == nullptr || f_new == nullptr) {
    return;
  }

  const HitboxHistory::EntitySnapshot* e_old = nullptr;
  for (const auto& e : f_old->entities) {
    if (e.entity_id == entity_id) {
      e_old = &e;
      break;
    }
  }
  const HitboxHistory::EntitySnapshot* e_new = nullptr;
  for (const auto& e : f_new->entities) {
    if (e.entity_id == entity_id) {
      e_new = &e;
      break;
    }
  }

  if (e_old != nullptr && e_new != nullptr) {
    if (!e_old->alive || !e_new->alive) {
      return;
    }
    if (e_old->capsules.size() == e_new->capsules.size()) {
      out.reserve(e_old->capsules.size());
      for (std::size_t i = 0; i < e_old->capsules.size(); ++i) {
        const auto& c0 = e_old->capsules[i];
        const auto& c1 = e_new->capsules[i];
        InterpCapsule ic{};
        ic.capsule.a = lerp(c0.capsule.a, c1.capsule.a, alpha);
        ic.capsule.b = lerp(c0.capsule.b, c1.capsule.b, alpha);
        ic.capsule.radius = c0.capsule.radius + (c1.capsule.radius - c0.capsule.radius) * alpha;
        ic.zone = c0.zone;
        ic.damage_multiplier = c0.damage_multiplier;
        out.push_back(ic);
      }
      return;
    }
  }

  const HitboxHistory::EntitySnapshot* pick = e_old != nullptr ? e_old : e_new;
  if (pick == nullptr || !pick->alive) {
    return;
  }
  out.reserve(pick->capsules.size());
  for (const auto& c : pick->capsules) {
    InterpCapsule ic{};
    ic.capsule = c.capsule;
    ic.zone = c.zone;
    ic.damage_multiplier = c.damage_multiplier;
    out.push_back(ic);
  }
}

}  // namespace

RayHit HitboxHistory::queryRewoundSegment(double target_time_s,
                                          const Vec3& seg_a,
                                          const Vec3& seg_b,
                                          EntityId ignore_entity_id,
                                          double* out_damage_multiplier) const noexcept {
  if (out_damage_multiplier != nullptr) {
    *out_damage_multiplier = 1.0;
  }
  RayHit best{};
  if (count_ == 0) {
    return best;
  }

  const TickFrame* newest = frameAtAge(0);
  const TickFrame* oldest = frameAtAge(count_ - 1);
  const TickFrame* f_old = newest;
  const TickFrame* f_new = newest;
  double alpha = 0.0;

  if (target_time_s <= oldest->server_time_s) {
    f_old = oldest;
    f_new = oldest;
    alpha = 0.0;
  } else if (target_time_s >= newest->server_time_s) {
    f_old = newest;
    f_new = newest;
    alpha = 0.0;
  } else {
    for (std::size_t age = 0; age + 1 < count_; ++age) {
      const TickFrame* newer = frameAtAge(age);
      const TickFrame* older = frameAtAge(age + 1);
      if (target_time_s >= older->server_time_s &&
          target_time_s <= newer->server_time_s) {
        f_old = older;
        f_new = newer;
        const double span = newer->server_time_s - older->server_time_s;
        alpha = (span > 1e-12) ? std::clamp((target_time_s - older->server_time_s) / span, 0.0, 1.0) : 0.0;
        break;
      }
    }
  }

  std::vector<InterpCapsule> capsules;
  const Vec3 seg_dir = normalized(seg_b - seg_a);

  for (const auto& ent_new : f_new->entities) {
    if (ent_new.entity_id == ignore_entity_id) {
      continue;
    }
    interpolateEntityCapsules(f_old, f_new, alpha, ent_new.entity_id, capsules);
    for (const auto& ic : capsules) {
      const SegmentCapsuleHit hit = intersectSegmentCapsule(seg_a, seg_b, ic.capsule);
      if (hit.hit && hit.t < best.t) {
        best.hit = true;
        best.t = hit.t;
        best.point = hit.point;
        best.normal = hit.normal;
        best.tri_index = 0;
        best.object_id = ent_new.entity_id;
        best.layer_mask = CollisionLayer::kHitbox;
        best.material = MaterialSurfaceId::SoftTissue;
        best.hit_zone = ic.zone;
        best.front_face = dot(hit.normal, seg_dir) <= 0.0;
        if (out_damage_multiplier != nullptr) {
          *out_damage_multiplier = ic.damage_multiplier;
        }
      }
    }
  }

  return best;
}

void HitboxHistory::sampleHitboxesAt(double target_time_s,
                                     EntityId entity_id,
                                     std::vector<HitboxCapsule>& out_capsules) const {
  out_capsules.clear();
  if (count_ == 0) {
    return;
  }

  const TickFrame* newest = frameAtAge(0);
  const TickFrame* oldest = frameAtAge(count_ - 1);
  const TickFrame* f_old = newest;
  const TickFrame* f_new = newest;
  double alpha = 0.0;

  if (target_time_s <= oldest->server_time_s) {
    f_old = oldest;
    f_new = oldest;
    alpha = 0.0;
  } else if (target_time_s >= newest->server_time_s) {
    f_old = newest;
    f_new = newest;
    alpha = 0.0;
  } else {
    for (std::size_t age = 0; age + 1 < count_; ++age) {
      const TickFrame* newer = frameAtAge(age);
      const TickFrame* older = frameAtAge(age + 1);
      if (target_time_s >= older->server_time_s &&
          target_time_s <= newer->server_time_s) {
        f_old = older;
        f_new = newer;
        const double span = newer->server_time_s - older->server_time_s;
        alpha = (span > 1e-12) ? std::clamp((target_time_s - older->server_time_s) / span, 0.0, 1.0) : 0.0;
        break;
      }
    }
  }

  std::vector<InterpCapsule> interp;
  interpolateEntityCapsules(f_old, f_new, alpha, entity_id, interp);
  out_capsules.reserve(interp.size());
  for (const auto& ic : interp) {
    HitboxCapsule hc{};
    hc.capsule = ic.capsule;
    hc.zone = ic.zone;
    hc.damage_multiplier = ic.damage_multiplier;
    out_capsules.push_back(hc);
  }
}

}  // namespace shooter::net
