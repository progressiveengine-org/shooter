// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

/**
 * Qualitative magazine fullness estimate returned by tactile magazine inspection
 * (without displaying exact numeric HUD counters).
 */
enum class MagCheckEstimate : std::uint8_t {
  Empty = 0,
  AlmostEmpty = 1,
  LessThanHalf = 2,
  AboutHalf = 3,
  MoreThanHalf = 4,
  Full = 5,
};

[[nodiscard]] const char* magCheckLabel(MagCheckEstimate est) noexcept;

[[nodiscard]] MagCheckEstimate evaluateMagCheck(std::uint16_t ammo_in_mag,
                                                std::uint16_t mag_capacity,
                                                bool round_in_chamber) noexcept;

/** Result of probing waist/chest cover geometry ahead for weapon bipod/parapet mounting. */
struct WeaponMountProbeResult {
  bool can_mount = false;
  Vec3 rest_pos{};
  Vec3 surface_normal{0.0, 1.0, 0.0};
  double surface_height_m = 0.0;
};

/**
 * Probes `bvh` ahead of `player_pos` along `yaw_rad` for a solid waist-to-chest
 * ledge, concrete parapet, or fence lip suitable for bracing a weapon/bipod.
 */
[[nodiscard]] WeaponMountProbeResult probeWeaponMountAhead(
    const Vec3& player_pos,
    double yaw_rad,
    Stance stance,
    const spatial::Bvh3D& bvh) noexcept;

struct TacticalMovementState {
  double lean_target = 0.0;          // [-1.0 left .. +1.0 right]
  double lean_amount = 0.0;          // smoothed [-1.0 .. +1.0]
  double lean_roll_rad = 0.0;        // camera roll proportional to lean_amount
  Vec3 lean_eye_offset{};            // world-space head/hitbox lateral & arc offset
  bool weapon_mounted = false;
  Vec3 mount_anchor_pos{};
  double mount_recoil_mult = 1.0;    // 0.35 when mounted (~65% recoil reduction)
  double mount_sway_mult = 1.0;      // 0.35 when mounted (~65% sway reduction)
  bool prone_active = false;
  bool sliding = false;
  double slide_timer_s = 0.0;
  double slide_cooldown_s = 0.0;
  Vec3 slide_dir{0.0, 0.0, -1.0};
  double slide_speed_mps = 0.0;
  double check_mag_timer_s = 0.0;
  MagCheckEstimate last_mag_estimate = MagCheckEstimate::Full;
  std::string last_mag_label;
};

/**
 * Clean-room tactical movement controller layered over `CharacterProxyState`
 * without duplicating biological anatomy (owned by `body-simulator`).
 * Handles Q/E lean with BVH wall-clearance clamping, parapet/bipod weapon mounting,
 * prone stance transitions with headroom checks, sprint-slide bursts, and mag check.
 */
class TacticalMovementController {
 public:
  void reset();

  void setLeanTarget(double target) noexcept;

  /** Toggles between Prone and Standing/Crouching with BVH headroom verification. */
  bool toggleProne(CharacterProxyState& ch, const spatial::Bvh3D& bvh) noexcept;

  /**
   * Triggers a momentum-driven tactical sprint-slide if grounded, moving fast forward,
   * not prone, and slide cooldown has elapsed.
   */
  bool tryStartSprintSlide(CharacterProxyState& ch,
                           double yaw_rad,
                           double move_forward,
                           bool sprinting) noexcept;

  /** Toggles weapon mounting onto an adjacent parapet/fence or while prone (bipod). */
  bool toggleWeaponMount(const CharacterProxyState& ch,
                         const spatial::Bvh3D& bvh) noexcept;

  /** Forces weapon unmount cleanly (e.g. when switching weapons or sprinting). */
  void unmountWeapon() noexcept;

  /** Starts a short tactile magazine check animation & qualitative readout. */
  void startCheckMag(std::uint16_t ammo_in_mag,
                     std::uint16_t mag_capacity,
                     bool round_in_chamber);

  /**
   * Advances smooth lean interpolation (with BVH collision clamp), slide deceleration,
   * mount validity checks, and check-mag timer.
   */
  void step(double dt_s, CharacterProxyState& ch, const spatial::Bvh3D& bvh) noexcept;

  [[nodiscard]] const TacticalMovementState& state() const noexcept { return state_; }

 private:
  TacticalMovementState state_{};
};

}  // namespace shooter::gameplay
