// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "gameplay/mobs_and_lairs.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#include "engine/procedural_vfx.h"
#endif

namespace shooter::render {

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Renders all 7 distinct Step-16 Mob silhouettes, pulsing Mob Lairs, hovering
 * Kinetic debris, flying Acid globs, bubbling Acid pools, chain-lightning /
 * psychic / telekinetic beams (`fs::vfx::BeamArcPool`), and expanding jumpable
 * Seismic Shockwave rings (`fs::vfx::ShockwaveRingPool`).
 *
 * Uses zero dynamic `fs::Light` objects so WebGL 2 and GLES3 never stall.
 */
class Mob3DRenderer {
 public:
  void init(const std::shared_ptr<fs::Scene>& scene);
  void clear();

  /**
   * Registers an articulated `.glb` 3D model for a specific `MobKind`
   * (preserving `mob_body`, `limb_l`, `limb_r`, and `weakpoint_glow` pivots).
   * Instances share GPU buffers via `fs::gltf::cloneHierarchy`.
   */
  bool registerMobGlbBytes(gameplay::MobKind kind,
                           const fs::Bytes& glb_bytes,
                           std::string* why = nullptr);

  /** Native helper loading any present `<kind>.glb` and `anomaly_lair.glb` files from `assets/models/mobs/`. */
  std::size_t loadMobModelsFromDir(const std::string& mobs_dir);

  [[nodiscard]] bool hasMobGlb(gameplay::MobKind kind) const noexcept;

  /**
   * Registers an articulated `.glb` 3D model for destructible Anomaly Lairs
   * (preserving `lair_mound`, `lair_ribs`, `lair_core`, and `lair_tendrils` pivots).
   */
  bool registerLairGlbBytes(const fs::Bytes& glb_bytes,
                            std::string* why = nullptr);

  [[nodiscard]] bool hasLairGlb() const noexcept;

  void sync(const gameplay::MobsAndLairsSystem& sys,
            bool thermal_active,
            double elapsed_s,
            double dt_s);

  void spawnShockwaveRing(const Vec3& center,
                          double end_radius_m,
                          std::uint32_t color_hex,
                          double duration_s = 1.1);

  [[nodiscard]] bool isInitialized() const noexcept { return root_ != nullptr; }
  [[nodiscard]] std::size_t activeMobRigCount() const noexcept { return mob_rigs_.size(); }
  [[nodiscard]] std::size_t lairMeshCount() const noexcept { return lair_groups_.size(); }
  [[nodiscard]] std::size_t activeBeamSegmentCount() const noexcept {
    return beam_pool_.activeSegmentCount();
  }
  [[nodiscard]] std::size_t activeShockwaveCount() const noexcept {
    return shockwave_pool_.activeCount();
  }

 private:
  struct MobVisualRig {
    struct GlbMaterialSlot {
      std::shared_ptr<fs::Material> material;
      double base_r = 0.0;
      double base_g = 0.0;
      double base_b = 0.0;
      double base_intensity = 1.0;
      bool is_weakpoint = false;
      bool is_halo = false;
    };

    gameplay::MobKind kind = gameplay::MobKind::Phantom;
    bool uses_glb = false;
    std::shared_ptr<fs::Group> root;
    std::shared_ptr<fs::Group> body;
    std::shared_ptr<fs::Group> limb_l;
    std::shared_ptr<fs::Group> limb_r;
    std::shared_ptr<fs::Mesh> weakpoint_glow;
    std::shared_ptr<fs::Group> glb_weakpoint_group;
    std::shared_ptr<fs::Group> glb_halo_group;
    std::shared_ptr<fs::Group> glb_shard3_group;
    std::shared_ptr<fs::Group> glb_leg_rl;
    std::shared_ptr<fs::Group> glb_leg_rr;
    double glb_halo_base_y = 3.10;
    std::shared_ptr<fs::Mesh> shield_or_aura;
    std::vector<std::shared_ptr<fs::Material>> cloak_materials;
    std::vector<GlbMaterialSlot> glb_materials;
  };

  struct LairGlbRefs {
    bool uses_glb = false;
    std::shared_ptr<fs::Group> core_group;
    std::shared_ptr<fs::Group> ribs_group;
    std::shared_ptr<fs::Group> tendrils_group;
    double core_base_y = 1.38;
    std::vector<std::shared_ptr<fs::Material>> core_materials;
    std::vector<std::shared_ptr<fs::Material>> tendril_materials;
    std::vector<std::shared_ptr<fs::Material>> biomass_materials;
  };

  std::shared_ptr<fs::Scene> scene_;
  std::shared_ptr<fs::Group> root_;
  std::unordered_map<std::uint8_t, fs::gltf::BuiltHierarchy> glb_templates_;
  fs::gltf::BuiltHierarchy lair_glb_template_;
  std::unordered_map<std::uint32_t, MobVisualRig> mob_rigs_;
  std::vector<std::shared_ptr<fs::Group>> lair_groups_;
  std::vector<LairGlbRefs> lair_glb_refs_;
  std::vector<std::shared_ptr<fs::Mesh>> debris_meshes_;
  std::vector<std::shared_ptr<fs::Mesh>> acid_glob_meshes_;
  std::vector<std::shared_ptr<fs::Mesh>> acid_pool_meshes_;
  fs::vfx::BeamArcPool beam_pool_;
  fs::vfx::ShockwaveRingPool shockwave_pool_;

  [[nodiscard]] MobVisualRig buildMobRig(gameplay::MobKind kind);
};

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
