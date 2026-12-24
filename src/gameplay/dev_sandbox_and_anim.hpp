// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Weapon Holster / Sling Mount Sockets (Compatible with BodySimRigAdapter)
// ---------------------------------------------------------------------------

enum class WeaponMountSlot : std::uint8_t {
  ActiveHands = 0,
  BackLeft = 1,
  BackRight = 2,
  BackpackSide = 3,
  ChestRig = 4,
};

struct WeaponMountTransform {
  Vec3 local_offset{};     // Relative to torso/thorax anchor (+X right, +Y up, -Z forward)
  Vec3 local_euler_rad{};  // Pitch (X), Yaw (Y), Roll (Z) in radians
};

[[nodiscard]] const char* weaponMountSlotName(WeaponMountSlot slot) noexcept;
[[nodiscard]] WeaponMountTransform defaultMountTransform(WeaponMountSlot slot) noexcept;

struct CarriedWeaponEntry {
  std::uint16_t weapon_id = 4;
  WeaponMountSlot mount_slot = WeaponMountSlot::ActiveHands;
  std::string label;
};

/**
 * Manages equipped and holstered weapons on the third-person operator body,
 * supporting Back Left, Back Right, Backpack Side, and Chest Rig mounts.
 */
class WeaponMountLoadout {
 public:
  void initDefault();

  /** Equips `weapon_id` into `ActiveHands` and stows the previous active weapon onto a holster slot. */
  void setActiveWeapon(std::uint16_t weapon_id);

  /** Moves a specific carried weapon to `slot` (evicting any conflicting non-hand occupant cleanly). */
  void assignStowedMountSlot(std::uint16_t weapon_id, WeaponMountSlot slot);

  /**
   * Moves the highlighted stowed weapon (or preferred secondary sling slot) to `slot`
   * so developers can immediately preview Back Left / Back Right / Backpack Side / Chest Rig mounts.
   */
  void setPrimaryHolsterSlot(WeaponMountSlot slot);

  /** Equips a floor-picked weapon into hands and stows the prior weapon on `preferred_holster_slot_`. */
  void equipPickedUpWeapon(std::uint16_t weapon_id);

  [[nodiscard]] std::uint16_t activeWeaponId() const noexcept { return active_weapon_id_; }
  [[nodiscard]] WeaponMountSlot preferredHolsterSlot() const noexcept {
    return preferred_holster_slot_;
  }
  [[nodiscard]] const std::vector<CarriedWeaponEntry>& entries() const noexcept { return entries_; }

 private:
  std::uint16_t active_weapon_id_ = 4;
  WeaponMountSlot preferred_holster_slot_ = WeaponMountSlot::BackLeft;
  std::vector<CarriedWeaponEntry> entries_;

  [[nodiscard]] WeaponMountSlot findFreeHolsterSlot(WeaponMountSlot preferred) const noexcept;
};

// ---------------------------------------------------------------------------
// Physical Ground Weapons for [F] Floor Pickup Testing
// ---------------------------------------------------------------------------

struct GroundWeaponItem {
  std::uint32_t ground_id = 0;
  std::uint16_t weapon_id = 5;
  std::string label;
  Vec3 position{};
  double yaw_rad = 0.0;
  bool picked_up = false;
};

class GroundWeaponRegistry {
 public:
  void clear();

  std::uint32_t spawnGroundWeapon(std::uint16_t weapon_id,
                                  const Vec3& pos,
                                  double yaw_rad = 0.4);

  /** Spawns sample dropped weapons (Shotgun, Carbine, SMG, 40mm Launcher) near camp spawn. */
  void spawnDefaultTestWeapons(const Vec3& camp_center);

  [[nodiscard]] const GroundWeaponItem* findNearest(const Vec3& player_pos,
                                                    double max_dist_m = 2.6) const noexcept;
  bool markPickedUp(std::uint32_t ground_id);
  [[nodiscard]] const std::vector<GroundWeaponItem>& items() const noexcept { return items_; }

 private:
  std::uint32_t next_id_ = 1;
  std::vector<GroundWeaponItem> items_;
};

// ---------------------------------------------------------------------------
// Vaultable Fences, BVH Vault Probe & Character Action Animation Controller
// ---------------------------------------------------------------------------

struct VaultableFence {
  std::uint32_t fence_id = 0;
  Vec3 center{};
  Vec3 half_extents{2.2, 0.52, 0.14};
};

struct VaultProbeResult {
  bool can_vault = false;
  Vec3 start_pos{};
  Vec3 apex_pos{};
  Vec3 landing_pos{};
  double obstacle_height_m = 0.0;
};

/**
 * Probes the BVH directly ahead of `player_pos` along `yaw_rad` for a waist-high
 * vaultable fence, rail, or concrete barricade (0.45 m .. 1.45 m height) with clear
 * chest headroom and a solid landing deck on the far side.
 */
[[nodiscard]] VaultProbeResult probeVaultAhead(const Vec3& player_pos,
                                               double yaw_rad,
                                               const spatial::Bvh3D& bvh) noexcept;

/** Appends a waist-high concrete/steel vaultable test fence into a BVH triangle list. */
void appendVaultableFenceTriangles(std::vector<spatial::Triangle>& out,
                                   const VaultableFence& fence,
                                   EntityId object_id = 9100);

enum class CharacterAnimAction : std::uint8_t {
  None = 0,
  PickupFloorWeapon = 1,
  VaultFence = 2,
  ReloadPreview = 3,
};

struct CharacterActionAnimState {
  CharacterAnimAction action = CharacterAnimAction::None;
  double elapsed_s = 0.0;
  double duration_s = 0.65;
  Vec3 vault_start{};
  Vec3 vault_apex{};
  Vec3 vault_end{};
  Vec3 pickup_target{};
  std::uint32_t pending_ground_weapon_id = 0;
  std::uint16_t pending_weapon_id = 0;
  bool grab_applied = false;

  [[nodiscard]] bool isActive() const noexcept { return action != CharacterAnimAction::None; }
  [[nodiscard]] double normalizedProgress() const noexcept {
    if (duration_s <= 1e-6) {
      return 1.0;
    }
    const double t = elapsed_s / duration_s;
    return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
  }
};

struct ActionAnimStepOutput {
  bool position_override = false;
  Vec3 new_pos{};
  bool pickup_grab_now = false;
  std::uint32_t grabbed_ground_id = 0;
  std::uint16_t grabbed_weapon_id = 0;
  double fp_camera_dip_m = 0.0;
  double fp_camera_roll_rad = 0.0;
};

class PlayerActionAnimController {
 public:
  void reset();

  bool startPickupFloorWeapon(const GroundWeaponItem& item);
  bool startVault(const VaultProbeResult& probe);
  bool startSyntheticVaultPreview(const Vec3& player_pos, double yaw_rad);
  bool startSyntheticPickupPreview(const Vec3& player_pos,
                                   double yaw_rad,
                                   std::uint16_t weapon_id);
  bool startReloadPreview();

  ActionAnimStepOutput step(double dt_s);

  [[nodiscard]] const CharacterActionAnimState& state() const noexcept { return state_; }
  [[nodiscard]] const char* activeActionLabel() const noexcept;

 private:
  CharacterActionAnimState state_{};
};

// ---------------------------------------------------------------------------
// Developer Sandbox Mode Flags & Camera Settings
// ---------------------------------------------------------------------------

struct DevSandboxState {
  bool panel_open = false;
  bool god_mode = false;
  bool enemy_esp = false;
  bool third_person = false;
  bool free_orbit_cam = false;
  double orbit_yaw_offset_rad = 0.65;
  double orbit_pitch_offset_rad = 0.16;
  double third_person_distance_m = 3.2;
  double time_scale = 1.0;  // 1.0, 0.5, or 0.25
};

}  // namespace shooter::gameplay
