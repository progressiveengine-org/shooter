// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/vertical_and_breach.hpp"
#include "spatial/bvh3d.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/biomes.h"
#include "engine/engine.h"
#include "engine/procedural_vfx.h"
#endif

namespace shooter {

struct ArenaGeometrySpec;
struct ShooterPeScene;

#if SH_HAS_PROGRESSIVE_ENGINE

using GroupPtr = std::shared_ptr<fs::Group>;

/**
 * Step 17: Visual scene-graph state for the open-world 3D Biome Map (~240x240 m):
 * seasonal terrain/canopy/roof material palettes, interactive EMP transformers,
 * Arcane portal rings, toxic SporePod mushrooms, and pooled ambient energy arcs.
 * Uses zero dynamic `fs::Light` objects so WebGL 2 / GLES3 stay at 60 FPS.
 */
struct BiomeWorldVisuals {
  GroupPtr root;
  std::vector<fs::MaterialPtr> ground_natural_mats;
  std::vector<fs::MaterialPtr> foliage_deciduous_mats;
  std::vector<fs::MaterialPtr> foliage_pine_mats;
  std::vector<fs::MaterialPtr> village_roof_mats;
  std::vector<GroupPtr> transformer_groups;  // matches biomes.empTransformers() order
  std::vector<GroupPtr> portal_groups;       // matches biomes.arcanePortals() order
  std::vector<GroupPtr> spore_pod_groups;    // matches biomes.sporePods() order
  fs::vfx::BeamArcPool world_arc_pool;       // overhead Power Plant pylon lightning & Rift energy veins
  gameplay::SeasonKind applied_season = gameplay::SeasonKind::Spring;
  bool season_initialized = false;

  struct ActiveArc {
    Vec3 start{};
    Vec3 end{};
    std::uint32_t color_hex = 0x38bdf8u;
    double remaining_s = 0.0;
    double duration_s = 0.35;
    bool pylon_lightning = false;
  };
  std::vector<ActiveArc> active_arcs_;
  std::uint32_t arc_seed_ = 1;

  void clear();
  void applySeasonPalette(gameplay::SeasonKind season);
  void sync(const gameplay::BiomeWorldSystem& biomes,
            const gameplay::BiomeTickOutput& tick,
            double elapsed_s,
            double dt_s);
};

#endif

/**
 * Builds the Step-17 240x240 m Open-World 3D Biome Map into `bvh` and
 * (when `out_scene != nullptr`) matching Progressive Engine 3D scene nodes.
 * Also optionally initializes `out_biomes` (default layout) and registers
 * Deep Rift Chasm / Basalt Quarry ladders and ziplines into `out_vertical`.
 */
[[nodiscard]] ArenaGeometrySpec buildBiomeWorldArena(
    spatial::Bvh3D& bvh,
    ShooterPeScene* out_scene = nullptr,
    gameplay::BiomeWorldSystem* out_biomes = nullptr,
    gameplay::VerticalTraversalSystem* out_vertical = nullptr);

}  // namespace shooter
