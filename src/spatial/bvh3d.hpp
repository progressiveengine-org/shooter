// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/shooter_types.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
namespace fs {
class BufferGeometry;
namespace gltf {
struct Model;
}  // namespace gltf
}  // namespace fs
#endif

namespace shooter::spatial {

struct Triangle {
  Vec3 v0{};
  Vec3 v1{};
  Vec3 v2{};
  EntityId object_id = kInvalidEntityId;
  std::uint32_t layer_mask = CollisionLayer::kWorldStatic;
  MaterialSurfaceId material = MaterialSurfaceId::Generic;
  double thickness_hint_m = 0.15;
};

struct SphereSweepHit {
  bool hit = false;
  double t = 1.0;  // Normalized fraction along displacement [0, 1].
  Vec3 center{};
  Vec3 point{};
  Vec3 normal{0.0, 1.0, 0.0};
  std::uint32_t tri_index = 0;
  EntityId object_id = kInvalidEntityId;
  std::uint32_t layer_mask = CollisionLayer::kNone;
  MaterialSurfaceId material = MaterialSurfaceId::Generic;
};

struct BvhStats {
  std::size_t triangle_count = 0;
  std::size_t node_count = 0;
  std::size_t leaf_count = 0;
  std::size_t max_depth = 0;
};

/**
 * Clean-room 3D binned-SAH BVH designed to graduate upstream into
 * Progressive Engine as `pe_spatial`.
 *
 * Queries are allocation-free (except `raycastAll` / `overlapAabb` output vectors)
 * and thread-safe for concurrent readers once `build()` completes.
 */
class Bvh3D {
 public:
  void clear() noexcept;
  void build(std::vector<Triangle> triangles);

  [[nodiscard]] bool empty() const noexcept { return triangles_.empty(); }
  [[nodiscard]] const BvhStats& stats() const noexcept { return stats_; }
  [[nodiscard]] Aabb3 worldBounds() const noexcept;
  [[nodiscard]] const std::vector<Triangle>& triangles() const noexcept { return triangles_; }

  [[nodiscard]] RayHit raycast(const RayQuery& query) const noexcept;
  void raycastAll(const RayQuery& query, std::vector<RayHit>& out_hits) const;
  [[nodiscard]] bool anyHit(const RayQuery& query) const noexcept;

  /**
   * Sweeps a sphere from `origin` to `origin + delta` against triangles matching `layer_mask`.
   */
  [[nodiscard]] SphereSweepHit sweepSphere(const Vec3& origin,
                                           const Vec3& delta,
                                           double radius,
                                           std::uint32_t layer_mask = CollisionLayer::kAll) const noexcept;

  void overlapAabb(const Aabb3& box,
                   std::uint32_t layer_mask,
                   std::vector<std::uint32_t>& out_tri_indices) const;

 private:
  struct Node {
    Aabb3 bounds{};
    std::uint32_t left_or_first = 0;
    std::uint32_t count = 0;  // >0 => leaf referencing [left_or_first, left_or_first + count).
    std::uint32_t layer_union = CollisionLayer::kNone;
  };

  std::vector<Triangle> triangles_;
  std::vector<std::uint32_t> tri_indices_;
  std::vector<Node> nodes_;
  BvhStats stats_{};

  std::uint32_t buildRecursive(std::uint32_t first, std::uint32_t count, std::size_t depth);
};

/**
 * Utility builders appending axis-aligned box geometry (12 triangles) into a triangle soup.
 */
void appendBoxTriangles(std::vector<Triangle>& out,
                        const Vec3& center,
                        const Vec3& half_extents,
                        EntityId object_id,
                        std::uint32_t layer_mask,
                        MaterialSurfaceId material,
                        double thickness_hint_m = 0.25);

/**
 * Utility builder appending an inclined ramp prism (e.g., parking garage deck ramp).
 */
void appendRampTriangles(std::vector<Triangle>& out,
                         const Vec3& start_center,
                         const Vec3& end_center,
                         double width,
                         double slab_thickness,
                         EntityId object_id,
                         std::uint32_t layer_mask,
                         MaterialSurfaceId material);

#if SH_HAS_PROGRESSIVE_ENGINE
/**
 * Extracts collision triangles directly from a Progressive Engine `fs::BufferGeometry`.
 */
void appendFromBufferGeometry(std::vector<Triangle>& out,
                              const fs::BufferGeometry& geom,
                              EntityId object_id,
                              std::uint32_t layer_mask,
                              MaterialSurfaceId material,
                              const Vec3& offset = {},
                              double thickness_hint_m = 0.20);

/**
 * Extracts collision triangles from a parsed `fs::gltf::Model` (e.g., DriveSim
 * multi-story buildings / Baunatal ZOB parking garage GLB), honoring
 * `Primitive::colliderTag` (`FS_COLLIDER`) and `Primitive::drivableTag` (`FS_DRIVABLE`).
 */
void appendFromGltfModel(std::vector<Triangle>& out,
                         const fs::gltf::Model& model,
                         EntityId object_id,
                         MaterialSurfaceId default_material = MaterialSurfaceId::Concrete,
                         const Vec3& offset = {},
                         bool prefer_tagged_colliders = true);
#endif

}  // namespace shooter::spatial
