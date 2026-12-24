// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter {
struct ShooterPeScene;
}  // namespace shooter

namespace shooter::spatial {

/**
 * Parametric specification for a clean-room DriveSim-compatible multi-story
 * Parkhaus (parking garage) glTF 2.0 `.glb` building using `FS_DRIVABLE_*` and
 * `FS_COLLIDER_*` node naming conventions.
 */
struct ParkhausSpec {
  int floor_count = 4;          // EG (0), OG1 (1), OG2 (2), Roof (3)
  double floor_height_m = 3.2;  // vertical deck-to-deck height
  double slab_thickness_m = 0.24;
  double width_x_m = 36.0;
  double depth_z_m = 24.0;
  double ramp_width_m = 4.6;
  double ramp_length_m = 11.5;  // ~15.5 deg walkable/drivable ramp slope
};

struct ParkhausArenaInfo {
  std::vector<double> floor_y_m;
  Vec3 player_spawn{};
  std::vector<Vec3> bot_spawns;
  std::vector<Vec3> ramp_waypoints;
  std::vector<Vec3> cover_pillars;
  std::vector<Vec3> domination_zones;  // EG, OG1, Roof
  Vec3 extraction_zone{};              // Roof helipad / overlook
  std::vector<Vec3> loot_spawns;
  std::size_t glb_byte_size = 0;
  std::size_t bvh_triangle_count = 0;
  std::size_t static_mesh_count = 0;
};

/**
 * Generates a self-contained, spec-compliant glTF 2.0 binary (`.glb`) 4-level
 * Parkhaus containing:
 * - `FS_DRIVABLE_Deck_EG/OG1/OG2/Roof` horizontal floor slabs
 * - `FS_DRIVABLE_Ramp_0_1/1_2/2_3` sloped connecting ramps
 * - `FS_COLLIDER_Pillars_Concrete` structural cover columns per floor
 * - `FS_COLLIDER_Parapets_Concrete` waist-high perimeter & ramp cover walls
 * - `FS_COLLIDER_Stairwell_Glass` penetrable glass stairwell partitions
 * - `FS_COLLIDER_GuardRails_Steel` ricochet-prone steel ramp guard rails
 */
[[nodiscard]] std::vector<std::uint8_t> generateParkhausGlbBytes(
    const ParkhausSpec& spec = {});

#if SH_HAS_PROGRESSIVE_ENGINE
/**
 * Generates the Parkhaus `.glb`, parses it via Progressive Engine's
 * `fs::gltf::parseGlb`, ingests all `FS_DRIVABLE*` / `FS_COLLIDER*` geometry
 * into `out_bvh` with surface material IDs (`Concrete`, `GlassSodaLime`,
 * `SteelRha`), and optionally populates `out_scene` with lit 3D meshes.
 */
[[nodiscard]] ParkhausArenaInfo buildParkhausArena(
    Bvh3D& out_bvh,
    shooter::ShooterPeScene* out_scene = nullptr,
    const ParkhausSpec& spec = {});

/**
 * Loads the real DriveSim Baunatal ZOB interior parking garage `.glb` bytes
 * (`assets/models/bz_zob_parkhaus_interior.glb`), ingests both drivable decks/ramps
 * and interior structural pillars into `out_bvh`, runs Progressive Engine's
 * `analyzeBuildingFloors(...)` to auto-discover walkable floor bands, clear spawn,
 * rooftop overlook, and tactical cover positions, and populates `out_scene`.
 */
[[nodiscard]] ParkhausArenaInfo buildBaunatalParkhausArena(
    Bvh3D& out_bvh,
    shooter::ShooterPeScene* out_scene,
    const std::vector<std::uint8_t>& glb_bytes);

/** Native convenience helper loading Baunatal ZOB `.glb` from disk (falls back cleanly to procedural Parkhaus if missing). */
[[nodiscard]] ParkhausArenaInfo buildBaunatalParkhausArenaFromFile(
    Bvh3D& out_bvh,
    shooter::ShooterPeScene* out_scene,
    const std::string& glb_path);
#else
[[nodiscard]] ParkhausArenaInfo buildParkhausArena(
    Bvh3D& out_bvh,
    void* out_scene = nullptr,
    const ParkhausSpec& spec = {});
#endif

}  // namespace shooter::spatial
