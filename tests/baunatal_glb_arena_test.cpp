// SPDX-License-Identifier: AGPL-3.0-only

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/quests_and_factions.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "spatial/bvh3d.hpp"
#include "spatial/parkhaus_glb.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "render/pe_shooter_scene.hpp"
#endif

namespace {

using namespace shooter;

int g_fails = 0;

#define CHECK(cond, ...)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d] %s: ", __FILE__, __LINE__, #cond); \
      std::fprintf(stderr, __VA_ARGS__);                                     \
      std::fprintf(stderr, "\n");                                            \
      ++g_fails;                                                             \
    }                                                                        \
  } while (0)

}  // namespace

int main() {
  std::printf("[TEST] Baunatal ZOB Parkhaus GLB arena integration test\n");

#if SH_HAS_PROGRESSIVE_ENGINE
  const std::string glb_path =
      std::string(SH_SOURCE_DIR) +
      "/assets/models/bz_zob_parkhaus_interior.glb";

  spatial::Bvh3D bvh{};
  ShooterPeScene scene{};
  const spatial::ParkhausArenaInfo info =
      spatial::buildBaunatalParkhausArenaFromFile(bvh, &scene, glb_path);

  // 1) Verify real Baunatal ZOB GLB loaded and multi-deck floors were discovered.
  std::printf(
      "[INFO] glb_bytes=%zu tris=%zu floors=%zu spawn=(%.2f,%.2f,%.2f) bots=%zu\n",
      info.glb_byte_size,
      info.bvh_triangle_count,
      info.floor_y_m.size(),
      info.player_spawn.x,
      info.player_spawn.y,
      info.player_spawn.z,
      info.bot_spawns.size());

  CHECK(info.glb_byte_size > 500000u,
        "Expected real Baunatal GLB > 500000 bytes (got %zu)",
        info.glb_byte_size);
  CHECK(info.bvh_triangle_count > 1000u,
        "Expected BVH triangle count > 1000 (got %zu)",
        info.bvh_triangle_count);
  CHECK(info.floor_y_m.size() >= 2u,
        "Expected >= 2 discovered floor bands (got %zu)",
        info.floor_y_m.size());
  CHECK(scene.scene != nullptr, "PE scene initialized");
  CHECK(scene.camera != nullptr, "PE camera initialized");
  CHECK(scene.dynamic_group != nullptr, "PE dynamic_group initialized");
  CHECK(scene.scene->getObjectByName("parkhaus_static_geometry") != nullptr,
        "Baunatal GLB geometry added to PE scene");

  // 2) Verify player_spawn has solid floor directly underneath and 1.75 m headroom.
  {
    RayQuery down_q{};
    down_q.origin = {info.player_spawn.x, info.player_spawn.y + 0.35, info.player_spawn.z};
    down_q.dir = {0.0, -1.0, 0.0};
    down_q.t_min = 0.0;
    down_q.t_max = 1.0;
    down_q.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
    down_q.backface_cull = false;
    const RayHit floor_hit = bvh.raycast(down_q);
    CHECK(floor_hit.hit,
          "player_spawn has a downward BVH floor hit underneath (y=%.2f)",
          info.player_spawn.y);

    RayQuery up_q{};
    up_q.origin = {info.player_spawn.x, info.player_spawn.y + 0.05, info.player_spawn.z};
    up_q.dir = {0.0, 1.0, 0.0};
    up_q.t_min = 0.0;
    up_q.t_max = 1.75;
    up_q.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
    up_q.backface_cull = false;
    const RayHit head_hit = bvh.raycast(up_q);
    CHECK(!head_hit.hit,
          "player_spawn has clear 1.75 m headroom above (hit t=%.3f)",
          head_hit.t);
  }

  // 3) Build NavMesh3D on the real Baunatal BVH and verify pathfinding.
  {
    const Aabb3 wb = bvh.worldBounds();
    const Vec3 nav_min{wb.min.x - 1.0, wb.min.y - 0.5, wb.min.z - 1.0};
    const Vec3 nav_max{wb.max.x + 1.0, wb.max.y + 1.0, wb.max.z + 1.0};

    gameplay::WorldCombatDirector director{};
    director.buildNavMeshFromBvh(bvh, nav_min, nav_max, 2.0);

    const fs::spatial::NavMeshStats& stats = director.navMesh().stats();
    std::printf(
        "[INFO] NavMesh nodes=%zu edges=%zu y=[%.2f, %.2f]\n",
        stats.node_count,
        stats.edge_count,
        stats.min_y,
        stats.max_y);

    CHECK(stats.node_count > 80u,
          "Expected NavMesh node_count > 80 (got %zu)",
          stats.node_count);
    CHECK(!info.bot_spawns.empty(),
          "Expected at least one bot spawn");
    if (!info.bot_spawns.empty()) {
      std::vector<Vec3> path;
      const bool found =
          director.findNavPath(info.player_spawn, info.bot_spawns[0], path);
      std::printf(
          "[INFO] Path from player_spawn to bot_spawns[0]=(%.2f,%.2f,%.2f): found=%d waypoints=%zu\n",
          info.bot_spawns[0].x,
          info.bot_spawns[0].y,
          info.bot_spawns[0].z,
          found ? 1 : 0,
          path.size());
      CHECK(found && !path.empty(),
            "Expected findNavPath(player_spawn, bot_spawns[0]) to succeed");
    }
  }

  // 4) Verify 3D Safe-Zone NPC rendering creates 3 visible NPC groups.
  {
    gameplay::SafeZoneNpcRegistry npc_reg{};
    npc_reg.spawnDefaultCampNpcs(info.player_spawn);
    scene.syncSafeZoneNpcs(npc_reg, 0.5);

    CHECK(scene.npc_groups.size() == 3u,
          "Expected 3 NPC groups synced (got %zu)",
          scene.npc_groups.size());
    std::size_t visible_npcs = 0u;
    for (const auto& grp : scene.npc_groups) {
      if (grp && grp->visible) {
        ++visible_npcs;
      }
    }
    CHECK(visible_npcs == 3u,
          "Expected 3 visible Safe-Zone NPC groups (got %zu)",
          visible_npcs);
  }

  if (g_fails > 0) {
    std::fprintf(stderr, "TOTAL FAILURES: %d\n", g_fails);
    return 1;
  }
  std::printf("[PASS] All Baunatal ZOB Parkhaus GLB arena tests passed.\n");
  return 0;
#else
  std::printf("[SKIP] Baunatal GLB arena test requires SH_HAS_PROGRESSIVE_ENGINE=1\n");
  return 0;
#endif
}
