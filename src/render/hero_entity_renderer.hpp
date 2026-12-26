// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#endif

namespace shooter::render {

enum class HeroEntityKind : std::uint8_t {
  RiftLeviathan = 0,       // Colossal 3-phase Deep Rift Raid Boss
  SlagGolem = 1,           // Floor-2 vitrified granite + rebar mini-boss
  PolarBear = 2,           // Cryo Zone / Floor-4 Arctic apex predator
  Yeti = 3,                // Cryo Zone / Cryo Vault shaggy frost hominid
  CorruptedFactoryBot = 4, // Anomalous industrial manipulator automaton
  FpvFiberDrone = 5,       // Baunatal Union DIY fiber-optic quadrotor scout
  UnionMech = 6,           // Baunatal Union heavy riveted bipedal walker
};

inline constexpr std::size_t kHeroEntityKindCount = 7u;

[[nodiscard]] const char* heroEntityKindKey(HeroEntityKind kind) noexcept;
[[nodiscard]] const char* heroEntityKindRelPath(HeroEntityKind kind) noexcept;

struct HeroEntityVisualState {
  std::uint32_t entity_id = 0;
  HeroEntityKind kind = HeroEntityKind::RiftLeviathan;
  Vec3 position{};
  double yaw_rad = 0.0;
  double scale = 1.0;
  double anim_phase_rad = 0.0;
  double attack_telegraph = 0.0;  // [0..1] slam/attack windup telegraph
  std::uint8_t boss_phase = 1;    // 1..3 (Phase 3 exposes enraged core)
  bool alive = true;
  bool hit_flash = false;
};

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Renders all 7 Phase-2 sculpted hero dungeon bosses, Cryo elites, and Union /
 * corrupted industrial robots from embedded-PBR GLBs (`assets/models/mobs/` and
 * `assets/models/robots/`) with articulated limb/propeller/weakpoint animation,
 * Thermal (F9) FLIR support, and ZERO dynamic `fs::Light` objects.
 */
class HeroEntity3DRenderer {
 public:
  void init(const std::shared_ptr<fs::Scene>& scene);
  void clear();

  bool registerHeroGlbBytes(HeroEntityKind kind,
                            const fs::Bytes& glb_bytes,
                            std::string* why = nullptr);

  /**
   * Native helper loading all 7 hero boss/elite/robot GLBs from
   * `<assets_models_dir>/mobs/` and `<assets_models_dir>/robots/`.
   */
  std::size_t loadHeroModelsFromModelsDir(const std::string& assets_models_dir);

  [[nodiscard]] bool hasHeroGlb(HeroEntityKind kind) const noexcept;
  [[nodiscard]] std::size_t loadedHeroGlbCount() const noexcept { return glb_templates_.size(); }

  void sync(const std::vector<HeroEntityVisualState>& entities,
            bool thermal_active,
            double elapsed_s,
            double dt_s);

  [[nodiscard]] bool isInitialized() const noexcept { return root_ != nullptr; }
  [[nodiscard]] const fs::Scene* attachedScene() const noexcept { return scene_.get(); }
  [[nodiscard]] std::size_t activeRigCount() const noexcept { return rigs_.size(); }
  [[nodiscard]] std::shared_ptr<fs::Group> root() const noexcept { return root_; }
  [[nodiscard]] const fs::Object3D* entityRigNode(std::uint32_t entity_id) const noexcept;

 private:
  struct MaterialSlot {
    std::shared_ptr<fs::Material> material;
    fs::Color base_color;
    fs::Color base_emissive;
    double base_emissive_intensity = 0.0;
    bool is_glow = false;
  };

  struct HeroRig {
    HeroEntityKind kind = HeroEntityKind::RiftLeviathan;
    bool uses_glb = false;
    std::shared_ptr<fs::Group> root;
    std::shared_ptr<fs::Group> body;
    std::shared_ptr<fs::Group> limb_l;
    std::shared_ptr<fs::Group> limb_r;
    std::shared_ptr<fs::Group> leg_l;
    std::shared_ptr<fs::Group> leg_r;
    std::shared_ptr<fs::Group> weakpoint;
    std::shared_ptr<fs::Group> props[4];
    std::vector<MaterialSlot> materials;
  };

  std::shared_ptr<fs::Scene> scene_;
  std::shared_ptr<fs::Group> root_;
  std::unordered_map<std::uint8_t, fs::gltf::BuiltHierarchy> glb_templates_;
  std::unordered_map<std::uint32_t, HeroRig> rigs_;

  [[nodiscard]] HeroRig buildRig(HeroEntityKind kind, std::uint32_t entity_id);
};

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
