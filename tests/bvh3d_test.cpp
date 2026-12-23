// SPDX-License-Identifier: AGPL-3.0-only

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <vector>

#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::spatial;

inline constexpr double kEps = 1e-6;

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,    \
                   #cond);                                                       \
      std::abort();                                                              \
    }                                                                            \
  } while (0)

[[nodiscard]] inline bool approxEqual(double a, double b, double eps = kEps) noexcept {
  return std::abs(a - b) <= eps;
}

[[nodiscard]] inline bool approxVec(const Vec3& a, const Vec3& b, double eps = kEps) noexcept {
  return approxEqual(a.x, b.x, eps) && approxEqual(a.y, b.y, eps) && approxEqual(a.z, b.z, eps);
}

struct RefRayResult {
  bool hit = false;
  double t = 0.0;
  std::uint32_t tri_index = 0;
  std::uint32_t layer_mask = CollisionLayer::kNone;
  MaterialSurfaceId material = MaterialSurfaceId::Generic;
  bool front_face = true;
  Vec3 normal{0.0, 1.0, 0.0};
};

RefRayResult bruteForceRaycast(const std::vector<Triangle>& tris, const RayQuery& q) {
  RefRayResult best{};
  bool has_best = false;
  for (std::uint32_t tri_idx = 0; tri_idx < tris.size(); ++tri_idx) {
    const Triangle& tri = tris[tri_idx];
    if ((tri.layer_mask & q.layer_mask) == 0u) {
      continue;
    }
    const Vec3 e1 = tri.v1 - tri.v0;
    const Vec3 e2 = tri.v2 - tri.v0;
    const Vec3 pvec = cross(q.dir, e2);
    const double det = dot(e1, pvec);
    if (std::abs(det) <= 1e-12) {
      continue;
    }
    const bool front = det > 0.0;
    if (q.backface_cull && !front) {
      continue;
    }
    const double inv_det = 1.0 / det;
    const Vec3 tvec = q.origin - tri.v0;
    const double u = dot(tvec, pvec) * inv_det;
    if (u < -1e-9 || u > 1.0 + 1e-9) {
      continue;
    }
    const Vec3 qvec = cross(tvec, e1);
    const double v = dot(q.dir, qvec) * inv_det;
    if (v < -1e-9 || u + v > 1.0 + 1e-9) {
      continue;
    }
    const double t = dot(e2, qvec) * inv_det;
    if (t < q.t_min || t > q.t_max) {
      continue;
    }
    if (!has_best || t < best.t - 1e-12 ||
        (std::abs(t - best.t) <= 1e-12 && tri_idx < best.tri_index)) {
      has_best = true;
      best.hit = true;
      best.t = t;
      best.tri_index = tri_idx;
      best.layer_mask = tri.layer_mask;
      best.material = tri.material;
      best.front_face = front;
      best.normal = normalized(cross(e1, e2), {0.0, 1.0, 0.0});
    }
  }
  return best;
}

struct RefSweepHit {
  bool hit = false;
  double t = 1.0;
  std::uint32_t tri_index = 0;
  Vec3 normal{0.0, 1.0, 0.0};
  Vec3 point{};
};

bool pointInTri2DProj(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
  const Vec3 n = cross(b - a, c - a);
  int drop = 0;
  if (std::abs(n.y) >= std::abs(n.x) && std::abs(n.y) >= std::abs(n.z)) {
    drop = 1;
  } else if (std::abs(n.z) >= std::abs(n.x) && std::abs(n.z) >= std::abs(n.y)) {
    drop = 2;
  }
  const auto p2 = [&](const Vec3& v) {
    if (drop == 0) return std::array<double, 2>{v.y, v.z};
    if (drop == 1) return std::array<double, 2>{v.x, v.z};
    return std::array<double, 2>{v.x, v.y};
  };
  const auto pa = p2(a);
  const auto pb = p2(b);
  const auto pc = p2(c);
  const auto pp = p2(p);
  const auto sign2 = [](const std::array<double, 2>& u,
                        const std::array<double, 2>& v,
                        const std::array<double, 2>& w) {
    return (v[0] - u[0]) * (w[1] - u[1]) - (v[1] - u[1]) * (w[0] - u[0]);
  };
  const double s1 = sign2(pa, pb, pp);
  const double s2 = sign2(pb, pc, pp);
  const double s3 = sign2(pc, pa, pp);
  const bool has_neg = (s1 < -1e-10) || (s2 < -1e-10) || (s3 < -1e-10);
  const bool has_pos = (s1 > 1e-10) || (s2 > 1e-10) || (s3 > 1e-10);
  return !(has_neg && has_pos);
}

RefSweepHit bruteForceSweepSphere(const std::vector<Triangle>& tris,
                                  const Vec3& origin,
                                  const Vec3& delta,
                                  double radius,
                                  std::uint32_t layer_mask) {
  RefSweepHit best{};
  bool has_best = false;
  const auto eval_tri = [&](std::uint32_t idx, const Triangle& tri, double& out_t, Vec3& out_n, Vec3& out_pt) -> bool {
    const Vec3 e1 = tri.v1 - tri.v0;
    const Vec3 e2 = tri.v2 - tri.v0;
    const Vec3 n = normalized(cross(e1, e2), {0.0, 1.0, 0.0});
    const double d_plane = dot(n, tri.v0);
    const double denom = dot(n, delta);
    if (std::abs(denom) <= 1e-12) return false;
    for (double side : {1.0, -1.0}) {
      const double t = (d_plane + side * radius - dot(n, origin)) / denom;
      if (t < -1e-9 || t > 1.0 + 1e-9) continue;
      const double tc = std::clamp(t, 0.0, 1.0);
      const Vec3 c = origin + delta * tc;
      const double sd = dot(n, c) - d_plane;
      const Vec3 proj = c - n * sd;
      if (pointInTri2DProj(proj, tri.v0, tri.v1, tri.v2)) {
        const Vec3 cn = (sd >= 0.0) ? n : -n;
        if (dot(delta, cn) >= 0.0 && tc > 1e-9) continue;
        out_t = tc;
        out_n = cn;
        out_pt = proj;
        (void)idx;
        return true;
      }
    }
    return false;
  };
  for (std::uint32_t idx = 0; idx < tris.size(); ++idx) {
    const Triangle& tri = tris[idx];
    if ((tri.layer_mask & layer_mask) == 0u) continue;
    double t = 0.0;
    Vec3 n{0.0, 1.0, 0.0};
    Vec3 pt{};
    if (eval_tri(idx, tri, t, n, pt)) {
      if (!has_best || t < best.t) {
        has_best = true;
        best.hit = true;
        best.t = t;
        best.tri_index = idx;
        best.normal = n;
        best.point = pt;
      }
    }
  }
  return best;
}

std::vector<Triangle> buildParkingGarageArena() {
  std::vector<Triangle> tris;
  tris.reserve(2000);

  // Ground concrete slab (y in [-0.3, 0.0])
  appendBoxTriangles(tris, {0.0, -0.15, 0.0}, {24.0, 0.15, 18.0},
                     1001, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                     MaterialSurfaceId::Concrete, 0.30);

  // 3-story parking garage upper decks at y = 3.2 and y = 6.4
  for (int story = 1; story <= 2; ++story) {
    const double deck_y = 3.2 * static_cast<double>(story);
    // Main upper deck split into panels around ramp cutouts
    appendBoxTriangles(tris, {-10.0, deck_y + 0.15, 0.0}, {14.0, 0.15, 18.0},
                        1001 + story * 10,
                        CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion |
                            CollisionLayer::kDrivable,
                        MaterialSurfaceId::Concrete, 0.30);
    appendBoxTriangles(tris, {12.0, deck_y + 0.15, 0.0}, {6.0, 0.15, 18.0},
                        1001 + story * 10 + 1,
                        CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion |
                            CollisionLayer::kDrivable,
                        MaterialSurfaceId::Concrete, 0.30);
    // Outer parapet walls
    appendBoxTriangles(tris, {0.0, deck_y + 0.65, -17.8}, {23.8, 0.5, 0.20},
                        1010 + story, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                        MaterialSurfaceId::Concrete, 0.20);
    appendBoxTriangles(tris, {0.0, deck_y + 0.65, 17.8}, {23.8, 0.5, 0.20},
                        1011 + story, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                        MaterialSurfaceId::Concrete, 0.20);
  }

  // Inclined ramps connecting ground -> deck 1 and deck 1 -> deck 2
  appendRampTriangles(tris,
                      {2.0, 0.0, -12.0},
                      {2.0, 3.2, -2.0},
                      5.0, 0.30,
                      2001,
                      CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion |
                          CollisionLayer::kDrivable,
                      MaterialSurfaceId::Concrete);
  appendRampTriangles(tris,
                      {20.0, 3.5, 10.0},
                      {20.0, 6.7, 0.0},
                      5.0, 0.30,
                      2002,
                      CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion |
                          CollisionLayer::kDrivable,
                      MaterialSurfaceId::Concrete);

  // Concrete structural columns (grid across 3 stories)
  EntityId obj = 3000;
  for (int gx = -3; gx <= 3; ++gx) {
    for (int gz = -2; gz <= 2; ++gz) {
      const double cx = static_cast<double>(gx) * 6.5;
      const double cz = static_cast<double>(gz) * 7.0;
      appendBoxTriangles(tris, {cx, 3.2, cz}, {0.25, 3.2, 0.25},
                         obj++, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                         MaterialSurfaceId::Concrete, 0.50);
    }
  }

  // Wooden penetrable cover walls inside the garage
  for (int i = 0; i < 16; ++i) {
    const double x = -14.0 + static_cast<double>(i) * 1.9;
    const double z = (i % 2 == 0) ? -5.5 : 5.5;
    appendBoxTriangles(tris, {x, 1.1, z}, {0.45, 1.1, 0.08},
                        4000 + i,
                        CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                            CollisionLayer::kSoundOcclusion,
                        MaterialSurfaceId::WoodTimber, 0.08);
  }

  // Thin steel plates (3 mm thick) to verify raycast and no-tunneling sweep
  for (int i = 0; i < 6; ++i) {
    appendBoxTriangles(tris, {-8.0 + static_cast<double>(i) * 3.0, 1.5, 10.0},
                       {0.6, 0.6, 0.003},  // horizontal? no: thin in Z
                       5000 + i,
                       CollisionLayer::kWorldStatic,
                       MaterialSurfaceId::SteelRha, 0.003);
  }

  // Additional barrier blocks and stairs/curbs to reach > 1,200 triangles
  for (int i = 0; i < 30; ++i) {
    const double bx = -18.0 + static_cast<double>(i % 10) * 3.8;
    const double by = 0.35 + static_cast<double>(i / 10) * 3.2;
    const double bz = 13.5;
    appendBoxTriangles(tris, {bx, by, bz}, {1.2, 0.35, 0.45},
                       6000 + i, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                       MaterialSurfaceId::Concrete, 0.45);
  }

  return tris;
}

void testEmptyAndBasicQueries() {
  Bvh3D bvh;
  CHECK(bvh.empty());
  CHECK(bvh.stats().triangle_count == 0);
  CHECK(bvh.stats().node_count == 0);

  RayQuery q;
  q.origin = {0.0, 0.0, 0.0};
  q.dir = {0.0, 0.0, -1.0};
  const RayHit miss = bvh.raycast(q);
  CHECK(!miss.hit);
  CHECK(!bvh.anyHit(q));
  std::vector<RayHit> all;
  bvh.raycastAll(q, all);
  CHECK(all.empty());

  std::vector<std::uint32_t> overlaps;
  Aabb3 box;
  box.min = {-1.0, -1.0, -1.0};
  box.max = {1.0, 1.0, 1.0};
  bvh.overlapAabb(box, CollisionLayer::kAll, overlaps);
  CHECK(overlaps.empty());

  const SphereSweepHit sw = bvh.sweepSphere({0.0, 0.0, 0.0}, {0.0, -5.0, 0.0}, 0.3);
  CHECK(!sw.hit);

  // Single axis-aligned box checks outward CCW faces and normals
  std::vector<Triangle> box_tris;
  appendBoxTriangles(box_tris, {0.0, 1.0, 0.0}, {2.0, 1.0, 3.0},
                     42, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                     MaterialSurfaceId::Concrete, 0.25);
  CHECK(box_tris.size() == 12);
  bvh.build(box_tris);
  CHECK(!bvh.empty());
  CHECK(bvh.stats().triangle_count == 12);
  CHECK(approxEqual(bvh.worldBounds().min.x, -2.0));
  CHECK(approxEqual(bvh.worldBounds().max.x, 2.0));
  CHECK(approxEqual(bvh.worldBounds().min.y, 0.0));
  CHECK(approxEqual(bvh.worldBounds().max.y, 2.0));
  CHECK(approxEqual(bvh.worldBounds().min.z, -3.0));
  CHECK(approxEqual(bvh.worldBounds().max.z, 3.0));

  // Hit +X face from outside
  const RayHit hx = bvh.raycast({{10.0, 1.0, 0.0}, {-1.0, 0.0, 0.0}, 0.0, 100.0,
                                 CollisionLayer::kAll, false});
  CHECK(hx.hit);
  CHECK(approxEqual(hx.t, 8.0));
  CHECK(approxVec(hx.point, {2.0, 1.0, 0.0}));
  CHECK(approxVec(hx.normal, {1.0, 0.0, 0.0}));
  CHECK(hx.front_face);
  CHECK(hx.object_id == 42);
  CHECK(hx.material == MaterialSurfaceId::Concrete);

  // Backface culling test: ray from inside box toward -Y goes out through -Y face (backface)
  const RayHit inside_cull = bvh.raycast({{0.0, 1.0, 0.0}, {0.0, -1.0, 0.0}, 0.0, 100.0,
                                          CollisionLayer::kAll, true});
  // With backface_cull=true, all faces are outward, so ray from inside misses!
  CHECK(!inside_cull.hit);

  const RayHit inside_nocull = bvh.raycast({{0.0, 1.0, 0.0}, {0.0, -1.0, 0.0}, 0.0, 100.0,
                                            CollisionLayer::kAll, false});
  CHECK(inside_nocull.hit);
  CHECK(approxEqual(inside_nocull.t, 1.0));
  CHECK(approxVec(inside_nocull.normal, {0.0, -1.0, 0.0}));
  CHECK(!inside_nocull.front_face);

  // Layer skip test
  const RayHit layer_miss = bvh.raycast({{10.0, 1.0, 0.0}, {-1.0, 0.0, 0.0}, 0.0, 100.0,
                                         CollisionLayer::kHitbox, false});
  CHECK(!layer_miss.hit);
}

void testParkingGarageRaycastAndBruteForce() {
  const std::vector<Triangle> arena_tris = buildParkingGarageArena();
  std::printf("[arena] triangles=%zu\n", arena_tris.size());
  CHECK(arena_tris.size() >= 1000u);

  Bvh3D bvh;
  bvh.build(arena_tris);
  const BvhStats st = bvh.stats();
  std::printf("[arena] bvh nodes=%zu leaves=%zu max_depth=%zu\n",
              st.node_count, st.leaf_count, st.max_depth);
  CHECK(st.triangle_count == arena_tris.size());
  CHECK(st.node_count >= st.leaf_count * 2 - 1);
  CHECK(st.max_depth <= 64u);

  std::mt19937_64 rng(0x5EED1234ULL);
  std::uniform_real_distribution<double> u_angle(0.0, 6.283185307179586);
  std::uniform_real_distribution<double> u_z(-1.0, 1.0);
  std::uniform_real_distribution<double> u_pos_x(-22.0, 22.0);
  std::uniform_real_distribution<double> u_pos_y(0.1, 8.0);
  std::uniform_real_distribution<double> u_pos_z(-16.0, 16.0);

  int total_hits = 0;
  for (int i = 0; i < 200; ++i) {
    const double az = u_angle(rng);
    const double z = u_z(rng);
    const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
    const Vec3 dir = {r * std::cos(az), z, r * std::sin(az)};

    RayQuery q;
    q.origin = {u_pos_x(rng), u_pos_y(rng), u_pos_z(rng)};
    q.dir = dir;
    q.t_min = 0.0;
    q.t_max = 120.0;
    q.layer_mask = (i % 5 == 0)
                       ? CollisionLayer::kPenetrableCover
                       : ((i % 5 == 1) ? CollisionLayer::kDrivable
                                       : CollisionLayer::kWorldStatic);
    q.backface_cull = (i % 7 == 0);

    const RayHit got = bvh.raycast(q);
    const RefRayResult ref = bruteForceRaycast(arena_tris, q);

    CHECK(got.hit == ref.hit);
    if (got.hit) {
      ++total_hits;
      CHECK(approxEqual(got.t, ref.t, 1e-7));
      CHECK(got.tri_index == ref.tri_index);
      CHECK(got.layer_mask == ref.layer_mask);
      CHECK(got.material == ref.material);
      CHECK(got.front_face == ref.front_face);
      CHECK(approxVec(got.point, q.origin + q.dir * got.t, 1e-6));
      CHECK(approxVec(got.normal, ref.normal, 1e-6));
    }
  }
  std::printf("[arena] raycast vs brute-force: 200 rays verified, %d hits\n", total_hits);
  CHECK(total_hits > 50);
}

void testRaycastAllAndAnyHit() {
  // Isolated multi-layer corridor:
  //   x = 4: wooden penetrable cover wall (kWorldStatic | kPenetrableCover)
  //   x = 8: concrete wall (kWorldStatic | kSoundOcclusion)
  //   x = 12: drivable steel deck panel (kWorldStatic | kDrivable)
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, {4.0, 1.0, 0.0}, {0.1, 1.0, 5.0},
                     10, CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover,
                     MaterialSurfaceId::WoodTimber, 0.2);
  appendBoxTriangles(tris, {8.0, 1.0, 0.0}, {0.2, 1.0, 5.0},
                     20, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                     MaterialSurfaceId::Concrete, 0.4);
  appendBoxTriangles(tris, {12.0, 1.0, 0.0}, {0.15, 1.0, 5.0},
                     30, CollisionLayer::kWorldStatic | CollisionLayer::kDrivable,
                     MaterialSurfaceId::SteelRha, 0.3);

  Bvh3D bvh;
  bvh.build(tris);

  RayQuery q;
  q.origin = {0.0, 1.13, 0.27};
  q.dir = {1.0, 0.0, 0.0};
  q.t_min = 0.0;
  q.t_max = 50.0;
  q.layer_mask = CollisionLayer::kAll;

  // raycast returns the closest surface: x = 3.9 (wood front face)
  const RayHit first = bvh.raycast(q);
  CHECK(first.hit);
  CHECK(approxEqual(first.t, 3.9, 1e-6));
  CHECK(first.object_id == 10);
  CHECK(first.material == MaterialSurfaceId::WoodTimber);

  // raycastAll returns all 6 face crossings sorted ascending by t
  std::vector<RayHit> hits;
  bvh.raycastAll(q, hits);
  CHECK(hits.size() == 6u);
  for (std::size_t i = 1; i < hits.size(); ++i) {
    CHECK(hits[i - 1].t <= hits[i].t);
  }
  // Expected face distances: 3.9, 4.1, 7.8, 8.2, 11.85, 12.15
  CHECK(approxEqual(hits[0].t, 3.9, 1e-6));
  CHECK(approxEqual(hits[1].t, 4.1, 1e-6));
  CHECK(approxEqual(hits[2].t, 7.8, 1e-6));
  CHECK(approxEqual(hits[3].t, 8.2, 1e-6));
  CHECK(approxEqual(hits[4].t, 11.85, 1e-6));
  CHECK(approxEqual(hits[5].t, 12.15, 1e-6));

  // Filter by kPenetrableCover: only wood wall faces
  q.layer_mask = CollisionLayer::kPenetrableCover;
  bvh.raycastAll(q, hits);
  CHECK(hits.size() == 2u);
  CHECK(hits[0].object_id == 10);
  CHECK(hits[1].object_id == 10);

  // anyHit LOS through concrete column
  std::vector<Triangle> los_tris;
  appendBoxTriangles(los_tris, {5.0, 1.0, 0.0}, {0.4, 2.0, 0.4},
                     77, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                     MaterialSurfaceId::Concrete, 0.8);
  Bvh3D los_bvh;
  los_bvh.build(los_tris);

  RayQuery los_blocked;
  los_blocked.origin = {0.0, 1.0, 0.0};
  los_blocked.dir = {1.0, 0.0, 0.0};
  los_blocked.t_min = 0.0;
  los_blocked.t_max = 20.0;
  los_blocked.layer_mask = CollisionLayer::kWorldStatic;
  CHECK(los_bvh.anyHit(los_blocked));

  RayQuery los_clear;
  los_clear.origin = {0.0, 1.0, 2.0};
  los_clear.dir = {1.0, 0.0, 0.0};
  los_clear.t_min = 0.0;
  los_clear.t_max = 20.0;
  los_clear.layer_mask = CollisionLayer::kWorldStatic;
  CHECK(!los_bvh.anyHit(los_clear));

  // Layer filter ignores column when querying non-matching layer
  RayQuery los_ignore_layer = los_blocked;
  los_ignore_layer.layer_mask = CollisionLayer::kPenetrableCover;
  CHECK(!los_bvh.anyHit(los_ignore_layer));

  // Short t_max stops before column (at x = 5 - 0.4 = 4.6)
  RayQuery los_too_short = los_blocked;
  los_too_short.t_max = 4.0;
  CHECK(!los_bvh.anyHit(los_too_short));
}

void testSweepSphere() {
  // 1. Flat floor + vertical wall + inclined ramp + thin plate
  std::vector<Triangle> tris;
  // Floor at y = 0.0 (top surface)
  appendBoxTriangles(tris, {0.0, -0.5, 0.0}, {50.0, 0.5, 50.0},
                     1, CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  // Vertical wall at x = 5.0 (front face x = 4.5)
  appendBoxTriangles(tris, {5.0, 3.0, 0.0}, {0.5, 3.0, 10.0},
                     2, CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  // Inclined ramp from (0, 0, -10) to (0, 3, -5), width 4, thickness 0.3
  appendRampTriangles(tris, {0.0, 0.0, -10.0}, {0.0, 3.0, -5.0},
                      4.0, 0.3, 3, CollisionLayer::kDrivable, MaterialSurfaceId::SoilAsphalt);
  // Thin steel plate at z = 8.0 (thickness 0.002 m = 2 mm)
  appendBoxTriangles(tris, {0.0, 2.0, 8.0}, {4.0, 4.0, 0.001},
                     4, CollisionLayer::kWorldStatic, MaterialSurfaceId::SteelRha, 0.002);

  Bvh3D bvh;
  bvh.build(tris);

  // 1a. Head-on drop to flat floor: sphere radius 0.25, origin y = 2.0, delta = (0, -4.0, 0)
  const double r = 0.25;
  const SphereSweepHit floor_hit = bvh.sweepSphere(
      {0.0, 2.0, 0.0}, {0.0, -4.0, 0.0}, r, CollisionLayer::kWorldStatic);
  CHECK(floor_hit.hit);
  // Distance to contact = 2.0 - 0.25 = 1.75 over |delta| = 4.0 => t = 0.4375
  CHECK(approxEqual(floor_hit.t, 1.75 / 4.0, 1e-6));
  CHECK(approxVec(floor_hit.center, {0.0, r, 0.0}, 1e-6));
  CHECK(approxVec(floor_hit.point, {floor_hit.center.x, 0.0, floor_hit.center.z}, 1e-5));
  CHECK(approxVec(floor_hit.normal, {0.0, 1.0, 0.0}, 1e-5));
  CHECK(floor_hit.material == MaterialSurfaceId::Concrete);
  CHECK(floor_hit.object_id == 1);

  // 1b. Head-on horizontal strike on vertical wall at x = 4.5
  const SphereSweepHit wall_hit = bvh.sweepSphere(
      {0.0, 2.0, 0.0}, {10.0, 0.0, 0.0}, r, CollisionLayer::kWorldStatic);
  CHECK(wall_hit.hit);
  const double expected_wall_x = 4.5 - r;
  CHECK(approxEqual(wall_hit.t, expected_wall_x / 10.0, 1e-6));
  CHECK(approxVec(wall_hit.center, {expected_wall_x, 2.0, 0.0}, 1e-6));
  CHECK(approxVec(wall_hit.normal, {-1.0, 0.0, 0.0}, 1e-5));
  CHECK(wall_hit.object_id == 2);

  // 1c. High-speed sweep against 2 mm steel plate (must not tunnel)
  const SphereSweepHit plate_hit = bvh.sweepSphere(
      {0.0, 2.0, 0.0}, {0.0, 0.0, 50.0}, 0.12, CollisionLayer::kWorldStatic);
  CHECK(plate_hit.hit);
  const double expected_z = 8.0 - 0.001 - 0.12;
  CHECK(approxEqual(plate_hit.t, expected_z / 50.0, 1e-6));
  CHECK(approxVec(plate_hit.normal, {0.0, 0.0, -1.0}, 1e-5));
  CHECK(plate_hit.object_id == 4);

  // 1d. Inclined ramp strike (drop from above midpoint of ramp)
  // Ramp from (0, 0, -10) to (0, 3, -5): horizontal span 5 m, rise 3 m, len = sqrt(34)
  // Top surface midpoint: (0, 1.5, -7.5)
  const Vec3 ramp_dir = normalized({0.0, 3.0, 5.0});
  const Vec3 ramp_normal_expected = normalized({0.0, 5.0, -3.0});
  CHECK(std::abs(dot(ramp_dir, ramp_normal_expected)) < 1e-6);
  const Vec3 drop_origin = Vec3{0.0, 1.5, -7.5} + ramp_normal_expected * 2.0;
  const Vec3 drop_delta = (-ramp_normal_expected) * 6.0;
  const SphereSweepHit ramp_hit = bvh.sweepSphere(
      drop_origin, drop_delta, 0.3, CollisionLayer::kDrivable);
  CHECK(ramp_hit.hit);
  CHECK(approxEqual(ramp_hit.t, (2.0 - 0.3) / 6.0, 1e-4));
  CHECK(approxVec(ramp_hit.normal, ramp_normal_expected, 1e-4));
  CHECK(ramp_hit.object_id == 3);
  CHECK(ramp_hit.material == MaterialSurfaceId::SoilAsphalt);
  CHECK(approxEqual(length(ramp_hit.normal), 1.0, 1e-6));

  // 1e. Grazing / angled sweep toward floor/wall/ramp and compare with reference
  std::mt19937_64 rng(0xABCDEF12345ULL);
  std::uniform_real_distribution<double> u_x(-6.0, 3.0);
  std::uniform_real_distribution<double> u_y(0.5, 4.0);
  std::uniform_real_distribution<double> u_z(-4.0, 5.0);
  std::uniform_real_distribution<double> u_dir(-1.0, 1.0);
  int sweep_hits = 0;
  for (int i = 0; i < 60; ++i) {
    const Vec3 o = {u_x(rng), u_y(rng), u_z(rng)};
    const Vec3 d = {u_dir(rng) * 3.0, -3.0 - std::abs(u_dir(rng)) * 2.0, u_dir(rng) * 3.0};
    const SphereSweepHit got = bvh.sweepSphere(o, d, 0.2, CollisionLayer::kAll);
    const RefSweepHit ref = bruteForceSweepSphere(tris, o, d, 0.2, CollisionLayer::kAll);
    CHECK(got.hit == ref.hit);
    if (got.hit) {
      ++sweep_hits;
      CHECK(approxEqual(got.t, ref.t, 1e-4));
      CHECK(approxEqual(length(got.normal), 1.0, 1e-6));
      // Normal must point toward sphere center (non-penetration: dot(center - point, normal) >= 0)
      CHECK(dot(got.center - got.point, got.normal) >= -1e-5);
      CHECK(approxVec(got.center, o + d * got.t, 1e-5));
    }
  }
  CHECK(sweep_hits > 20);

  // 1f. Already-touching sphere at exact radius above floor
  const SphereSweepHit touch_down = bvh.sweepSphere(
      {0.0, r, 0.0}, {0.0, -1.0, 0.0}, r, CollisionLayer::kWorldStatic);
  CHECK(touch_down.hit);
  CHECK(approxEqual(touch_down.t, 0.0, 1e-6));
  CHECK(approxVec(touch_down.normal, {0.0, 1.0, 0.0}, 1e-5));

  const SphereSweepHit touch_up = bvh.sweepSphere(
      {0.0, r, 0.0}, {0.0, 1.0, 0.0}, r, CollisionLayer::kWorldStatic);
  CHECK(!touch_up.hit);

  std::printf("[sweep] floor/wall/plate/ramp + %d random sweeps verified\n", sweep_hits);
}

void testOverlapAabb() {
  const std::vector<Triangle> arena_tris = buildParkingGarageArena();
  Bvh3D bvh;
  bvh.build(arena_tris);

  Aabb3 query_box;
  query_box.min = {-8.0, 0.0, -6.5};
  query_box.max = {-4.0, 2.5, -4.5};

  std::vector<std::uint32_t> got;
  bvh.overlapAabb(query_box, CollisionLayer::kAll, got);

  std::vector<std::uint32_t> expected;
  for (std::uint32_t i = 0; i < arena_tris.size(); ++i) {
    const Triangle& t = arena_tris[i];
    Aabb3 tb;
    tb.expand(t.v0);
    tb.expand(t.v1);
    tb.expand(t.v2);
    if (tb.overlaps(query_box)) {
      expected.push_back(i);
    }
  }
  std::sort(expected.begin(), expected.end());
  CHECK(got == expected);
  CHECK(!got.empty());

  // Filter by peneteable cover layer only
  std::vector<std::uint32_t> cover_got;
  bvh.overlapAabb(query_box, CollisionLayer::kPenetrableCover, cover_got);
  std::vector<std::uint32_t> cover_expected;
  for (std::uint32_t idx : expected) {
    if ((arena_tris[idx].layer_mask & CollisionLayer::kPenetrableCover) != 0u) {
      cover_expected.push_back(idx);
    }
  }
  CHECK(cover_got == cover_expected);
  CHECK(!cover_got.empty());
  CHECK(cover_got.size() < got.size());

  // Non-overlapping box returns nothing
  std::vector<std::uint32_t> empty_got;
  Aabb3 far_box;
  far_box.min = {500.0, 500.0, 500.0};
  far_box.max = {510.0, 510.0, 510.0};
  bvh.overlapAabb(far_box, CollisionLayer::kAll, empty_got);
  CHECK(empty_got.empty());
  std::printf("[overlap] matched %zu all / %zu cover triangles\n", got.size(), cover_got.size());
}

#if SH_HAS_PROGRESSIVE_ENGINE
void testProgressiveEngineAdapters() {
  // 1. appendFromBufferGeometry using fs::boxGeometry
  auto geom = fs::boxGeometry(2.0, 4.0, 6.0, 2, 2, 2);
  CHECK(geom != nullptr);
  std::vector<Triangle> out;
  appendFromBufferGeometry(out, *geom, 901, CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion,
                           MaterialSurfaceId::Concrete, {3.0, 1.0, -2.0}, 0.15);
  CHECK(!out.empty());
  Bvh3D geom_bvh;
  geom_bvh.build(out);
  const Aabb3 wb = geom_bvh.worldBounds();
  CHECK(approxEqual(wb.min.x, 2.0, 1e-5));
  CHECK(approxEqual(wb.max.x, 4.0, 1e-5));
  CHECK(approxEqual(wb.min.y, -1.0, 1e-5));
  CHECK(approxEqual(wb.max.y, 3.0, 1e-5));
  CHECK(approxEqual(wb.min.z, -5.0, 1e-5));
  CHECK(approxEqual(wb.max.z, 1.0, 1e-5));

  const RayHit h = geom_bvh.raycast({{10.0, 1.0, -2.0}, {-1.0, 0.0, 0.0}, 0.0, 50.0,
                                     CollisionLayer::kAll, false});
  CHECK(h.hit);
  CHECK(approxEqual(h.t, 6.0, 1e-5));
  CHECK(approxVec(h.normal, {1.0, 0.0, 0.0}, 1e-5));
  CHECK(h.object_id == 901);
  CHECK(h.material == MaterialSurfaceId::Concrete);

  // Degenerate triangle skipping check
  auto flat_geom = fs::make<fs::BufferGeometry>();
  fs::AttrPtr pos = fs::attr(std::vector<float>{
      0.0f, 0.0f, 0.0f,
      1.0f, 0.0f, 0.0f,
      2.0f, 0.0f, 0.0f,
      0.0f, 0.0f, 0.0f,
      0.0f, 1.0f, 0.0f,
      0.0f, 0.0f, 1.0f,
  }, 3);
  flat_geom->setAttribute("position", pos);
  std::vector<Triangle> flat_out;
  appendFromBufferGeometry(flat_out, *flat_geom, 902, CollisionLayer::kWorldStatic,
                           MaterialSurfaceId::Generic);
  CHECK(flat_out.size() == 1u);

  // 2. appendFromGltfModel with synthetic fs::gltf::Model
  fs::gltf::Model model;
  {
    fs::gltf::Primitive visual;
    visual.pos = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    visual.index = {0, 1, 2};
    visual.nodeName = "visual_detail";
    model.prims.push_back(visual);
  }
  {
    fs::gltf::Primitive collider;
    collider.pos = {0.0f, 0.0f, 5.0f, 2.0f, 0.0f, 5.0f, 0.0f, 2.0f, 5.0f};
    collider.index = {0, 1, 2};
    collider.colliderTag = true;
    collider.nodeName = "FS_COLLIDER_wall";
    model.prims.push_back(collider);
  }
  {
    fs::gltf::Primitive drivable;
    // Non-indexed triangle
    drivable.pos = {0.0f, 0.0f, 10.0f, 4.0f, 0.0f, 10.0f, 4.0f, 0.0f, 14.0f};
    drivable.drivableTag = true;
    drivable.nodeName = "FS_DRIVABLE_ramp";
    model.prims.push_back(drivable);
  }

  std::vector<Triangle> tagged_out;
  appendFromGltfModel(tagged_out, model, 950, MaterialSurfaceId::Concrete, {1.0, 0.0, 0.0}, true);
  CHECK(tagged_out.size() == 2u);
  CHECK(tagged_out[0].layer_mask == (CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion));
  CHECK(tagged_out[1].layer_mask == (CollisionLayer::kWorldStatic | CollisionLayer::kDrivable));
  CHECK(tagged_out[0].material == MaterialSurfaceId::Concrete);
  CHECK(tagged_out[0].object_id == 950);
  // Offset applied
  CHECK(approxEqual(tagged_out[0].v0.x, 1.0, 1e-6));

  // When prefer_tagged_colliders == false, all 3 primitives are ingested
  std::vector<Triangle> all_out;
  appendFromGltfModel(all_out, model, 950, MaterialSurfaceId::Concrete, {0.0, 0.0, 0.0}, false);
  CHECK(all_out.size() == 3u);
  CHECK(all_out[0].layer_mask == (CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion));

  // Model without tags falls back to all primitives as static + sound occlusion
  fs::gltf::Model untagged;
  fs::gltf::Primitive p;
  p.pos = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  p.index = {0, 1, 2};
  untagged.prims.push_back(p);
  std::vector<Triangle> untagged_out;
  appendFromGltfModel(untagged_out, untagged, 960, MaterialSurfaceId::Concrete, {0.0, 0.0, 0.0}, true);
  CHECK(untagged_out.size() == 1u);
  CHECK(untagged_out[0].layer_mask == (CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion));

  std::printf("[engine] BufferGeometry (%zu tris) and gltf tagged-collider selection verified\n", out.size());
}
#endif

void testBenchmark() {
  const std::vector<Triangle> arena_tris = buildParkingGarageArena();
  Bvh3D bvh;
  bvh.build(arena_tris);

  std::mt19937_64 rng(0xC0FFEE99ULL);
  std::uniform_real_distribution<double> u_pos_x(-20.0, 20.0);
  std::uniform_real_distribution<double> u_pos_y(0.5, 7.5);
  std::uniform_real_distribution<double> u_pos_z(-15.0, 15.0);
  std::uniform_real_distribution<double> u_angle(0.0, 6.283185307179586);
  std::uniform_real_distribution<double> u_z(-1.0, 1.0);

  constexpr int kRays = 10000;
  std::vector<RayQuery> queries(kRays);
  for (int i = 0; i < kRays; ++i) {
    const double az = u_angle(rng);
    const double z = u_z(rng);
    const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
    queries[i].origin = {u_pos_x(rng), u_pos_y(rng), u_pos_z(rng)};
    queries[i].dir = {r * std::cos(az), z, r * std::sin(az)};
    queries[i].t_min = 0.0;
    queries[i].t_max = 80.0;
    queries[i].layer_mask = CollisionLayer::kWorldStatic;
  }

  const clock_t start = std::clock();
  std::uint64_t checksum = 0;
  for (int i = 0; i < kRays; ++i) {
    const RayHit h = bvh.raycast(queries[i]);
    if (h.hit) {
      checksum += h.tri_index + 1u;
    }
  }
  const double elapsed_ms =
      (static_cast<double>(std::clock() - start) * 1000.0) /
      static_cast<double>(CLOCKS_PER_SEC);
  const double rays_per_sec =
      static_cast<double>(kRays) / std::max(elapsed_ms * 1e-3, 1e-9);
  std::printf("[bench] %d rays in %.3f ms (%.0f rays/s, checksum=%llu)\n",
              kRays, elapsed_ms, rays_per_sec,
              static_cast<unsigned long long>(checksum));
  CHECK(elapsed_ms < 5000.0);
  CHECK(checksum > 0u);
}

}  // namespace

int main() {
  testEmptyAndBasicQueries();
  testParkingGarageRaycastAndBruteForce();
  testRaycastAllAndAnyHit();
  testSweepSphere();
  testOverlapAabb();
#if SH_HAS_PROGRESSIVE_ENGINE
  testProgressiveEngineAdapters();
#endif
  testBenchmark();
  std::printf("All bvh3d tests passed.\n");
  return 0;
}
