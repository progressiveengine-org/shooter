// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/squad_ai_and_contracts.hpp"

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

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kMaxStepDtS = 0.2;

// Allied squadmate (`ALPHA-2`) movement, pathing, revive, and gunfire tuning.
constexpr float kAllyMaxHealth = 120.0f;
constexpr double kAllySpawnSideOffsetM = 2.5;
constexpr double kAllyFollowTrailM = 2.8;
constexpr double kAllyFollowSpeedMps = 4.9;
constexpr double kAllyHoldSpeedMps = 4.5;
constexpr double kAllyAssaultSpeedMps = 5.0;
constexpr double kAllyBreachSpeedMps = 5.0;
constexpr double kAllyBreachReachM = 2.6;
constexpr double kAllyFlashThrowForwardM = 2.5;
constexpr double kAllyReviveSprintSpeedMps = 5.2;
constexpr double kAllyStopDistM = 0.35;
constexpr double kAllyReviveStopDistM = 1.65;
constexpr double kAllyReviveRangeM = 2.6;
constexpr double kAllyReviveDurationS = 2.8;
constexpr double kAllyEyeOffsetYM = 1.45;
constexpr double kAllyTargetOffsetYM = 1.25;
constexpr double kAllyFireRangeM = 26.0;
constexpr double kAllyFireCooldownS = 0.42;
constexpr double kAllyShotDamage = 18.0;
constexpr double kAllyArmorAbsorptionRatio = 0.40;

// Locomotion collision parameters shared with character kinematics.
constexpr double kBodyRadiusM = 0.34;
constexpr double kChestOffsetYM = 1.30;
constexpr double kMaxStepHeightM = 0.42;
constexpr double kGroundSnapDownM = 0.55;
constexpr double kMinWalkableNormalY = 0.65;
constexpr std::uint32_t kWalkableLayerMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
    CollisionLayer::kDrivable;

// Raid contract tuning.
constexpr std::uint16_t kContractKeycardId = 101;
constexpr double kKeycardPickupRadiusM = 2.8;
constexpr double kTerminalDefendRadiusM = 8.5;
constexpr double kHackDurationS = 25.0;
constexpr double kDefenseWaveIntervalS = 8.0;
constexpr int kMaxDefenseWaves = 3;
constexpr double kRooftopExtractRadiusM = 4.5;
constexpr std::uint32_t kContractRewardCredits = 1500;
constexpr std::uint32_t kContractRewardXp = 450;

// Killhouse trial tuning.
constexpr double kKillhouseNoShootPenaltyS = 3.0;
constexpr double kKillhouseTargetRadiusM = 0.42;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr double kDegToMoa = 60.0;

struct KillhousePlacement {
  double forward_m = 0.0;
  double lateral_m = 0.0;
  bool is_no_shoot = false;
};

constexpr KillhousePlacement kKillhouseLayout[6] = {
    {6.0, 0.0, false},
    {8.5, -1.3, false},
    {11.0, 1.5, true},
    {13.5, 0.5, false},
    {15.5, -1.5, true},
    {18.0, 0.0, false},
};

[[nodiscard]] Vec3 yawForward(double yaw_rad) noexcept {
  return {-std::sin(yaw_rad), 0.0, -std::cos(yaw_rad)};
}

[[nodiscard]] Vec3 yawRight(double yaw_rad) noexcept {
  return {std::cos(yaw_rad), 0.0, -std::sin(yaw_rad)};
}

[[nodiscard]] bool intersectRaySphere(const Vec3& origin,
                                      const Vec3& unit_dir,
                                      const Vec3& center,
                                      double radius,
                                      double max_t,
                                      double& out_t) noexcept {
  if (radius <= 0.0 || max_t < 0.0) {
    return false;
  }
  const Vec3 oc = origin - center;
  const double b = dot(oc, unit_dir);
  const double c = dot(oc, oc) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) {
    return false;
  }
  const double sqrt_disc = std::sqrt(disc);
  double t = -b - sqrt_disc;
  if (t < 0.0) {
    t = -b + sqrt_disc;
  }
  if (t < 0.0 || t > max_t) {
    return false;
  }
  out_t = t;
  return true;
}

[[nodiscard]] bool hasClearLineOfSight(const spatial::Bvh3D& bvh,
                                       const Vec3& from,
                                       const Vec3& to) noexcept {
  if (bvh.empty()) {
    return true;
  }
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (dist <= 1e-4) {
    return true;
  }
  const Vec3 dir = delta * (1.0 / dist);
  RayQuery rq{};
  rq.origin = from;
  rq.dir = dir;
  rq.t_min = 0.05;
  rq.t_max = std::max(0.05, dist - 0.05);
  rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
                  CollisionLayer::kDrivable;
  rq.backface_cull = false;
  return !bvh.anyHit(rq);
}

void applyDamageToTarget(CharacterProxyState& target, double raw_damage) noexcept {
  if (raw_damage <= 0.0 || !target.alive) {
    return;
  }
  double remaining = raw_damage;
  if (target.armor > 0.0f) {
    const double absorbed = std::min(remaining * kAllyArmorAbsorptionRatio,
                                     static_cast<double>(target.armor));
    target.armor = static_cast<float>(
        std::max(0.0, static_cast<double>(target.armor) - absorbed));
    remaining -= absorbed;
  }
  target.health -= static_cast<float>(remaining);
  if (target.health <= 0.0f) {
    target.health = 0.0f;
    target.alive = false;
    target.velocity = {};
  }
}

[[nodiscard]] const char* orderRadioReply(SquadOrderKind order) noexcept {
  switch (order) {
    case SquadOrderKind::Follow:
      return "ALPHA-2: ROGER, ON YOUR SIX.";
    case SquadOrderKind::HoldPosition:
      return "ALPHA-2: HOLDING SECTOR.";
    case SquadOrderKind::Assault:
      return "ALPHA-2: MOVING TO ASSAULT!";
    case SquadOrderKind::CoverSector:
      return "ALPHA-2: COVERING LINE OF FIRE.";
    case SquadOrderKind::RevivePlayer:
      return "ALPHA-2: HANG IN THERE, MOVING TO REVIVE!";
    case SquadOrderKind::BreachAndFlash:
      return "ALPHA-2: Moving to breach and flash!";
  }
  return "ALPHA-2: ROGER, ON YOUR SIX.";
}

/** Nearest closed door to `from_pos`, or nullptr when none is available. */
[[nodiscard]] const InteractiveDoor* findNearestClosedDoor(
    const InteractiveWorldSystem* iw,
    const Vec3& from_pos) noexcept {
  if (iw == nullptr) {
    return nullptr;
  }
  const InteractiveDoor* best = nullptr;
  double best_dist_sq = std::numeric_limits<double>::infinity();
  for (const InteractiveDoor& door : iw->doors()) {
    if (door.is_open) {
      continue;
    }
    const double dist_sq = lengthSq(door.hinge_pos - from_pos);
    if (!std::isfinite(dist_sq) || dist_sq >= best_dist_sq) {
      continue;
    }
    best = &door;
    best_dist_sq = dist_sq;
  }
  return best;
}

}  // namespace

const char* squadOrderName(SquadOrderKind order) noexcept {
  switch (order) {
    case SquadOrderKind::Follow:
      return "FOLLOW";
    case SquadOrderKind::HoldPosition:
      return "HOLD POSITION";
    case SquadOrderKind::Assault:
      return "ASSAULT";
    case SquadOrderKind::CoverSector:
      return "COVER SECTOR";
    case SquadOrderKind::RevivePlayer:
      return "REVIVE ME";
    case SquadOrderKind::BreachAndFlash:
      return "BREACH & FLASH";
  }
  return "FOLLOW";
}

void SquadAiAndContractsSystem::clear() {
  ally_ = AlliedSquadmate{};
  contract_ = RaidContractState{};
  killhouse_ = KillhouseTrialState{};
  servers_.clear();
}

void SquadAiAndContractsSystem::initForArena(const Vec3& spawn_pos,
                                             const Vec3& mid_floor_pos,
                                             const Vec3& rooftop_pos) {
  ally_ = AlliedSquadmate{};
  ally_.active = true;
  ally_.entity_id = 8801;
  ally_.callsign = "ALPHA-2";
  ally_.position = spawn_pos + Vec3{kAllySpawnSideOffsetM, 0.0, 0.0};
  ally_.velocity = {};
  ally_.yaw_rad = 0.0;
  ally_.pitch_rad = 0.0;
  ally_.health = kAllyMaxHealth;
  ally_.max_health = kAllyMaxHealth;
  ally_.alive = true;
  ally_.order = SquadOrderKind::Follow;
  ally_.order_anchor = spawn_pos;
  ally_.fire_cooldown_s = 0.0;
  ally_.revive_progress = 0.0;
  ally_.last_radio_reply.clear();

  const Vec3 mid_blend = lerp(spawn_pos, mid_floor_pos, 0.5);
  contract_ = RaidContractState{};
  contract_.stage = RaidContractStage::Inactive;
  contract_.keycard_pos = Vec3{mid_blend.x + 3.5, spawn_pos.y, mid_blend.z - 3.5};
  contract_.terminal_pos = mid_floor_pos;
  contract_.extract_pos = rooftop_pos;
  contract_.keycard_collected = false;
  contract_.hack_elapsed_s = 0.0;
  contract_.hack_duration_s = kHackDurationS;
  contract_.next_wave_s = 5.0;
  contract_.waves_spawned = 0;
  contract_.reward_credits = kContractRewardCredits;
  contract_.reward_xp = kContractRewardXp;

  servers_.clear();
  servers_.push_back(ServerBrowserEntry{
      "SOLO-01",
      "Local Solo Raid",
      "BAUNATAL EXTRACTION",
      "local://solo",
      1,
      1,
      1,
      true,
  });
  servers_.push_back(ServerBrowserEntry{
      "LOCAL-WS",
      "Localhost WS Server",
      "MULTI-FLOOR PARKHAUS",
      "ws://127.0.0.1:27016",
      1,
      32,
      2,
      true,
  });
  servers_.push_back(ServerBrowserEntry{
      "BAU-EXT",
      "Baunatal Extraction EU-West",
      "BAUNATAL EXTRACTION",
      "ws://eu-west.baunatal-ext.local:27016",
      14,
      32,
      24,
      false,
  });
  servers_.push_back(ServerBrowserEntry{
      "PRK-TAC",
      "Parkhaus Tactical Arena",
      "PARKHAUS TACTICAL ARENA",
      "ws://parkhaus-arena.local:27016",
      8,
      16,
      18,
      false,
  });
}

std::string SquadAiAndContractsSystem::issueSquadOrder(SquadOrderKind order,
                                                       const Vec3& player_pos,
                                                       const Vec3& aim_point) {
  ally_.order = order;
  if (order == SquadOrderKind::HoldPosition || order == SquadOrderKind::Assault ||
      order == SquadOrderKind::CoverSector || order == SquadOrderKind::BreachAndFlash) {
    ally_.order_anchor = aim_point;
  } else {
    ally_.order_anchor = player_pos;
  }
  ally_.last_radio_reply = orderRadioReply(order);
  return ally_.last_radio_reply;
}

void SquadAiAndContractsSystem::respawnSquadmate(const Vec3& near_pos) {
  ally_.active = true;
  ally_.alive = true;
  ally_.health = ally_.max_health;
  ally_.position = near_pos + Vec3{2.0, 0.0, 1.5};
  ally_.velocity = {};
  ally_.yaw_rad = 0.0;
  ally_.pitch_rad = 0.0;
  ally_.order = SquadOrderKind::Follow;
  ally_.order_anchor = near_pos;
  ally_.fire_cooldown_s = 0.0;
  ally_.revive_progress = 0.0;
}

std::string SquadAiAndContractsSystem::startRaidContract() {
  contract_.stage = RaidContractStage::FindKeycard;
  contract_.keycard_collected = false;
  contract_.hack_elapsed_s = 0.0;
  contract_.waves_spawned = 0;
  contract_.next_wave_s = 5.0;
  return "[CONTRACT] STAGE 1/3: RETRIEVE SECURITY KEYCARD";
}

std::string SquadAiAndContractsSystem::contractObjectiveLabel() const {
  switch (contract_.stage) {
    case RaidContractStage::Inactive:
      return "NO ACTIVE CONTRACT";
    case RaidContractStage::FindKeycard:
      return "RETRIEVE SECURITY KEYCARD";
    case RaidContractStage::HackTerminal: {
      const double remaining_s =
          std::max(0.0, contract_.hack_duration_s - contract_.hack_elapsed_s);
      const int remaining_sec = static_cast<int>(std::ceil(remaining_s - 1e-9));
      return "DEFEND SECURITY TERMINAL (" + std::to_string(remaining_sec) + "s)";
    }
    case RaidContractStage::ExtractRooftop:
      return "REACH ROOFTOP EXTRACTION";
    case RaidContractStage::Completed:
      return "CONTRACT COMPLETE";
  }
  return "NO ACTIVE CONTRACT";
}

double SquadAiAndContractsSystem::contractProgressRatio() const noexcept {
  switch (contract_.stage) {
    case RaidContractStage::Inactive:
      return 0.0;
    case RaidContractStage::FindKeycard:
      return 0.15;
    case RaidContractStage::HackTerminal: {
      if (contract_.hack_duration_s <= 0.0) {
        return 0.78;
      }
      const double frac =
          std::clamp(contract_.hack_elapsed_s / contract_.hack_duration_s, 0.0, 1.0);
      return 0.33 + 0.45 * frac;
    }
    case RaidContractStage::ExtractRooftop:
      return 0.85;
    case RaidContractStage::Completed:
      return 1.0;
  }
  return 0.0;
}

std::string SquadAiAndContractsSystem::startKillhouseTrial(const Vec3& origin_pos,
                                                           double yaw_rad) {
  killhouse_ = KillhouseTrialState{};
  killhouse_.active = true;
  killhouse_.finished = false;
  killhouse_.elapsed_s = 0.0;
  killhouse_.penalty_s = 0.0;
  killhouse_.shots_fired = 0;
  killhouse_.hostile_hits = 0;
  killhouse_.no_shoot_hits = 0;
  killhouse_.angular_spread_accum_deg = 0.0;
  killhouse_.computed_moa = 0.0;

  const Vec3 fwd = yawForward(yaw_rad);
  const Vec3 right = yawRight(yaw_rad);
  killhouse_.targets.reserve(6);
  for (std::size_t i = 0; i < 6; ++i) {
    const KillhousePlacement& p = kKillhouseLayout[i];
    KillhouseTarget t{};
    t.target_id = static_cast<std::uint32_t>(i + 1);
    t.position = origin_pos + fwd * p.forward_m + right * p.lateral_m;
    t.radius_m = kKillhouseTargetRadiusM;
    t.is_no_shoot = p.is_no_shoot;
    t.hit = false;
    killhouse_.targets.push_back(t);
  }

  return "[KILLHOUSE] TIME-TRIAL STARTED: 4 HOSTILE / 2 NO-SHOOT";
}

bool SquadAiAndContractsSystem::recordKillhouseShot(const Vec3& ray_origin,
                                                    const Vec3& ray_dir,
                                                    double max_t,
                                                    std::string* out_log) {
  if (!killhouse_.active || killhouse_.finished) {
    return false;
  }
  if (!std::isfinite(max_t) || max_t < 0.0) {
    return false;
  }
  const Vec3 dir = normalized(ray_dir, {0.0, 0.0, 0.0});
  if (lengthSq(dir) <= 0.5) {
    return false;
  }

  ++killhouse_.shots_fired;

  bool hit_any = false;
  double closest_t = max_t;
  std::size_t closest_index = 0;

  for (std::size_t i = 0; i < killhouse_.targets.size(); ++i) {
    const KillhouseTarget& target = killhouse_.targets[i];
    if (target.hit) {
      continue;
    }
    double t = 0.0;
    if (intersectRaySphere(ray_origin, dir, target.position, target.radius_m, max_t, t) &&
        (!hit_any || t < closest_t)) {
      hit_any = true;
      closest_t = t;
      closest_index = i;
    }
  }

  if (!hit_any) {
    if (out_log != nullptr) {
      *out_log = "[KILLHOUSE] MISS";
    }
    return false;
  }

  KillhouseTarget& target = killhouse_.targets[closest_index];
  target.hit = true;

  // Compute off-center angular error between shot ray and target center in MOA.
  const double proj_t = dot(target.position - ray_origin, dir);
  const Vec3 closest_on_ray = ray_origin + dir * proj_t;
  const double miss_offset = distance(target.position, closest_on_ray);
  const double error_deg =
      std::atan2(miss_offset, std::max(1e-6, closest_t)) * kRadToDeg;
  const double error_moa = error_deg * kDegToMoa;

  killhouse_.angular_spread_accum_deg += error_deg;
  const double prev_hits =
      static_cast<double>(killhouse_.hostile_hits + killhouse_.no_shoot_hits);
  const double next_hits = prev_hits + 1.0;
  killhouse_.computed_moa =
      (prev_hits * killhouse_.computed_moa + error_moa) / next_hits;

  if (target.is_no_shoot) {
    ++killhouse_.no_shoot_hits;
    killhouse_.penalty_s += kKillhouseNoShootPenaltyS;
    if (out_log != nullptr) {
      *out_log = "[KILLHOUSE] NO-SHOOT PENALTY +3.0s!";
    }
    return true;
  }

  ++killhouse_.hostile_hits;
  const std::size_t remaining = remainingKillhouseHostiles();
  if (remaining == 0) {
    killhouse_.finished = true;
    killhouse_.active = false;
    if (out_log != nullptr) {
      *out_log = "[KILLHOUSE] COMPLETE! HOSTILES CLEARED";
    }
  } else if (out_log != nullptr) {
    *out_log = "[KILLHOUSE] HOSTILE HIT (" + std::to_string(remaining) + " REMAINING)";
  }
  return true;
}

std::size_t SquadAiAndContractsSystem::remainingKillhouseHostiles() const noexcept {
  std::size_t count = 0;
  for (const KillhouseTarget& t : killhouse_.targets) {
    if (!t.is_no_shoot && !t.hit) {
      ++count;
    }
  }
  return count;
}

SquadContractTickOutput SquadAiAndContractsSystem::step(
    double dt_s,
    const Vec3& player_pos,
    bool player_alive,
    bool player_downed,
    const spatial::Bvh3D& bvh,
    InteractiveWorldSystem* iw,
    net::AuthoritativeCellWorld* world) {
  SquadContractTickOutput out{};
  if (!std::isfinite(dt_s)) {
    return out;
  }
  const double dt = std::clamp(dt_s, 0.0, kMaxStepDtS);

  // --- Allied Squadmate (`ALPHA-2`) ---
  if (ally_.active && ally_.alive) {
    ally_.fire_cooldown_s = std::max(0.0, ally_.fire_cooldown_s - dt);

    const bool reviving = player_downed || ally_.order == SquadOrderKind::RevivePlayer;
    Vec3 dest = ally_.order_anchor;
    double move_speed = kAllyHoldSpeedMps;
    double stop_dist = kAllyStopDistM;

    if (reviving) {
      dest = player_pos;
      move_speed = kAllyReviveSprintSpeedMps;
      stop_dist = kAllyReviveStopDistM;
    } else {
      switch (ally_.order) {
        case SquadOrderKind::Follow:
          dest = player_pos + Vec3{0.0, 0.0, kAllyFollowTrailM};
          move_speed = kAllyFollowSpeedMps;
          break;
        case SquadOrderKind::HoldPosition:
        case SquadOrderKind::CoverSector:
          dest = ally_.order_anchor;
          move_speed = kAllyHoldSpeedMps;
          break;
        case SquadOrderKind::Assault: {
          bool found_hostile = false;
          double best_dist_sq = std::numeric_limits<double>::infinity();
          Vec3 nearest_hostile_pos = ally_.order_anchor;
          if (world != nullptr) {
            for (const auto& slot : world->players()) {
              if (!slot.character.alive || slot.character.team_id == 0 ||
                  slot.character.entity_id == ally_.entity_id) {
                continue;
              }
              const double d_sq = lengthSq(slot.character.position - ally_.position);
              if (d_sq < best_dist_sq) {
                best_dist_sq = d_sq;
                nearest_hostile_pos = slot.character.position;
                found_hostile = true;
              }
            }
          }
          dest = found_hostile ? nearest_hostile_pos : ally_.order_anchor;
          move_speed = kAllyAssaultSpeedMps;
          break;
        }
        case SquadOrderKind::RevivePlayer:
          dest = player_pos;
          move_speed = kAllyReviveSprintSpeedMps;
          stop_dist = kAllyReviveStopDistM;
          break;
        case SquadOrderKind::BreachAndFlash: {
          // Sprint for the nearest closed door so the kick lands right away.
          const InteractiveDoor* door = findNearestClosedDoor(iw, ally_.position);
          dest = (door != nullptr) ? door->hinge_pos : ally_.order_anchor;
          move_speed = kAllyBreachSpeedMps;
          break;
        }
      }
    }

    const Vec3 to_dest_h{dest.x - ally_.position.x, 0.0, dest.z - ally_.position.z};
    const double dist_h = length(to_dest_h);
    Vec3 horiz_vel{};

    if (dist_h > stop_dist && dt > 0.0) {
      const Vec3 move_dir = to_dest_h * (1.0 / dist_h);
      const double max_step = move_speed * dt;
      const double step_dist = std::min(max_step, dist_h - stop_dist * 0.5);
      Vec3 remaining_h = move_dir * step_dist;
      horiz_vel = move_dir * (step_dist / dt);

      if (bvh.empty()) {
        ally_.position.x += remaining_h.x;
        ally_.position.z += remaining_h.z;
        remaining_h = {};
      } else {
        const double foot_sweep_y = kBodyRadiusM + kMaxStepHeightM;
        const double probe_y[2] = {foot_sweep_y, kChestOffsetYM};
        for (int iter = 0; iter < 2; ++iter) {
          if (lengthSq(remaining_h) <= 1e-18) {
            break;
          }
          bool any_hit = false;
          for (double py : probe_y) {
            const Vec3 probe_origin{
                ally_.position.x, ally_.position.y + py, ally_.position.z};
            const spatial::SphereSweepHit hit =
                bvh.sweepSphere(probe_origin, remaining_h, kBodyRadiusM, kWalkableLayerMask);
            if (!hit.hit) {
              continue;
            }
            const double into_wall = dot(remaining_h, hit.normal);
            if (into_wall >= -1e-9 || hit.normal.y >= kMinWalkableNormalY) {
              continue;
            }
            any_hit = true;
            const double safe_t = std::clamp(hit.t, 0.0, 1.0);
            ally_.position.x += remaining_h.x * safe_t;
            ally_.position.z += remaining_h.z * safe_t;

            const double v_into = dot(horiz_vel, hit.normal);
            if (v_into < 0.0) {
              horiz_vel -= hit.normal * v_into;
            }
            remaining_h = remaining_h * std::max(0.0, 1.0 - safe_t);
            const double rem_into = dot(remaining_h, hit.normal);
            if (rem_into < 0.0) {
              remaining_h -= hit.normal * rem_into;
            }
            remaining_h.y = 0.0;
            horiz_vel.y = 0.0;
            break;
          }
          if (!any_hit) {
            ally_.position.x += remaining_h.x;
            ally_.position.z += remaining_h.z;
            remaining_h = {};
            break;
          }
        }
      }

      const double move_yaw = std::atan2(-move_dir.x, -move_dir.z);
      ally_.yaw_rad = move_yaw;
    }

    if (!bvh.empty()) {
      double allowed_lift = kMaxStepHeightM;
      const Vec3 headroom_origin{
          ally_.position.x, ally_.position.y + kChestOffsetYM, ally_.position.z};
      const spatial::SphereSweepHit head_hit = bvh.sweepSphere(
          headroom_origin, {0.0, kMaxStepHeightM, 0.0}, kBodyRadiusM, kWalkableLayerMask);
      if (head_hit.hit) {
        allowed_lift =
            std::clamp(kMaxStepHeightM * head_hit.t - 0.01, 0.0, kMaxStepHeightM);
      }

      const double down_dist = allowed_lift + kGroundSnapDownM;
      const Vec3 lifted_origin{
          ally_.position.x,
          ally_.position.y + kBodyRadiusM + allowed_lift,
          ally_.position.z};
      spatial::SphereSweepHit v_hit = bvh.sweepSphere(
          lifted_origin, {0.0, -down_dist, 0.0}, kBodyRadiusM, kWalkableLayerMask);
      if (v_hit.hit && v_hit.t <= 1e-6 && allowed_lift > 0.0) {
        allowed_lift = 0.0;
        const Vec3 foot_origin{
            ally_.position.x, ally_.position.y + kBodyRadiusM, ally_.position.z};
        v_hit = bvh.sweepSphere(
            foot_origin, {0.0, -kGroundSnapDownM, 0.0}, kBodyRadiusM, kWalkableLayerMask);
        if (v_hit.hit && v_hit.normal.y >= kMinWalkableNormalY) {
          ally_.position.y -= kGroundSnapDownM * std::clamp(v_hit.t, 0.0, 1.0);
        }
      } else if (v_hit.hit && v_hit.normal.y >= kMinWalkableNormalY) {
        const double safe_t = std::clamp(v_hit.t, 0.0, 1.0);
        ally_.position.y += allowed_lift - down_dist * safe_t;
      }
    }

    ally_.velocity = horiz_vel;

    // Breach & Flash: ALPHA-2 boots the nearest closed door and cooks off a
    // flashbang into the room, then rolls straight into the assault.
    if (ally_.order == SquadOrderKind::BreachAndFlash) {
      const InteractiveDoor* target_door = findNearestClosedDoor(iw, ally_.position);
      Vec3 breach_pos = ally_.order_anchor;
      std::uint32_t door_id = 0;
      if (target_door != nullptr) {
        breach_pos = target_door->hinge_pos;
        door_id = target_door->door_id;
      }
      if (distance(ally_.position, breach_pos) <= kAllyBreachReachM) {
        if (door_id != 0 && iw != nullptr) {
          iw->toggleDoorById(door_id, /*force_breach=*/false);
          out.squadmate_breached_door = true;
          out.breached_door_id = door_id;
        }
        out.squadmate_threw_flash = true;
        out.flash_target_pos = breach_pos + yawForward(ally_.yaw_rad) * kAllyFlashThrowForwardM;
        out.log_messages.push_back("ALPHA-2: FLASH OUT! BREACHING!");
        ally_.order = SquadOrderKind::Assault;
        ally_.order_anchor = breach_pos;
      }
    }

    // Revive downed operator when within reach.
    if (player_downed && distance(ally_.position, player_pos) <= kAllyReviveRangeM) {
      ally_.revive_progress += dt / kAllyReviveDurationS;
      if (ally_.revive_progress >= 1.0) {
        ally_.revive_progress = 0.0;
        out.player_revived_by_ally = true;
        out.log_messages.push_back(
            "[ALPHA-2] OPERATOR REVIVED - BACK IN THE FIGHT!");
      }
    } else if (!player_downed) {
      ally_.revive_progress = 0.0;
    }

    // Combat support: engage nearest visible hostile bot within 26 m.
    if (world != nullptr) {
      const Vec3 eye = ally_.position + Vec3{0.0, kAllyEyeOffsetYM, 0.0};
      auto& players = world->playersMut();
      std::size_t best_index = players.size();
      double best_dist_sq = kAllyFireRangeM * kAllyFireRangeM;
      Vec3 best_target_pos{};

      for (std::size_t i = 0; i < players.size(); ++i) {
        const auto& ch = players[i].character;
        if (!ch.alive || ch.team_id == 0 || ch.entity_id == ally_.entity_id) {
          continue;
        }
        const Vec3 target_pos = ch.position + Vec3{0.0, kAllyTargetOffsetYM, 0.0};
        const double dist_sq = lengthSq(target_pos - eye);
        if (dist_sq > kAllyFireRangeM * kAllyFireRangeM || dist_sq >= best_dist_sq) {
          continue;
        }
        if (!hasClearLineOfSight(bvh, eye, target_pos)) {
          continue;
        }
        best_dist_sq = dist_sq;
        best_index = i;
        best_target_pos = target_pos;
      }

      if (best_index < players.size()) {
        const Vec3 to_target = best_target_pos - eye;
        const Vec3 aim_dir = normalized(to_target, {0.0, 0.0, -1.0});
        const double desired_yaw = std::atan2(-aim_dir.x, -aim_dir.z);
        const double desired_pitch =
            std::asin(std::clamp(aim_dir.y, -1.0, 1.0));
        ally_.yaw_rad = desired_yaw;
        ally_.pitch_rad = desired_pitch;

        if (ally_.fire_cooldown_s <= 0.0) {
          ally_.fire_cooldown_s = kAllyFireCooldownS;
          out.squadmate_fired = true;
          out.squadmate_muzzle = eye + aim_dir * 0.25;
          out.squadmate_target = best_target_pos;
          applyDamageToTarget(players[best_index].character, kAllyShotDamage);
        }
      }
    }
  }

  // --- Multi-Stage Raid Contract ---
  switch (contract_.stage) {
    case RaidContractStage::Inactive:
    case RaidContractStage::Completed:
      break;

    case RaidContractStage::FindKeycard: {
      const bool near_keycard =
          distance(player_pos, contract_.keycard_pos) <= kKeycardPickupRadiusM;
      const bool already_has_keycard =
          (iw != nullptr) && iw->hasKeycard(kContractKeycardId);
      if (near_keycard || already_has_keycard) {
        contract_.keycard_collected = true;
        if (iw != nullptr) {
          iw->grantKeycard(kContractKeycardId);
        }
        contract_.stage = RaidContractStage::HackTerminal;
        contract_.hack_elapsed_s = 0.0;
        contract_.waves_spawned = 0;
        contract_.next_wave_s = kDefenseWaveIntervalS;
        out.contract_stage_advanced = true;
        out.log_messages.push_back(
            "[CONTRACT] STAGE 2/3: DEFEND SECURITY TERMINAL (25s)");
      }
      break;
    }

    case RaidContractStage::HackTerminal: {
      if (player_alive &&
          distance(player_pos, contract_.terminal_pos) <= kTerminalDefendRadiusM) {
        contract_.hack_elapsed_s += dt;
        if (contract_.waves_spawned < kMaxDefenseWaves &&
            contract_.hack_elapsed_s >= contract_.next_wave_s) {
          ++contract_.waves_spawned;
          out.spawn_defense_wave_now = true;
          out.defense_wave_pos = contract_.terminal_pos;
          contract_.next_wave_s += kDefenseWaveIntervalS;
          out.log_messages.push_back(
              "[CONTRACT] DEFENSE WAVE " + std::to_string(contract_.waves_spawned) +
              "/" + std::to_string(kMaxDefenseWaves) + " INBOUND");
        }
        if (contract_.hack_elapsed_s >= contract_.hack_duration_s) {
          contract_.stage = RaidContractStage::ExtractRooftop;
          out.contract_stage_advanced = true;
          out.log_messages.push_back(
              "[CONTRACT] STAGE 3/3: REACH ROOFTOP EXTRACTION");
        }
      }
      break;
    }

    case RaidContractStage::ExtractRooftop: {
      if (distance(player_pos, contract_.extract_pos) <= kRooftopExtractRadiusM) {
        contract_.stage = RaidContractStage::Completed;
        out.contract_stage_advanced = true;
        out.contract_completed_now = true;
        out.log_messages.push_back(
            "[CONTRACT COMPLETE] +" + std::to_string(contract_.reward_credits) +
            " CR +" + std::to_string(contract_.reward_xp) + " XP");
      }
      break;
    }
  }

  // --- Killhouse Time-Trial Timer ---
  if (killhouse_.active && !killhouse_.finished) {
    killhouse_.elapsed_s += dt;
  }

  return out;
}

}  // namespace shooter::gameplay
