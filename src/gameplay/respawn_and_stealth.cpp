// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/respawn_and_stealth.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

void RespawnSystem::clear() {
  next_beacon_id_ = 1;
  beacons_.clear();
  players_.clear();
}

std::uint32_t RespawnSystem::registerBeacon(RespawnBeaconKind kind,
                                            std::string label,
                                            const Vec3& position,
                                            std::uint8_t team_id,
                                            EntityId owner_id,
                                            double cooldown_s,
                                            std::uint32_t fee_credits) {
  RespawnBeacon beacon{};
  beacon.beacon_id = next_beacon_id_++;
  beacon.kind = kind;
  beacon.label = std::move(label);
  beacon.position = position;
  beacon.team_id = team_id;
  beacon.owner_id = owner_id;
  beacon.cooldown_s = std::max(0.0, cooldown_s);
  beacon.remaining_cooldown_s = 0.0;
  beacon.active = true;
  beacon.fee_credits = fee_credits;
  const std::uint32_t id = beacon.beacon_id;
  beacons_.push_back(std::move(beacon));
  return id;
}

std::uint32_t RespawnSystem::deploySquadRallyBeacon(EntityId owner_id,
                                                    std::uint8_t team_id,
                                                    const Vec3& position,
                                                    double cooldown_s) {
  beacons_.erase(
      std::remove_if(beacons_.begin(), beacons_.end(),
                     [owner_id](const RespawnBeacon& b) noexcept {
                       return b.kind == RespawnBeaconKind::SquadRally &&
                              b.owner_id == owner_id;
                     }),
      beacons_.end());
  return registerBeacon(RespawnBeaconKind::SquadRally,
                        "SQUAD RALLY BEACON",
                        position,
                        team_id,
                        owner_id,
                        cooldown_s,
                        0u);
}

void RespawnSystem::registerPlayer(EntityId entity_id, std::string callsign) {
  PlayerLifeState state{};
  state.entity_id = entity_id;
  state.callsign = std::move(callsign);
  players_[entity_id] = std::move(state);
}

PlayerLifeState& RespawnSystem::playerState(EntityId entity_id) {
  const auto it = players_.find(entity_id);
  if (it != players_.end()) {
    return it->second;
  }
  PlayerLifeState state{};
  state.entity_id = entity_id;
  state.callsign = "PLAYER";
  auto [inserted, ok] = players_.emplace(entity_id, std::move(state));
  (void)ok;
  return inserted->second;
}

const PlayerLifeState* RespawnSystem::findPlayerState(
    EntityId entity_id) const noexcept {
  const auto it = players_.find(entity_id);
  if (it == players_.end()) {
    return nullptr;
  }
  return &it->second;
}

bool RespawnSystem::purchaseGearInsurance(EntityId entity_id,
                                          std::uint32_t backpack_value,
                                          std::uint32_t& wallet,
                                          std::uint32_t* out_cost) {
  const std::uint64_t raw_cost =
      (static_cast<std::uint64_t>(backpack_value) * 18ULL) / 100ULL;
  const std::uint32_t cost = static_cast<std::uint32_t>(
      std::max<std::uint64_t>(50ULL, raw_cost));
  if (out_cost != nullptr) {
    *out_cost = cost;
  }
  if (wallet < cost) {
    return false;
  }
  wallet -= cost;
  PlayerLifeState& st = playerState(entity_id);
  st.gear_insured = true;
  st.insurance_policy_cost = cost;
  return true;
}

void RespawnSystem::enterDowned(EntityId entity_id, double bleedout_s) {
  PlayerLifeState& st = playerState(entity_id);
  const double duration = std::max(0.1, bleedout_s);
  st.phase = PlayerLifePhase::Downed;
  st.bleedout_duration_s = duration;
  st.bleedout_remaining_s = duration;
  st.revive_progress = 0.0;
}

bool RespawnSystem::stepAllyRevive(EntityId downed_id,
                                   const Vec3& downed_pos,
                                   const Vec3& ally_pos,
                                   bool revive_held,
                                   double dt_s,
                                   net::AuthoritativeCellWorld& world) {
  const auto it = players_.find(downed_id);
  if (it == players_.end() || it->second.phase != PlayerLifePhase::Downed) {
    return false;
  }
  PlayerLifeState& st = it->second;
  const double dt = std::max(0.0, dt_s);
  constexpr double kMaxReviveDistM = 2.8;
  constexpr double kReviveDurationS = 3.0;
  constexpr double kGraceOnReviveS = 1.5;

  if (!revive_held || distance(downed_pos, ally_pos) > kMaxReviveDistM) {
    st.revive_progress = std::max(0.0, st.revive_progress - 0.5 * dt);
    return false;
  }

  st.revive_progress += dt / kReviveDurationS;
  if (st.revive_progress < 1.0 - 1e-9) {
    return false;
  }

  st.revive_progress = 0.0;
  st.bleedout_remaining_s = 0.0;
  st.phase = PlayerLifePhase::Alive;
  st.spawn_grace_remaining_s = kGraceOnReviveS;

  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id != downed_id) {
      continue;
    }
    slot.character.alive = true;
    slot.character.health = 45.0f;
    slot.character.velocity = {};
    slot.character.grounded = true;
    break;
  }
  return true;
}

void RespawnSystem::confirmDeath(EntityId entity_id,
                                 PlayerInventory* inv,
                                 ParcelMailBox* mail_box,
                                 double now_s,
                                 double respawn_lockout_s) {
  PlayerLifeState& st = playerState(entity_id);
  st.phase = PlayerLifePhase::DeadAwaitingRespawn;
  st.bleedout_remaining_s = 0.0;
  st.revive_progress = 0.0;
  st.respawn_lockout_s = std::max(0.0, respawn_lockout_s);

  if (st.gear_insured && inv != nullptr && mail_box != nullptr &&
      !inv->backpack.empty()) {
    std::vector<LootItem> insured_items;
    insured_items.swap(inv->backpack);
    (void)mail_box->enqueueSystemParcel(
        ParcelKind::InsuranceReturn,
        "RECOVERY DRONE",
        st.callsign,
        "INSURED GEAR RECOVERY",
        std::move(insured_items),
        0u,
        now_s);
    st.gear_insured = false;
  }
}

void RespawnSystem::step(double dt_s,
                         net::AuthoritativeCellWorld& world,
                         PlayerInventory* local_inv,
                         ParcelMailBox* mail_box,
                         double now_s) {
  const double dt = std::max(0.0, dt_s);

  for (RespawnBeacon& beacon : beacons_) {
    if (beacon.remaining_cooldown_s > 0.0) {
      beacon.remaining_cooldown_s =
          std::max(0.0, beacon.remaining_cooldown_s - dt);
    }
  }

  for (auto& [entity_id, st] : players_) {
    (void)entity_id;
    if (st.spawn_grace_remaining_s > 0.0) {
      st.spawn_grace_remaining_s =
          std::max(0.0, st.spawn_grace_remaining_s - dt);
    }
    if (st.respawn_lockout_s > 0.0) {
      st.respawn_lockout_s = std::max(0.0, st.respawn_lockout_s - dt);
    }
    if (st.phase == PlayerLifePhase::Downed) {
      st.bleedout_remaining_s = std::max(0.0, st.bleedout_remaining_s - dt);
      if (st.bleedout_remaining_s <= 0.0) {
        confirmDeath(st.entity_id, local_inv, mail_box, now_s);
      }
    }
  }

  for (auto& slot : world.playersMut()) {
    CharacterProxyState& ch = slot.character;
    const auto it = players_.find(ch.entity_id);
    if (it == players_.end()) {
      continue;
    }
    const PlayerLifeState& st = it->second;
    if (st.phase == PlayerLifePhase::Alive && st.spawn_grace_remaining_s > 0.0) {
      if (!ch.alive || ch.health < 100.0f) {
        ch.alive = true;
        ch.health = 100.0f;
        if (ch.armor < 50.0f) {
          ch.armor = 50.0f;
        }
        ch.velocity = {};
      }
    }
  }
}

std::vector<RespawnBeacon> RespawnSystem::availableBeaconsForTeam(
    std::uint8_t team_id) const {
  std::vector<RespawnBeacon> result;
  result.reserve(beacons_.size());
  for (const RespawnBeacon& beacon : beacons_) {
    if (!beacon.active) {
      continue;
    }
    const bool shared = (beacon.kind == RespawnBeaconKind::SafeCamp ||
                         beacon.kind == RespawnBeaconKind::Clinic);
    if (beacon.team_id == team_id || shared) {
      result.push_back(beacon);
    }
  }
  return result;
}

bool RespawnSystem::respawnAtBeacon(EntityId entity_id,
                                    std::uint32_t beacon_id,
                                    net::AuthoritativeCellWorld& world,
                                    std::uint32_t* wallet,
                                    double spawn_grace_s,
                                    std::string* out_msg) {
  net::AuthoritativeCellWorld::PlayerSlot* target_slot = nullptr;
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id == entity_id) {
      target_slot = &slot;
      break;
    }
  }
  if (target_slot == nullptr) {
    if (out_msg != nullptr) {
      *out_msg = "Player not found";
    }
    return false;
  }

  PlayerLifeState& st = playerState(entity_id);
  if (st.respawn_lockout_s > 0.0) {
    if (out_msg != nullptr) {
      *out_msg = "Respawn lockout active";
    }
    return false;
  }

  RespawnBeacon* beacon = nullptr;
  for (RespawnBeacon& b : beacons_) {
    if (b.beacon_id == beacon_id) {
      beacon = &b;
      break;
    }
  }
  if (beacon == nullptr) {
    if (out_msg != nullptr) {
      *out_msg = "Beacon not found";
    }
    return false;
  }
  if (!beacon->active) {
    if (out_msg != nullptr) {
      *out_msg = "Beacon inactive";
    }
    return false;
  }
  if (beacon->remaining_cooldown_s > 0.0) {
    if (out_msg != nullptr) {
      *out_msg = "Beacon on cooldown";
    }
    return false;
  }
  if (beacon->fee_credits > 0u && wallet != nullptr) {
    if (*wallet < beacon->fee_credits) {
      if (out_msg != nullptr) {
        *out_msg = "Insufficient credits";
      }
      return false;
    }
    *wallet -= beacon->fee_credits;
  }

  beacon->remaining_cooldown_s = beacon->cooldown_s;

  target_slot->character.position = beacon->position;
  target_slot->character.velocity = {};
  target_slot->character.health = 100.0f;
  target_slot->character.armor = 50.0f;
  target_slot->character.alive = true;
  target_slot->character.grounded = true;

  st.phase = PlayerLifePhase::Alive;
  st.bleedout_remaining_s = 0.0;
  st.revive_progress = 0.0;
  st.respawn_lockout_s = 0.0;
  st.spawn_grace_remaining_s = std::max(0.0, spawn_grace_s);

  if (out_msg != nullptr) {
    *out_msg = "Respawned at " + beacon->label;
  }
  return true;
}

bool RespawnSystem::isInSpawnGrace(EntityId entity_id) const noexcept {
  const PlayerLifeState* st = findPlayerState(entity_id);
  return st != nullptr && st->spawn_grace_remaining_s > 0.0;
}

// ---------------------------------------------------------------------------
// Day/Night, Flashlight, Crouch & Suppressor Stealth Sensor Model
// ---------------------------------------------------------------------------

StealthDetectionResult StealthSensorModel::evaluate(
    const Vec3& observer_eye,
    const Vec3& target_eye,
    const spatial::Bvh3D& bvh,
    const TacticalUtilitySystem* tactical_util,
    const StealthEnvironmentParams& params) noexcept {
  StealthDetectionResult result{};
  const Vec3 delta = target_eye - observer_eye;
  const double dist = length(delta);
  const double ambient_dark =
      std::clamp(params.ambient_darkness, 0.0, 1.0);

  double dark_scale = 1.0 - 0.68 * ambient_dark;
  if (params.target_crouching) {
    dark_scale *= 0.72;
  }
  if (params.target_flashlight_on) {
    const double flashlight_scale = 0.92 + 0.35 * ambient_dark;
    dark_scale = std::max(dark_scale, flashlight_scale);
  }
  result.effective_vision_range_m = params.base_vision_range_m * dark_scale;

  double hearing_range = 0.0;
  if (params.target_firing_recently) {
    hearing_range =
        params.base_hearing_range_m * (params.target_suppressed ? 0.32 : 1.0);
  } else {
    hearing_range = params.target_crouching ? 4.5 : 13.0;
  }

  bool wall_between = false;
  if (dist > 0.25 && !bvh.empty()) {
    RayQuery rq{};
    rq.origin = observer_eye;
    rq.dir = delta * (1.0 / dist);
    rq.t_min = 0.0;
    rq.t_max = std::max(0.0, dist - 0.05);
    rq.layer_mask = CollisionLayer::kWorldStatic;
    rq.backface_cull = false;
    wall_between = bvh.anyHit(rq);
  }

  const double acoustic_wall_scale = wall_between ? 0.65 : 1.0;
  result.effective_hearing_range_m = hearing_range * acoustic_wall_scale;

  bool smoke_blocked = false;
  if (tactical_util != nullptr) {
    smoke_blocked =
        tactical_util->isLineOccludedBySmoke(observer_eye, target_eye);
  }

  result.visually_detected =
      (dist <= result.effective_vision_range_m) && !wall_between &&
      !smoke_blocked;
  result.acoustically_detected = (dist <= result.effective_hearing_range_m);
  return result;
}

}  // namespace shooter::gameplay
