// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

namespace shooter {

#if SH_HAS_PROGRESSIVE_ENGINE
namespace net {
class AuthoritativeCellWorld;
class PredictedClient;
}  // namespace net

using ScenePtr = std::shared_ptr<fs::Scene>;
using CameraPtr = std::shared_ptr<fs::Camera>;
using GroupPtr = std::shared_ptr<fs::Group>;
using MeshPtr = std::shared_ptr<fs::Mesh>;
using LineSegmentsPtr = std::shared_ptr<fs::LineSegments>;
#endif

/**
 * Platform-independent metadata describing the multi-story shooting range arena
 * shared by the physics BVH and the 3D Progressive Engine scene graph.
 */
struct ArenaGeometrySpec {
  double arena_half_extent_m = 25.0;
  double upper_deck_y_m = 4.0;
  double ramp_width_m = 4.0;
  double range_lane_max_z_m = -52.5;
  std::size_t cover_column_count = 6;
  std::size_t bvh_triangle_count = 0;
  std::size_t pe_static_mesh_count = 0;
  bool glb_loaded = false;
  std::size_t glb_triangle_count = 0;
  Vec3 player_spawn_pos{0.0, 0.0, 18.0};
  Vec3 bot_patrol_20m_a{0.0, 0.0, -2.0};
  Vec3 bot_patrol_20m_b{2.4, 0.0, -2.0};
  Vec3 bot_patrol_40m_a{-1.8, 0.0, -22.0};
  Vec3 bot_patrol_40m_b{1.8, 0.0, -22.0};
  Vec3 bot_patrol_65m_a{-1.6, 0.0, -47.0};
  Vec3 bot_patrol_65m_b{1.6, 0.0, -47.0};
};

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Live Progressive Engine 3D scene graph bound to `AuthoritativeCellWorld` and
 * `PredictedClient` for rendering the shooting range, patrol bots, grenades,
 * ballistic tracers, and optional live/rewound hitbox wireframes.
 */
struct ShooterPeScene {
  ScenePtr scene;
  CameraPtr camera;
  GroupPtr dynamic_group;
  LineSegmentsPtr tracer_lines;
  LineSegmentsPtr hitbox_lines;
  std::vector<MeshPtr> target_meshes;
  std::vector<MeshPtr> grenade_meshes;

  /// Shared geometries for dynamic target and grenade meshes.
  fs::GeometryPtr target_geometry;
  fs::GeometryPtr grenade_geometry;

  /// Short-lived rolling tracer segments for smooth visual trails.
  struct RecentTracer {
    Vec3 start{};
    Vec3 end{};
    double remaining_s = 0.0;
  };
  std::vector<RecentTracer> recent_tracers_;
  std::uint32_t last_synced_tick_ = 0xFFFFFFFFu;

  /**
   * Synchronizes remote character targets (alive/damaged/dead color coding),
   * active grenade meshes, rolling tracer `LineSegments`, optional debug hitbox
   * wire-segments (live server capsules plus rewound lag-comp ghost capsules),
   * and camera eye position, yaw/pitch orientation, and ADS FOV.
   */
  void syncFromWorld(const net::AuthoritativeCellWorld& world,
                     const net::PredictedClient& client,
                     bool show_debug_hitboxes,
                     double rewind_preview_s);
};

/**
 * Builds the multi-story shooting range arena into both `out_bvh` and
 * (when `out_scene != nullptr`) matching `fs::Mesh` nodes in `out_scene->scene`.
 * If `optional_glb_path` is non-empty and readable, parses the GLB via
 * `fs::gltf::parseGlb`, adds its `buildObject` group to the scene, and extracts
 * its collision triangles into the same BVH.
 */
[[nodiscard]] ArenaGeometrySpec buildMultiStoryRangeArena(
    spatial::Bvh3D& out_bvh,
    ShooterPeScene* out_scene = nullptr,
    const std::string& optional_glb_path = "");

#else

/**
 * Builds the multi-story shooting range arena collision BVH without a graphics layer.
 */
[[nodiscard]] ArenaGeometrySpec buildMultiStoryRangeArena(
    spatial::Bvh3D& out_bvh,
    void* out_scene = nullptr,
    const std::string& optional_glb_path = "");

#endif

}  // namespace shooter
