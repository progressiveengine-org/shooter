// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/dungeon_system.hpp"
#include "render/dungeon_prop_catalog.hpp"
#include "spatial/bvh3d.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

namespace shooter {
struct ArenaGeometrySpec;
struct ShooterPeScene;
}  // namespace shooter

namespace shooter::render {

struct DungeonRenderStats {
  std::uint32_t floor_number = 0;
  std::size_t static_arch_mesh_count = 0;
  std::size_t cc0_prop_instance_count = 0;
  std::size_t deferred_prop_count = 0;
  std::size_t built_structure_mesh_count = 0;
  std::size_t dynamic_light_count = 0;  // Always 0 (strict zero-dynamic-light invariant)
};

/**
 * Rebuilds the collision BVH for the active dungeon floor, carving recesses for
 * Chasm/AcidVat hazards while adding walkable decks for intact ThinIce and built
 * TimberBridges, solid walls/archways, closed AirlockDoors, and built Barricades.
 */
std::size_t rebuildDungeonCollisionBvh(const gameplay::DungeonSystem& sys,
                                       spatial::Bvh3D& out_bvh);

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Step-19 Multi-Level 3D Subterranean Dungeon & Tactical Building Renderer.
 * Renders beveled cavern/bunker architecture dressed with Phase-3 Poly Haven
 * CC0 dungeon props, animated airlocks/switches/lifts/hazards, jagged electric
 * arcs, color-coded green/red build ghosts, and all 5 physical buildables with
 * ZERO dynamic `fs::Light` objects.
 */
class Dungeon3DRenderer {
 public:
  void init(const std::shared_ptr<fs::Scene>& scene);
  void clear();

  void rebuildFloor(const gameplay::FloorLayout& floor,
                    const DungeonPropLibrary* prop_lib,
                    const std::unordered_map<std::string, fs::TexturePtr>* world_textures = nullptr);

  void sync(const gameplay::DungeonSystem& sys,
            const DungeonPropLibrary* prop_lib,
            double elapsed_s);

  [[nodiscard]] bool isInitialized() const noexcept { return root_ != nullptr; }
  [[nodiscard]] const fs::Scene* attachedScene() const noexcept { return scene_.get(); }
  [[nodiscard]] std::uint32_t builtFloorNumber() const noexcept { return built_floor_number_; }
  [[nodiscard]] std::shared_ptr<fs::Group> root() const noexcept { return root_; }
  [[nodiscard]] const DungeonRenderStats& stats() const noexcept { return stats_; }

  /** Counts `fs::Light` nodes under `root_` (always 0 by contract). */
  [[nodiscard]] std::size_t countLightsUnderRoot() const;

 private:
  struct AirlockVisual {
    std::uint32_t door_id = 0;
    Vec3 base_pos{};
    double half_width = 2.0;
    double yaw_rad = 0.0;
    std::shared_ptr<fs::Group> group;
    std::shared_ptr<fs::Mesh> left_leaf;
    std::shared_ptr<fs::Mesh> right_leaf;
    std::shared_ptr<fs::Material> beacon_mat;
  };

  struct SwitchVisual {
    std::uint32_t switch_id = 0;
    std::shared_ptr<fs::Group> group;
    std::shared_ptr<fs::Group> lever_pivot;
    std::shared_ptr<fs::Material> lamp_mat;
  };

  struct CheckpointVisual {
    std::uint32_t checkpoint_id = 0;
    std::shared_ptr<fs::Group> group;
    std::shared_ptr<fs::Material> ring_mat;
  };

  struct LootVisual {
    std::uint32_t cache_id = 0;
    std::shared_ptr<fs::Group> group;
    std::shared_ptr<fs::Mesh> fallback_box;
    std::shared_ptr<fs::Mesh> beacon_mesh;
    std::shared_ptr<fs::Material> beacon_mat;
    bool has_cc0_prop = false;
  };

  struct TransitionVisual {
    std::uint32_t transition_id = 0;
    std::shared_ptr<fs::Group> group;
    std::shared_ptr<fs::Material> beacon_mat;
  };

  struct HazardVisual {
    std::uint32_t hazard_id = 0;
    gameplay::DungeonHazardKind kind = gameplay::DungeonHazardKind::AcidVat;
    double base_y = 0.0;
    std::shared_ptr<fs::Mesh> surface_mesh;
    std::shared_ptr<fs::Material> surface_mat;
  };

  struct DeferredPropSlot {
    DungeonPropKind kind = DungeonPropKind::Boulder01;
    Vec3 position{};
    double yaw_rad = 0.0;
    double scale = 1.0;
    std::shared_ptr<fs::Group> placeholder;
    bool resolved = false;
  };

  struct StructureVisual {
    std::uint32_t structure_id = 0;
    gameplay::BuildableKind kind = gameplay::BuildableKind::TimberBridge;
    std::shared_ptr<fs::Group> group;
    std::shared_ptr<fs::Mesh> glow_ring;
    std::shared_ptr<fs::Material> accent_mat;
    std::shared_ptr<fs::Material> body_mat;
    std::uint32_t base_body_hex = 0x9ca3afu;
    bool uses_cc0_prop = false;
  };

  void buildGhostRig();
  void refreshDeferredProps(const DungeonPropLibrary* prop_lib);
  void syncBuiltStructures(const gameplay::DungeonSystem& sys,
                           const DungeonPropLibrary* prop_lib,
                           double elapsed_s);
  void syncElectricArcs(const gameplay::DungeonSystem& sys, double elapsed_s);
  [[nodiscard]] StructureVisual createStructureVisual(
      const gameplay::BuiltStructure& st,
      const DungeonPropLibrary* prop_lib);

  std::shared_ptr<fs::Scene> scene_;
  std::shared_ptr<fs::Group> root_;
  std::shared_ptr<fs::Group> arch_group_;
  std::shared_ptr<fs::Group> props_group_;
  std::shared_ptr<fs::Group> interact_group_;
  std::shared_ptr<fs::Group> structures_group_;
  std::shared_ptr<fs::Group> ghost_group_;
  std::shared_ptr<fs::Mesh> ghost_body_mesh_;
  std::shared_ptr<fs::Mesh> ghost_top_mesh_;
  std::shared_ptr<fs::Mesh> ghost_radius_ring_;
  std::shared_ptr<fs::Material> ghost_mat_;
  std::shared_ptr<fs::Material> ghost_ring_mat_;
  std::shared_ptr<fs::Mesh> boss_telegraph_ring_;
  std::shared_ptr<fs::Material> boss_telegraph_mat_;
  std::shared_ptr<fs::LineSegments> arc_lines_;

  std::uint32_t built_floor_number_ = 0;
  std::size_t last_prop_lib_count_ = 0;
  gameplay::BuildableKind ghost_mesh_kind_ = gameplay::BuildableKind::TimberBridge;
  bool ghost_built_ = false;

  std::vector<AirlockVisual> airlocks_;
  std::vector<SwitchVisual> switches_;
  std::vector<CheckpointVisual> checkpoints_;
  std::vector<LootVisual> loot_visuals_;
  std::vector<TransitionVisual> transitions_;
  std::vector<HazardVisual> hazards_;
  std::vector<DeferredPropSlot> deferred_props_;
  std::unordered_map<std::uint32_t, StructureVisual> structure_visuals_;
  DungeonRenderStats stats_{};
};

/**
 * Initializes a dedicated subterranean `ShooterPeScene` + collision `Bvh3D` for
 * the active floor of `sys`, dressing rooms with Phase-3 CC0 dungeon props.
 */
ArenaGeometrySpec buildDungeonFloorArena(const gameplay::DungeonSystem& sys,
                                         spatial::Bvh3D& out_bvh,
                                         ShooterPeScene* out_scene = nullptr);

#else

ArenaGeometrySpec buildDungeonFloorArena(const gameplay::DungeonSystem& sys,
                                         spatial::Bvh3D& out_bvh,
                                         void* out_scene = nullptr);

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
