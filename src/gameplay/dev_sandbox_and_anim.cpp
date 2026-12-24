// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/dev_sandbox_and_anim.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] Vec3 yawForward(double yaw_rad) noexcept {
  return {-std::sin(yaw_rad), 0.0, -std::cos(yaw_rad)};
}

[[nodiscard]] std::string_view groundWeaponDisplayName(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 1:
      return "CARBINE 5.56";
    case 2:
      return "PISTOL 9MM";
    case 3:
      return "DMR 7.62";
    case 4:
      return "BOLT RIFLE 7.62";
    case 5:
      return "SHOTGUN 12G";
    case 6:
      return "SMG 9MM";
    case 7:
      return "40MM LAUNCHER";
    default:
      return "UNKNOWN WEAPON";
  }
}

[[nodiscard]] bool isHolsterSlot(WeaponMountSlot slot) noexcept {
  return slot == WeaponMountSlot::BackLeft || slot == WeaponMountSlot::BackRight ||
         slot == WeaponMountSlot::BackpackSide || slot == WeaponMountSlot::ChestRig;
}

constexpr WeaponMountSlot kHolsterSlots[] = {
    WeaponMountSlot::BackLeft,
    WeaponMountSlot::BackRight,
    WeaponMountSlot::BackpackSide,
    WeaponMountSlot::ChestRig,
};

}  // namespace

const char* weaponMountSlotName(WeaponMountSlot slot) noexcept {
  switch (slot) {
    case WeaponMountSlot::ActiveHands:
      return "HANDS";
    case WeaponMountSlot::BackLeft:
      return "BACK LEFT";
    case WeaponMountSlot::BackRight:
      return "BACK RIGHT";
    case WeaponMountSlot::BackpackSide:
      return "PACK SIDE";
    case WeaponMountSlot::ChestRig:
      return "CHEST RIG";
  }
  return "HANDS";
}

WeaponMountTransform defaultMountTransform(WeaponMountSlot slot) noexcept {
  switch (slot) {
    case WeaponMountSlot::ActiveHands:
      return WeaponMountTransform{Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, 0.0}};
    case WeaponMountSlot::BackLeft:
      return WeaponMountTransform{Vec3{-0.18, 0.14, 0.19}, Vec3{0.20, 0.12, 1.32}};
    case WeaponMountSlot::BackRight:
      return WeaponMountTransform{Vec3{0.18, 0.14, 0.19}, Vec3{-0.20, -0.12, -1.32}};
    case WeaponMountSlot::BackpackSide:
      return WeaponMountTransform{Vec3{0.29, 0.08, 0.28}, Vec3{0.08, 0.0, 1.54}};
    case WeaponMountSlot::ChestRig:
      return WeaponMountTransform{Vec3{0.02, 0.02, -0.22}, Vec3{-0.16, 1.57, 0.34}};
  }
  return WeaponMountTransform{};
}

// ---------------------------------------------------------------------------
// WeaponMountLoadout
// ---------------------------------------------------------------------------

WeaponMountSlot WeaponMountLoadout::findFreeHolsterSlot(WeaponMountSlot preferred) const noexcept {
  auto isOccupied = [this](WeaponMountSlot candidate) {
    for (const CarriedWeaponEntry& entry : entries_) {
      if (entry.mount_slot == candidate) {
        return true;
      }
    }
    return false;
  };

  if (isHolsterSlot(preferred) && !isOccupied(preferred)) {
    return preferred;
  }
  for (WeaponMountSlot slot : kHolsterSlots) {
    if (!isOccupied(slot)) {
      return slot;
    }
  }
  return isHolsterSlot(preferred) ? preferred : WeaponMountSlot::BackLeft;
}

void WeaponMountLoadout::initDefault() {
  entries_.clear();
  entries_.reserve(4);
  active_weapon_id_ = 4;
  preferred_holster_slot_ = WeaponMountSlot::BackLeft;

  entries_.push_back(CarriedWeaponEntry{4, WeaponMountSlot::ActiveHands, "BOLT RIFLE 7.62"});
  entries_.push_back(CarriedWeaponEntry{1, WeaponMountSlot::BackLeft, "CARBINE 5.56"});
  entries_.push_back(CarriedWeaponEntry{5, WeaponMountSlot::BackpackSide, "SHOTGUN 12G"});
  entries_.push_back(CarriedWeaponEntry{6, WeaponMountSlot::ChestRig, "SMG 9MM"});
}

void WeaponMountLoadout::setActiveWeapon(std::uint16_t weapon_id) {
  if (entries_.empty()) {
    initDefault();
  }

  std::size_t target_idx = entries_.size();
  for (std::size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].weapon_id == weapon_id) {
      target_idx = i;
      break;
    }
  }

  if (target_idx >= entries_.size()) {
    // Weapon is not yet carried: promote current active weapon to a holster slot first.
    for (CarriedWeaponEntry& entry : entries_) {
      if (entry.mount_slot == WeaponMountSlot::ActiveHands) {
        entry.mount_slot = findFreeHolsterSlot(preferred_holster_slot_);
        break;
      }
    }
    const std::string label(groundWeaponDisplayName(weapon_id));
    entries_.push_back(CarriedWeaponEntry{weapon_id, WeaponMountSlot::ActiveHands, label});
    active_weapon_id_ = weapon_id;
    return;
  }

  if (entries_[target_idx].mount_slot == WeaponMountSlot::ActiveHands) {
    active_weapon_id_ = weapon_id;
    return;
  }

  // Swap holster slot between previous active weapon and newly selected weapon.
  const WeaponMountSlot target_prev_slot = entries_[target_idx].mount_slot;
  entries_[target_idx].mount_slot = WeaponMountSlot::ActiveHands;
  for (CarriedWeaponEntry& entry : entries_) {
    if (entry.mount_slot == WeaponMountSlot::ActiveHands && entry.weapon_id != weapon_id) {
      entry.mount_slot = target_prev_slot;
      break;
    }
  }
  active_weapon_id_ = weapon_id;
}

void WeaponMountLoadout::assignStowedMountSlot(std::uint16_t weapon_id, WeaponMountSlot slot) {
  if (entries_.empty()) {
    initDefault();
  }

  if (slot == WeaponMountSlot::ActiveHands) {
    setActiveWeapon(weapon_id);
    return;
  }

  std::size_t target_idx = entries_.size();
  for (std::size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].weapon_id == weapon_id) {
      target_idx = i;
      break;
    }
  }

  if (target_idx >= entries_.size()) {
    // Add new weapon if the requested stowed slot is free; otherwise evict its occupant to a free slot.
    if (findFreeHolsterSlot(slot) == slot) {
      const std::string label(groundWeaponDisplayName(weapon_id));
      entries_.push_back(CarriedWeaponEntry{weapon_id, slot, label});
      return;
    }
    const WeaponMountSlot displaced_slot = findFreeHolsterSlot(preferred_holster_slot_);
    for (CarriedWeaponEntry& entry : entries_) {
      if (entry.mount_slot == slot) {
        entry.mount_slot = displaced_slot;
        break;
      }
    }
    const std::string label(groundWeaponDisplayName(weapon_id));
    entries_.push_back(CarriedWeaponEntry{weapon_id, slot, label});
    return;
  }

  if (entries_[target_idx].mount_slot == slot) {
    return;
  }

  const WeaponMountSlot old_slot = entries_[target_idx].mount_slot;

  // If another weapon currently occupies the requested stowed slot, relocate it cleanly.
  for (CarriedWeaponEntry& entry : entries_) {
    if (entry.weapon_id != weapon_id && entry.mount_slot == slot) {
      if (old_slot != WeaponMountSlot::ActiveHands) {
        entry.mount_slot = old_slot;
      } else {
        entry.mount_slot = findFreeHolsterSlot(preferred_holster_slot_);
      }
      break;
    }
  }

  entries_[target_idx].mount_slot = slot;
  if (old_slot == WeaponMountSlot::ActiveHands) {
    active_weapon_id_ = 0;
    for (const CarriedWeaponEntry& entry : entries_) {
      if (entry.mount_slot == WeaponMountSlot::ActiveHands) {
        active_weapon_id_ = entry.weapon_id;
        break;
      }
    }
  }
}

void WeaponMountLoadout::setPrimaryHolsterSlot(WeaponMountSlot slot) {
  if (!isHolsterSlot(slot)) {
    return;
  }
  if (entries_.empty()) {
    initDefault();
  }
  preferred_holster_slot_ = slot;

  // Select the most recently stowed non-active weapon as the primary sling weapon.
  std::size_t primary_idx = entries_.size();
  for (std::size_t i = entries_.size(); i > 0; --i) {
    if (entries_[i - 1].mount_slot != WeaponMountSlot::ActiveHands) {
      primary_idx = i - 1;
      break;
    }
  }
  if (primary_idx >= entries_.size()) {
    return;
  }

  if (entries_[primary_idx].mount_slot == slot) {
    return;
  }

  const WeaponMountSlot old_slot = entries_[primary_idx].mount_slot;
  for (CarriedWeaponEntry& entry : entries_) {
    if (entry.mount_slot == slot) {
      entry.mount_slot = old_slot;
      break;
    }
  }
  entries_[primary_idx].mount_slot = slot;
}

void WeaponMountLoadout::equipPickedUpWeapon(std::uint16_t weapon_id) {
  if (entries_.empty()) {
    initDefault();
  }

  const WeaponMountSlot stow_preferred =
      isHolsterSlot(preferred_holster_slot_) ? preferred_holster_slot_ : WeaponMountSlot::BackLeft;

  std::size_t target_idx = entries_.size();
  for (std::size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].weapon_id == weapon_id) {
      target_idx = i;
      break;
    }
  }

  if (target_idx < entries_.size() && entries_[target_idx].mount_slot == WeaponMountSlot::ActiveHands) {
    active_weapon_id_ = weapon_id;
    return;
  }

  // Determine a unique stow slot for the prior active weapon, evicting any occupant if needed.
  WeaponMountSlot stow_slot = stow_preferred;
  if (target_idx < entries_.size() && entries_[target_idx].mount_slot == stow_preferred) {
    // Target carried weapon itself sits on stow_preferred; swap its slot with old active cleanly.
    stow_slot = stow_preferred;
  } else {
    std::size_t occupant_idx = entries_.size();
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      if (entries_[i].weapon_id != weapon_id && entries_[i].mount_slot == stow_preferred) {
        occupant_idx = i;
        break;
      }
    }
    if (occupant_idx < entries_.size()) {
      WeaponMountSlot fallback = WeaponMountSlot::BackLeft;
      for (WeaponMountSlot candidate : kHolsterSlots) {
        if (candidate == stow_preferred) {
          continue;
        }
        bool occupied = false;
        for (const CarriedWeaponEntry& entry : entries_) {
          if (entry.mount_slot == candidate) {
            occupied = true;
            break;
          }
        }
        if (!occupied) {
          fallback = candidate;
          break;
        }
      }
      entries_[occupant_idx].mount_slot = fallback;
    }
  }

  if (target_idx < entries_.size()) {
    entries_[target_idx].mount_slot = WeaponMountSlot::ActiveHands;
  } else {
    const std::string label(groundWeaponDisplayName(weapon_id));
    entries_.push_back(CarriedWeaponEntry{weapon_id, WeaponMountSlot::ActiveHands, label});
  }

  for (CarriedWeaponEntry& entry : entries_) {
    if (entry.weapon_id != weapon_id && entry.mount_slot == WeaponMountSlot::ActiveHands) {
      entry.mount_slot = stow_slot;
      break;
    }
  }
  active_weapon_id_ = weapon_id;
}

// ---------------------------------------------------------------------------
// GroundWeaponRegistry
// ---------------------------------------------------------------------------

void GroundWeaponRegistry::clear() {
  next_id_ = 1;
  items_.clear();
}

std::uint32_t GroundWeaponRegistry::spawnGroundWeapon(std::uint16_t weapon_id,
                                                      const Vec3& pos,
                                                      double yaw_rad) {
  GroundWeaponItem item{};
  item.ground_id = next_id_++;
  item.weapon_id = weapon_id;
  item.label = std::string(groundWeaponDisplayName(weapon_id));
  item.position = pos;
  item.yaw_rad = yaw_rad;
  item.picked_up = false;
  items_.push_back(std::move(item));
  return items_.back().ground_id;
}

void GroundWeaponRegistry::spawnDefaultTestWeapons(const Vec3& camp_center) {
  clear();
  items_.reserve(4);
  spawnGroundWeapon(5, camp_center + Vec3{-2.4, 0.0, -2.0}, 0.35);
  spawnGroundWeapon(1, camp_center + Vec3{2.4, 0.0, -2.0}, -0.40);
  spawnGroundWeapon(6, camp_center + Vec3{-1.4, 0.0, -3.5}, 0.72);
  spawnGroundWeapon(7, camp_center + Vec3{1.6, 0.0, -3.5}, -0.65);
}

const GroundWeaponItem* GroundWeaponRegistry::findNearest(const Vec3& player_pos,
                                                          double max_dist_m) const noexcept {
  if (max_dist_m < 0.0) {
    return nullptr;
  }
  const GroundWeaponItem* best = nullptr;
  double best_dist_sq = std::numeric_limits<double>::infinity();
  for (const GroundWeaponItem& item : items_) {
    if (item.picked_up) {
      continue;
    }
    const double dist = distance(player_pos, item.position);
    if (dist <= max_dist_m && dist < best_dist_sq) {
      best_dist_sq = dist;
      best = &item;
    }
  }
  return best;
}

bool GroundWeaponRegistry::markPickedUp(std::uint32_t ground_id) {
  for (GroundWeaponItem& item : items_) {
    if (item.ground_id == ground_id) {
      if (item.picked_up) {
        return false;
      }
      item.picked_up = true;
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Vaultable Fence Geometry & BVH Vault Probe
// ---------------------------------------------------------------------------

void appendVaultableFenceTriangles(std::vector<spatial::Triangle>& out,
                                   const VaultableFence& fence,
                                   EntityId object_id) {
  spatial::appendBoxTriangles(out,
                              fence.center,
                              fence.half_extents,
                              object_id,
                              CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete,
                              fence.half_extents.z * 2.0);
}

VaultProbeResult probeVaultAhead(const Vec3& player_pos,
                                 double yaw_rad,
                                 const spatial::Bvh3D& bvh) noexcept {
  VaultProbeResult result{};
  result.can_vault = false;
  if (bvh.empty()) {
    return result;
  }

  const Vec3 forward = yawForward(yaw_rad);

  // 1. Cast waist ray from +0.58 m along forward for t in [0.15, 1.55].
  RayQuery waist_query{};
  waist_query.origin = player_pos + Vec3{0.0, 0.58, 0.0};
  waist_query.dir = forward;
  waist_query.t_min = 0.15;
  waist_query.t_max = 1.55;
  waist_query.layer_mask = CollisionLayer::kAll;
  const RayHit waist_hit = bvh.raycast(waist_query);
  if (!waist_hit.hit) {
    return result;
  }

  // 2. Cast chest/head clearance ray from +1.58 m along forward for t in [0.10, 2.25].
  RayQuery head_query{};
  head_query.origin = player_pos + Vec3{0.0, 1.58, 0.0};
  head_query.dir = forward;
  head_query.t_min = 0.10;
  head_query.t_max = 2.25;
  head_query.layer_mask = CollisionLayer::kAll;
  if (bvh.raycast(head_query).hit) {
    return result;
  }

  // 3. Probe obstacle top height from hit_point + forward * 0.14 + {0, 1.45, 0} down 2.2 m.
  const Vec3 top_point = waist_hit.point + forward * 0.14;
  RayQuery top_query{};
  top_query.origin = top_point + Vec3{0.0, 1.45, 0.0};
  top_query.dir = Vec3{0.0, -1.0, 0.0};
  top_query.t_min = 0.0;
  top_query.t_max = 2.2;
  top_query.layer_mask = CollisionLayer::kAll;
  const RayHit top_hit = bvh.raycast(top_query);
  if (!top_hit.hit) {
    return result;
  }

  const double obstacle_height_m = top_hit.point.y - player_pos.y;
  if (obstacle_height_m < 0.42 || obstacle_height_m > 1.45) {
    return result;
  }

  // 4. Probe far-side landing floor from player_pos + forward * (waist_hit.t + 1.15) + {0, 1.9, 0} down 3.5 m.
  RayQuery land_query{};
  land_query.origin =
      player_pos + forward * (waist_hit.t + 1.15) + Vec3{0.0, 1.9, 0.0};
  land_query.dir = Vec3{0.0, -1.0, 0.0};
  land_query.t_min = 0.0;
  land_query.t_max = 3.5;
  land_query.layer_mask = CollisionLayer::kAll;
  const RayHit land_hit = bvh.raycast(land_query);
  if (!land_hit.hit || land_hit.normal.y < 0.65) {
    return result;
  }

  const double landing_y = land_hit.point.y;
  if (landing_y < player_pos.y - 1.4 || landing_y > player_pos.y + 1.2) {
    return result;
  }

  result.can_vault = true;
  result.start_pos = player_pos;
  result.apex_pos = Vec3{top_point.x, top_hit.point.y + 0.32, top_point.z};
  result.landing_pos = Vec3{land_hit.point.x, land_hit.point.y, land_hit.point.z};
  result.obstacle_height_m = obstacle_height_m;
  return result;
}

// ---------------------------------------------------------------------------
// PlayerActionAnimController
// ---------------------------------------------------------------------------

void PlayerActionAnimController::reset() {
  state_ = CharacterActionAnimState{};
}

bool PlayerActionAnimController::startPickupFloorWeapon(const GroundWeaponItem& item) {
  if (item.picked_up) {
    return false;
  }
  state_ = CharacterActionAnimState{};
  state_.action = CharacterAnimAction::PickupFloorWeapon;
  state_.duration_s = 0.72;
  state_.pickup_target = item.position;
  state_.pending_ground_weapon_id = item.ground_id;
  state_.pending_weapon_id = item.weapon_id;
  state_.grab_applied = false;
  return true;
}

bool PlayerActionAnimController::startVault(const VaultProbeResult& probe) {
  if (!probe.can_vault) {
    return false;
  }
  state_ = CharacterActionAnimState{};
  state_.action = CharacterAnimAction::VaultFence;
  state_.duration_s = 0.66;
  state_.vault_start = probe.start_pos;
  state_.vault_apex = probe.apex_pos;
  state_.vault_end = probe.landing_pos;
  return true;
}

bool PlayerActionAnimController::startSyntheticVaultPreview(const Vec3& player_pos,
                                                            double yaw_rad) {
  const Vec3 forward = yawForward(yaw_rad);
  state_ = CharacterActionAnimState{};
  state_.action = CharacterAnimAction::VaultFence;
  state_.duration_s = 0.66;
  state_.vault_start = player_pos;
  state_.vault_end = Vec3{
      player_pos.x + forward.x * 1.8,
      player_pos.y,
      player_pos.z + forward.z * 1.8,
  };
  state_.vault_apex = Vec3{
      player_pos.x + forward.x * 0.9,
      player_pos.y + 1.15,
      player_pos.z + forward.z * 0.9,
  };
  return true;
}

bool PlayerActionAnimController::startSyntheticPickupPreview(const Vec3& player_pos,
                                                             double yaw_rad,
                                                             std::uint16_t weapon_id) {
  const Vec3 forward = yawForward(yaw_rad);
  state_ = CharacterActionAnimState{};
  state_.action = CharacterAnimAction::PickupFloorWeapon;
  state_.duration_s = 0.72;
  state_.pickup_target = Vec3{
      player_pos.x + forward.x * 0.9,
      player_pos.y + 0.06,
      player_pos.z + forward.z * 0.9,
  };
  state_.pending_ground_weapon_id = 0;
  state_.pending_weapon_id = weapon_id;
  state_.grab_applied = false;
  return true;
}

bool PlayerActionAnimController::startReloadPreview() {
  state_ = CharacterActionAnimState{};
  state_.action = CharacterAnimAction::ReloadPreview;
  state_.duration_s = 1.10;
  return true;
}

ActionAnimStepOutput PlayerActionAnimController::step(double dt_s) {
  ActionAnimStepOutput out{};
  if (state_.action == CharacterAnimAction::None) {
    return out;
  }

  state_.elapsed_s += std::max(0.0, dt_s);
  const double t = state_.normalizedProgress();
  const double sin_pi_t = std::sin(kPi * t);

  switch (state_.action) {
    case CharacterAnimAction::VaultFence: {
      const double u = t * t * (3.0 - 2.0 * t);
      const double om = 1.0 - u;
      out.position_override = true;
      out.new_pos = state_.vault_start * (om * om) + state_.vault_apex * (2.0 * om * u) +
                    state_.vault_end * (u * u);
      out.fp_camera_dip_m = -0.14 * sin_pi_t;
      out.fp_camera_roll_rad = 0.14 * sin_pi_t;
      break;
    }
    case CharacterAnimAction::PickupFloorWeapon: {
      out.fp_camera_dip_m = -0.42 * sin_pi_t;
      if (t >= 0.48 && !state_.grab_applied) {
        state_.grab_applied = true;
        out.pickup_grab_now = true;
        out.grabbed_ground_id = state_.pending_ground_weapon_id;
        out.grabbed_weapon_id = state_.pending_weapon_id;
      }
      break;
    }
    case CharacterAnimAction::ReloadPreview:
    case CharacterAnimAction::None:
      break;
  }

  if (state_.elapsed_s >= state_.duration_s) {
    state_.action = CharacterAnimAction::None;
  }

  return out;
}

const char* PlayerActionAnimController::activeActionLabel() const noexcept {
  switch (state_.action) {
    case CharacterAnimAction::None:
      return "";
    case CharacterAnimAction::PickupFloorWeapon:
      return "PICKUP WEAPON";
    case CharacterAnimAction::VaultFence:
      return "VAULT FENCE";
    case CharacterAnimAction::ReloadPreview:
      return "RELOAD PREVIEW";
  }
  return "";
}

}  // namespace shooter::gameplay
