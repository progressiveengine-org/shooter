// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/dev_sandbox_and_anim.hpp"
#include "spatial/bvh3d.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

namespace shooter::render {

struct ThirdPersonPoseInput {
  Vec3 position{};
  double yaw_rad = 0.0;
  double pitch_rad = 0.0;
  double horiz_speed_mps = 0.0;
  double walk_phase_rad = 0.0;
  Stance stance = Stance::Standing;
  bool grounded = true;
  bool aiming_ads = false;
  bool visible = false;
  double lean_amount = 0.0;      // [-1 left .. +1 right] lateral torso/head lean
  bool sliding = false;
  bool weapon_mounted = false;
  bool blind_fire_active = false;
  double blind_fire_side = 0.0;  // -1 left, 0 over cover, +1 right
  double cover_peek_y_m = 0.0;   // vertical torso rise when auto-peeking over a window sill
  // Step 15: canted sight roll, vertical traversal poses, and 3P tactical gear visuals.
  bool canted_sight = false;
  bool on_ladder = false;
  bool on_zipline = false;
  bool flashlight_on = false;
  bool laser_on = false;
  bool scoping_glint = false;
  gameplay::CharacterActionAnimState action_anim{};
  std::vector<gameplay::CarriedWeaponEntry> carried_weapons;
};

struct ThirdPersonCameraPose {
  Vec3 eye{};
  Vec3 look_at{};
};

/**
 * Computes a collision-checked third-person over-the-shoulder (or 360-degree orbit)
 * camera position around the character, pulling in smoothly against BVH walls.
 */
[[nodiscard]] ThirdPersonCameraPose computeThirdPersonCamera(
    const Vec3& player_pos,
    double yaw_rad,
    double pitch_rad,
    const gameplay::DevSandboxState& dev,
    const spatial::Bvh3D& bvh) noexcept;

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Articulated third-person tactical operator proxy rig with live animation states
 * (walk/run/crouch, floor weapon pickup crouch-reach, waist-high fence vaulting)
 * and visible weapon holster mount sockets (ActiveHands, BackLeft, BackRight,
 * BackpackSide, ChestRig), plus physical 3D ground weapons and vaultable fences.
 */
class ThirdPersonCharacterRig {
 public:
  void init(const std::shared_ptr<fs::Scene>& scene);

  void update(const ThirdPersonPoseInput& pose, double dt_s);

  /** Synchronizes 3D weapons lying on the floor for `[F]` pickup testing. */
  void syncGroundWeapons(const gameplay::GroundWeaponRegistry& reg, double elapsed_s);

  /** Synchronizes visual 3D vaultable fences/barriers placed in the test arena. */
  void syncVaultFences(const std::vector<gameplay::VaultableFence>& fences);

  [[nodiscard]] bool isInitialized() const noexcept { return root_ != nullptr; }
  [[nodiscard]] std::size_t holsteredMeshCount() const noexcept { return weapon_slot_groups_.size(); }
  [[nodiscard]] std::size_t groundWeaponMeshCount() const noexcept { return ground_weapon_groups_.size(); }
  [[nodiscard]] std::size_t fenceMeshCount() const noexcept { return fence_groups_.size(); }

 private:
  std::shared_ptr<fs::Scene> scene_;
  std::shared_ptr<fs::Group> root_;
  std::shared_ptr<fs::Group> pelvis_;
  std::shared_ptr<fs::Group> torso_;
  std::shared_ptr<fs::Group> head_;
  std::shared_ptr<fs::Group> backpack_;
  std::shared_ptr<fs::Group> arm_l_;
  std::shared_ptr<fs::Group> forearm_l_;
  std::shared_ptr<fs::Group> arm_r_;
  std::shared_ptr<fs::Group> forearm_r_;
  std::shared_ptr<fs::Group> hand_weapon_socket_;
  std::shared_ptr<fs::Group> leg_l_;
  std::shared_ptr<fs::Group> shin_l_;
  std::shared_ptr<fs::Group> leg_r_;
  std::shared_ptr<fs::Group> shin_r_;

  // Reusable weapon visual groups mounted on ActiveHands or the 4 torso/backpack sockets.
  struct MountedWeaponVisual {
    std::uint16_t weapon_id = 4;
    std::shared_ptr<fs::Group> group;
  };
  std::vector<MountedWeaponVisual> weapon_slot_groups_;

  // World-space physical ground weapons & vault fences.
  std::shared_ptr<fs::Group> world_props_root_;
  std::vector<std::shared_ptr<fs::Group>> ground_weapon_groups_;
  std::vector<std::shared_ptr<fs::Group>> fence_groups_;
  std::shared_ptr<fs::Mesh> tactical_flashlight_cone_;
  std::shared_ptr<fs::Mesh> tactical_laser_beam_;
  std::shared_ptr<fs::Mesh> scope_glint_star_;

  static std::shared_ptr<fs::Group> buildMiniWeaponModel(std::uint16_t weapon_id);
};

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
