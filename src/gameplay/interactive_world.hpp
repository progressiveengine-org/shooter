// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "spatial/portal_culler.h"
#endif

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Interactive Doors (Open / Close / Keycard Lock / Breach + Portal Sync)
// ---------------------------------------------------------------------------

struct InteractiveDoor {
  std::uint32_t door_id = 0;
  std::uint32_t portal_id = 0;  // optional link to fs::spatial::PortalCuller
  std::string label = "SECURITY DOOR";
  Vec3 hinge_pos{};
  Vec3 half_extents{0.62, 1.15, 0.08};
  double base_yaw_rad = 0.0;
  double open_angle_rad = 0.0;   // animated [0 .. 1.62 rad]
  double target_angle_rad = 0.0;
  bool is_open = false;
  bool locked = false;
  bool breached = false;
  std::uint16_t required_keycard_id = 0;
};

// ---------------------------------------------------------------------------
// Floor Electrical Breaker Switches (Lights On/Off -> Darkness Stealth Bonus)
// ---------------------------------------------------------------------------

struct PowerBreakerBox {
  std::uint32_t breaker_id = 0;
  int floor_index = 0;
  std::string label = "FLOOR BREAKER";
  Vec3 position{};
  double min_y = -2.0;
  double max_y = 3.0;
  bool power_on = true;
};

// ---------------------------------------------------------------------------
// Toxic / Radiation / Electrical Hazard Zones + Wearable Gas Mask
// ---------------------------------------------------------------------------

enum class HazardKind : std::uint8_t {
  ToxicGas = 0,
  Radiation = 1,
  ElectricAnomaly = 2,
};

struct HazardZone {
  std::uint32_t hazard_id = 0;
  HazardKind kind = HazardKind::ToxicGas;
  std::string label = "TOXIC GAS POCKET";
  Vec3 center{};
  double radius_m = 4.5;
  double dps = 11.0;
};

struct GasMaskState {
  bool owned = true;
  bool equipped = false;
  double filter_ratio = 1.0;  // [0..1], drains slowly while protecting inside hazards
};

struct HazardSampleResult {
  bool in_hazard = false;
  HazardKind kind = HazardKind::ToxicGas;
  double intensity = 0.0;      // [0..1] proximity/core intensity for Geiger clicks & HUD
  double damage_this_tick = 0.0;
  bool geiger_click_now = false;
  std::string label;
};

class InteractiveWorldSystem {
 public:
  void clear();

  /** Spawns default doors, floor power breakers, and hazard zones relative to `spawn_pos`. */
  void spawnDefaultProps(const Vec3& spawn_pos);

  std::uint32_t addDoor(const InteractiveDoor& door);
  std::uint32_t addBreaker(const PowerBreakerBox& breaker);
  std::uint32_t addHazard(const HazardZone& hazard);

  void grantKeycard(std::uint16_t keycard_id);
  [[nodiscard]] bool hasKeycard(std::uint16_t keycard_id) const noexcept;

  /** Interacts with nearest door or breaker within `max_dist_m`. Returns human-readable log or empty. */
  std::string interactNearest(const Vec3& player_pos,
                              double max_dist_m = 2.8,
                              bool force_breach = false,
                              std::uint32_t* out_door_id = nullptr,
                              std::uint32_t* out_breaker_id = nullptr);

  /** Builds a contextual HUD prompt if standing near a door or power breaker. */
  [[nodiscard]] std::string nearestInteractPrompt(const Vec3& player_pos,
                                                  double max_dist_m = 2.8) const;

  bool toggleDoorById(std::uint32_t door_id, bool force_breach = false);
  bool toggleBreakerById(std::uint32_t breaker_id);

  /** Advances door hinge animations and updates optional `PortalCuller` gates. */
  void step(double dt_s
#if SH_HAS_PROGRESSIVE_ENGINE
            , fs::spatial::PortalCuller* portal_culler = nullptr
#endif
  );

  /** Evaluates hazard exposure at `pos`, drains active gas mask filter, and emits Geiger clicks. */
  HazardSampleResult sampleHazards(const Vec3& pos,
                                   double dt_s,
                                   GasMaskState& gas_mask);

  /** Returns extra darkness penalty [0..0.65] when the floor breaker covering `pos.y` is OFF. */
  [[nodiscard]] double floorPowerDarknessBonus(const Vec3& pos) const noexcept;
  [[nodiscard]] bool isFloorPowered(double y_m) const noexcept;

  [[nodiscard]] const std::vector<InteractiveDoor>& doors() const noexcept { return doors_; }
  [[nodiscard]] const std::vector<PowerBreakerBox>& breakers() const noexcept { return breakers_; }
  [[nodiscard]] const std::vector<HazardZone>& hazards() const noexcept { return hazards_; }

 private:
  std::uint32_t next_door_id_ = 1;
  std::uint32_t next_breaker_id_ = 1;
  std::uint32_t next_hazard_id_ = 1;
  double geiger_accum_s_ = 0.0;
  std::vector<std::uint16_t> keycards_;
  std::vector<InteractiveDoor> doors_;
  std::vector<PowerBreakerBox> breakers_;
  std::vector<HazardZone> hazards_;
};

}  // namespace shooter::gameplay
