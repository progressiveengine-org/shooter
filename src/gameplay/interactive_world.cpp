// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/interactive_world.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

// Door hinge animation and portal gate thresholds.
constexpr double kDoorMaxAngleRad = 1.62;
constexpr double kDoorOpenAngleRad = 1.52;
constexpr double kDoorBreachAngleRad = 1.62;
constexpr double kDoorAngularSpeedRadS = 4.2;
constexpr double kDoorPortalOpenThresholdRad = 0.15;

// Floor power loss darkness stealth bonus.
constexpr double kFloorDarknessBonus = 0.58;

// Hazard detector / damage tuning.
constexpr double kHazardProximityScale = 1.6;
constexpr double kHazardEdgeCoreFactor = 0.55;
constexpr double kMinHazardRadiusM = 0.05;
constexpr double kGasMaskDamageScale = 0.08;
constexpr double kGasMaskFilterDrainPerS = 0.025;
constexpr double kGasMaskMinFilterRatio = 0.01;
constexpr double kGeigerOuterHz = 2.0;
constexpr double kGeigerCoreHz = 12.0;

[[nodiscard]] Vec3 doorCenter(const InteractiveDoor& door) noexcept {
  return door.hinge_pos + Vec3{door.half_extents.x, 0.0, 0.0};
}

[[nodiscard]] bool withinBreakerSpan(const PowerBreakerBox& breaker, double y_m) noexcept {
  return y_m >= breaker.min_y && y_m <= breaker.max_y;
}

/** Outcome of a single door interaction, kept so callers can build HUD log lines. */
struct DoorToggleResult {
  bool changed = false;
  bool denied = false;  // Locked, no matching keycard, no breach requested.
  bool unlocked_with_keycard = false;
  bool breached_now = false;
  bool is_open_after = false;
};

DoorToggleResult applyDoorToggle(InteractiveDoor& door,
                                 bool force_breach,
                                 bool has_required_keycard) {
  DoorToggleResult result{};
  result.is_open_after = door.is_open;

  if (force_breach) {
    door.locked = false;
    door.breached = true;
    door.is_open = true;
    door.target_angle_rad = kDoorBreachAngleRad;
    result.changed = true;
    result.breached_now = true;
    result.is_open_after = true;
    return result;
  }

  if (door.locked) {
    if (door.required_keycard_id == 0 || !has_required_keycard) {
      result.denied = true;
      return result;
    }
    door.locked = false;
    door.is_open = true;
    door.target_angle_rad = kDoorOpenAngleRad;
    result.changed = true;
    result.unlocked_with_keycard = true;
    result.is_open_after = true;
    return result;
  }

  door.is_open = !door.is_open;
  door.target_angle_rad = door.is_open ? kDoorOpenAngleRad : 0.0;
  result.changed = true;
  result.is_open_after = door.is_open;
  return result;
}

/** Nearest door or floor breaker eligible for an `[E]` interaction. */
struct NearestInteractable {
  bool found = false;
  bool is_door = false;
  std::size_t index = 0;
  double distance_m = std::numeric_limits<double>::infinity();
};

NearestInteractable findNearestInteractable(const std::vector<InteractiveDoor>& doors,
                                            const std::vector<PowerBreakerBox>& breakers,
                                            const Vec3& player_pos,
                                            double max_dist_m) {
  NearestInteractable best{};
  const double limit_m = std::max(0.0, max_dist_m);

  for (std::size_t i = 0; i < doors.size(); ++i) {
    const double dist_m = distance(player_pos, doorCenter(doors[i]));
    if (dist_m <= limit_m && dist_m < best.distance_m) {
      best.found = true;
      best.is_door = true;
      best.index = i;
      best.distance_m = dist_m;
    }
  }
  for (std::size_t i = 0; i < breakers.size(); ++i) {
    const double dist_m = distance(player_pos, breakers[i].position);
    if (dist_m <= limit_m && dist_m < best.distance_m) {
      best.found = true;
      best.is_door = false;
      best.index = i;
      best.distance_m = dist_m;
    }
  }
  return best;
}

}  // namespace

void InteractiveWorldSystem::clear() {
  next_door_id_ = 1;
  next_breaker_id_ = 1;
  next_hazard_id_ = 1;
  geiger_accum_s_ = 0.0;
  keycards_.clear();
  doors_.clear();
  breakers_.clear();
  hazards_.clear();
}

std::uint32_t InteractiveWorldSystem::addDoor(const InteractiveDoor& door) {
  InteractiveDoor placed = door;
  if (placed.door_id == 0) {
    placed.door_id = next_door_id_++;
  } else if (placed.door_id >= next_door_id_) {
    next_door_id_ = placed.door_id + 1;
  }
  placed.open_angle_rad = std::clamp(placed.open_angle_rad, 0.0, kDoorMaxAngleRad);
  placed.target_angle_rad = std::clamp(placed.target_angle_rad, 0.0, kDoorMaxAngleRad);
  const std::uint32_t id = placed.door_id;
  doors_.push_back(std::move(placed));
  return id;
}

std::uint32_t InteractiveWorldSystem::addBreaker(const PowerBreakerBox& breaker) {
  PowerBreakerBox placed = breaker;
  if (placed.breaker_id == 0) {
    placed.breaker_id = next_breaker_id_++;
  } else if (placed.breaker_id >= next_breaker_id_) {
    next_breaker_id_ = placed.breaker_id + 1;
  }
  if (placed.min_y > placed.max_y) {
    std::swap(placed.min_y, placed.max_y);
  }
  const std::uint32_t id = placed.breaker_id;
  breakers_.push_back(std::move(placed));
  return id;
}

std::uint32_t InteractiveWorldSystem::addHazard(const HazardZone& hazard) {
  HazardZone placed = hazard;
  if (placed.hazard_id == 0) {
    placed.hazard_id = next_hazard_id_++;
  } else if (placed.hazard_id >= next_hazard_id_) {
    next_hazard_id_ = placed.hazard_id + 1;
  }
  placed.radius_m = std::max(placed.radius_m, kMinHazardRadiusM);
  placed.dps = std::max(0.0, placed.dps);
  const std::uint32_t id = placed.hazard_id;
  hazards_.push_back(std::move(placed));
  return id;
}

void InteractiveWorldSystem::spawnDefaultProps(const Vec3& spawn_pos) {
  // Rebuilding the prop layout is deterministic: only authored props are reset,
  // while already granted keycards survive a respawn of the default layout.
  doors_.clear();
  breakers_.clear();
  hazards_.clear();
  next_door_id_ = 1;
  next_breaker_id_ = 1;
  next_hazard_id_ = 1;
  geiger_accum_s_ = 0.0;

  InteractiveDoor security_door{};
  security_door.label = "SECURITY DOOR";
  security_door.portal_id = 10;
  security_door.hinge_pos = spawn_pos + Vec3{-3.8, 0.0, -6.2};
  security_door.locked = false;
  addDoor(security_door);

  InteractiveDoor armory_door{};
  armory_door.label = "LOCKED ARMORY DOOR";
  armory_door.portal_id = 20;
  armory_door.hinge_pos = spawn_pos + Vec3{3.8, 0.0, -6.2};
  armory_door.locked = true;
  armory_door.required_keycard_id = 101;
  addDoor(armory_door);

  PowerBreakerBox deck_power{};
  deck_power.label = "DECK 0 POWER BREAKER";
  deck_power.floor_index = 0;
  deck_power.position = spawn_pos + Vec3{-4.5, 0.0, -1.2};
  deck_power.min_y = spawn_pos.y - 2.0;
  deck_power.max_y = spawn_pos.y + 2.8;
  deck_power.power_on = true;
  addBreaker(deck_power);

  PowerBreakerBox upper_power{};
  upper_power.label = "UPPER DECK BREAKER";
  upper_power.floor_index = 1;
  upper_power.position = spawn_pos + Vec3{4.5, 3.2, -1.2};
  upper_power.min_y = spawn_pos.y + 2.8;
  upper_power.max_y = spawn_pos.y + 9.0;
  upper_power.power_on = true;
  addBreaker(upper_power);

  HazardZone toxic_gas{};
  toxic_gas.label = "TOXIC GAS POCKET";
  toxic_gas.kind = HazardKind::ToxicGas;
  toxic_gas.center = spawn_pos + Vec3{-9.0, 0.0, -11.5};
  toxic_gas.radius_m = 4.2;
  toxic_gas.dps = 12.0;
  addHazard(toxic_gas);

  HazardZone radiation{};
  radiation.label = "RADIATION HOTSPOT";
  radiation.kind = HazardKind::Radiation;
  radiation.center = spawn_pos + Vec3{9.0, 0.0, -11.5};
  radiation.radius_m = 4.0;
  radiation.dps = 10.0;
  addHazard(radiation);
}

void InteractiveWorldSystem::grantKeycard(std::uint16_t keycard_id) {
  if (std::find(keycards_.begin(), keycards_.end(), keycard_id) == keycards_.end()) {
    keycards_.push_back(keycard_id);
  }
}

bool InteractiveWorldSystem::hasKeycard(std::uint16_t keycard_id) const noexcept {
  return std::find(keycards_.begin(), keycards_.end(), keycard_id) != keycards_.end();
}

bool InteractiveWorldSystem::toggleDoorById(std::uint32_t door_id, bool force_breach) {
  for (InteractiveDoor& door : doors_) {
    if (door.door_id != door_id) {
      continue;
    }
    const bool has_card =
        door.required_keycard_id != 0 && hasKeycard(door.required_keycard_id);
    return applyDoorToggle(door, force_breach, has_card).changed;
  }
  return false;
}

bool InteractiveWorldSystem::toggleBreakerById(std::uint32_t breaker_id) {
  for (PowerBreakerBox& breaker : breakers_) {
    if (breaker.breaker_id != breaker_id) {
      continue;
    }
    breaker.power_on = !breaker.power_on;
    return true;
  }
  return false;
}

std::string InteractiveWorldSystem::nearestInteractPrompt(const Vec3& player_pos,
                                                          double max_dist_m) const {
  const NearestInteractable nearest =
      findNearestInteractable(doors_, breakers_, player_pos, max_dist_m);
  if (!nearest.found) {
    return {};
  }

  if (nearest.is_door) {
    const InteractiveDoor& door = doors_[nearest.index];
    if (door.locked) {
      const bool has_card =
          door.required_keycard_id != 0 && hasKeycard(door.required_keycard_id);
      if (has_card) {
        return "[E] UNLOCK " + door.label + " (KEYCARD)";
      }
      return "[E] LOCKED " + door.label + " (NEED KEYCARD / BREACH)";
    }
    return "[E] OPEN/CLOSE " + door.label;
  }

  const PowerBreakerBox& breaker = breakers_[nearest.index];
  if (breaker.power_on) {
    return "[E] CUT POWER: " + breaker.label;
  }
  return "[E] RESTORE POWER: " + breaker.label;
}

std::string InteractiveWorldSystem::interactNearest(const Vec3& player_pos,
                                                    double max_dist_m,
                                                    bool force_breach,
                                                    std::uint32_t* out_door_id,
                                                    std::uint32_t* out_breaker_id) {
  if (out_door_id != nullptr) {
    *out_door_id = 0;
  }
  if (out_breaker_id != nullptr) {
    *out_breaker_id = 0;
  }

  const NearestInteractable nearest =
      findNearestInteractable(doors_, breakers_, player_pos, max_dist_m);
  if (!nearest.found) {
    return {};
  }

  if (nearest.is_door) {
    InteractiveDoor& door = doors_[nearest.index];
    const std::uint32_t door_id = door.door_id;
    const std::string label = door.label;
    if (out_door_id != nullptr) {
      *out_door_id = door_id;
    }
    const bool has_card =
        door.required_keycard_id != 0 && hasKeycard(door.required_keycard_id);
    const DoorToggleResult outcome = applyDoorToggle(door, force_breach, has_card);
    if (outcome.denied) {
      return "DOOR SEALED: " + label + " (NEED KEYCARD OR BREACH)";
    }
    if (outcome.breached_now) {
      return "BREACHED DOOR: " + label;
    }
    if (outcome.unlocked_with_keycard) {
      return "UNLOCKED DOOR WITH KEYCARD: " + label;
    }
    return outcome.is_open_after ? ("OPENED DOOR: " + label)
                                 : ("CLOSED DOOR: " + label);
  }

  PowerBreakerBox& breaker = breakers_[nearest.index];
  const std::uint32_t breaker_id = breaker.breaker_id;
  const std::string label = breaker.label;
  if (out_breaker_id != nullptr) {
    *out_breaker_id = breaker_id;
  }
  breaker.power_on = !breaker.power_on;
  return breaker.power_on ? ("POWER RESTORED: " + label)
                          : ("POWER CUT: " + label);
}

void InteractiveWorldSystem::step(double dt_s
#if SH_HAS_PROGRESSIVE_ENGINE
                                  ,
                                  fs::spatial::PortalCuller* portal_culler
#endif
) {
  const double dt = (std::isfinite(dt_s) && dt_s > 0.0) ? dt_s : 0.0;
  const double max_delta_rad = kDoorAngularSpeedRadS * dt;

  for (InteractiveDoor& door : doors_) {
    const double target_rad = std::clamp(door.target_angle_rad, 0.0, kDoorMaxAngleRad);
    double angle_rad = std::clamp(door.open_angle_rad, 0.0, kDoorMaxAngleRad);
    const double delta_rad = target_rad - angle_rad;
    if (dt > 0.0) {
      if (std::fabs(delta_rad) <= max_delta_rad) {
        angle_rad = target_rad;
      } else {
        angle_rad += (delta_rad > 0.0) ? max_delta_rad : -max_delta_rad;
      }
    }
    door.open_angle_rad = std::clamp(angle_rad, 0.0, kDoorMaxAngleRad);

#if SH_HAS_PROGRESSIVE_ENGINE
    if (portal_culler != nullptr && door.portal_id != 0) {
      portal_culler->setPortalOpen(door.portal_id,
                                   door.open_angle_rad > kDoorPortalOpenThresholdRad);
    }
#endif
  }
}

HazardSampleResult InteractiveWorldSystem::sampleHazards(const Vec3& pos,
                                                          double dt_s,
                                                          GasMaskState& gas_mask) {
  HazardSampleResult result{};
  const double dt = (std::isfinite(dt_s) && dt_s > 0.0) ? dt_s : 0.0;

  double inside_intensity = 0.0;
  double proximity_intensity = 0.0;
  const HazardZone* inside_zone = nullptr;
  const HazardZone* proximity_zone = nullptr;
  double raw_damage = 0.0;

  for (const HazardZone& zone : hazards_) {
    const double radius_m = std::max(zone.radius_m, kMinHazardRadiusM);
    const double dist_m = distance(pos, zone.center);
    const double proximity_m = radius_m * kHazardProximityScale;
    if (dist_m > proximity_m) {
      continue;
    }
    const double intensity = std::clamp(1.0 - dist_m / proximity_m, 0.0, 1.0);
    if (intensity > proximity_intensity) {
      proximity_intensity = intensity;
      proximity_zone = &zone;
    }
    if (dist_m <= radius_m) {
      if (intensity > inside_intensity) {
        inside_intensity = intensity;
        inside_zone = &zone;
      }
      // Dose falls off mildly toward the shell so only the core deals full DPS.
      const double core_t = std::clamp(dist_m / radius_m, 0.0, 1.0);
      const double core_factor = 1.0 - (1.0 - kHazardEdgeCoreFactor) * core_t;
      raw_damage += std::max(0.0, zone.dps) * core_factor * dt;
    }
  }

  const HazardZone* displayed_zone =
      (inside_zone != nullptr) ? inside_zone : proximity_zone;
  const double displayed_intensity =
      (inside_zone != nullptr) ? inside_intensity : proximity_intensity;
  if (displayed_zone != nullptr) {
    result.kind = displayed_zone->kind;
    result.label = displayed_zone->label;
    result.intensity = displayed_intensity;
    result.in_hazard = inside_zone != nullptr;
  }

  const bool mask_active =
      gas_mask.equipped && gas_mask.filter_ratio > kGasMaskMinFilterRatio;
  if (mask_active) {
    raw_damage *= kGasMaskDamageScale;
    if (displayed_intensity > 0.0) {
      gas_mask.filter_ratio = std::max(
          0.0, gas_mask.filter_ratio -
                   dt * kGasMaskFilterDrainPerS * displayed_intensity);
    }
  }
  result.damage_this_tick = raw_damage;

  if (displayed_intensity > 0.0) {
    const double click_hz =
        kGeigerOuterHz + (kGeigerCoreHz - kGeigerOuterHz) * displayed_intensity;
    geiger_accum_s_ += dt * click_hz;
    if (geiger_accum_s_ >= 1.0) {
      result.geiger_click_now = true;
      geiger_accum_s_ -= std::floor(geiger_accum_s_);
    }
  } else {
    geiger_accum_s_ = 0.0;
  }
  return result;
}

double InteractiveWorldSystem::floorPowerDarknessBonus(const Vec3& pos) const noexcept {
  for (const PowerBreakerBox& breaker : breakers_) {
    if (!breaker.power_on && withinBreakerSpan(breaker, pos.y)) {
      return kFloorDarknessBonus;
    }
  }
  return 0.0;
}

bool InteractiveWorldSystem::isFloorPowered(double y_m) const noexcept {
  for (const PowerBreakerBox& breaker : breakers_) {
    if (withinBreakerSpan(breaker, y_m) && !breaker.power_on) {
      return false;
    }
  }
  return true;
}

}  // namespace shooter::gameplay
