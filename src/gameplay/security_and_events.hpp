// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/interactive_world.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Power-Linked Security Cameras & Automated Defense Turrets
// ---------------------------------------------------------------------------

struct SecurityCamera {
  std::uint32_t camera_id = 0;
  int floor_index = 0;
  std::string label = "CCTV CAM";
  Vec3 mount_pos{};
  double base_yaw_rad = 0.0;
  double sweep_arc_rad = 1.05;
  double sweep_speed_rad_s = 0.55;
  double sweep_phase_rad = 0.0;
  double current_yaw_rad = 0.0;
  double pitch_down_rad = -0.32;
  double detection_range_m = 22.0;
  double cone_half_angle_rad = 0.42;
  double alert_level = 0.0;      // [0..1], triggers alarm at >= 1.0
  double hp = 35.0;
  bool destroyed = false;
  bool powered = true;
  bool alerted = false;
  double radio_cooldown_s = 0.0;
  Vec3 last_spotted_pos{};
};

struct AutoTurret {
  std::uint32_t turret_id = 0;
  int floor_index = 0;
  std::string label = "AUTO TURRET";
  Vec3 base_pos{};
  double yaw_rad = 0.0;
  double pitch_rad = 0.0;
  double range_m = 24.0;
  double fov_half_rad = 1.15;
  double hp = 120.0;
  bool destroyed = false;
  bool powered = true;
  bool locked_on = false;
  double fire_cooldown_s = 0.0;
  double fire_interval_s = 0.24;
  double damage_per_shot = 12.0;
  std::uint8_t team_id = 1;
  Vec3 aim_target_pos{};
};

// ---------------------------------------------------------------------------
// Dynamic Raid World Events (Rooftop Airdrop Crate + Elite Heavy Boss Patrol)
// ---------------------------------------------------------------------------

struct AirdropSupplyEvent {
  std::uint32_t drop_id = 0;
  bool active = false;
  bool landed = false;
  bool looted = false;
  Vec3 position{};
  double ground_y = 0.0;
  double descent_speed_mps = 4.2;
  double smoke_remaining_s = 0.0;
  std::uint32_t reward_credits = 850;
  std::uint16_t reward_keycard_id = 101;
  std::uint16_t reward_weapon_id = 7;  // 40mm launcher or rare tier
};

struct BossPatrolEvent {
  std::uint32_t event_id = 0;
  bool active = false;
  bool defeated = false;
  std::string boss_callsign = "WARDEN HEAVY-01";
  Vec3 anchor_pos{};
  std::vector<EntityId> squad_entity_ids;
  std::uint16_t drop_keycard_id = 101;
  std::uint32_t bounty_credits = 1200;
};

struct SecurityEventTickOutput {
  bool camera_alarm_triggered = false;
  Vec3 alarm_pos{};
  bool turret_fired = false;
  Vec3 turret_muzzle{};
  Vec3 turret_target{};
  double player_damage_taken = 0.0;
  bool airdrop_landed_now = false;
  bool boss_defeated_now = false;
  std::vector<std::string> log_messages;
};

/**
 * Manages floor-breaker-powered security cameras, automated defense turrets,
 * descending rooftop airdrop supply crates, and elite heavy patrol boss events.
 */
class SecurityAndEventsSystem {
 public:
  void clear();

  /** Places default cameras & turrets across floors and remembers rooftop drop pad. */
  void spawnDefaultSecurity(const Vec3& spawn_pos,
                            const std::vector<double>& floor_ys,
                            const Vec3& rooftop_pos);

  std::uint32_t addCamera(const SecurityCamera& cam);
  std::uint32_t addTurret(const AutoTurret& turret);

  /**
   * Ray-tests a fired bullet against live cameras and turrets. Reduces HP, destroys
   * targets cleanly on 0 HP, and optionally fills `out_log`.
   */
  bool applyBulletHit(const Vec3& ray_origin,
                      const Vec3& ray_dir,
                      double max_t,
                      double damage,
                      std::string* out_log = nullptr);

  /** Spawns a descending airdrop crate with colored smoke beacon above `drop_ground_pos`. */
  void triggerAirdrop(const Vec3& drop_ground_pos, double drop_altitude_m = 26.0);

  /** Spawns an elite armored patrol boss squad near `anchor_pos` (optionally in `world`). */
  void triggerBossPatrol(const Vec3& anchor_pos,
                         net::AuthoritativeCellWorld* world = nullptr);

  /** Claims loot from a landed airdrop crate if player is within `max_dist_m`. */
  std::string lootAirdropNearest(const Vec3& player_pos,
                                 InteractiveWorldSystem* iw = nullptr,
                                 std::uint32_t* out_credits = nullptr,
                                 std::uint16_t* out_weapon_id = nullptr,
                                 double max_dist_m = 3.2);

  /** Builds a contextual HUD prompt if standing next to a landed unlooted airdrop. */
  [[nodiscard]] std::string nearestAirdropPrompt(const Vec3& player_pos,
                                                 double max_dist_m = 3.2) const;

  /**
   * Steps cameras, turrets (powered automatically by `iw.isFloorPowered(...)`),
   * airdrop descent, and boss squad defeat detection.
   */
  SecurityEventTickOutput step(double dt_s,
                               const Vec3& player_pos,
                               bool player_alive,
                               bool player_in_safe_zone,
                               double stealth_visibility_scale,
                               const spatial::Bvh3D& bvh,
                               const InteractiveWorldSystem& iw,
                               net::AuthoritativeCellWorld* world = nullptr);

  [[nodiscard]] const std::vector<SecurityCamera>& cameras() const noexcept { return cameras_; }
  [[nodiscard]] const std::vector<AutoTurret>& turrets() const noexcept { return turrets_; }
  [[nodiscard]] const AirdropSupplyEvent& airdrop() const noexcept { return airdrop_; }
  [[nodiscard]] const BossPatrolEvent& bossEvent() const noexcept { return boss_; }
  [[nodiscard]] std::size_t activeCameraCount() const noexcept;
  [[nodiscard]] std::size_t activeTurretCount() const noexcept;
  [[nodiscard]] Vec3 defaultAirdropPad() const noexcept { return default_airdrop_pad_; }

 private:
  std::uint32_t next_cam_id_ = 1;
  std::uint32_t next_turret_id_ = 1;
  std::uint32_t next_event_id_ = 1;
  Vec3 default_airdrop_pad_{0.0, 0.0, -18.0};
  std::vector<SecurityCamera> cameras_;
  std::vector<AutoTurret> turrets_;
  AirdropSupplyEvent airdrop_{};
  BossPatrolEvent boss_{};
};

}  // namespace shooter::gameplay
