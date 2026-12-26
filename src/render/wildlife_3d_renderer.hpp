// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "gameplay/wildlife_and_hunting.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#endif

namespace shooter::render {

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Renders the eight Step-18 forest species as articulated procedural 3D
 * silhouettes, plus their ground sign (footprint / blood trail decals), the
 * warm-amber harvest beacons on unharvested carcasses and the optical tag
 * chevrons left by Binoculars / Drone spotting.
 *
 * Everything is built from plain `fs::Mesh` nodes and emissive / vertex colour
 * tints.  No `fs::Light` object is ever created, so the WebGL 2 and OpenGL ES 3
 * uniform blocks and shader permutations never change at runtime and the
 * renderer keeps its 60 FPS budget on integrated GPUs.
 *
 * Geometry is authored once per species into a keyed cache, so every Roe Deer
 * in the world shares the same GPU buffers while keeping its own materials for
 * per-instance thermal, hit-flash and carcass-cooling tints.
 */
class Wildlife3DRenderer {
 public:
  /**
   * One authored material of a rig, with the authored (non-thermal) colour
   * recorded so the F9 FLIR pass can be reverted exactly.
   */
  struct MaterialTint {
    std::shared_ptr<fs::Material> material;
    fs::Color base_color{};
    fs::Color base_emissive{};
    double base_emissive_intensity = 0.0;
    double base_opacity = 1.0;
    /// Warm flesh: takes the full FLIR heat signature.
    bool flesh = true;
    /// Sensitive glowing bit (eye / chelicera): gets its own hot or cold palette.
    bool eye = false;
  };

  /**
   * Live visual record of one animal.  Public only so this translation unit's
   * species builders can fill it in; it is not part of the integration API.
   */
  struct AnimalRig {
    gameplay::WildlifeKind kind = gameplay::WildlifeKind::RoeDeer;
    bool uses_glb = false;
    std::shared_ptr<fs::Group> root;
    /// Presentation frame below `root`: the BrownBear authors its parts facing
    /// local +Z and carries the half turn here, so `root.rotation.y = yaw` keeps
    /// the project look convention (yaw 0 faces -Z) for every species.
    std::shared_ptr<fs::Group> model;
    std::shared_ptr<fs::Group> body;
    std::shared_ptr<fs::Group> neck;
    std::shared_ptr<fs::Group> head;
    std::shared_ptr<fs::Group> tail;
    std::shared_ptr<fs::Group> leg_fl;
    std::shared_ptr<fs::Group> leg_fr;
    std::shared_ptr<fs::Group> leg_rl;
    std::shared_ptr<fs::Group> leg_rr;
    std::shared_ptr<fs::Group> wing_l;
    std::shared_ptr<fs::Group> wing_r;
    std::shared_ptr<fs::Group> horns;
    std::shared_ptr<fs::Group> tusks;
    std::shared_ptr<fs::Group> mane;
    std::shared_ptr<fs::Group> tag_marker;
    std::vector<std::shared_ptr<fs::Group>> spider_legs;
    /// Authored materials that respond to F9 FLIR / hit flash / carcass cooling.
    std::vector<MaterialTint> tints;
    /// Optical tag chevron materials, tinted separately from the body palette.
    std::vector<std::shared_ptr<fs::Material>> tag_materials;
    double body_base_y = 0.0;
    double body_drop = 0.2;
    double head_base_pitch = 0.0;
    double tail_base_pitch = 0.0;
    double tag_base_y = 1.2;
    double last_altitude_m = 0.0;
    double base_scale = 1.0;
  };

  void init(const std::shared_ptr<fs::Scene>& scene);
  void clear();

  /**
   * Registers an articulated sculpted `.glb` 3D model for a specific
   * `WildlifeKind` (preserving `animal_body`, `animal_head`, `animal_tail`,
   * `leg_fl`/`fr`/`rl`/`rr`, `wing_l`/`wing_r`, or `spider_leg_0..7` pivots).
   * Instances share GPU buffers via `fs::gltf::cloneHierarchy`.
   */
  bool registerWildlifeGlbBytes(gameplay::WildlifeKind kind,
                                const fs::Bytes& glb_bytes,
                                std::string* why = nullptr);

  /** Native helper loading any present wildlife GLBs from `assets/models/wildlife/`. */
  std::size_t loadWildlifeModelsFromDir(const std::string& wildlife_dir);

  [[nodiscard]] bool hasWildlifeGlb(gameplay::WildlifeKind kind) const noexcept;
  [[nodiscard]] std::size_t loadedWildlifeGlbCount() const noexcept { return glb_templates_.size(); }

  void sync(const gameplay::WildlifeAndHuntingSystem& sys,
            bool thermal_active,
            double elapsed_s,
            double dt_s);

  [[nodiscard]] bool isInitialized() const noexcept { return root_ != nullptr; }
  [[nodiscard]] std::size_t activeAnimalRigCount() const noexcept { return animal_rigs_.size(); }
  [[nodiscard]] std::size_t activeTrackMeshCount() const noexcept { return visible_track_count_; }
  [[nodiscard]] std::size_t activeCarcassRingCount() const noexcept { return visible_carcass_ring_count_; }
  /// Ground sign rendered as crimson wound spoor rather than hoof / paw sign.
  [[nodiscard]] std::size_t activeBloodTrackCount() const noexcept {
    return visible_blood_track_count_;
  }

  [[nodiscard]] std::shared_ptr<fs::Group> root() const noexcept { return root_; }

  /// The rig root of one animal (null: not rendered right now).
  [[nodiscard]] const fs::Object3D* animalRigNode(std::uint32_t animal_id) const noexcept;

 private:
  std::shared_ptr<fs::Scene> scene_;
  std::shared_ptr<fs::Group> root_;
  std::unordered_map<std::uint8_t, fs::gltf::BuiltHierarchy> glb_templates_;
  std::unordered_map<std::string, std::shared_ptr<fs::BufferGeometry>> geometry_cache_;
  std::unordered_map<std::uint32_t, AnimalRig> animal_rigs_;
  std::vector<std::shared_ptr<fs::Mesh>> track_meshes_;
  std::vector<std::shared_ptr<fs::Mesh>> carcass_rings_;
  std::size_t visible_track_count_ = 0;
  std::size_t visible_blood_track_count_ = 0;
  std::size_t visible_carcass_ring_count_ = 0;

  [[nodiscard]] AnimalRig buildAnimalRig(gameplay::WildlifeKind kind, std::uint32_t animal_id);
  void syncAnimal(AnimalRig& rig,
                  const gameplay::WildlifeInstance& animal,
                  bool thermal_active,
                  double now,
                  double dt);
  void applyMaterialTints(AnimalRig& rig,
                          const gameplay::WildlifeInstance& animal,
                          bool thermal_active);
  void ensureTrackMesh(std::size_t index);
  void ensureCarcassRing(std::size_t index);
};

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
