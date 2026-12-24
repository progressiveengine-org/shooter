// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/inventory_and_modes.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace shooter::gameplay {

namespace {

constexpr double kPlateInsertTimeS = 1.8;
constexpr double kMedkitUseTimeS = 2.5;
constexpr float kPlateRestoreAmount = 50.0f;
constexpr float kMedkitHealAmount = 60.0f;
constexpr float kMaxVitalStat = 100.0f;
constexpr float kFullThreshold = 99.5f;
constexpr double kDominationCaptureRate = 0.25;
constexpr double kDominationScoreRate = 2.0;

std::uint16_t addClampedU16(std::uint16_t a, std::uint16_t b) noexcept {
  const std::uint32_t sum = static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b);
  const std::uint32_t max_val = std::numeric_limits<std::uint16_t>::max();
  return static_cast<std::uint16_t>(std::min(sum, max_val));
}

std::uint8_t addClampedU8(std::uint8_t a, std::uint16_t b) noexcept {
  const std::uint32_t sum = static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b);
  const std::uint32_t max_val = std::numeric_limits<std::uint8_t>::max();
  return static_cast<std::uint8_t>(std::min(sum, max_val));
}

bool isKnownAttachmentSubtype(std::uint16_t subtype, AttachmentKind& out_kind) noexcept {
  switch (static_cast<AttachmentKind>(subtype)) {
    case AttachmentKind::Suppressor:
    case AttachmentKind::RedDotOptic:
    case AttachmentKind::Scope4x:
    case AttachmentKind::ExtendedMag:
    case AttachmentKind::VerticalGrip:
    case AttachmentKind::LaserSight:
      out_kind = static_cast<AttachmentKind>(subtype);
      return true;
    case AttachmentKind::None:
    default:
      return false;
  }
}

}  // namespace

weapons::WeaponSpec applyAttachments(const weapons::WeaponSpec& base,
                                     const std::vector<AttachmentKind>& attachments,
                                     WeaponLoadoutModifiers* out_mods) noexcept {
  weapons::WeaponSpec spec = base;
  WeaponLoadoutModifiers mods{};
  mods.ads_fov_scale = base.ads_fov_scale;

  for (const AttachmentKind att : attachments) {
    switch (att) {
      case AttachmentKind::Suppressor:
        mods.sound_range_scale *= 0.40;
        mods.recoil_scale *= 0.90;
        mods.suppressed = true;
        break;
      case AttachmentKind::RedDotOptic:
        mods.ads_fov_scale = std::min(mods.ads_fov_scale, 0.72);
        mods.spread_scale *= 0.92;
        spec.ads_in_time_s *= 0.90;
        break;
      case AttachmentKind::Scope4x:
        mods.ads_fov_scale = 0.25;
        mods.spread_scale *= 0.65;
        spec.ads_in_time_s *= 1.35;
        break;
      case AttachmentKind::ExtendedMag:
        mods.bonus_mag_capacity =
            addClampedU16(mods.bonus_mag_capacity, static_cast<std::uint16_t>(15));
        spec.reload_tactical_s *= 1.12;
        spec.reload_empty_s *= 1.12;
        break;
      case AttachmentKind::VerticalGrip:
        mods.recoil_scale *= 0.78;
        mods.spread_scale *= 0.90;
        break;
      case AttachmentKind::LaserSight:
        if (!mods.has_laser_sight) {
          mods.has_laser_sight = true;
          spec.spread_hip_base_rad *= 0.62;
          spec.spread_move_penalty_rad *= 0.80;
        }
        break;
      case AttachmentKind::None:
      default:
        break;
    }
  }

  spec.mag_capacity = addClampedU16(spec.mag_capacity, mods.bonus_mag_capacity);
  spec.ads_fov_scale = mods.ads_fov_scale;

  spec.recoil_pitch_rad *= mods.recoil_scale;
  spec.recoil_yaw_std_rad *= mods.recoil_scale;

  spec.spread_hip_base_rad *= mods.spread_scale;
  spec.spread_ads_base_rad *= mods.spread_scale;
  spec.spread_move_penalty_rad *= mods.spread_scale;
  spec.spread_air_penalty_rad *= mods.spread_scale;
  spec.spread_per_shot_rad *= mods.spread_scale;
  spec.spread_max_bloom_rad *= mods.spread_scale;

  if (out_mods != nullptr) {
    *out_mods = mods;
  }
  return spec;
}

void PlayerInventory::grantDefaultKit() {
  ammo_by_caliber[1] = 120;
  ammo_by_caliber[2] = 60;
  ammo_by_caliber[3] = 40;
  ammo_by_caliber[4] = 32;
  ammo_by_caliber[5] = 6;
  armor_plates = 2;
  medkits = 1;
}

bool PlayerInventory::startInsertArmorPlate(const CharacterProxyState& ch) {
  if (!ch.alive || armor_plates == 0 || ch.armor >= kFullThreshold || using_plate || using_medkit) {
    return false;
  }
  using_plate = true;
  plate_timer_s = kPlateInsertTimeS;
  return true;
}

bool PlayerInventory::startUseMedkit(const CharacterProxyState& ch) {
  if (!ch.alive || medkits == 0 || ch.health >= kFullThreshold || using_medkit || using_plate) {
    return false;
  }
  using_medkit = true;
  medkit_timer_s = kMedkitUseTimeS;
  return true;
}

void PlayerInventory::stepConsumables(CharacterProxyState& ch, double dt_s) {
  if (!ch.alive) {
    using_plate = false;
    plate_timer_s = 0.0;
    using_medkit = false;
    medkit_timer_s = 0.0;
    return;
  }

  if (dt_s <= 0.0) {
    return;
  }

  if (using_plate) {
    plate_timer_s -= dt_s;
    if (plate_timer_s <= 0.0) {
      plate_timer_s = 0.0;
      using_plate = false;
      if (armor_plates > 0) {
        --armor_plates;
        ch.armor = std::min(kMaxVitalStat, ch.armor + kPlateRestoreAmount);
      }
    }
  }

  if (using_medkit) {
    medkit_timer_s -= dt_s;
    if (medkit_timer_s <= 0.0) {
      medkit_timer_s = 0.0;
      using_medkit = false;
      if (medkits > 0) {
        --medkits;
        ch.health = std::min(kMaxVitalStat, ch.health + kMedkitHealAmount);
      }
    }
  }
}

bool PlayerInventory::pickupItem(const LootItem& item) {
  switch (item.kind) {
    case LootItemKind::AmmoBox:
      ammo_by_caliber[item.subtype] = addClampedU16(ammo_by_caliber[item.subtype], item.quantity);
      return true;
    case LootItemKind::ArmorPlate:
      armor_plates = addClampedU8(armor_plates, item.quantity);
      return true;
    case LootItemKind::Medkit:
      medkits = addClampedU8(medkits, item.quantity);
      return true;
    case LootItemKind::Attachment: {
      AttachmentKind kind = AttachmentKind::None;
      if (!isKnownAttachmentSubtype(item.subtype, kind)) {
        return false;
      }
      if (std::find(primary_attachments.begin(), primary_attachments.end(), kind) ==
          primary_attachments.end()) {
        primary_attachments.push_back(kind);
      }
      return true;
    }
    case LootItemKind::ValuableIntel:
      backpack.push_back(item);
      return true;
    default:
      return false;
  }
}

std::uint32_t PlayerInventory::backpackValue() const noexcept {
  std::uint64_t total = 0;
  for (const LootItem& item : backpack) {
    total += static_cast<std::uint64_t>(item.value_credits) *
             static_cast<std::uint64_t>(item.quantity);
  }
  return static_cast<std::uint32_t>(total);
}

std::uint32_t WorldLootRegistry::spawnDrop(const Vec3& pos, LootItem item) {
  WorldLootDrop drop{};
  drop.drop_id = next_drop_id_++;
  drop.position = pos;
  drop.item = std::move(item);
  drop.picked_up = false;
  const std::uint32_t id = drop.drop_id;
  drops_.push_back(std::move(drop));
  return id;
}

bool WorldLootRegistry::tryPickupNearest(const Vec3& player_pos,
                                         double pickup_radius_m,
                                         PlayerInventory& inv,
                                         LootItem* out_picked) {
  WorldLootDrop* best = nullptr;
  double best_dist = std::numeric_limits<double>::infinity();

  for (WorldLootDrop& drop : drops_) {
    if (drop.picked_up) {
      continue;
    }
    const double dist = distance(player_pos, drop.position);
    if (dist <= pickup_radius_m && dist < best_dist) {
      best_dist = dist;
      best = &drop;
    }
  }

  if (best == nullptr) {
    return false;
  }
  if (!inv.pickupItem(best->item)) {
    return false;
  }
  best->picked_up = true;
  if (out_picked != nullptr) {
    *out_picked = best->item;
  }
  return true;
}

void GameModeController::initDomination(double score_limit) {
  mode_ = GameModeKind::Domination;
  score_limit_ = score_limit;
  team0_score_ = 0.0;
  team1_score_ = 0.0;
  winner_team_ = -1;
  next_zone_id_ = 1;
  capture_zones_.clear();
  extraction_zones_.clear();
}

void GameModeController::initExtraction() {
  mode_ = GameModeKind::Extraction;
  score_limit_ = 0.0;
  team0_score_ = 0.0;
  team1_score_ = 0.0;
  winner_team_ = -1;
  next_zone_id_ = 1;
  capture_zones_.clear();
  extraction_zones_.clear();
}

void GameModeController::addCaptureZone(std::string label, const Vec3& pos, double radius_m) {
  CaptureZone zone{};
  zone.id = next_zone_id_++;
  zone.label = std::move(label);
  zone.position = pos;
  zone.radius_m = radius_m;
  zone.progress = 0.0;
  zone.owner_team = -1;
  zone.contested = false;
  capture_zones_.push_back(std::move(zone));
}

void GameModeController::addExtractionZone(std::string label,
                                           const Vec3& pos,
                                           double radius_m,
                                           double hold_s) {
  ExtractionZone zone{};
  zone.id = next_zone_id_++;
  zone.label = std::move(label);
  zone.position = pos;
  zone.radius_m = radius_m;
  zone.hold_required_s = hold_s;
  extraction_zones_.push_back(std::move(zone));
}

void GameModeController::stepDomination(const std::vector<CharacterProxyState>& characters,
                                        double dt_s) {
  const double step_dt = std::max(0.0, dt_s);

  for (CaptureZone& zone : capture_zones_) {
    std::uint32_t count0 = 0;
    std::uint32_t count1 = 0;
    for (const CharacterProxyState& ch : characters) {
      if (!ch.alive) {
        continue;
      }
      if (distance(ch.position, zone.position) <= zone.radius_m) {
        if (ch.team_id == 0) {
          ++count0;
        } else if (ch.team_id == 1) {
          ++count1;
        }
      }
    }

    zone.contested = (count0 > 0 && count1 > 0);
    if (!zone.contested) {
      if (count0 > 0 && count1 == 0) {
        zone.progress += kDominationCaptureRate * static_cast<double>(count0) * step_dt;
        zone.progress = std::clamp(zone.progress, -1.0, 1.0);
      } else if (count1 > 0 && count0 == 0) {
        zone.progress -= kDominationCaptureRate * static_cast<double>(count1) * step_dt;
        zone.progress = std::clamp(zone.progress, -1.0, 1.0);
      }
    }

    if (zone.progress >= 1.0) {
      zone.owner_team = 0;
    } else if (zone.progress <= -1.0) {
      zone.owner_team = 1;
    }

    if (!zone.contested && zone.owner_team == 0) {
      team0_score_ += kDominationScoreRate * step_dt;
    } else if (!zone.contested && zone.owner_team == 1) {
      team1_score_ += kDominationScoreRate * step_dt;
    }
  }

  if (winner_team_ == -1 && score_limit_ > 0.0) {
    if (team0_score_ >= score_limit_) {
      winner_team_ = 0;
    } else if (team1_score_ >= score_limit_) {
      winner_team_ = 1;
    }
  }
}

void GameModeController::stepExtraction(
    const std::vector<CharacterProxyState>& characters,
    std::unordered_map<EntityId, PlayerInventory>& inventories,
    double dt_s,
    std::vector<ExtractionReceipt>& out_receipts) {
  const double step_dt = std::max(0.0, dt_s);

  for (ExtractionZone& zone : extraction_zones_) {
    std::vector<EntityId> inside_alive;
    inside_alive.reserve(characters.size());
    for (const CharacterProxyState& ch : characters) {
      if (ch.alive && distance(ch.position, zone.position) <= zone.radius_m) {
        inside_alive.push_back(ch.entity_id);
      }
    }

    for (auto& entry : zone.player_progress_s) {
      const EntityId pid = entry.first;
      const bool inside =
          std::find(inside_alive.begin(), inside_alive.end(), pid) != inside_alive.end();
      if (!inside) {
        entry.second = 0.0;
      }
    }

    for (const EntityId pid : inside_alive) {
      double& progress = zone.player_progress_s[pid];
      progress += step_dt;
      if (progress >= zone.hold_required_s) {
        ExtractionReceipt receipt{};
        receipt.player_id = pid;
        auto inv_it = inventories.find(pid);
        if (inv_it != inventories.end()) {
          PlayerInventory& inv = inv_it->second;
          receipt.credits_extracted = inv.backpackValue();
          receipt.items_extracted = inv.backpack.size();
          inv.extracted_credits += receipt.credits_extracted;
          inv.backpack.clear();
        }
        out_receipts.push_back(receipt);
        progress = 0.0;
      }
    }
  }
}

}  // namespace shooter::gameplay
