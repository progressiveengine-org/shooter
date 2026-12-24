// SPDX-License-Identifier: AGPL-3.0-only
#include "weapons/weapon_core.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace shooter::weapons {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPhaseEps = 1e-9;
constexpr double kHalfPi = 0.5 * kPi;

constexpr std::uint64_t kSplitMixGamma = 0x9e3779b97f4a7c15ULL;
constexpr std::uint64_t kSplitMixMul1 = 0xbf58476d1ce4e5b9ULL;
constexpr std::uint64_t kSplitMixMul2 = 0x94d049bb133111ebULL;

[[nodiscard]] inline std::uint64_t splitMix64(std::uint64_t& state) noexcept {
  std::uint64_t z = (state += kSplitMixGamma);
  z = (z ^ (z >> 30)) * kSplitMixMul1;
  z = (z ^ (z >> 27)) * kSplitMixMul2;
  return z ^ (z >> 31);
}

[[nodiscard]] inline std::uint64_t deriveShotSeed(std::uint64_t rng_seed,
                                                  std::uint32_t shot_counter,
                                                  std::uint16_t weapon_id) noexcept {
  std::uint64_t s = rng_seed ^
                    (static_cast<std::uint64_t>(shot_counter) * kSplitMixGamma) ^
                    (static_cast<std::uint64_t>(weapon_id) * kSplitMixMul1);
  s ^= (s >> 30) * kSplitMixMul1;
  s ^= (s >> 27) * kSplitMixMul2;
  return s ^ (s >> 31);
}

[[nodiscard]] inline double unitDoubleFromBits(std::uint64_t bits) noexcept {
  return static_cast<double>(bits >> 11) * (1.0 / 9007199254740992.0);
}

[[nodiscard]] inline bool isModeEnabled(const WeaponSpec& spec, FireMode mode) noexcept {
  const auto bit = static_cast<std::uint8_t>(mode);
  return (spec.fire_modes_mask & (1u << bit)) != 0u;
}

[[nodiscard]] FireMode selectInitialFireMode(const WeaponSpec& spec) noexcept {
  if (isModeEnabled(spec, FireMode::Auto)) {
    return FireMode::Auto;
  }
  if (isModeEnabled(spec, FireMode::Burst)) {
    return FireMode::Burst;
  }
  return FireMode::Semi;
}

}  // namespace

const WeaponSpec& presetCarbine556() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 1,
      .name = "carbine_556",
      .caliber_id = 1,
      .muzzle_velocity_mps = 880.0,
      .projectile_mass_kg = 0.004,
      .drag_coeff = 0.28,
      .base_damage = 34.0,
      .rpm = 720.0,
      .mag_capacity = 30,
      .supports_chamber_round = true,
      .fire_modes_mask = static_cast<std::uint8_t>((1u << 0) | (1u << 1) | (1u << 2)),
      .burst_count = 3,
      .equip_time_s = 0.35,
      .reload_tactical_s = 1.65,
      .reload_empty_s = 2.15,
      .ads_in_time_s = 0.20,
      .ads_out_time_s = 0.16,
      .ads_fov_scale = 0.65,
      .recoil_pitch_rad = 0.011,
      .recoil_yaw_std_rad = 0.004,
      .recoil_recovery_rate = 9.0,
      .spread_hip_base_rad = 0.014,
      .spread_ads_base_rad = 0.0018,
      .spread_move_penalty_rad = 0.018,
      .spread_air_penalty_rad = 0.035,
      .spread_crouch_factor = 0.65,
      .spread_per_shot_rad = 0.0035,
      .spread_max_bloom_rad = 0.045,
      .spread_decay_rate = 6.5,
  };
  return kSpec;
}

const WeaponSpec& presetPistol9mm() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 2,
      .name = "pistol_9mm",
      .caliber_id = 2,
      .muzzle_velocity_mps = 370.0,
      .projectile_mass_kg = 0.008,
      .drag_coeff = 0.32,
      .base_damage = 26.0,
      .rpm = 400.0,
      .mag_capacity = 15,
      .supports_chamber_round = true,
      .fire_modes_mask = static_cast<std::uint8_t>(1u << 0),
      .burst_count = 1,
      .equip_time_s = 0.22,
      .reload_tactical_s = 1.35,
      .reload_empty_s = 1.80,
      .ads_in_time_s = 0.15,
      .ads_out_time_s = 0.12,
      .ads_fov_scale = 0.78,
      .recoil_pitch_rad = 0.018,
      .recoil_yaw_std_rad = 0.006,
      .recoil_recovery_rate = 11.0,
      .spread_hip_base_rad = 0.016,
      .spread_ads_base_rad = 0.0022,
      .spread_move_penalty_rad = 0.014,
      .spread_air_penalty_rad = 0.032,
      .spread_crouch_factor = 0.70,
      .spread_per_shot_rad = 0.0050,
      .spread_max_bloom_rad = 0.040,
      .spread_decay_rate = 8.0,
  };
  return kSpec;
}

const WeaponSpec& presetDmr762() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 3,
      .name = "dmr_762",
      .caliber_id = 3,
      .muzzle_velocity_mps = 830.0,
      .projectile_mass_kg = 0.0095,
      .drag_coeff = 0.24,
      .base_damage = 68.0,
      .rpm = 300.0,
      .mag_capacity = 20,
      .supports_chamber_round = true,
      .fire_modes_mask = static_cast<std::uint8_t>(1u << 0),
      .burst_count = 1,
      .equip_time_s = 0.45,
      .reload_tactical_s = 2.05,
      .reload_empty_s = 2.65,
      .ads_in_time_s = 0.28,
      .ads_out_time_s = 0.20,
      .ads_fov_scale = 0.50,
      .recoil_pitch_rad = 0.022,
      .recoil_yaw_std_rad = 0.005,
      .recoil_recovery_rate = 7.5,
      .spread_hip_base_rad = 0.020,
      .spread_ads_base_rad = 0.0008,
      .spread_move_penalty_rad = 0.022,
      .spread_air_penalty_rad = 0.045,
      .spread_crouch_factor = 0.60,
      .spread_per_shot_rad = 0.0080,
      .spread_max_bloom_rad = 0.050,
      .spread_decay_rate = 5.5,
  };
  return kSpec;
}

const WeaponSpec& presetBoltRifle762() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 4,
      .name = "bolt_rifle_762",
      .caliber_id = 4,
      .muzzle_velocity_mps = 835.0,
      .projectile_mass_kg = 0.0096,
      .drag_coeff = 0.24,
      .base_damage = 92.0,
      .rpm = 48.0,
      .mag_capacity = 5,
      .supports_chamber_round = false,
      .fire_modes_mask = static_cast<std::uint8_t>(1u << 0),
      .burst_count = 1,
      .equip_time_s = 0.45,
      .reload_tactical_s = 2.10,
      .reload_empty_s = 2.65,
      .ads_in_time_s = 0.26,
      .ads_out_time_s = 0.18,
      .ads_fov_scale = 0.52,
      .recoil_pitch_rad = 0.036,
      .recoil_yaw_std_rad = 0.008,
      .recoil_recovery_rate = 6.5,
      .spread_hip_base_rad = 0.022,
      .spread_ads_base_rad = 0.0005,
      .spread_move_penalty_rad = 0.028,
      .spread_air_penalty_rad = 0.055,
      .spread_crouch_factor = 0.55,
      .spread_per_shot_rad = 0.006,
      .spread_max_bloom_rad = 0.045,
      .spread_decay_rate = 5.5,
      .bolt_action = true,
      .bolt_cycle_time_s = 0.88,
      .wear_per_shot = 0.0014,
      .jam_clear_time_s = 0.85,
      .sway_amplitude_rad = 0.0038,
  };
  return kSpec;
}

const WeaponSpec& presetShotgun12g() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 5,
      .name = "shotgun_12g",
      .caliber_id = 4,
      .muzzle_velocity_mps = 410.0,
      .projectile_mass_kg = 0.0038,
      .drag_coeff = 0.45,
      .base_damage = 19.0,
      .rpm = 75.0,
      .mag_capacity = 8,
      .supports_chamber_round = true,
      .fire_modes_mask = static_cast<std::uint8_t>(1u << 0),
      .burst_count = 1,
      .equip_time_s = 0.42,
      .reload_tactical_s = 1.8,
      .reload_empty_s = 2.4,
      .ads_in_time_s = 0.24,
      .ads_out_time_s = 0.18,
      .ads_fov_scale = 0.72,
      .recoil_pitch_rad = 0.036,
      .recoil_yaw_std_rad = 0.008,
      .recoil_recovery_rate = 7.0,
      .spread_hip_base_rad = 0.022,
      .spread_ads_base_rad = 0.0035,
      .spread_move_penalty_rad = 0.020,
      .spread_air_penalty_rad = 0.038,
      .spread_crouch_factor = 0.70,
      .spread_per_shot_rad = 0.0045,
      .spread_max_bloom_rad = 0.040,
      .spread_decay_rate = 6.0,
      .bolt_action = true,
      .bolt_cycle_time_s = 0.58,
      .wear_per_shot = 0.0014,
      .jam_clear_time_s = 0.80,
      .sway_amplitude_rad = 0.0032,
      .pellet_count = 8,
      .pellet_spread_rad = 0.042,
  };
  return kSpec;
}

const WeaponSpec& presetSmg9mm() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 6,
      .name = "smg_9mm",
      .caliber_id = 2,
      .muzzle_velocity_mps = 420.0,
      .projectile_mass_kg = 0.0075,
      .drag_coeff = 0.33,
      .base_damage = 24.0,
      .rpm = 900.0,
      .mag_capacity = 32,
      .supports_chamber_round = true,
      .fire_modes_mask = static_cast<std::uint8_t>((1u << 0) | (1u << 1) | (1u << 2)),
      .burst_count = 3,
      .equip_time_s = 0.26,
      .reload_tactical_s = 1.35,
      .reload_empty_s = 1.75,
      .ads_in_time_s = 0.14,
      .ads_out_time_s = 0.12,
      .ads_fov_scale = 0.76,
      .recoil_pitch_rad = 0.0075,
      .recoil_yaw_std_rad = 0.0045,
      .recoil_recovery_rate = 12.5,
      .spread_hip_base_rad = 0.010,
      .spread_ads_base_rad = 0.0024,
      .spread_move_penalty_rad = 0.008,
      .spread_air_penalty_rad = 0.028,
      .spread_crouch_factor = 0.72,
      .spread_per_shot_rad = 0.0024,
      .spread_max_bloom_rad = 0.036,
      .spread_decay_rate = 10.5,
      .wear_per_shot = 0.0006,
      .sway_amplitude_rad = 0.0022,
  };
  return kSpec;
}

const WeaponSpec& presetGrenadeLauncher40mm() noexcept {
  static const WeaponSpec kSpec{
      .weapon_id = 7,
      .name = "launcher_40mm",
      .caliber_id = 5,
      .muzzle_velocity_mps = 68.0,
      .projectile_mass_kg = 0.22,
      .drag_coeff = 0.30,
      .base_damage = 135.0,
      .rpm = 32.0,
      .mag_capacity = 1,
      .supports_chamber_round = false,
      .fire_modes_mask = static_cast<std::uint8_t>(1u << 0),
      .burst_count = 1,
      .equip_time_s = 0.45,
      .reload_tactical_s = 2.1,
      .reload_empty_s = 2.1,
      .ads_in_time_s = 0.26,
      .ads_out_time_s = 0.20,
      .ads_fov_scale = 0.68,
      .recoil_pitch_rad = 0.044,
      .recoil_yaw_std_rad = 0.007,
      .recoil_recovery_rate = 6.0,
      .spread_hip_base_rad = 0.012,
      .spread_ads_base_rad = 0.0020,
      .spread_move_penalty_rad = 0.012,
      .spread_air_penalty_rad = 0.030,
      .spread_crouch_factor = 0.75,
      .spread_per_shot_rad = 0.006,
      .spread_max_bloom_rad = 0.035,
      .spread_decay_rate = 5.0,
      .wear_per_shot = 0.0005,
      .sway_amplitude_rad = 0.0030,
      .fires_impact_grenade = true,
      .grenade_blast_radius_m = 6.5,
      .grenade_max_damage = 135.0,
  };
  return kSpec;
}

const WeaponSpec& findWeaponPreset(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 2:
      return presetPistol9mm();
    case 3:
      return presetDmr762();
    case 4:
      return presetBoltRifle762();
    case 5:
      return presetShotgun12g();
    case 6:
      return presetSmg9mm();
    case 7:
      return presetGrenadeLauncher40mm();
    case 1:
    default:
      return presetCarbine556();
  }
}

WeaponState makeInitialWeaponState(const WeaponSpec& spec,
                                   std::uint16_t reserve_ammo) noexcept {
  WeaponState state{};
  state.weapon_id = spec.weapon_id;
  state.phase = WeaponPhase::Ready;
  state.fire_mode = selectInitialFireMode(spec);
  state.ammo_in_mag = spec.mag_capacity;
  state.round_in_chamber = spec.supports_chamber_round;
  state.reserve_ammo = reserve_ammo;
  state.phase_timer_s = 0.0;
  state.ads_alpha = 0.0;
  state.recoil_pitch_offset_rad = 0.0;
  state.recoil_yaw_offset_rad = 0.0;
  state.spread_bloom_rad = 0.0;
  state.burst_remaining = 0;
  state.trigger_held_prev = false;
  state.toggle_mode_held_prev = false;
  state.shot_counter = 0;
  state.condition = 1.0;
  state.bolt_cycle_progress = 0.0;
  state.sway_phase_rad = 0.0;
  state.sway_yaw_rad = 0.0;
  state.sway_pitch_rad = 0.0;
  state.holding_breath = false;
  return state;
}

void startEquipWeapon(WeaponState& state, const WeaponSpec& spec) noexcept {
  state.weapon_id = spec.weapon_id;
  state.phase = WeaponPhase::Equipping;
  state.phase_timer_s = spec.equip_time_s;
  state.burst_remaining = 0;
}

WeaponStepEvent stepWeapon(WeaponState& state,
                           const WeaponSpec& spec,
                           const WeaponStepInput& input,
                           double aim_yaw_rad,
                           double aim_pitch_rad,
                           double dt_s) noexcept {
  WeaponStepEvent ev{};
  const double dt = std::max(0.0, dt_s);

  // Edge detection for toggle and trigger inputs.
  const bool toggle_rising = input.toggle_fire_mode_pressed && !state.toggle_mode_held_prev;
  state.toggle_mode_held_prev = input.toggle_fire_mode_pressed;
  const bool trigger_rising = input.fire_held && !state.trigger_held_prev;
  state.trigger_held_prev = input.fire_held;

  // Fire-mode cycling across enabled bits.
  if (toggle_rising && spec.fire_modes_mask != 0u) {
    const std::uint8_t start = static_cast<std::uint8_t>(state.fire_mode);
    for (std::uint8_t step = 1; step <= 3; ++step) {
      const auto candidate = static_cast<std::uint8_t>((start + step) % 3u);
      if ((spec.fire_modes_mask & (1u << candidate)) != 0u) {
        const auto next_mode = static_cast<FireMode>(candidate);
        if (next_mode != state.fire_mode) {
          state.fire_mode = next_mode;
          ev.fire_mode_changed = true;
        }
        break;
      }
    }
  }

  // Phase timers and transitions.
  if (state.phase == WeaponPhase::Equipping || state.phase == WeaponPhase::Cycling) {
    state.phase_timer_s -= dt;
    if (state.phase_timer_s <= kPhaseEps) {
      state.phase = WeaponPhase::Ready;
      state.phase_timer_s = 0.0;
    }
  } else if (state.phase == WeaponPhase::ReloadingTactical ||
             state.phase == WeaponPhase::ReloadingEmpty) {
    state.phase_timer_s -= dt;
    if (state.phase_timer_s <= kPhaseEps) {
      const std::uint16_t needed = (spec.mag_capacity > state.ammo_in_mag)
                                       ? static_cast<std::uint16_t>(spec.mag_capacity - state.ammo_in_mag)
                                       : 0u;
      const std::uint16_t transfer = std::min(needed, state.reserve_ammo);
      state.ammo_in_mag = static_cast<std::uint16_t>(state.ammo_in_mag + transfer);
      state.reserve_ammo = static_cast<std::uint16_t>(state.reserve_ammo - transfer);
      if (!state.round_in_chamber && spec.supports_chamber_round && state.ammo_in_mag > 0u) {
        state.round_in_chamber = true;
        state.ammo_in_mag = static_cast<std::uint16_t>(state.ammo_in_mag - 1u);
      }
      state.phase = WeaponPhase::Ready;
      state.phase_timer_s = 0.0;
      state.burst_remaining = 0;
      ev.reload_finished = true;
    }
  } else if (state.phase == WeaponPhase::BoltCycling) {
    const double prev_progress = state.bolt_cycle_progress;
    const double cycle_time =
        (spec.bolt_cycle_time_s > 1e-6) ? spec.bolt_cycle_time_s : 0.88;
    state.phase_timer_s -= dt;
    state.bolt_cycle_progress =
        std::clamp(1.0 - state.phase_timer_s / cycle_time, 0.0, 1.0);
    if (prev_progress < 0.45 && state.bolt_cycle_progress >= 0.45) {
      ev.eject_brass = true;
    }
    if (state.phase_timer_s <= kPhaseEps) {
      state.phase = WeaponPhase::Ready;
      state.phase_timer_s = 0.0;
      state.bolt_cycle_progress = 0.0;
      ev.bolt_cycled = true;
      ev.eject_brass = true;
    }
  } else if (state.phase == WeaponPhase::Jammed) {
    if (trigger_rising) {
      ev.dry_fired = true;
    }
    if (input.reload_pressed) {
      state.phase = WeaponPhase::ClearingJam;
      state.phase_timer_s = spec.jam_clear_time_s;
      state.burst_remaining = 0;
    }
  } else if (state.phase == WeaponPhase::ClearingJam) {
    state.phase_timer_s -= dt;
    if (state.phase_timer_s <= kPhaseEps) {
      state.phase = WeaponPhase::Ready;
      state.phase_timer_s = 0.0;
      state.condition = std::min(1.0, state.condition + 0.03);
      ev.jam_cleared = true;
      ev.eject_brass = true;
    }
  }

  // Smooth ADS interpolation.
  const bool ads_active = input.ads_held &&
                          state.phase != WeaponPhase::ReloadingTactical &&
                          state.phase != WeaponPhase::ReloadingEmpty &&
                          state.phase != WeaponPhase::Equipping;
  if (ads_active) {
    const double rate = (spec.ads_in_time_s > 1e-6) ? (1.0 / spec.ads_in_time_s) : 1000.0;
    state.ads_alpha = std::min(1.0, state.ads_alpha + rate * dt);
  } else {
    const double rate = (spec.ads_out_time_s > 1e-6) ? (1.0 / spec.ads_out_time_s) : 1000.0;
    state.ads_alpha = std::max(0.0, state.ads_alpha - rate * dt);
  }
  state.ads_alpha = std::clamp(state.ads_alpha, 0.0, 1.0);

  // Smooth figure-8 sight sway and hold-breath stabilization.
  state.sway_phase_rad += dt * 1.45;
  state.holding_breath =
      input.ads_held && input.hold_breath_held && input.horiz_speed_mps < 2.0;
  const double sway_scale =
      state.holding_breath
          ? 0.15
          : ((input.stance == Stance::Crouching) ? 0.65 : 1.0);
  const double sway_amp = std::max(0.0, spec.sway_amplitude_rad) * sway_scale;
  state.sway_yaw_rad = std::sin(state.sway_phase_rad) * sway_amp;
  state.sway_pitch_rad =
      std::sin(2.0 * state.sway_phase_rad) * sway_amp * 0.55;

  // Exponential decay for recoil offsets and spread bloom.
  const double recoil_decay = std::exp(-std::max(0.0, spec.recoil_recovery_rate) * dt);
  state.recoil_pitch_offset_rad *= recoil_decay;
  state.recoil_yaw_offset_rad *= recoil_decay;
  if (std::abs(state.recoil_pitch_offset_rad) < 1e-8) {
    state.recoil_pitch_offset_rad = 0.0;
  }
  if (std::abs(state.recoil_yaw_offset_rad) < 1e-8) {
    state.recoil_yaw_offset_rad = 0.0;
  }

  const double bloom_decay = std::exp(-std::max(0.0, spec.spread_decay_rate) * dt);
  state.spread_bloom_rad *= bloom_decay;
  if (state.spread_bloom_rad < 1e-8) {
    state.spread_bloom_rad = 0.0;
  }

  // Reload initiation.
  if (input.reload_pressed &&
      (state.phase == WeaponPhase::Ready || state.phase == WeaponPhase::Cycling) &&
      state.reserve_ammo > 0u) {
    const bool needs_chamber = !state.round_in_chamber && spec.supports_chamber_round;
    const bool can_reload = (state.ammo_in_mag < spec.mag_capacity) || needs_chamber;
    if (can_reload) {
      state.burst_remaining = 0;
      if (state.round_in_chamber || state.ammo_in_mag > 0u) {
        state.phase = WeaponPhase::ReloadingTactical;
        state.phase_timer_s = spec.reload_tactical_s;
      } else {
        state.phase = WeaponPhase::ReloadingEmpty;
        state.phase_timer_s = spec.reload_empty_s;
      }
      ev.reload_started = true;
    }
  }

  // Firing logic when ready.
  if (state.phase == WeaponPhase::Ready) {
    bool want_fire = false;
    switch (state.fire_mode) {
      case FireMode::Semi:
        want_fire = trigger_rising;
        break;
      case FireMode::Burst:
        want_fire = (state.burst_remaining > 0u) || trigger_rising;
        break;
      case FireMode::Auto:
        want_fire = input.fire_held;
        break;
    }

    const bool has_round = spec.supports_chamber_round
                               ? state.round_in_chamber
                               : (state.ammo_in_mag > 0u);

    if (want_fire && !has_round) {
      if (trigger_rising) {
        ev.dry_fired = true;
      }
      state.burst_remaining = 0;
    } else if (want_fire && has_round) {
      // Consume chambered/mag round and auto-feed next round if supported.
      if (spec.supports_chamber_round) {
        state.round_in_chamber = false;
        if (state.ammo_in_mag > 0u) {
          state.ammo_in_mag = static_cast<std::uint16_t>(state.ammo_in_mag - 1u);
          state.round_in_chamber = true;
        }
      } else {
        state.ammo_in_mag = static_cast<std::uint16_t>(state.ammo_in_mag - 1u);
        state.round_in_chamber = false;
      }

      // Burst queue management.
      if (state.fire_mode == FireMode::Burst) {
        if (state.burst_remaining == 0u) {
          const std::uint8_t total = std::max<std::uint8_t>(1u, spec.burst_count);
          state.burst_remaining = static_cast<std::uint8_t>(total - 1u);
        } else {
          state.burst_remaining = static_cast<std::uint8_t>(state.burst_remaining - 1u);
        }
      } else {
        state.burst_remaining = 0;
      }

      // Mechanical wear and deterministic jamming under low condition.
      state.condition = std::max(0.0, state.condition - spec.wear_per_shot);
      bool jammed_now = false;
      if (state.condition < 0.60) {
        const double jam_prob =
            0.22 * std::clamp((0.60 - state.condition) / 0.60, 0.0, 1.0);
        std::uint64_t jam_bits =
            input.rng_seed ^ static_cast<std::uint64_t>(state.shot_counter);
        jam_bits = (jam_bits ^ (jam_bits >> 30)) * kSplitMixMul1;
        jam_bits = (jam_bits ^ (jam_bits >> 27)) * kSplitMixMul2;
        jam_bits ^= (jam_bits >> 31);
        const double jam_roll = unitDoubleFromBits(jam_bits);
        jammed_now = (jam_roll < jam_prob);
      }

      // Effective spread calculation.
      const double base_spread =
          spec.spread_hip_base_rad * (1.0 - state.ads_alpha) +
          spec.spread_ads_base_rad * state.ads_alpha;
      const double move_scale = std::clamp(input.horiz_speed_mps / 5.0, 0.0, 1.0);
      const double move_penalty = spec.spread_move_penalty_rad * move_scale;
      const double air_penalty = input.grounded ? 0.0 : spec.spread_air_penalty_rad;
      const double stance_scale = (input.stance == Stance::Standing) ? 1.0 : spec.spread_crouch_factor;
      const double effective_spread =
          std::max(0.0, (base_spread + move_penalty + air_penalty + state.spread_bloom_rad) * stance_scale);

      // Deterministic SplitMix64 draws from (rng_seed, shot_counter, weapon_id).
      std::uint64_t rng_state = deriveShotSeed(input.rng_seed, state.shot_counter, state.weapon_id);
      const double u1 = unitDoubleFromBits(splitMix64(rng_state));
      const double u2 = unitDoubleFromBits(splitMix64(rng_state));
      const double u3 = unitDoubleFromBits(splitMix64(rng_state));

      const double spread_radius = std::sqrt(u1) * effective_spread;
      const double spread_phi = u2 * 2.0 * kPi;
      const double yaw_offset = std::cos(spread_phi) * spread_radius;
      const double pitch_offset = std::sin(spread_phi) * spread_radius;

      const double base_yaw = aim_yaw_rad + state.recoil_yaw_offset_rad;
      const double base_pitch = aim_pitch_rad + state.recoil_pitch_offset_rad;
      double final_yaw = base_yaw + yaw_offset;
      double final_pitch = base_pitch + pitch_offset;
      if (spec.bolt_action || state.ads_alpha > 0.5) {
        final_yaw += state.sway_yaw_rad;
        final_pitch += state.sway_pitch_rad;
      }
      final_pitch = std::clamp(final_pitch, -(kHalfPi - 1e-4), kHalfPi - 1e-4);

      ev.shot_dir = lookDirection(final_yaw, final_pitch);
      ev.effective_spread_rad = effective_spread;

      // Deterministic recoil kick.
      const double kick_pitch = spec.recoil_pitch_rad * (1.0 - 0.15 * state.ads_alpha);
      const double kick_yaw = (u3 * 2.0 - 1.0) * spec.recoil_yaw_std_rad;
      state.recoil_pitch_offset_rad += kick_pitch;
      state.recoil_yaw_offset_rad += kick_yaw;
      ev.recoil_kick_pitch_rad = kick_pitch;
      ev.recoil_kick_yaw_rad = kick_yaw;

      state.spread_bloom_rad = std::min(spec.spread_max_bloom_rad,
                                        state.spread_bloom_rad + spec.spread_per_shot_rad);
      state.shot_counter += 1u;

      if (jammed_now) {
        state.phase = WeaponPhase::Jammed;
        state.phase_timer_s = 0.0;
        state.bolt_cycle_progress = 0.0;
        ev.jammed = true;
      } else if (spec.bolt_action && state.ammo_in_mag > 0u) {
        state.phase = WeaponPhase::BoltCycling;
        state.phase_timer_s =
            (spec.bolt_cycle_time_s > 1e-6) ? spec.bolt_cycle_time_s : 0.88;
        state.bolt_cycle_progress = 0.0;
      } else {
        state.phase = WeaponPhase::Cycling;
        state.phase_timer_s = (spec.rpm > 1e-6) ? (60.0 / spec.rpm) : 0.05;
        ev.eject_brass = true;
      }
      ev.fired = true;
    }
  }

  return ev;
}

}  // namespace shooter::weapons
