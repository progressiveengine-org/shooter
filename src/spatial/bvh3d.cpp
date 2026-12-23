// SPDX-License-Identifier: AGPL-3.0-only

#include "spatial/bvh3d.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#endif

namespace shooter::spatial {

namespace {

inline constexpr std::uint32_t kLeafThreshold = 4;
inline constexpr int kSahBinCount = 12;
inline constexpr std::size_t kForceMedianDepth = 32;
inline constexpr std::size_t kTraversalStackSize = 64;

[[nodiscard]] inline Aabb3 triangleBounds(const Triangle& tri) noexcept {
  Aabb3 box;
  box.expand(tri.v0);
  box.expand(tri.v1);
  box.expand(tri.v2);
  return box;
}

[[nodiscard]] inline Vec3 triangleCentroid(const Triangle& tri) noexcept {
  return (tri.v0 + tri.v1 + tri.v2) * (1.0 / 3.0);
}

[[nodiscard]] inline bool triangleDegenerate(const Vec3& v0,
                                             const Vec3& v1,
                                             const Vec3& v2) noexcept {
  const Vec3 cross_val = cross(v1 - v0, v2 - v0);
  return lengthSq(cross_val) <= 1e-24;
}

[[nodiscard]] inline bool intersectRayAabb(const Aabb3& box,
                                           const Vec3& origin,
                                           const Vec3& dir,
                                           double t_min,
                                           double t_max,
                                           double& out_t_near) noexcept {
  double tmin = t_min;
  double tmax = t_max;
  for (int axis = 0; axis < 3; ++axis) {
    const double d = dir[axis];
    const double o = origin[axis];
    if (d == 0.0) {
      if (o < box.min[axis] || o > box.max[axis]) {
        return false;
      }
    } else {
      const double inv_d = 1.0 / d;
      double t1 = (box.min[axis] - o) * inv_d;
      double t2 = (box.max[axis] - o) * inv_d;
      if (t1 > t2) {
        std::swap(t1, t2);
      }
      tmin = std::max(tmin, t1);
      tmax = std::min(tmax, t2);
      if (tmin > tmax) {
        return false;
      }
    }
  }
  out_t_near = tmin;
  return true;
}

[[nodiscard]] inline bool intersectRayAabbExpanded(const Aabb3& box,
                                                   double radius,
                                                   const Vec3& origin,
                                                   const Vec3& delta,
                                                   double t_min,
                                                   double t_max,
                                                   double& out_t_near) noexcept {
  double tmin = t_min;
  double tmax = t_max;
  for (int axis = 0; axis < 3; ++axis) {
    const double d = delta[axis];
    const double o = origin[axis];
    const double bmin = box.min[axis] - radius;
    const double bmax = box.max[axis] + radius;
    if (d == 0.0) {
      if (o < bmin || o > bmax) {
        return false;
      }
    } else {
      const double inv_d = 1.0 / d;
      double t1 = (bmin - o) * inv_d;
      double t2 = (bmax - o) * inv_d;
      if (t1 > t2) {
        std::swap(t1, t2);
      }
      tmin = std::max(tmin, t1);
      tmax = std::min(tmax, t2);
      if (tmin > tmax) {
        return false;
      }
    }
  }
  out_t_near = tmin;
  return true;
}

struct TriRayResult {
  bool hit = false;
  double t = 0.0;
  Vec3 normal{0.0, 1.0, 0.0};
  bool front_face = true;
};

[[nodiscard]] inline TriRayResult intersectRayTriangle(const Triangle& tri,
                                                       const Vec3& origin,
                                                       const Vec3& dir,
                                                       double t_min,
                                                       double t_max,
                                                       bool backface_cull) noexcept {
  TriRayResult res{};
  const Vec3 e1 = tri.v1 - tri.v0;
  const Vec3 e2 = tri.v2 - tri.v0;
  const Vec3 pvec = cross(dir, e2);
  const double det = dot(e1, pvec);
  if (std::abs(det) <= 1e-12) {
    return res;
  }
  const bool front = det > 0.0;
  if (backface_cull && !front) {
    return res;
  }
  const double inv_det = 1.0 / det;
  const Vec3 tvec = origin - tri.v0;
  const double u = dot(tvec, pvec) * inv_det;
  if (u < -1e-9 || u > 1.0 + 1e-9) {
    return res;
  }
  const Vec3 qvec = cross(tvec, e1);
  const double v = dot(dir, qvec) * inv_det;
  if (v < -1e-9 || u + v > 1.0 + 1e-9) {
    return res;
  }
  const double t = dot(e2, qvec) * inv_det;
  if (t < t_min || t > t_max) {
    return res;
  }
  res.hit = true;
  res.t = t;
  res.normal = normalized(cross(e1, e2), {0.0, 1.0, 0.0});
  res.front_face = front;
  return res;
}

[[nodiscard]] inline Vec3 closestPointOnSegment(const Vec3& p,
                                                const Vec3& a,
                                                const Vec3& b) noexcept {
  const Vec3 ab = b - a;
  const double len_sq = lengthSq(ab);
  if (len_sq <= 1e-24) {
    return a;
  }
  const double t = std::clamp(dot(p - a, ab) / len_sq, 0.0, 1.0);
  return a + ab * t;
}

[[nodiscard]] inline Vec3 closestPointOnTriangle(const Vec3& p,
                                                 const Vec3& a,
                                                 const Vec3& b,
                                                 const Vec3& c) noexcept {
  const Vec3 ab = b - a;
  const Vec3 ac = c - a;
  const Vec3 n = cross(ab, ac);
  if (lengthSq(n) <= 1e-24) {
    const Vec3 p_ab = closestPointOnSegment(p, a, b);
    const Vec3 p_bc = closestPointOnSegment(p, b, c);
    const Vec3 p_ca = closestPointOnSegment(p, c, a);
    const double d_ab = lengthSq(p - p_ab);
    const double d_bc = lengthSq(p - p_bc);
    const double d_ca = lengthSq(p - p_ca);
    if (d_ab <= d_bc && d_ab <= d_ca) return p_ab;
    if (d_bc <= d_ca) return p_bc;
    return p_ca;
  }

  const Vec3 ap = p - a;
  const double d1 = dot(ab, ap);
  const double d2 = dot(ac, ap);
  if (d1 <= 0.0 && d2 <= 0.0) {
    return a;
  }

  const Vec3 bp = p - b;
  const double d3 = dot(ab, bp);
  const double d4 = dot(ac, bp);
  if (d3 >= 0.0 && d4 <= d3) {
    return b;
  }

  const double vc = d1 * d4 - d3 * d2;
  if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
    const double denom = d1 - d3;
    if (std::abs(denom) <= 1e-24) return a;
    const double v = d1 / denom;
    return a + ab * v;
  }

  const Vec3 cp = p - c;
  const double d5 = dot(ab, cp);
  const double d6 = dot(ac, cp);
  if (d6 >= 0.0 && d5 <= d6) {
    return c;
  }

  const double vb = d5 * d2 - d1 * d6;
  if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
    const double denom = d2 - d6;
    if (std::abs(denom) <= 1e-24) return a;
    const double w = d2 / denom;
    return a + ac * w;
  }

  const double va = d3 * d6 - d5 * d4;
  if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) {
    const double denom = (d4 - d3) + (d5 - d6);
    if (std::abs(denom) <= 1e-24) return b;
    const double w = (d4 - d3) / denom;
    return b + (c - b) * w;
  }

  const double total = va + vb + vc;
  if (std::abs(total) <= 1e-24) {
    return a;
  }
  const double inv_total = 1.0 / total;
  const double v = vb * inv_total;
  const double w = vc * inv_total;
  return a + ab * v + ac * w;
}

struct TriSphereSweepResult {
  bool hit = false;
  double t = 1.0;
  Vec3 point{};
  Vec3 normal{0.0, 1.0, 0.0};
};

[[nodiscard]] inline TriSphereSweepResult sweepSphereAgainstTriangle(
    const Triangle& tri,
    const Vec3& origin,
    const Vec3& delta,
    double radius,
    double t_max) noexcept {
  TriSphereSweepResult result{};
  const double safe_r = std::max(radius, 0.0);
  const double r_sq = safe_r * safe_r;
  const double r_tol = 1e-7 * std::max(1.0, safe_r);

  const Vec3 e1 = tri.v1 - tri.v0;
  const Vec3 e2 = tri.v2 - tri.v0;
  const Vec3 n_raw = cross(e1, e2);
  const double n_len = length(n_raw);
  const Vec3 tri_n = (n_len > 1e-12)
                         ? (n_raw * (1.0 / n_len))
                         : normalized(origin - tri.v0, {0.0, 1.0, 0.0});

  const Vec3 c0 = closestPointOnTriangle(origin, tri.v0, tri.v1, tri.v2);
  const Vec3 diff0 = origin - c0;
  const double dist0 = length(diff0);

  if (dist0 < safe_r - r_tol) {
    result.hit = true;
    result.t = 0.0;
    result.point = c0;
    result.normal = (dist0 > 1e-12) ? (diff0 * (1.0 / dist0)) : tri_n;
    return result;
  }

  const double delta_len_sq = lengthSq(delta);
  const double delta_len = std::sqrt(delta_len_sq);

  if (dist0 <= safe_r + r_tol) {
    const Vec3 n0 = (dist0 > 1e-12) ? (diff0 * (1.0 / dist0)) : tri_n;
    if (dot(delta, n0) < -1e-9 * std::max(1.0, delta_len)) {
      result.hit = true;
      result.t = 0.0;
      result.point = c0;
      result.normal = n0;
      return result;
    }
  }

  if (delta_len_sq <= 1e-24) {
    return result;
  }

  bool found = false;
  double best_t = t_max;
  Vec3 best_point{};
  Vec3 best_normal{tri_n};

  const auto consider = [&](double t, const Vec3& point, const Vec3& normal) noexcept {
    if (t < -1e-9 || t > best_t + 1e-9) {
      return;
    }
    const double tc = std::clamp(t, 0.0, best_t);
    const double approach = dot(delta, normal);
    if (tc > 1e-12) {
      if (approach > 1e-8 * delta_len) {
        return;
      }
    } else {
      if (approach >= 0.0) {
        return;
      }
    }
    if (!found || tc < best_t - 1e-12) {
      found = true;
      best_t = tc;
      best_point = point;
      best_normal = normal;
    }
  };

  const double d0_plane = dot(tri_n, tri.v0);
  const double tri_scale = 1.0 + lengthSq(e1) + lengthSq(e2);
  const double face_err_tol = 1e-9 * tri_scale;

  const double plane_denom = dot(tri_n, delta);
  if (std::abs(plane_denom) > 1e-12) {
    for (double side : {1.0, -1.0}) {
      const double t = (d0_plane + side * safe_r - dot(tri_n, origin)) / plane_denom;
      if (t < -1e-9 || t > best_t + 1e-9) {
        continue;
      }
      const double tc = std::clamp(t, 0.0, best_t);
      const Vec3 center = origin + delta * tc;
      const double signed_dist = dot(tri_n, center) - d0_plane;
      const Vec3 proj = center - tri_n * signed_dist;
      const Vec3 cp = closestPointOnTriangle(proj, tri.v0, tri.v1, tri.v2);
      if (lengthSq(proj - cp) <= face_err_tol) {
        const Vec3 contact_normal = (signed_dist >= 0.0) ? tri_n : -tri_n;
        consider(t, proj, contact_normal);
      }
    }
  }

  const std::array<std::pair<Vec3, Vec3>, 3> edges = {{
      {tri.v0, tri.v1},
      {tri.v1, tri.v2},
      {tri.v2, tri.v0},
  }};
  const double dist_tol = 1e-4 * std::max(1.0, safe_r);

  for (const auto& [edge_a, edge_b] : edges) {
    const Vec3 edge = edge_b - edge_a;
    const double len_sq = lengthSq(edge);
    if (len_sq <= 1e-24) {
      continue;
    }
    const Vec3 e_hat = edge * (1.0 / std::sqrt(len_sq));
    const Vec3 origin_rel = origin - edge_a;
    const Vec3 v0 = origin_rel - e_hat * dot(origin_rel, e_hat);
    const Vec3 vd = delta - e_hat * dot(delta, e_hat);
    const double a = lengthSq(vd);
    if (a <= 1e-24) {
      continue;
    }
    const double b = 2.0 * dot(v0, vd);
    const double c = lengthSq(v0) - r_sq;
    const double disc = b * b - 4.0 * a * c;
    if (disc < 0.0) {
      continue;
    }
    const double sqrt_disc = std::sqrt(disc);
    const double inv_2a = 0.5 / a;
    const std::array<double, 2> roots = {
        (-b - sqrt_disc) * inv_2a,
        (-b + sqrt_disc) * inv_2a,
    };
    for (double t : roots) {
      if (t < -1e-9 || t > best_t + 1e-9) {
        continue;
      }
      const double tc = std::clamp(t, 0.0, best_t);
      const Vec3 center = origin + delta * tc;
      const double s = dot(center - edge_a, edge) / len_sq;
      if (s < 0.0 || s > 1.0) {
        continue;
      }
      const Vec3 c_edge = edge_a + edge * s;
      const Vec3 diff = center - c_edge;
      const double d_len = length(diff);
      if (d_len <= 1e-12) {
        continue;
      }
      const Vec3 contact_normal = diff * (1.0 / d_len);
      const Vec3 cp_tri = closestPointOnTriangle(center, tri.v0, tri.v1, tri.v2);
      if (length(center - cp_tri) <= safe_r + dist_tol) {
        consider(t, cp_tri, contact_normal);
      }
    }
  }

  const std::array<Vec3, 3> vertices = {tri.v0, tri.v1, tri.v2};
  const double inv_2a = 0.5 / delta_len_sq;
  for (const Vec3& vert : vertices) {
    const Vec3 origin_rel = origin - vert;
    const double b = 2.0 * dot(origin_rel, delta);
    const double c = lengthSq(origin_rel) - r_sq;
    const double disc = b * b - 4.0 * delta_len_sq * c;
    if (disc < 0.0) {
      continue;
    }
    const double sqrt_disc = std::sqrt(disc);
    const std::array<double, 2> roots = {
        (-b - sqrt_disc) * inv_2a,
        (-b + sqrt_disc) * inv_2a,
    };
    for (double t : roots) {
      if (t < -1e-9 || t > best_t + 1e-9) {
        continue;
      }
      const double tc = std::clamp(t, 0.0, best_t);
      const Vec3 center = origin + delta * tc;
      const Vec3 diff = center - vert;
      const double d_len = length(diff);
      if (d_len <= 1e-12) {
        continue;
      }
      const Vec3 contact_normal = diff * (1.0 / d_len);
      const Vec3 cp_tri = closestPointOnTriangle(center, tri.v0, tri.v1, tri.v2);
      if (length(center - cp_tri) <= safe_r + dist_tol) {
        consider(t, cp_tri, contact_normal);
      }
    }
  }

  if (!found) {
    return result;
  }

  const Vec3 final_center = origin + delta * best_t;
  const Vec3 final_cp = closestPointOnTriangle(final_center, tri.v0, tri.v1, tri.v2);
  const Vec3 final_diff = final_center - final_cp;
  const double final_dist = length(final_diff);
  result.hit = true;
  result.t = best_t;
  result.point = final_cp;
  result.normal = (final_dist > 1e-12) ? (final_diff * (1.0 / final_dist)) : best_normal;
  return result;
}

[[nodiscard]] inline bool isCloserCandidate(double t, std::uint32_t tri_index,
                                            double best_t, std::uint32_t best_tri,
                                            bool has_best) noexcept {
  if (!has_best) {
    return true;
  }
  if (t < best_t - 1e-12) {
    return true;
  }
  if (std::abs(t - best_t) <= 1e-12 && tri_index < best_tri) {
    return true;
  }
  return false;
}

}  // namespace

void Bvh3D::clear() noexcept {
  triangles_.clear();
  tri_indices_.clear();
  nodes_.clear();
  stats_ = BvhStats{};
}

void Bvh3D::build(std::vector<Triangle> triangles) {
  triangles_ = std::move(triangles);
  tri_indices_.clear();
  nodes_.clear();
  stats_ = BvhStats{};

  const std::size_t count = triangles_.size();
  stats_.triangle_count = count;
  if (count == 0) {
    return;
  }

  tri_indices_.resize(count);
  std::iota(tri_indices_.begin(), tri_indices_.end(), 0u);
  nodes_.reserve(count * 2);
  buildRecursive(0, static_cast<std::uint32_t>(count), 0);
  stats_.node_count = nodes_.size();
}

Aabb3 Bvh3D::worldBounds() const noexcept {
  if (nodes_.empty()) {
    return Aabb3{};
  }
  return nodes_[0].bounds;
}

std::uint32_t Bvh3D::buildRecursive(std::uint32_t first,
                                    std::uint32_t count,
                                    std::size_t depth) {
  const std::uint32_t node_index = static_cast<std::uint32_t>(nodes_.size());
  nodes_.emplace_back();
  stats_.max_depth = std::max(stats_.max_depth, depth);

  Aabb3 bounds;
  Aabb3 centroid_bounds;
  for (std::uint32_t i = 0; i < count; ++i) {
    const Triangle& tri = triangles_[tri_indices_[first + i]];
    bounds.expand(tri.v0);
    bounds.expand(tri.v1);
    bounds.expand(tri.v2);
    centroid_bounds.expand(triangleCentroid(tri));
  }

  if (count <= kLeafThreshold) {
    std::uint32_t layer_union = CollisionLayer::kNone;
    for (std::uint32_t i = 0; i < count; ++i) {
      layer_union |= triangles_[tri_indices_[first + i]].layer_mask;
    }
    Node& node = nodes_[node_index];
    node.bounds = bounds;
    node.left_or_first = first;
    node.count = count;
    node.layer_union = layer_union;
    ++stats_.leaf_count;
    return node_index;
  }

  const Vec3 c_extent = centroid_bounds.extent();
  int split_axis = 0;
  if (c_extent.y > c_extent.x && c_extent.y >= c_extent.z) {
    split_axis = 1;
  } else if (c_extent.z > c_extent.x && c_extent.z > c_extent.y) {
    split_axis = 2;
  }
  const double axis_extent = c_extent[split_axis];

  std::uint32_t mid = first + count / 2;
  bool use_median = (depth >= kForceMedianDepth) || (axis_extent <= 1e-12);

  if (!use_median) {
    const double c_min = centroid_bounds.min[split_axis];
    const double scale = static_cast<double>(kSahBinCount) / axis_extent;

    std::array<Aabb3, kSahBinCount> bin_bounds{};
    std::array<std::uint32_t, kSahBinCount> bin_counts{};

    for (std::uint32_t i = 0; i < count; ++i) {
      const Triangle& tri = triangles_[tri_indices_[first + i]];
      const Vec3 centroid = triangleCentroid(tri);
      const int bin = std::clamp(
          static_cast<int>((centroid[split_axis] - c_min) * scale),
          0, kSahBinCount - 1);
      bin_counts[bin] += 1;
      bin_bounds[bin].expand(tri.v0);
      bin_bounds[bin].expand(tri.v1);
      bin_bounds[bin].expand(tri.v2);
    }

    std::array<double, kSahBinCount - 1> left_areas{};
    std::array<std::uint32_t, kSahBinCount - 1> left_counts{};
    Aabb3 accum_left;
    std::uint32_t accum_count = 0;
    for (int b = 0; b < kSahBinCount - 1; ++b) {
      if (bin_counts[b] > 0) {
        accum_left.expand(bin_bounds[b]);
        accum_count += bin_counts[b];
      }
      left_areas[b] = accum_left.surfaceArea();
      left_counts[b] = accum_count;
    }

    int best_bin = -1;
    double best_cost = std::numeric_limits<double>::infinity();
    Aabb3 accum_right;
    std::uint32_t right_count = 0;
    for (int b = kSahBinCount - 1; b >= 1; --b) {
      if (bin_counts[b] > 0) {
        accum_right.expand(bin_bounds[b]);
        right_count += bin_counts[b];
      }
      const int split_b = b - 1;
      const std::uint32_t lc = left_counts[split_b];
      const std::uint32_t rc = count - lc;
      if (lc == 0 || rc == 0) {
        continue;
      }
      const double cost = static_cast<double>(lc) * left_areas[split_b] +
                          static_cast<double>(rc) * accum_right.surfaceArea();
      if (cost < best_cost) {
        best_cost = cost;
        best_bin = split_b;
      }
    }

    if (best_bin >= 0) {
      const double split_pos =
          c_min + (static_cast<double>(best_bin + 1) / static_cast<double>(kSahBinCount)) * axis_extent;
      const auto begin_it = tri_indices_.begin() + first;
      const auto end_it = begin_it + count;
      const auto mid_it = std::partition(
          begin_it, end_it, [&](std::uint32_t tri_idx) {
            return triangleCentroid(triangles_[tri_idx])[split_axis] < split_pos;
          });
      const auto left_count = static_cast<std::uint32_t>(mid_it - begin_it);
      if (left_count > 0 && left_count < count) {
        mid = first + left_count;
      } else {
        use_median = true;
      }
    } else {
      use_median = true;
    }
  }

  if (use_median || mid <= first || mid >= first + count) {
    mid = first + count / 2;
    const auto begin_it = tri_indices_.begin() + first;
    const auto mid_it = begin_it + (count / 2);
    const auto end_it = begin_it + count;
    std::nth_element(
        begin_it, mid_it, end_it, [&](std::uint32_t a, std::uint32_t b) {
          return triangleCentroid(triangles_[a])[split_axis] <
                 triangleCentroid(triangles_[b])[split_axis];
        });
  }

  const std::uint32_t left_count = mid - first;
  const std::uint32_t right_count = count - left_count;

  const std::uint32_t left_child = buildRecursive(first, left_count, depth + 1);
  const std::uint32_t right_child_slot = static_cast<std::uint32_t>(nodes_.size());
  const std::uint32_t right_child = buildRecursive(mid, right_count, depth + 1);
  (void)right_child_slot;

  Node& node = nodes_[node_index];
  node.bounds = bounds;
  node.left_or_first = right_child;
  node.count = 0;
  node.layer_union = nodes_[left_child].layer_union | nodes_[right_child].layer_union;
  return node_index;
}

RayHit Bvh3D::raycast(const RayQuery& query) const noexcept {
  RayHit best{};
  if (nodes_.empty() || query.layer_mask == CollisionLayer::kNone) {
    return best;
  }

  const Node& root = nodes_[0];
  if ((root.layer_union & query.layer_mask) == 0u) {
    return best;
  }

  double root_t_near = 0.0;
  if (!intersectRayAabb(root.bounds, query.origin, query.dir,
                        query.t_min, query.t_max, root_t_near)) {
    return best;
  }

  std::array<std::uint32_t, kTraversalStackSize> stack{};
  std::size_t sp = 0;
  stack[sp++] = 0;

  double closest_t = query.t_max;
  bool has_best = false;

  while (sp > 0) {
    const std::uint32_t node_idx = stack[--sp];
    const Node& node = nodes_[node_idx];
    if ((node.layer_union & query.layer_mask) == 0u) {
      continue;
    }

    if (node.count > 0) {
      const std::uint32_t end = node.left_or_first + node.count;
      for (std::uint32_t i = node.left_or_first; i < end; ++i) {
        const std::uint32_t tri_idx = tri_indices_[i];
        const Triangle& tri = triangles_[tri_idx];
        if ((tri.layer_mask & query.layer_mask) == 0u) {
          continue;
        }
        const TriRayResult hit = intersectRayTriangle(
            tri, query.origin, query.dir, query.t_min, closest_t, query.backface_cull);
        if (hit.hit && isCloserCandidate(hit.t, tri_idx, closest_t, best.tri_index, has_best)) {
          closest_t = hit.t;
          has_best = true;
          best.hit = true;
          best.t = hit.t;
          best.point = query.origin + query.dir * hit.t;
          best.normal = hit.normal;
          best.tri_index = tri_idx;
          best.object_id = tri.object_id;
          best.layer_mask = tri.layer_mask;
          best.material = tri.material;
          best.hit_zone = HitZone::None;
          best.front_face = hit.front_face;
        }
      }
    } else {
      const std::uint32_t left_idx = node_idx + 1;
      const std::uint32_t right_idx = node.left_or_first;

      const bool left_layer = (nodes_[left_idx].layer_union & query.layer_mask) != 0u;
      const bool right_layer = (nodes_[right_idx].layer_union & query.layer_mask) != 0u;

      double left_t = 0.0;
      double right_t = 0.0;
      const bool left_hit = left_layer &&
                            intersectRayAabb(nodes_[left_idx].bounds, query.origin, query.dir,
                                             query.t_min, closest_t, left_t);
      const bool right_hit = right_layer &&
                             intersectRayAabb(nodes_[right_idx].bounds, query.origin, query.dir,
                                              query.t_min, closest_t, right_t);

      if (left_hit && right_hit) {
        if (left_t <= right_t) {
          stack[sp++] = right_idx;
          stack[sp++] = left_idx;
        } else {
          stack[sp++] = left_idx;
          stack[sp++] = right_idx;
        }
      } else if (left_hit) {
        stack[sp++] = left_idx;
      } else if (right_hit) {
        stack[sp++] = right_idx;
      }
    }
  }

  return best;
}

void Bvh3D::raycastAll(const RayQuery& query, std::vector<RayHit>& out_hits) const {
  out_hits.clear();
  if (nodes_.empty() || query.layer_mask == CollisionLayer::kNone) {
    return;
  }

  const Node& root = nodes_[0];
  if ((root.layer_union & query.layer_mask) == 0u) {
    return;
  }

  double root_t_near = 0.0;
  if (!intersectRayAabb(root.bounds, query.origin, query.dir,
                        query.t_min, query.t_max, root_t_near)) {
    return;
  }

  std::array<std::uint32_t, kTraversalStackSize> stack{};
  std::size_t sp = 0;
  stack[sp++] = 0;

  while (sp > 0) {
    const std::uint32_t node_idx = stack[--sp];
    const Node& node = nodes_[node_idx];
    if ((node.layer_union & query.layer_mask) == 0u) {
      continue;
    }

    if (node.count > 0) {
      const std::uint32_t end = node.left_or_first + node.count;
      for (std::uint32_t i = node.left_or_first; i < end; ++i) {
        const std::uint32_t tri_idx = tri_indices_[i];
        const Triangle& tri = triangles_[tri_idx];
        if ((tri.layer_mask & query.layer_mask) == 0u) {
          continue;
        }
        const TriRayResult hit = intersectRayTriangle(
            tri, query.origin, query.dir, query.t_min, query.t_max, query.backface_cull);
        if (hit.hit) {
          RayHit out{};
          out.hit = true;
          out.t = hit.t;
          out.point = query.origin + query.dir * hit.t;
          out.normal = hit.normal;
          out.tri_index = tri_idx;
          out.object_id = tri.object_id;
          out.layer_mask = tri.layer_mask;
          out.material = tri.material;
          out.hit_zone = HitZone::None;
          out.front_face = hit.front_face;
          out_hits.push_back(out);
        }
      }
    } else {
      const std::uint32_t left_idx = node_idx + 1;
      const std::uint32_t right_idx = node.left_or_first;
      double dummy_t = 0.0;
      if ((nodes_[right_idx].layer_union & query.layer_mask) != 0u &&
          intersectRayAabb(nodes_[right_idx].bounds, query.origin, query.dir,
                           query.t_min, query.t_max, dummy_t)) {
        stack[sp++] = right_idx;
      }
      if ((nodes_[left_idx].layer_union & query.layer_mask) != 0u &&
          intersectRayAabb(nodes_[left_idx].bounds, query.origin, query.dir,
                           query.t_min, query.t_max, dummy_t)) {
        stack[sp++] = left_idx;
      }
    }
  }

  std::sort(out_hits.begin(), out_hits.end(), [](const RayHit& a, const RayHit& b) {
    if (a.t != b.t) {
      return a.t < b.t;
    }
    return a.tri_index < b.tri_index;
  });
}

bool Bvh3D::anyHit(const RayQuery& query) const noexcept {
  if (nodes_.empty() || query.layer_mask == CollisionLayer::kNone) {
    return false;
  }

  const Node& root = nodes_[0];
  if ((root.layer_union & query.layer_mask) == 0u) {
    return false;
  }

  double root_t_near = 0.0;
  if (!intersectRayAabb(root.bounds, query.origin, query.dir,
                        query.t_min, query.t_max, root_t_near)) {
    return false;
  }

  std::array<std::uint32_t, kTraversalStackSize> stack{};
  std::size_t sp = 0;
  stack[sp++] = 0;

  while (sp > 0) {
    const std::uint32_t node_idx = stack[--sp];
    const Node& node = nodes_[node_idx];
    if ((node.layer_union & query.layer_mask) == 0u) {
      continue;
    }

    if (node.count > 0) {
      const std::uint32_t end = node.left_or_first + node.count;
      for (std::uint32_t i = node.left_or_first; i < end; ++i) {
        const std::uint32_t tri_idx = tri_indices_[i];
        const Triangle& tri = triangles_[tri_idx];
        if ((tri.layer_mask & query.layer_mask) == 0u) {
          continue;
        }
        const TriRayResult hit = intersectRayTriangle(
            tri, query.origin, query.dir, query.t_min, query.t_max, query.backface_cull);
        if (hit.hit) {
          return true;
        }
      }
    } else {
      const std::uint32_t left_idx = node_idx + 1;
      const std::uint32_t right_idx = node.left_or_first;
      double dummy_t = 0.0;
      if ((nodes_[left_idx].layer_union & query.layer_mask) != 0u &&
          intersectRayAabb(nodes_[left_idx].bounds, query.origin, query.dir,
                           query.t_min, query.t_max, dummy_t)) {
        stack[sp++] = left_idx;
      }
      if ((nodes_[right_idx].layer_union & query.layer_mask) != 0u &&
          intersectRayAabb(nodes_[right_idx].bounds, query.origin, query.dir,
                           query.t_min, query.t_max, dummy_t)) {
        stack[sp++] = right_idx;
      }
    }
  }

  return false;
}

SphereSweepHit Bvh3D::sweepSphere(const Vec3& origin,
                                  const Vec3& delta,
                                  double radius,
                                  std::uint32_t layer_mask) const noexcept {
  SphereSweepHit best{};
  if (nodes_.empty() || layer_mask == CollisionLayer::kNone) {
    return best;
  }

  const double safe_r = std::max(radius, 0.0);
  const Node& root = nodes_[0];
  if ((root.layer_union & layer_mask) == 0u) {
    return best;
  }

  double root_t_near = 0.0;
  if (!intersectRayAabbExpanded(root.bounds, safe_r, origin, delta,
                                0.0, 1.0, root_t_near)) {
    return best;
  }

  std::array<std::uint32_t, kTraversalStackSize> stack{};
  std::size_t sp = 0;
  stack[sp++] = 0;

  double closest_t = 1.0;
  bool has_best = false;

  while (sp > 0) {
    const std::uint32_t node_idx = stack[--sp];
    const Node& node = nodes_[node_idx];
    if ((node.layer_union & layer_mask) == 0u) {
      continue;
    }

    if (node.count > 0) {
      const std::uint32_t end = node.left_or_first + node.count;
      for (std::uint32_t i = node.left_or_first; i < end; ++i) {
        const std::uint32_t tri_idx = tri_indices_[i];
        const Triangle& tri = triangles_[tri_idx];
        if ((tri.layer_mask & layer_mask) == 0u) {
          continue;
        }
        const TriSphereSweepResult hit = sweepSphereAgainstTriangle(
            tri, origin, delta, safe_r, closest_t);
        if (hit.hit &&
            isCloserCandidate(hit.t, tri_idx, closest_t, best.tri_index, has_best)) {
          closest_t = hit.t;
          has_best = true;
          best.hit = true;
          best.t = hit.t;
          best.center = origin + delta * hit.t;
          best.point = hit.point;
          best.normal = hit.normal;
          best.tri_index = tri_idx;
          best.object_id = tri.object_id;
          best.layer_mask = tri.layer_mask;
          best.material = tri.material;
        }
      }
    } else {
      const std::uint32_t left_idx = node_idx + 1;
      const std::uint32_t right_idx = node.left_or_first;

      double left_t = 0.0;
      double right_t = 0.0;
      const bool left_hit =
          ((nodes_[left_idx].layer_union & layer_mask) != 0u) &&
          intersectRayAabbExpanded(nodes_[left_idx].bounds, safe_r, origin, delta,
                                   0.0, closest_t, left_t);
      const bool right_hit =
          ((nodes_[right_idx].layer_union & layer_mask) != 0u) &&
          intersectRayAabbExpanded(nodes_[right_idx].bounds, safe_r, origin, delta,
                                   0.0, closest_t, right_t);

      if (left_hit && right_hit) {
        if (left_t <= right_t) {
          stack[sp++] = right_idx;
          stack[sp++] = left_idx;
        } else {
          stack[sp++] = left_idx;
          stack[sp++] = right_idx;
        }
      } else if (left_hit) {
        stack[sp++] = left_idx;
      } else if (right_hit) {
        stack[sp++] = right_idx;
      }
    }
  }

  return best;
}

void Bvh3D::overlapAabb(const Aabb3& box,
                        std::uint32_t layer_mask,
                        std::vector<std::uint32_t>& out_tri_indices) const {
  out_tri_indices.clear();
  if (nodes_.empty() || layer_mask == CollisionLayer::kNone || !box.valid()) {
    return;
  }

  const Node& root = nodes_[0];
  if ((root.layer_union & layer_mask) == 0u || !root.bounds.overlaps(box)) {
    return;
  }

  std::array<std::uint32_t, kTraversalStackSize> stack{};
  std::size_t sp = 0;
  stack[sp++] = 0;

  while (sp > 0) {
    const std::uint32_t node_idx = stack[--sp];
    const Node& node = nodes_[node_idx];
    if ((node.layer_union & layer_mask) == 0u || !node.bounds.overlaps(box)) {
      continue;
    }

    if (node.count > 0) {
      const std::uint32_t end = node.left_or_first + node.count;
      for (std::uint32_t i = node.left_or_first; i < end; ++i) {
        const std::uint32_t tri_idx = tri_indices_[i];
        const Triangle& tri = triangles_[tri_idx];
        if ((tri.layer_mask & layer_mask) == 0u) {
          continue;
        }
        const Aabb3 tri_box = triangleBounds(tri);
        if (tri_box.overlaps(box)) {
          out_tri_indices.push_back(tri_idx);
        }
      }
    } else {
      const std::uint32_t left_idx = node_idx + 1;
      const std::uint32_t right_idx = node.left_or_first;
      if ((nodes_[right_idx].layer_union & layer_mask) != 0u &&
          nodes_[right_idx].bounds.overlaps(box)) {
        stack[sp++] = right_idx;
      }
      if ((nodes_[left_idx].layer_union & layer_mask) != 0u &&
          nodes_[left_idx].bounds.overlaps(box)) {
        stack[sp++] = left_idx;
      }
    }
  }

  std::sort(out_tri_indices.begin(), out_tri_indices.end());
}

namespace {

inline void appendTriangleWithMeta(std::vector<Triangle>& out,
                                   const Vec3& v0,
                                   const Vec3& v1,
                                   const Vec3& v2,
                                   EntityId object_id,
                                   std::uint32_t layer_mask,
                                   MaterialSurfaceId material,
                                   double thickness_hint_m) {
  Triangle tri;
  tri.v0 = v0;
  tri.v1 = v1;
  tri.v2 = v2;
  tri.object_id = object_id;
  tri.layer_mask = layer_mask;
  tri.material = material;
  tri.thickness_hint_m = thickness_hint_m;
  out.push_back(tri);
}

inline void appendQuad(std::vector<Triangle>& out,
                       const Vec3& a,
                       const Vec3& b,
                       const Vec3& c,
                       const Vec3& d,
                       EntityId object_id,
                       std::uint32_t layer_mask,
                       MaterialSurfaceId material,
                       double thickness_hint_m) {
  appendTriangleWithMeta(out, a, b, c, object_id, layer_mask, material, thickness_hint_m);
  appendTriangleWithMeta(out, a, c, d, object_id, layer_mask, material, thickness_hint_m);
}

#if SH_HAS_PROGRESSIVE_ENGINE
[[nodiscard]] inline Vec3 readBufferPosition(const fs::BufferAttribute& attr,
                                             std::size_t vertex_index,
                                             const Vec3& offset) noexcept {
  const std::size_t stride = attr.itemSize > 0 ? static_cast<std::size_t>(attr.itemSize) : 3u;
  const std::size_t base = vertex_index * stride;
  if (attr.type == fs::AttrType::F32 && base + 2 < attr.f32.size()) {
    return {
        static_cast<double>(attr.f32[base + 0]) + offset.x,
        static_cast<double>(attr.f32[base + 1]) + offset.y,
        static_cast<double>(attr.f32[base + 2]) + offset.z,
    };
  }
  return {
      attr.getX(vertex_index) + offset.x,
      attr.getY(vertex_index) + offset.y,
      attr.getZ(vertex_index) + offset.z,
  };
}

[[nodiscard]] inline std::uint32_t readBufferIndex(const fs::BufferAttribute& idx_attr,
                                                   std::size_t index_pos) noexcept {
  if (idx_attr.type == fs::AttrType::U16 && idx_attr.itemSize == 1 &&
      index_pos < idx_attr.u16.size()) {
    return static_cast<std::uint32_t>(idx_attr.u16[index_pos]);
  }
  if (idx_attr.type == fs::AttrType::U32 && idx_attr.itemSize == 1 &&
      index_pos < idx_attr.u32.size()) {
    return idx_attr.u32[index_pos];
  }
  if (idx_attr.type == fs::AttrType::U8 && idx_attr.itemSize == 1 &&
      index_pos < idx_attr.u8.size()) {
    return static_cast<std::uint32_t>(idx_attr.u8[index_pos]);
  }
  return static_cast<std::uint32_t>(idx_attr.at(index_pos));
}
#endif

}  // namespace

void appendBoxTriangles(std::vector<Triangle>& out,
                        const Vec3& center,
                        const Vec3& half_extents,
                        EntityId object_id,
                        std::uint32_t layer_mask,
                        MaterialSurfaceId material,
                        double thickness_hint_m) {
  const double x0 = center.x - half_extents.x;
  const double x1 = center.x + half_extents.x;
  const double y0 = center.y - half_extents.y;
  const double y1 = center.y + half_extents.y;
  const double z0 = center.z - half_extents.z;
  const double z1 = center.z + half_extents.z;

  // +X face
  appendQuad(out, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1},
             object_id, layer_mask, material, thickness_hint_m);
  // -X face
  appendQuad(out, {x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0},
             object_id, layer_mask, material, thickness_hint_m);
  // +Y face
  appendQuad(out, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0},
             object_id, layer_mask, material, thickness_hint_m);
  // -Y face
  appendQuad(out, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1},
             object_id, layer_mask, material, thickness_hint_m);
  // +Z face
  appendQuad(out, {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1},
             object_id, layer_mask, material, thickness_hint_m);
  // -Z face
  appendQuad(out, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0},
             object_id, layer_mask, material, thickness_hint_m);
}

void appendRampTriangles(std::vector<Triangle>& out,
                         const Vec3& start_center,
                         const Vec3& end_center,
                         double width,
                         double slab_thickness,
                         EntityId object_id,
                         std::uint32_t layer_mask,
                         MaterialSurfaceId material) {
  const Vec3 along = end_center - start_center;
  const double along_len_sq = lengthSq(along);
  if (along_len_sq <= 1e-18 || width <= 1e-9 || slab_thickness <= 1e-9) {
    return;
  }

  const Vec3 u = along * (1.0 / std::sqrt(along_len_sq));
  const Vec3 side = normalized(cross(Vec3{0.0, 1.0, 0.0}, u), {1.0, 0.0, 0.0});
  const Vec3 up = normalized(cross(u, side), {0.0, 1.0, 0.0});

  const Vec3 half_w = side * (width * 0.5);
  const Vec3 thickness_vec = up * slab_thickness;

  const Vec3 s_l = start_center - half_w;
  const Vec3 s_r = start_center + half_w;
  const Vec3 e_l = end_center - half_w;
  const Vec3 e_r = end_center + half_w;

  const Vec3 s_l_b = s_l - thickness_vec;
  const Vec3 s_r_b = s_r - thickness_vec;
  const Vec3 e_l_b = e_l - thickness_vec;
  const Vec3 e_r_b = e_r - thickness_vec;

  const double hint = slab_thickness;
  // Top deck (+up)
  appendQuad(out, s_r, s_l, e_l, e_r, object_id, layer_mask, material, hint);
  // Bottom deck (-up)
  appendQuad(out, s_r_b, e_r_b, e_l_b, s_l_b, object_id, layer_mask, material, hint);
  // Start cap (-u)
  appendQuad(out, s_l_b, s_l, s_r, s_r_b, object_id, layer_mask, material, hint);
  // End cap (+u)
  appendQuad(out, e_r_b, e_r, e_l, e_l_b, object_id, layer_mask, material, hint);
  // Left side (-side)
  appendQuad(out, s_l, s_l_b, e_l_b, e_l, object_id, layer_mask, material, hint);
  // Right side (+side)
  appendQuad(out, s_r_b, s_r, e_r, e_r_b, object_id, layer_mask, material, hint);
}

#if SH_HAS_PROGRESSIVE_ENGINE
void appendFromBufferGeometry(std::vector<Triangle>& out,
                              const fs::BufferGeometry& geom,
                              EntityId object_id,
                              std::uint32_t layer_mask,
                              MaterialSurfaceId material,
                              const Vec3& offset,
                              double thickness_hint_m) {
  const fs::BufferAttribute* pos_attr = geom.positionRaw();
  if (!pos_attr) {
    return;
  }
  const std::size_t vcount = pos_attr->count();
  if (vcount == 0) {
    return;
  }

  if (geom.index) {
    const std::size_t icount = geom.index->count();
    for (std::size_t i = 0; i + 2 < icount; i += 3) {
      const std::uint32_t i0 = readBufferIndex(*geom.index, i + 0);
      const std::uint32_t i1 = readBufferIndex(*geom.index, i + 1);
      const std::uint32_t i2 = readBufferIndex(*geom.index, i + 2);
      if (i0 >= vcount || i1 >= vcount || i2 >= vcount) {
        continue;
      }
      const Vec3 v0 = readBufferPosition(*pos_attr, i0, offset);
      const Vec3 v1 = readBufferPosition(*pos_attr, i1, offset);
      const Vec3 v2 = readBufferPosition(*pos_attr, i2, offset);
      if (triangleDegenerate(v0, v1, v2)) {
        continue;
      }
      appendTriangleWithMeta(out, v0, v1, v2, object_id, layer_mask, material, thickness_hint_m);
    }
  } else {
    for (std::size_t i = 0; i + 2 < vcount; i += 3) {
      const Vec3 v0 = readBufferPosition(*pos_attr, i + 0, offset);
      const Vec3 v1 = readBufferPosition(*pos_attr, i + 1, offset);
      const Vec3 v2 = readBufferPosition(*pos_attr, i + 2, offset);
      if (triangleDegenerate(v0, v1, v2)) {
        continue;
      }
      appendTriangleWithMeta(out, v0, v1, v2, object_id, layer_mask, material, thickness_hint_m);
    }
  }
}

void appendFromGltfModel(std::vector<Triangle>& out,
                         const fs::gltf::Model& model,
                         EntityId object_id,
                         MaterialSurfaceId default_material,
                         const Vec3& offset,
                         bool prefer_tagged_colliders) {
  bool has_tagged = false;
  if (prefer_tagged_colliders) {
    for (const fs::gltf::Primitive& prim : model.prims) {
      if (prim.colliderTag || prim.drivableTag) {
        has_tagged = true;
        break;
      }
    }
  }

  constexpr double kDefaultGltfThickness = 0.20;

  for (const fs::gltf::Primitive& prim : model.prims) {
    const bool is_tagged = prim.colliderTag || prim.drivableTag;
    if (prefer_tagged_colliders && has_tagged && !is_tagged) {
      continue;
    }

    std::uint32_t layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
    if (prim.drivableTag) {
      layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
      if (prim.colliderTag) {
        layer_mask |= CollisionLayer::kSoundOcclusion;
      }
    } else if (prim.colliderTag) {
      layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
    }

    const std::size_t vcount = prim.pos.size() / 3u;
    if (vcount == 0) {
      continue;
    }

    const auto vertex_at = [&](std::uint32_t idx) noexcept -> Vec3 {
      const std::size_t base = static_cast<std::size_t>(idx) * 3u;
      return {
          static_cast<double>(prim.pos[base + 0]) + offset.x,
          static_cast<double>(prim.pos[base + 1]) + offset.y,
          static_cast<double>(prim.pos[base + 2]) + offset.z,
      };
    };

    if (!prim.index.empty()) {
      for (std::size_t i = 0; i + 2 < prim.index.size(); i += 3) {
        const std::uint32_t i0 = prim.index[i + 0];
        const std::uint32_t i1 = prim.index[i + 1];
        const std::uint32_t i2 = prim.index[i + 2];
        if (i0 >= vcount || i1 >= vcount || i2 >= vcount) {
          continue;
        }
        const Vec3 v0 = vertex_at(i0);
        const Vec3 v1 = vertex_at(i1);
        const Vec3 v2 = vertex_at(i2);
        if (triangleDegenerate(v0, v1, v2)) {
          continue;
        }
        appendTriangleWithMeta(out, v0, v1, v2, object_id, layer_mask,
                               default_material, kDefaultGltfThickness);
      }
    } else {
      for (std::size_t i = 0; i + 2 < vcount; i += 3) {
        const Vec3 v0 = vertex_at(static_cast<std::uint32_t>(i + 0));
        const Vec3 v1 = vertex_at(static_cast<std::uint32_t>(i + 1));
        const Vec3 v2 = vertex_at(static_cast<std::uint32_t>(i + 2));
        if (triangleDegenerate(v0, v1, v2)) {
          continue;
        }
        appendTriangleWithMeta(out, v0, v1, v2, object_id, layer_mask,
                               default_material, kDefaultGltfThickness);
      }
    }
  }
}
#endif

}  // namespace shooter::spatial
