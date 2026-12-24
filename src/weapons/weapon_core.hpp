// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string_view>

#include "core/shooter_types.hpp"

namespace shooter::weapons {

enum class FireMode : std::uint8_t {
  Semi = 0,
  Burst = 1,
  Auto = 2,
};

enum class WeaponPhase : std::uint8_t {
  Ready = 0,
  Equipping = 1,
  Cycling = 2,
  ReloadingTactical = 3,
  ReloadingEmpty = 4,
  BoltCycling = 5,
  Jammed = 6,
  ClearingJam = 7,
};

struct WeaponSpec {
  std::uint16_t weapon_id = 1;
  std::string_view name = "carbine_556";
  std::uint16_t caliber_id = 1;
  double muzzle_velocity_mps = 880.0;
  double projectile_mass_kg = 0.004;
  double drag_coeff = 0.28;
  double base_damage = 34.0;
  double rpm = 720.0;
  std::uint16_t mag_capacity = 30;
  bool supports_chamber_round = true;
  std::uint8_t fire_modes_mask = (1u << 0) | (1u << 1) | (1u << 2);
  std::uint8_t burst_count = 3;
  double equip_time_s = 0.35;
  double reload_tactical_s = 1.65;
  double reload_empty_s = 2.15;
  double ads_in_time_s = 0.20;
  double ads_out_time_s = 0.16;
  double ads_fov_scale = 0.65;

  // Deterministic recoil & spread parameters (exported as angular impulses
  // suitable for driving body-simulator arms/camera later).
  double recoil_pitch_rad = 0.011;
  double recoil_yaw_std_rad = 0.004;
  double recoil_recovery_rate = 9.0;
  double spread_hip_base_rad = 0.014;
  double spread_ads_base_rad = 0.0018;
  double spread_move_penalty_rad = 0.018;
  double spread_air_penalty_rad = 0.035;
  double spread_crouch_factor = 0.65;
  double spread_per_shot_rad = 0.0035;
  double spread_max_bloom_rad = 0.045;
  double spread_decay_rate = 6.5;

  // Step 7: manual bolt-action cycling, mechanical wear/jamming, and sight sway.
  bool bolt_action = false;
  double bolt_cycle_time_s = 0.0;
  double wear_per_shot = 0.0008;
  double jam_clear_time_s = 0.75;
  double sway_amplitude_rad = 0.0024;

  // Step 9: multi-pellet buckshot spread and impact-detonating 40mm HE launchers.
  std::uint8_t pellet_count = 1;
  double pellet_spread_rad = 0.0;
  bool fires_impact_grenade = false;
  double grenade_blast_radius_m = 6.5;
  double grenade_max_damage = 135.0;
};

struct WeaponState {
  std::uint16_t weapon_id = 1;
  WeaponPhase phase = WeaponPhase::Ready;
  FireMode fire_mode = FireMode::Auto;
  std::uint16_t ammo_in_mag = 30;
  bool round_in_chamber = true;
  std::uint16_t reserve_ammo = 120;
  double phase_timer_s = 0.0;
  double ads_alpha = 0.0;  // 0 = hip, 1 = full ADS
  double recoil_pitch_offset_rad = 0.0;
  double recoil_yaw_offset_rad = 0.0;
  double spread_bloom_rad = 0.0;
  std::uint8_t burst_remaining = 0;
  bool trigger_held_prev = false;
  bool toggle_mode_held_prev = false;
  std::uint32_t shot_counter = 0;

  // Step 7: condition, bolt animation, and sight sway telemetry.
  double condition = 1.0;            // [0, 1] mechanical condition
  double bolt_cycle_progress = 0.0;  // [0, 1] during BoltCycling
  double sway_phase_rad = 0.0;
  double sway_yaw_rad = 0.0;
  double sway_pitch_rad = 0.0;
  bool holding_breath = false;
};

struct WeaponStepInput {
  bool fire_held = false;
  bool ads_held = false;
  bool reload_pressed = false;
  bool toggle_fire_mode_pressed = false;
  bool grounded = true;
  Stance stance = Stance::Standing;
  double horiz_speed_mps = 0.0;
  std::uint64_t rng_seed = 0;
  bool hold_breath_held = false;
};

struct WeaponStepEvent {
  bool fired = false;
  bool dry_fired = false;
  bool reload_started = false;
  bool reload_finished = false;
  bool fire_mode_changed = false;
  bool bolt_cycled = false;
  bool jammed = false;
  bool jam_cleared = false;
  bool eject_brass = false;
  Vec3 shot_dir{0.0, 0.0, -1.0};
  double recoil_kick_pitch_rad = 0.0;
  double recoil_kick_yaw_rad = 0.0;
  double effective_spread_rad = 0.0;
};

[[nodiscard]] const WeaponSpec& presetCarbine556() noexcept;
[[nodiscard]] const WeaponSpec& presetPistol9mm() noexcept;
[[nodiscard]] const WeaponSpec& presetDmr762() noexcept;
[[nodiscard]] const WeaponSpec& presetBoltRifle762() noexcept;
[[nodiscard]] const WeaponSpec& presetShotgun12g() noexcept;
[[nodiscard]] const WeaponSpec& presetSmg9mm() noexcept;
[[nodiscard]] const WeaponSpec& presetGrenadeLauncher40mm() noexcept;
[[nodiscard]] const WeaponSpec& findWeaponPreset(std::uint16_t weapon_id) noexcept;

[[nodiscard]] WeaponState makeInitialWeaponState(const WeaponSpec& spec,
                                                 std::uint16_t reserve_ammo = 120) noexcept;

void startEquipWeapon(WeaponState& state, const WeaponSpec& spec) noexcept;

[[nodiscard]] WeaponStepEvent stepWeapon(WeaponState& state,
                                         const WeaponSpec& spec,
                                         const WeaponStepInput& input,
                                         double aim_yaw_rad,
                                         double aim_pitch_rad,
                                         double dt_s) noexcept;

}  // namespace shooter::weapons
