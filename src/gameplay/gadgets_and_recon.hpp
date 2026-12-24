// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// FPV Recon Drone (BVH-Colliding Flying Scout + Auto-Spotter)
// ---------------------------------------------------------------------------

struct FpvReconDrone {
  bool active = false;
  Vec3 position{};
  Vec3 velocity{};
  double yaw_rad = 0.0;
  double pitch_rad = -0.18;
  double battery_ratio = 1.0;  // [0..1], drains in flight, recharges when recalled
  double max_range_m = 65.0;
  std::vector<EntityId> spotted_entities;
};

// ---------------------------------------------------------------------------
// Laser Rangefinder Binoculars & Thermal Vision Overlay
// ---------------------------------------------------------------------------

struct BinocularsState {
  bool active = false;
  double zoom_level = 4.0;          // 2.0x, 4.0x, 8.0x
  bool thermal_active = false;      // toggled via F9 or N inside binoculars
  double measured_distance_m = 0.0;
  double recommended_zeroing_m = 100.0;
  std::string target_label;
  Vec3 aim_point{};
};

// ---------------------------------------------------------------------------
// Laser Tripwire Mines & Remote C4 Breaching Charges
// ---------------------------------------------------------------------------

struct TripwireMine {
  std::uint32_t mine_id = 0;
  Vec3 anchor_pos{};
  Vec3 beam_end_pos{};
  std::uint8_t owner_team = 0;
  double hp = 20.0;
  bool armed = true;
  bool detonated = false;
  double blast_radius_m = 4.8;
  double blast_damage = 115.0;
};

struct RemoteC4Charge {
  std::uint32_t charge_id = 0;
  Vec3 position{};
  Vec3 surface_normal{0.0, 1.0, 0.0};
  std::uint32_t attached_door_id = 0;  // breaches even keycard-locked doors on detonation
  std::uint8_t owner_team = 0;
  bool armed = true;
  bool detonated = false;
  double blast_radius_m = 6.5;
  double blast_damage = 165.0;
};

// ---------------------------------------------------------------------------
// Destructible Ceiling Light Fixtures (Shootable Lights -> Corridor Darkness)
// ---------------------------------------------------------------------------

struct DestructibleLightFixture {
  std::uint32_t light_id = 0;
  int floor_index = 0;
  Vec3 position{};
  std::uint32_t color_hex = 0xfff0d4u;
  double base_intensity = 1.15;
  double radius_m = 12.0;
  double hp = 15.0;
  bool destroyed = false;
};

struct GadgetDetonationEvent {
  Vec3 position{};
  double radius_m = 5.0;
  bool is_c4 = false;
  std::string summary;
};

struct GadgetTickOutput {
  std::vector<GadgetDetonationEvent> detonations;
  std::vector<std::string> log_messages;
  bool light_shattered = false;
  Vec3 shattered_light_pos{};
  std::size_t newly_spotted_count = 0;
};

/**
 * Orchestrates Step-13 tactical gadgets & destructible lighting:
 * - FPV Recon Drone with BVH sphere collision and enemy auto-spotting
 * - Laser Rangefinder Binoculars (`binoculars.glb`) + Thermal mode
 * - Laser Tripwire Mines and Remote C4 Breachers (breaks locked doors & turrets)
 * - Shootable ceiling lights dimming corridors and boosting stealth
 */
class GadgetsAndReconSystem {
 public:
  void clear();

  /** Spawns default ceiling light fixtures across discovered floor bands. */
  void spawnDefaultLights(const Vec3& spawn_pos, const std::vector<double>& floor_ys);

  // --- FPV Recon Drone ---
  bool toggleDrone(const Vec3& operator_pos, double operator_yaw_rad);
  void recallDrone();
  void stepDrone(double dt_s,
                 const Vec3& operator_pos,
                 double move_fwd,
                 double move_right,
                 double move_up,
                 double dyaw_rad,
                 double dpitch_rad,
                 const spatial::Bvh3D& bvh,
                 const net::AuthoritativeCellWorld* world,
                 GadgetTickOutput* out = nullptr);

  // --- Binoculars & Thermal ---
  void toggleBinoculars() noexcept;
  void cycleBinocularsZoom() noexcept;
  void toggleThermal() noexcept;
  void updateBinocularsRangefinder(const Vec3& eye_pos,
                                   const Vec3& look_dir,
                                   const spatial::Bvh3D& bvh,
                                   const net::AuthoritativeCellWorld* world) noexcept;

  // --- Tripwire Mines & Remote C4 ---
  std::uint32_t placeTripwireMine(const Vec3& player_pos,
                                  double yaw_rad,
                                  const spatial::Bvh3D& bvh,
                                  std::uint8_t owner_team = 0,
                                  std::string* out_log = nullptr);

  std::uint32_t plantC4Charge(const Vec3& eye_pos,
                              const Vec3& look_dir,
                              const spatial::Bvh3D& bvh,
                              const InteractiveWorldSystem* iw = nullptr,
                              std::uint8_t owner_team = 0,
                              std::string* out_log = nullptr);

  GadgetTickOutput detonateArmedC4(const spatial::Bvh3D& bvh,
                                   InteractiveWorldSystem* iw = nullptr,
                                   SecurityAndEventsSystem* sec = nullptr,
                                   net::AuthoritativeCellWorld* world = nullptr);

  void addInventoryCharges(int tripwires, int c4_charges) noexcept;

  // --- Destructible Lights & Bullet Hits ---
  std::uint32_t addLightFixture(const DestructibleLightFixture& light);

  /** Ray-tests bullets against ceiling lights and armed tripwire mines. */
  bool applyBulletHit(const Vec3& ray_origin,
                      const Vec3& ray_dir,
                      double max_t,
                      double damage,
                      const spatial::Bvh3D& bvh,
                      net::AuthoritativeCellWorld* world,
                      GadgetTickOutput* out = nullptr);

  /** Evaluates tripwire triggers & drone battery recharge when recalled. */
  GadgetTickOutput stepWorld(double dt_s,
                             const spatial::Bvh3D& bvh,
                             net::AuthoritativeCellWorld* world = nullptr);

  /** Returns extra stealth darkness bonus [0..0.38] near shattered ceiling lights. */
  [[nodiscard]] double brokenLightDarknessBonus(const Vec3& pos) const noexcept;

  [[nodiscard]] const FpvReconDrone& drone() const noexcept { return drone_; }
  [[nodiscard]] const BinocularsState& binoculars() const noexcept { return binos_; }
  [[nodiscard]] const std::vector<TripwireMine>& tripwires() const noexcept { return tripwires_; }
  [[nodiscard]] const std::vector<RemoteC4Charge>& c4Charges() const noexcept { return c4_charges_; }
  [[nodiscard]] const std::vector<DestructibleLightFixture>& lights() const noexcept { return lights_; }
  [[nodiscard]] int tripwireAmmo() const noexcept { return tripwire_ammo_; }
  [[nodiscard]] int c4Ammo() const noexcept { return c4_ammo_; }
  [[nodiscard]] bool hasArmedC4() const noexcept;
  [[nodiscard]] std::size_t intactLightCount() const noexcept;

 private:
  FpvReconDrone drone_{};
  BinocularsState binos_{};
  int tripwire_ammo_ = 2;
  int c4_ammo_ = 2;
  std::uint32_t next_mine_id_ = 1;
  std::uint32_t next_c4_id_ = 1;
  std::uint32_t next_light_id_ = 1;
  std::vector<TripwireMine> tripwires_;
  std::vector<RemoteC4Charge> c4_charges_;
  std::vector<DestructibleLightFixture> lights_;

  void applyBlastDamage(const Vec3& center,
                        double radius_m,
                        double max_damage,
                        const spatial::Bvh3D& bvh,
                        net::AuthoritativeCellWorld* world);
};

}  // namespace shooter::gameplay
