// SPDX-License-Identifier: AGPL-3.0-only
#include "ai/tactical_ai_alife.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "gameplay/cover_and_aperture.hpp"

namespace shooter::ai {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t kCoverOccMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;

constexpr double kSightRangeM = 80.0;
constexpr double kThreatMemoryS = 8.0;
constexpr double kGrenadeOccludedS = 2.5;
constexpr double kGrenadeMinRangeM = 10.0;
constexpr double kGrenadeMaxRangeM = 28.0;

constexpr double kPeekHoldS = 2.2;
constexpr double kSuppressHoldS = 2.0;
constexpr double kFlankHoldS = 2.8;

constexpr double kSelfEyeY = 1.45;
constexpr double kSelfCrouchChestY = 1.0;
constexpr double kThreatAimY = 1.25;
constexpr double kThreatCoverEyeY = 1.5;
constexpr double kPeekLateralOffsetM = 1.1;

// Step-14 cover-aperture leaning: how far a bot commits its shoulder past a corner
// jamb while firing, and how firmly it pulls back in behind cover to reload.
constexpr double kAiPeekLeanOutScale = 0.55;
constexpr double kAiPeekPullBackScale = 0.65;

/**
 * True when the agent stands behind a waist-high obstacle (`LowCover`) or a
 * fortified window sill, so it must rise above the sill line to shoot cleanly.
 */
[[nodiscard]] bool aiPeekWantsSillStand(const gameplay::AiCoverPeekSuggestion& peek) noexcept {
  return peek.has_cover && (peek.type == gameplay::CoverApertureType::WindowSill ||
                            peek.type == gameplay::CoverApertureType::LowCover);
}

/**
 * True when the agent hugs a corner jamb and must lean sideways (`lean_direction`)
 * to expose the target instead of firing into the wall.
 */
[[nodiscard]] bool aiPeekWantsCornerLean(const gameplay::AiCoverPeekSuggestion& peek) noexcept {
  return peek.has_cover && (peek.type == gameplay::CoverApertureType::CornerLeft ||
                            peek.type == gameplay::CoverApertureType::CornerRight);
}

constexpr double kSkirmishContactRangeM = 12.0;
constexpr double kSkirmishBaseDamage = 18.0;

// Safe Zone guard tuning: squads never materialize on the spawn camp and never
// keep firing once they are standing on top of it.
constexpr double kSafeGuardSpawnMarginM = 10.0;
constexpr double kSafeGuardSpawnPushM = 12.0;
constexpr double kSafeGuardSelfPaddingM = 2.0;

thread_local const spatial::Bvh3D* g_sync_world_bvh = nullptr;

[[nodiscard]] const spatial::Bvh3D& fallbackEmptyBvh() {
  static const spatial::Bvh3D kEmpty;
  return kEmpty;
}

[[nodiscard]] double horizontalDistance(const Vec3& a, const Vec3& b) noexcept {
  return std::hypot(a.x - b.x, a.z - b.z);
}

/** Safe Zone guard test shared by the spawn push-out and the A-Life fire gate. */
[[nodiscard]] bool insideSafeGuardVolume(bool guard_enabled,
                                         const Vec3& center,
                                         double radius_m,
                                         const Vec3& p) noexcept {
  return guard_enabled && horizontalDistance(p, center) <= radius_m;
}

/**
 * Pushes `p` radially (XZ) out of the Safe Zone guard bubble to `push_radius_m`.
 * `fallback_angle_rad` keeps the result deterministic when `p` sits exactly on
 * the Safe Zone center and no radial direction exists.
 */
[[nodiscard]] Vec3 pushOutOfSafeGuard(const Vec3& p,
                                      const Vec3& center,
                                      double push_radius_m,
                                      double fallback_angle_rad) noexcept {
  double dx = p.x - center.x;
  double dz = p.z - center.z;
  const double horiz = std::hypot(dx, dz);
  if (horiz <= 1e-4) {
    dx = std::cos(fallback_angle_rad);
    dz = std::sin(fallback_angle_rad);
  } else {
    dx /= horiz;
    dz /= horiz;
  }
  return {center.x + dx * push_radius_m, p.y, center.z + dz * push_radius_m};
}

[[nodiscard]] bool segmentBlocked(const spatial::Bvh3D& world,
                                  const Vec3& from,
                                  const Vec3& to,
                                  std::uint32_t mask) noexcept {
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (dist <= 1e-6) {
    return false;
  }
  RayQuery query{};
  query.origin = from;
  query.dir = delta * (1.0 / dist);
  query.t_min = 0.0;
  query.t_max = dist;
  query.layer_mask = mask;
  query.backface_cull = false;
  return world.anyHit(query);
}

void computeLocalMove(const Vec3& from,
                      const Vec3& to,
                      float yaw_rad,
                      float& out_mf,
                      float& out_mr) noexcept {
  Vec3 delta = to - from;
  delta.y = 0.0;
  const double dist = length(delta);
  if (dist <= 1e-4) {
    out_mf = 0.0f;
    out_mr = 0.0f;
    return;
  }
  const Vec3 dir = delta * (1.0 / dist);
  const double yaw = static_cast<double>(yaw_rad);
  const double sy = std::sin(yaw);
  const double cy = std::cos(yaw);
  const Vec3 forward{-sy, 0.0, -cy};
  const Vec3 right{cy, 0.0, -sy};
  out_mf = static_cast<float>(std::clamp(dot(dir, forward), -1.0, 1.0));
  out_mr = static_cast<float>(std::clamp(dot(dir, right), -1.0, 1.0));
}

void computeAim(const Vec3& from_pos,
                const Vec3& target_pos,
                float& out_yaw,
                float& out_pitch) noexcept {
  const Vec3 from = from_pos + Vec3{0.0, kSelfEyeY, 0.0};
  const Vec3 to = target_pos + Vec3{0.0, kThreatAimY, 0.0};
  const Vec3 delta = to - from;
  const double horiz = std::hypot(delta.x, delta.z);
  out_yaw = static_cast<float>(std::atan2(-delta.x, -delta.z));
  out_pitch = static_cast<float>(std::atan2(delta.y, std::max(horiz, 1e-6)));
}

[[nodiscard]] bool squadsInContact(const ALifeSquad& a,
                                   const ALifeSquad& b,
                                   const std::vector<SmartTerrainNode>& nodes) noexcept {
  if (a.squad_id == b.squad_id || a.member_count <= 0 || b.member_count <= 0) {
    return false;
  }
  if (a.faction == FactionId::Neutral || b.faction == FactionId::Neutral) {
    return false;
  }
  if (a.faction == b.faction) {
    return false;
  }
  if (distance(a.world_pos, b.world_pos) <= kSkirmishContactRangeM) {
    return true;
  }
  if (a.current_node != 0 && a.current_node == b.current_node) {
    for (const auto& node : nodes) {
      if (node.id == a.current_node) {
        if (distance(a.world_pos, node.position) <= node.radius_m + 4.0 &&
            distance(b.world_pos, node.position) <= node.radius_m + 4.0) {
          return true;
        }
      }
    }
  }
  return false;
}

[[nodiscard]] std::uint32_t selectNextNode(
    const ALifeSquad& squad,
    const SmartTerrainNode& cur,
    std::uint32_t arrived_from,
    const std::vector<SmartTerrainNode>& nodes) {
  if (squad.goal == SquadGoal::HoldNode || cur.neighbors.empty()) {
    return cur.id;
  }
  auto lookup = [&](std::uint32_t id) -> const SmartTerrainNode* {
    for (const auto& node : nodes) {
      if (node.id == id) {
        return &node;
      }
    }
    return nullptr;
  };

  std::vector<const SmartTerrainNode*> all_neighbors;
  std::vector<const SmartTerrainNode*> forward_neighbors;
  for (std::uint32_t nid : cur.neighbors) {
    const SmartTerrainNode* neighbor = lookup(nid);
    if (neighbor == nullptr || neighbor->id == cur.id) {
      continue;
    }
    bool duplicate = false;
    for (const SmartTerrainNode* existing : all_neighbors) {
      if (existing->id == neighbor->id) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) {
      continue;
    }
    all_neighbors.push_back(neighbor);
    if (neighbor->id != arrived_from) {
      forward_neighbors.push_back(neighbor);
    }
  }
  if (all_neighbors.empty()) {
    return cur.id;
  }
  const auto& pool = forward_neighbors.empty() ? all_neighbors : forward_neighbors;

  switch (squad.goal) {
    case SquadGoal::HoldNode:
      return cur.id;
    case SquadGoal::PatrolRoute: {
      const std::size_t idx =
          (static_cast<std::size_t>(squad.squad_id) +
           static_cast<std::size_t>(cur.id)) %
          pool.size();
      return pool[idx]->id;
    }
    case SquadGoal::AssaultNode: {
      for (const SmartTerrainNode* neighbor : pool) {
        if (neighbor->owner_faction != FactionId::Neutral &&
            neighbor->owner_faction != squad.faction) {
          return neighbor->id;
        }
      }
      for (const SmartTerrainNode* neighbor : pool) {
        if (neighbor->owner_faction == FactionId::Neutral) {
          return neighbor->id;
        }
      }
      return pool.front()->id;
    }
    case SquadGoal::Retreat: {
      for (const SmartTerrainNode* neighbor : all_neighbors) {
        if (neighbor->owner_faction == squad.faction) {
          return neighbor->id;
        }
      }
      for (const SmartTerrainNode* neighbor : all_neighbors) {
        if (neighbor->owner_faction == FactionId::Neutral) {
          return neighbor->id;
        }
      }
      return pool.front()->id;
    }
  }
  return cur.id;
}

void applySkirmishDamage(ALifeSquad& target,
                         double raw_damage,
                         double fresh_health) noexcept {
  double remaining = std::max(0.0, raw_damage);
  while (remaining > 0.0 && target.member_count > 0) {
    const double hp = std::max(1.0, target.avg_health);
    if (remaining >= hp) {
      remaining -= hp;
      --target.member_count;
      if (target.member_count > 0) {
        target.avg_health = std::clamp(fresh_health, 40.0, 100.0);
      } else {
        target.avg_health = 0.0;
      }
    } else {
      target.avg_health = std::max(0.0, target.avg_health - remaining);
      remaining = 0.0;
    }
  }
}

}  // namespace

CoverSpot TacticalCombatBrain::findBestCover(const Vec3& agent_pos,
                                             const Vec3& threat_pos,
                                             const spatial::Bvh3D& world,
                                             double search_radius_m) {
  CoverSpot best{};
  const Vec3 threat_eye = threat_pos + Vec3{0.0, kThreatCoverEyeY, 0.0};
  const double radius = std::max(1.0, search_radius_m);

  auto evaluateCandidate = [&](const Vec3& p, double proximity_weight) {
    const Vec3 crouch_chest = p + Vec3{0.0, kSelfCrouchChestY, 0.0};
    // Must be occluded from threat to qualify as cover.
    if (!segmentBlocked(world, crouch_chest, threat_eye, kCoverOccMask)) {
      return;
    }

    const Vec3 to_threat = threat_pos - p;
    const Vec3 threat_dir =
        normalized({to_threat.x, 0.0, to_threat.z}, {0.0, 0.0, -1.0});
    const Vec3 right = cross(threat_dir, Vec3{0.0, 1.0, 0.0});
    const Vec3 threat_chest = threat_pos + Vec3{0.0, kThreatAimY, 0.0};

    const Vec3 peek_right =
        p + right * kPeekLateralOffsetM + Vec3{0.0, kSelfEyeY, 0.0};
    const Vec3 peek_left =
        p - right * kPeekLateralOffsetM + Vec3{0.0, kSelfEyeY, 0.0};
    const bool right_clear = !segmentBlocked(world, peek_right, threat_chest, kCoverOccMask);
    const bool left_clear = !segmentBlocked(world, peek_left, threat_chest, kCoverOccMask);
    const bool peek_clear = right_clear || left_clear;

    Vec3 peek_world = p;
    if (right_clear) {
      peek_world = p + right * kPeekLateralOffsetM;
    } else if (left_clear) {
      peek_world = p - right * kPeekLateralOffsetM;
    } else {
      // Fallback peek position near the side of cover even when blocked.
      peek_world = p + right * (kPeekLateralOffsetM * 0.7);
    }
    peek_world.y = p.y;

    const double dist_agent = distance(p, agent_pos);
    const double dist_threat = std::hypot(to_threat.x, to_threat.z);

    double score = 100.0;  // Occlusion bonus.
    if (peek_clear) {
      score += 40.0;
    }
    score -= proximity_weight * dist_agent;
    if (dist_threat >= 8.0 && dist_threat <= 35.0) {
      score += 30.0;
    } else if (dist_threat < 8.0) {
      score -= (8.0 - dist_threat) * 4.0;
    } else {
      score -= (dist_threat - 35.0) * 0.5;
    }

    if (!best.valid || score > best.score + 1e-9) {
      best.position = p;
      best.peek_position = peek_world;
      best.cover_normal = normalized({to_threat.x, 0.0, to_threat.z}, {0.0, 0.0, 1.0});
      best.score = score;
      best.valid = true;
    }
  };

  // Include agent's current position first.
  evaluateCandidate(agent_pos, 2.0);

  constexpr double kRingFactors[3] = {0.35, 0.65, 1.0};
  constexpr int kAngleCount = 12;
  for (double factor : kRingFactors) {
    const double ring_r = radius * factor;
    for (int ai = 0; ai < kAngleCount; ++ai) {
      const double angle = (2.0 * kPi * static_cast<double>(ai)) /
                           static_cast<double>(kAngleCount);
      const Vec3 candidate{
          agent_pos.x + std::cos(angle) * ring_r,
          agent_pos.y,
          agent_pos.z + std::sin(angle) * ring_r,
      };
      evaluateCandidate(candidate, 1.5);
    }
  }

  return best;
}

InputCmd TacticalCombatBrain::thinkTick(TacticalAgentMemory& mem,
                                        const CharacterProxyState& self,
                                        const weapons::WeaponState& weapon,
                                        const std::vector<CharacterProxyState>& all_characters,
                                        const spatial::Bvh3D& world,
                                        Tick current_tick,
                                        double dt_s) {
  InputCmd cmd{};
  cmd.tick = current_tick;
  cmd.sequence = mem.seq_counter++;

  const double dt = std::max(0.0, dt_s);
  mem.state_timer_s += dt;
  mem.burst_timer_s += dt;
  mem.threat_age_s += dt;

  const Vec3 self_chest = self.position + Vec3{0.0, kSelfEyeY, 0.0};

  const CharacterProxyState* nearest_visible = nullptr;
  double nearest_visible_dist_sq = std::numeric_limits<double>::infinity();
  const CharacterProxyState* nearest_any = nullptr;
  double nearest_any_dist_sq = std::numeric_limits<double>::infinity();

  for (const auto& other : all_characters) {
    if (!other.alive || other.entity_id == self.entity_id ||
        other.team_id == self.team_id) {
      continue;
    }
    const double d_sq = lengthSq(other.position - self.position);
    if (d_sq > kSightRangeM * kSightRangeM) {
      continue;
    }
    if (d_sq < nearest_any_dist_sq) {
      nearest_any_dist_sq = d_sq;
      nearest_any = &other;
    }
    const Vec3 other_aim = other.position + Vec3{0.0, kThreatAimY, 0.0};
    if (!segmentBlocked(world, self_chest, other_aim, kCoverOccMask)) {
      if (d_sq < nearest_visible_dist_sq) {
        nearest_visible_dist_sq = d_sq;
        nearest_visible = &other;
      }
    }
  }

  bool has_los = false;
  const CharacterProxyState* primary_threat = nullptr;
  if (nearest_visible != nullptr) {
    mem.has_threat = true;
    mem.last_known_threat_pos = nearest_visible->position;
    mem.threat_age_s = 0.0;
    has_los = true;
    primary_threat = nearest_visible;
  } else if (nearest_any != nullptr) {
    if (!mem.has_threat) {
      mem.has_threat = true;
      mem.last_known_threat_pos = nearest_any->position;
      if (mem.threat_age_s > kThreatMemoryS) {
        mem.threat_age_s = 1.0;
      }
    } else {
      mem.last_known_threat_pos = nearest_any->position;
    }
    primary_threat = nearest_any;
  }

  const double threat_dist = (primary_threat != nullptr)
                                 ? distance(self.position, primary_threat->position)
                                 : distance(self.position, mem.last_known_threat_pos);

  const bool weapon_reloading =
      weapon.phase == weapons::WeaponPhase::ReloadingTactical ||
      weapon.phase == weapons::WeaponPhase::ReloadingEmpty;
  const bool ammo_low =
      (weapon.ammo_in_mag <= 3 && !weapon.round_in_chamber) || weapon_reloading;
  const bool has_loaded_round =
      !weapon_reloading && (weapon.ammo_in_mag > 0 || weapon.round_in_chamber);

  auto aimAt = [&](const Vec3& target_pos) {
    computeAim(self.position, target_pos, cmd.yaw_rad, cmd.pitch_rad);
  };
  auto faceAndMoveToward = [&](const Vec3& target_pos) {
    Vec3 delta = target_pos - self.position;
    delta.y = 0.0;
    if (lengthSq(delta) > 0.0625) {
      cmd.yaw_rad = static_cast<float>(std::atan2(-delta.x, -delta.z));
      cmd.move_forward = 1.0f;
      cmd.move_right = 0.0f;
    } else {
      cmd.move_forward = 0.0f;
      cmd.move_right = 0.0f;
    }
  };
  auto maybeThrowGrenade = [&]() {
    if (has_los || !mem.has_threat || mem.threat_age_s <= kGrenadeOccludedS ||
        !mem.grenade_available) {
      return;
    }
    const double gren_dist = distance(self.position, mem.last_known_threat_pos);
    if (gren_dist >= kGrenadeMinRangeM && gren_dist <= kGrenadeMaxRangeM) {
      cmd.buttons |= InputButton::kThrowGrenade;
      cmd.pitch_rad = static_cast<float>(
          std::clamp(static_cast<double>(cmd.pitch_rad) + 0.25, -1.4, 1.4));
      mem.grenade_available = false;
    }
  };

  // Samples the cover aperture directly ahead of the bot with its current look yaw
  // so every state can lean out around a jamb or duck under a sill deliberately.
  auto evaluatePeek = [&]() {
    return gameplay::evaluateAiCoverPeek(
        self.position, static_cast<double>(cmd.yaw_rad), self.stance, world);
  };

  // 1) Patrol when no known threat or threat memory expired.
  if (!mem.has_threat || mem.threat_age_s > kThreatMemoryS) {
    if (mem.state != TacticalState::Patrol) {
      mem.state = TacticalState::Patrol;
      mem.state_timer_s = 0.0;
      mem.active_cover = CoverSpot{};
    }
    const double angle = mem.state_timer_s * 0.25;
    const Vec3 patrol_target =
        mem.home_pos + Vec3{std::cos(angle) * 6.0, 0.0, std::sin(angle) * 6.0};
    faceAndMoveToward(patrol_target);
    if (ammo_low) {
      cmd.buttons |= InputButton::kReload;
    }
    return cmd;
  }

  // 2) Reload in cover when weapon is low or already reloading.
  if (ammo_low) {
    if (mem.state != TacticalState::ReloadInCover) {
      mem.state = TacticalState::ReloadInCover;
      mem.state_timer_s = 0.0;
      if (!mem.active_cover.valid) {
        const CoverSpot spot =
            findBestCover(self.position, mem.last_known_threat_pos, world, 16.0);
        if (spot.valid) {
          mem.active_cover = spot;
        }
      }
    }
    const Vec3 threat_cover_eye =
        mem.last_known_threat_pos + Vec3{0.0, kThreatCoverEyeY, 0.0};
    const bool self_occluded = segmentBlocked(
        world,
        self.position + Vec3{0.0, kSelfCrouchChestY, 0.0},
        threat_cover_eye,
        kCoverOccMask);
    const bool near_cover =
        mem.active_cover.valid &&
        distance(self.position, mem.active_cover.position) <= 1.35;
    const bool in_cover = self_occluded || near_cover || !mem.active_cover.valid;

    aimAt(mem.last_known_threat_pos);
    if (in_cover) {
      cmd.move_forward = 0.0f;
      cmd.move_right = 0.0f;
      cmd.buttons |= InputButton::kCrouch | InputButton::kReload;
    } else {
      faceAndMoveToward(mem.active_cover.position);
      cmd.buttons |= InputButton::kSprint;
      if (self_occluded) {
        cmd.buttons |= InputButton::kCrouch | InputButton::kReload;
      }
    }
    // Step-14: reload visibly below a window sill or low wall, and pull the
    // shoulder back in behind a corner jamb instead of hanging out in the open.
    const gameplay::AiCoverPeekSuggestion reload_peek = evaluatePeek();
    if (aiPeekWantsSillStand(reload_peek)) {
      if (in_cover) {
        cmd.move_forward = 0.0f;
        cmd.move_right = 0.0f;
        cmd.buttons |= InputButton::kCrouch;
      }
    } else if (aiPeekWantsCornerLean(reload_peek)) {
      cmd.move_right = static_cast<float>(-reload_peek.lean_direction *
                                          kAiPeekPullBackScale);
    }
    maybeThrowGrenade();
    return cmd;
  }

  // 3) Combat states with available ammunition.
  if (mem.state == TacticalState::ReloadInCover ||
      mem.state == TacticalState::Patrol) {
    mem.state = TacticalState::PeekAndFire;
    mem.state_timer_s = 0.0;
  }

  if (!mem.active_cover.valid) {
    const CoverSpot spot =
        findBestCover(self.position, mem.last_known_threat_pos, world, 16.0);
    if (spot.valid) {
      mem.active_cover = spot;
      mem.state = TacticalState::SeekCover;
      mem.state_timer_s = 0.0;
    }
  } else if (self.health < 65.0f && mem.state != TacticalState::SeekCover &&
             distance(self.position, mem.active_cover.position) > 2.0) {
    mem.state = TacticalState::SeekCover;
    mem.state_timer_s = 0.0;
  }

  if (mem.state == TacticalState::SeekCover) {
    if (!mem.active_cover.valid ||
        distance(self.position, mem.active_cover.position) <= 1.25) {
      mem.state = TacticalState::PeekAndFire;
      mem.state_timer_s = 0.0;
    } else {
      faceAndMoveToward(mem.active_cover.position);
      const gameplay::AiCoverPeekSuggestion seek_peek = evaluatePeek();
      if (aiPeekWantsCornerLean(seek_peek)) {
        cmd.move_right =
            static_cast<float>(-seek_peek.lean_direction * kAiPeekPullBackScale);
      }
      cmd.buttons |= InputButton::kSprint;
      maybeThrowGrenade();
      return cmd;
    }
  }

  // Alternating tactical cycle: PeekAndFire -> Suppress -> Flank -> PeekAndFire.
  if (mem.state == TacticalState::PeekAndFire && mem.state_timer_s >= kPeekHoldS) {
    mem.state = TacticalState::Suppress;
    mem.state_timer_s = 0.0;
  }
  if (mem.state == TacticalState::Suppress && mem.state_timer_s >= kSuppressHoldS) {
    mem.state = (threat_dist > 12.0) ? TacticalState::Flank : TacticalState::PeekAndFire;
    mem.state_timer_s = 0.0;
  }
  if (mem.state == TacticalState::Flank && mem.state_timer_s >= kFlankHoldS) {
    mem.state = TacticalState::PeekAndFire;
    mem.state_timer_s = 0.0;
  }

  switch (mem.state) {
    case TacticalState::PeekAndFire: {
      aimAt(mem.last_known_threat_pos);
      if (mem.active_cover.valid &&
          distance(self.position, mem.active_cover.peek_position) > 0.35) {
        computeLocalMove(self.position,
                         mem.active_cover.peek_position,
                         cmd.yaw_rad,
                         cmd.move_forward,
                         cmd.move_right);
      } else {
        cmd.move_forward = 0.0f;
        cmd.move_right = 0.0f;
      }
      cmd.buttons |= InputButton::kAds;
      if (has_los && has_loaded_round) {
        const double burst_cycle =
            std::fmod(std::max(0.0, mem.state_timer_s), 1.2);
        if (burst_cycle < 0.55) {
          cmd.buttons |= InputButton::kFire;
        }
      }
      break;
    }
    case TacticalState::Suppress: {
      aimAt(mem.last_known_threat_pos);
      if (mem.active_cover.valid &&
          distance(self.position, mem.active_cover.position) > 0.4) {
        computeLocalMove(self.position,
                         mem.active_cover.position,
                         cmd.yaw_rad,
                         cmd.move_forward,
                         cmd.move_right);
      } else {
        cmd.move_forward = 0.0f;
        cmd.move_right = 0.0f;
      }
      cmd.buttons |= InputButton::kCrouch;
      if (has_loaded_round) {
        const double burst_cycle =
            std::fmod(std::max(0.0, mem.state_timer_s), 1.4);
        if (burst_cycle < 0.35) {
          cmd.buttons |= InputButton::kFire;
        }
      }
      break;
    }
    case TacticalState::Flank: {
      if (mem.active_cover.valid) {
        const Vec3 to_threat = mem.last_known_threat_pos - mem.active_cover.position;
        const Vec3 threat_dir =
            normalized({to_threat.x, 0.0, to_threat.z}, {0.0, 0.0, -1.0});
        const Vec3 right = cross(threat_dir, Vec3{0.0, 1.0, 0.0});
        const double side = ((mem.entity_id & 1ULL) == 0ULL) ? 1.0 : -1.0;
        const Vec3 flank_target =
            mem.active_cover.position + right * (side * 4.5) + threat_dir * 1.5;
        Vec3 to_flank = flank_target - self.position;
        to_flank.y = 0.0;
        if (lengthSq(to_flank) > 0.64) {
          faceAndMoveToward(flank_target);
          cmd.buttons |= InputButton::kSprint;
        } else {
          aimAt(mem.last_known_threat_pos);
          cmd.move_forward = 0.0f;
          cmd.move_right = 0.0f;
        }
      } else {
        aimAt(mem.last_known_threat_pos);
        cmd.move_forward = 0.0f;
        cmd.move_right = 0.0f;
      }
      if (has_los && has_loaded_round) {
        cmd.buttons |= InputButton::kAds | InputButton::kFire;
      }
      break;
    }
    case TacticalState::SeekCover:
    case TacticalState::ReloadInCover:
    case TacticalState::Patrol: {
      aimAt(mem.last_known_threat_pos);
      break;
    }
  }

  // Step-14 cover-aperture leaning during the firing states: rise above a window
  // sill or low wall to shoot cleanly, or commit a shoulder past a corner jamb.
  if (mem.state == TacticalState::PeekAndFire || mem.state == TacticalState::Suppress) {
    const gameplay::AiCoverPeekSuggestion peek = evaluatePeek();
    if (aiPeekWantsSillStand(peek)) {
      cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kCrouch);
    } else if (aiPeekWantsCornerLean(peek)) {
      cmd.move_right = static_cast<float>(peek.lean_direction * kAiPeekLeanOutScale);
    }
  }

  maybeThrowGrenade();
  return cmd;
}

void ALifeWorldSimulator::clear() {
  sim_time_s_ = 0.0;
  next_node_id_ = 1;
  next_squad_id_ = 1;
  rng_state_ = 0xA11FE20261223ULL;
  offline_skirmishes_ = 0;
  nodes_.clear();
  squads_.clear();
  events_.clear();
  online_brains_.clear();
}

std::uint32_t ALifeWorldSimulator::addNode(std::string name,
                                           const Vec3& pos,
                                           double radius_m,
                                           FactionId initial_owner) {
  const std::uint32_t id = next_node_id_++;
  SmartTerrainNode node{};
  node.id = id;
  node.name = std::move(name);
  node.position = pos;
  node.radius_m = std::max(0.5, radius_m);
  node.owner_faction = initial_owner;
  nodes_.push_back(std::move(node));
  return id;
}

void ALifeWorldSimulator::connectBidirectional(std::uint32_t node_a,
                                               std::uint32_t node_b) {
  if (node_a == node_b) {
    return;
  }
  SmartTerrainNode* a = findNode(node_a);
  SmartTerrainNode* b = findNode(node_b);
  if (a == nullptr || b == nullptr) {
    return;
  }
  if (std::find(a->neighbors.begin(), a->neighbors.end(), node_b) ==
      a->neighbors.end()) {
    a->neighbors.push_back(node_b);
  }
  if (std::find(b->neighbors.begin(), b->neighbors.end(), node_a) ==
      b->neighbors.end()) {
    b->neighbors.push_back(node_a);
  }
}

std::uint32_t ALifeWorldSimulator::spawnSquad(FactionId faction,
                                              std::uint32_t start_node,
                                              int member_count,
                                              SquadGoal goal) {
  const std::uint32_t id = next_squad_id_++;
  ALifeSquad squad{};
  squad.squad_id = id;
  squad.faction = faction;
  squad.goal = goal;
  squad.current_node = start_node;
  squad.target_node = start_node;
  squad.travel_progress = 0.0;
  squad.member_count = std::max(1, member_count);
  squad.avg_combat_power = 1.0;
  squad.avg_health = 100.0;
  squad.is_online = false;

  const SmartTerrainNode* node = findNode(start_node);
  if (node != nullptr) {
    squad.world_pos = node->position;
  }
  squads_.push_back(std::move(squad));
  return id;
}

void ALifeWorldSimulator::setOnlineSwitchDistances(double switch_online_m,
                                                   double switch_offline_m) noexcept {
  switch_online_m_ = std::max(1.0, switch_online_m);
  switch_offline_m_ = std::max(switch_online_m_, switch_offline_m);
}

std::size_t ALifeWorldSimulator::onlineSquadCount() const noexcept {
  std::size_t count = 0;
  for (const auto& squad : squads_) {
    if (squad.is_online && squad.member_count > 0) {
      ++count;
    }
  }
  return count;
}

std::size_t ALifeWorldSimulator::offlineSquadCount() const noexcept {
  std::size_t count = 0;
  for (const auto& squad : squads_) {
    if (!squad.is_online && squad.member_count > 0) {
      ++count;
    }
  }
  return count;
}

SmartTerrainNode* ALifeWorldSimulator::findNode(std::uint32_t id) noexcept {
  for (auto& node : nodes_) {
    if (node.id == id) {
      return &node;
    }
  }
  return nullptr;
}

const SmartTerrainNode* ALifeWorldSimulator::findNode(std::uint32_t id) const noexcept {
  for (const auto& node : nodes_) {
    if (node.id == id) {
      return &node;
    }
  }
  return nullptr;
}

double ALifeWorldSimulator::nextUniform01() noexcept {
  std::uint64_t z = (rng_state_ += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  z ^= (z >> 31);
  return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
}

void ALifeWorldSimulator::resolveOfflineSkirmishes() {
  const std::size_t count = squads_.size();
  for (std::size_t i = 0; i < count; ++i) {
    for (std::size_t j = i + 1; j < count; ++j) {
      ALifeSquad& a = squads_[i];
      ALifeSquad& b = squads_[j];
      if (!squadsInContact(a, b, nodes_)) {
        continue;
      }
      ++offline_skirmishes_;

      const double eff_a = static_cast<double>(a.member_count) *
                           std::max(0.1, a.avg_combat_power) *
                           (std::clamp(a.avg_health, 10.0, 100.0) / 100.0);
      const double eff_b = static_cast<double>(b.member_count) *
                           std::max(0.1, b.avg_combat_power) *
                           (std::clamp(b.avg_health, 10.0, 100.0) / 100.0);

      const double dmg_to_b =
          eff_a * kSkirmishBaseDamage * (0.85 + 0.30 * nextUniform01());
      const double dmg_to_a =
          eff_b * kSkirmishBaseDamage * (0.85 + 0.30 * nextUniform01());
      const double fresh_a = 65.0 + 30.0 * nextUniform01();
      const double fresh_b = 65.0 + 30.0 * nextUniform01();

      const int prev_a = a.member_count;
      const int prev_b = b.member_count;

      const std::uint32_t node_a = a.current_node;
      const std::uint32_t node_b = b.current_node;

      applySkirmishDamage(a, dmg_to_a, fresh_a);
      applySkirmishDamage(b, dmg_to_b, fresh_b);

      if (a.member_count < prev_a) {
        if (a.member_count > 0) {
          events_.push_back(ALifeEvent{
              sim_time_s_,
              "Skirmish: squad " + std::to_string(a.squad_id) +
                  " suffered casualties",
              a.squad_id,
              b.squad_id,
              node_a,
          });
          if (a.member_count <= 1 && a.avg_health < 45.0) {
            a.goal = SquadGoal::Retreat;
          }
        } else {
          events_.push_back(ALifeEvent{
              sim_time_s_,
              "Skirmish: squad " + std::to_string(a.squad_id) + " eliminated",
              a.squad_id,
              b.squad_id,
              node_a,
          });
        }
      }
      if (b.member_count < prev_b) {
        if (b.member_count > 0) {
          events_.push_back(ALifeEvent{
              sim_time_s_,
              "Skirmish: squad " + std::to_string(b.squad_id) +
                  " suffered casualties",
              b.squad_id,
              a.squad_id,
              node_b,
          });
          if (b.member_count <= 1 && b.avg_health < 45.0) {
            b.goal = SquadGoal::Retreat;
          }
        } else {
          events_.push_back(ALifeEvent{
              sim_time_s_,
              "Skirmish: squad " + std::to_string(b.squad_id) + " eliminated",
              b.squad_id,
              a.squad_id,
              node_b,
          });
        }
      }
    }
  }
}

void ALifeWorldSimulator::syncOnlineOffline(const Vec3& player_pos,
                                            net::AuthoritativeCellWorld& world) {
  const spatial::Bvh3D& bvh =
      (g_sync_world_bvh != nullptr) ? *g_sync_world_bvh : fallbackEmptyBvh();

  // Guard test honoured by every online A-Life decision below. When no Safe Zone
  // guard is configured the predicate is always false, so the offline/online
  // simulation stays bit-identical for callers that never set a Safe Zone.
  const auto isInsideSafeGuard = [this](const Vec3& p) noexcept {
    return insideSafeGuardVolume(safe_zone_guard_enabled_, safe_zone_center_,
                                 safe_zone_radius_m_, p);
  };
  const bool safe_guard_active = safe_zone_guard_enabled_ && safe_zone_radius_m_ > 0.0;

  // Phase 1: Offline -> Online materialization.
  for (auto& squad : squads_) {
    if (squad.is_online || squad.member_count <= 0) {
      continue;
    }
    if (distance(squad.world_pos, player_pos) <= switch_online_m_) {
      squad.is_online = true;
      squad.online_entity_ids.clear();
      squad.online_entity_ids.reserve(static_cast<std::size_t>(squad.member_count));

      const std::uint8_t team_id = static_cast<std::uint8_t>(squad.faction);
      const float member_health =
          static_cast<float>(std::clamp(squad.avg_health, 15.0, 100.0));
      Vec3 centroid_sum{0.0, 0.0, 0.0};

      for (int i = 0; i < squad.member_count; ++i) {
        const double angle =
            (2.0 * kPi * static_cast<double>(i)) /
            static_cast<double>(squad.member_count);
        const double ring_r = (squad.member_count > 1) ? 1.5 : 0.0;
        Vec3 spawn_pos = squad.world_pos +
                         Vec3{std::cos(angle) * ring_r, 0.0, std::sin(angle) * ring_r};
        spawn_pos.y = squad.world_pos.y;

        // A-Life Raiders must never materialize inside the spawn camp or right on
        // its doorstep: push any member that lands inside radius + 10 m radially
        // outward to radius + 12 m before it becomes a live entity.
        if (safe_guard_active &&
            horizontalDistance(spawn_pos, safe_zone_center_) <=
                safe_zone_radius_m_ + kSafeGuardSpawnMarginM) {
          spawn_pos = pushOutOfSafeGuard(spawn_pos, safe_zone_center_,
                                         safe_zone_radius_m_ + kSafeGuardSpawnPushM,
                                         angle);
        }

        const EntityId eid = world.spawnPlayer(spawn_pos, team_id);
        squad.online_entity_ids.push_back(eid);

        if (!world.playersMut().empty()) {
          auto& slot = world.playersMut().back();
          if (slot.character.entity_id == eid) {
            slot.character.health = member_health;
            slot.character.armor = 50.0f;
            slot.character.grounded = true;
            slot.character.alive = true;
          }
        }

        TacticalAgentMemory mem{};
        mem.entity_id = eid;
        mem.state = TacticalState::Patrol;
        mem.home_pos = spawn_pos;
        mem.last_known_threat_pos = spawn_pos;
        mem.has_threat = false;
        mem.threat_age_s = 999.0;
        mem.grenade_available = true;
        mem.seq_counter = 1;
        online_brains_[eid] = mem;

        centroid_sum += spawn_pos;
      }
      if (!squad.online_entity_ids.empty()) {
        squad.world_pos =
            centroid_sum / static_cast<double>(squad.online_entity_ids.size());
      }
    }
  }

  std::vector<CharacterProxyState> all_chars;
  all_chars.reserve(world.players().size());
  for (const auto& slot : world.players()) {
    all_chars.push_back(slot.character);
  }

  // Safe Zone guard: characters standing inside the spawn bubble are stripped
  // from the perception list once per tick, so no online A-Life member can
  // acquire them as a threat, turn toward them, or open fire on the camp.
  std::vector<CharacterProxyState> guarded_chars;
  if (safe_guard_active) {
    guarded_chars.reserve(all_chars.size());
    for (const CharacterProxyState& other : all_chars) {
      if (isInsideSafeGuard(other.position)) {
        continue;
      }
      guarded_chars.push_back(other);
    }
  }

  // Phase 2: Drive online members and handle Online -> Offline dematerialization.
  for (auto& squad : squads_) {
    if (!squad.is_online) {
      continue;
    }

    int alive_count = 0;
    double health_sum = 0.0;
    Vec3 pos_sum{0.0, 0.0, 0.0};

    for (EntityId eid : squad.online_entity_ids) {
      const net::AuthoritativeCellWorld::PlayerSlot* slot = world.findPlayer(eid);
      if (slot != nullptr && slot->character.alive) {
        ++alive_count;
        health_sum += static_cast<double>(slot->character.health);
        pos_sum += slot->character.position;
      }
    }

    if (alive_count > 0) {
      squad.member_count = alive_count;
      squad.world_pos = pos_sum / static_cast<double>(alive_count);
      squad.avg_health = health_sum / static_cast<double>(alive_count);
    } else {
      squad.member_count = 0;
      squad.avg_health = 0.0;
    }

    if (squad.member_count <= 0 ||
        distance(squad.world_pos, player_pos) >= switch_offline_m_) {
      for (EntityId eid : squad.online_entity_ids) {
        world.removePlayer(eid);
        online_brains_.erase(eid);
      }
      squad.online_entity_ids.clear();
      squad.is_online = false;
      continue;
    }

    const Tick next_tick = world.currentTick() + 1;
    for (EntityId eid : squad.online_entity_ids) {
      const net::AuthoritativeCellWorld::PlayerSlot* slot = world.findPlayer(eid);
      if (slot == nullptr || !slot->character.alive) {
        continue;
      }
      auto brain_it = online_brains_.find(eid);
      if (brain_it == online_brains_.end()) {
        TacticalAgentMemory mem{};
        mem.entity_id = eid;
        mem.home_pos = slot->character.position;
        mem.grenade_available = true;
        mem.seq_counter = 1;
        brain_it = online_brains_.emplace(eid, mem).first;
      }
      TacticalAgentMemory& mem = brain_it->second;
      const weapons::WeaponState& active_weapon =
          (slot->active_slot == 0) ? slot->primary_weapon : slot->secondary_weapon;

      // Safe Zone guard: a threat remembered inside the spawn bubble is dropped
      // outright, so no online A-Life member ever chases the spawn camp.
      if (safe_guard_active && mem.has_threat &&
          isInsideSafeGuard(mem.last_known_threat_pos)) {
        mem.has_threat = false;
        mem.threat_age_s = kThreatMemoryS + 1.0;
        mem.active_cover = CoverSpot{};
      }

      // Guarded perception list (or the raw list when no guard is configured).
      const std::vector<CharacterProxyState>& brain_chars =
          safe_guard_active ? guarded_chars : all_chars;

      InputCmd cmd = TacticalCombatBrain::thinkTick(
          mem, slot->character, active_weapon, brain_chars, bvh, next_tick, kFixedDt);

      // A member standing on the spawn bubble keeps moving but never fires.
      if (safe_guard_active &&
          horizontalDistance(slot->character.position, safe_zone_center_) <=
              safe_zone_radius_m_ + kSafeGuardSelfPaddingM) {
        cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kFire);
        cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kThrowGrenade);
      }

      world.submitInput(eid, cmd);
    }
  }
}

void ALifeWorldSimulator::step(double dt_s,
                               const Vec3& player_pos,
                               net::AuthoritativeCellWorld* online_world,
                               const spatial::Bvh3D* world_bvh) {
  const double dt = std::max(0.0, dt_s);
  sim_time_s_ += dt;

  // 1) Advance offline squads across the strategic node graph.
  if (!nodes_.empty()) {
    for (auto& squad : squads_) {
      if (squad.is_online || squad.member_count <= 0) {
        continue;
      }
      if (findNode(squad.current_node) == nullptr) {
        squad.current_node = nodes_.front().id;
        squad.target_node = squad.current_node;
        squad.travel_progress = 0.0;
        squad.world_pos = nodes_.front().position;
      }

      const bool arrived = (squad.target_node == squad.current_node) ||
                           (squad.travel_progress >= 1.0);
      if (arrived) {
        const std::uint32_t arrived_from = squad.current_node;
        if (squad.target_node != squad.current_node) {
          squad.current_node = squad.target_node;
        }
        squad.travel_progress = 0.0;

        SmartTerrainNode* node = findNode(squad.current_node);
        if (node != nullptr) {
          squad.world_pos = node->position;
          if (node->owner_faction != squad.faction) {
            bool guarded = false;
            for (const auto& other : squads_) {
              if (other.squad_id == squad.squad_id || other.member_count <= 0 ||
                  other.is_online || other.faction == FactionId::Neutral ||
                  other.faction == squad.faction) {
                continue;
              }
              if (other.current_node == node->id &&
                  distance(other.world_pos, node->position) <= node->radius_m + 6.0) {
                guarded = true;
                break;
              }
            }
            if (!guarded) {
              node->owner_faction = squad.faction;
              events_.push_back(ALifeEvent{
                  sim_time_s_,
                  "Squad " + std::to_string(squad.squad_id) + " captured " +
                      node->name,
                  squad.squad_id,
                  0,
                  node->id,
              });
            }
          }
          squad.target_node = selectNextNode(squad, *node, arrived_from, nodes_);
          squad.travel_progress = 0.0;
        }
      }

      // Hold ground if engaged with a hostile offline squad so skirmish resolves.
      bool engaged = false;
      for (const auto& other : squads_) {
        if (squadsInContact(squad, other, nodes_)) {
          engaged = true;
          break;
        }
      }
      if (engaged) {
        continue;
      }

      if (squad.target_node != squad.current_node) {
        const SmartTerrainNode* node_a = findNode(squad.current_node);
        const SmartTerrainNode* node_b = findNode(squad.target_node);
        if (node_a != nullptr && node_b != nullptr) {
          const double edge_len = distance(node_b->position, node_a->position);
          if (edge_len <= 1e-6) {
            squad.travel_progress = 1.0;
            squad.world_pos = node_b->position;
          } else {
            if (squad.speed_mps > 0.0) {
              squad.travel_progress += (squad.speed_mps * dt) / edge_len;
            }
            squad.travel_progress = std::clamp(squad.travel_progress, 0.0, 1.0);
            squad.world_pos =
                lerp(node_a->position, node_b->position, squad.travel_progress);
          }
        }
      }
    }
  }

  // 2) Resolve offline squad skirmishes.
  resolveOfflineSkirmishes();

  // 3) Synchronize online/offline squads when a live world is supplied.
  if (online_world != nullptr) {
    const spatial::Bvh3D* prev_bvh = g_sync_world_bvh;
    g_sync_world_bvh = (world_bvh != nullptr) ? world_bvh : &fallbackEmptyBvh();
    syncOnlineOffline(player_pos, *online_world);
    g_sync_world_bvh = prev_bvh;
  }
}

// ---------------------------------------------------------------------------
// Step 15: Squad Tactics AI 2.0 (Squad Blackboard, Roles, Suppression &
// Light/Sound Hunting)
// ---------------------------------------------------------------------------

namespace {

constexpr std::size_t kMaxActiveStimuli = 32;
constexpr std::size_t kMaxRadioCallouts = 24;
constexpr double kSquadSightRangeM = 80.0;
constexpr double kSharedTargetTimeoutS = 8.0;
constexpr double kCalloutCooldownS = 1.0;
constexpr double kCalloutLifetimeS = 5.0;
constexpr double kStaggerExpireEps = 1e-6;
constexpr double kSuppressionMax = 0.85;
constexpr double kSuppressionMinImpulse = 0.32;
constexpr double kSuppressionDecayRate = 0.45;
constexpr double kFlankLateralOffsetM = 8.5;
constexpr double kSniperPreferredDistM = 14.0;
constexpr double kSniperElevationMarginM = 1.5;
constexpr double kSniperHoldDistM = 18.0;
constexpr double kLightDetectBaseRangeM = 35.0;
constexpr double kLightDetectMaxRangeM = 48.0;
constexpr double kLightAimDotThreshold = 0.45;
constexpr double kSquadBotEyeY = 1.45;
constexpr double kSquadPlayerEyeY = 1.4;

[[nodiscard]] double defaultStimulusLifetime(AiSensoryStimulusKind kind) noexcept {
  switch (kind) {
    case AiSensoryStimulusKind::Gunshot:
      return 4.0;
    case AiSensoryStimulusKind::LightBeam:
      return 3.0;
    case AiSensoryStimulusKind::LaserDot:
      return 4.0;
    case AiSensoryStimulusKind::GlassShatter:
      return 5.0;
    case AiSensoryStimulusKind::Blackout:
      return 12.0;
    case AiSensoryStimulusKind::DoorBreach:
      return 5.0;
  }
  return 6.0;
}

[[nodiscard]] BotTacticalRole assignSquadRole(std::size_t index,
                                              std::size_t count) noexcept {
  if (count >= 2 && index == 0) {
    return BotTacticalRole::Suppressor;
  }
  if (count >= 2 && index == 1) {
    return BotTacticalRole::Flanker;
  }
  if (count >= 3 && index == 2) {
    return BotTacticalRole::Sniper;
  }
  const std::size_t rem = (index >= 3) ? (index - 3) : index;
  switch (rem % 3) {
    case 0:
      return BotTacticalRole::Rifleman;
    case 1:
      return BotTacticalRole::Flanker;
    default:
      return BotTacticalRole::Suppressor;
  }
}

[[nodiscard]] bool hasRecentCalloutText(
    const std::vector<AiRadioCallout>& callouts,
    const std::string& text,
    double window_s) noexcept {
  for (const auto& callout : callouts) {
    if (callout.text == text && callout.age_s < window_s) {
      return true;
    }
  }
  return false;
}

}  // namespace

const char* botTacticalRoleName(BotTacticalRole role) noexcept {
  switch (role) {
    case BotTacticalRole::Rifleman:
      return "RIFLEMAN";
    case BotTacticalRole::Suppressor:
      return "SUPPRESSOR";
    case BotTacticalRole::Flanker:
      return "FLANKER";
    case BotTacticalRole::Sniper:
      return "SNIPER";
  }
  return "RIFLEMAN";
}

void SquadTacticsCoordinator::clear() {
  board_ = SquadBlackboard{};
  stimuli_.clear();
  directives_.clear();
  callouts_.clear();
  stagger_timers_.clear();
  callout_cooldown_s_ = 0.0;
  callout_seq_ = 0;
}

void SquadTacticsCoordinator::pushStimulus(AiSensoryStimulusKind kind,
                                           const Vec3& world_pos,
                                           double radius_m) {
  if (stimuli_.size() >= kMaxActiveStimuli) {
    stimuli_.erase(stimuli_.begin());
  }
  AiSensoryStimulus stim{};
  stim.kind = kind;
  stim.position = world_pos;
  stim.radius_m = std::max(1.0, radius_m);
  stim.age_s = 0.0;
  stim.lifetime_s = defaultStimulusLifetime(kind);
  stimuli_.push_back(stim);
}

void SquadTacticsCoordinator::staggerEntity(EntityId entity_id, double duration_s) {
  if (entity_id == kInvalidEntityId || duration_s <= 0.0) {
    return;
  }
  double& remaining = stagger_timers_[entity_id];
  remaining = std::max(remaining, duration_s);
}

void SquadTacticsCoordinator::emitCallout(EntityId speaker_id,
                                          BotTacticalRole role,
                                          std::string text) {
  if (text.empty()) {
    return;
  }
  if (hasRecentCalloutText(callouts_, text, kCalloutCooldownS)) {
    return;
  }
  if (callouts_.size() >= kMaxRadioCallouts) {
    callouts_.erase(callouts_.begin());
  }
  AiRadioCallout callout{};
  callout.speaker_id = speaker_id;
  callout.speaker_role = role;
  callout.text = std::move(text);
  callout.age_s = 0.0;
  callout.lifetime_s = kCalloutLifetimeS;
  callouts_.push_back(std::move(callout));
  callout_cooldown_s_ = kCalloutCooldownS;
  ++callout_seq_;
}

const SquadBotDirective* SquadTacticsCoordinator::findDirective(
    EntityId id) const noexcept {
  for (const auto& directive : directives_) {
    if (directive.entity_id == id) {
      return &directive;
    }
  }
  return nullptr;
}

std::string SquadTacticsCoordinator::latestCalloutText() const {
  if (callouts_.empty()) {
    return {};
  }
  return callouts_.back().text;
}

void SquadTacticsCoordinator::step(double dt_s,
                                   const Vec3& player_pos,
                                   const Vec3& player_look_dir,
                                   bool player_alive,
                                   bool player_in_cover,
                                   bool player_in_safe_zone,
                                   bool player_flashlight_on,
                                   bool player_laser_on,
                                   bool dark_environment,
                                   const std::vector<CharacterProxyState>& combatants,
                                   const spatial::Bvh3D& world,
                                   EntityId local_player_id) {
  const double dt = std::max(0.0, dt_s);

  // 1) Age and prune transient stimuli, callouts, stagger timers, and cooldown.
  for (auto& stimulus : stimuli_) {
    stimulus.age_s += dt;
  }
  stimuli_.erase(
      std::remove_if(stimuli_.begin(), stimuli_.end(),
                     [](const AiSensoryStimulus& s) {
                       return s.age_s >= s.lifetime_s;
                     }),
      stimuli_.end());

  for (auto& callout : callouts_) {
    callout.age_s += dt;
  }
  callouts_.erase(
      std::remove_if(callouts_.begin(), callouts_.end(),
                     [](const AiRadioCallout& c) {
                       return c.age_s >= c.lifetime_s;
                     }),
      callouts_.end());

  for (auto it = stagger_timers_.begin(); it != stagger_timers_.end();) {
    it->second -= dt;
    if (it->second <= kStaggerExpireEps) {
      it = stagger_timers_.erase(it);
    } else {
      ++it;
    }
  }
  callout_cooldown_s_ = std::max(0.0, callout_cooldown_s_ - dt);

  const bool prev_dark = board_.dark_environment;
  board_.dark_environment = dark_environment;

  bool blackout_active = false;
  bool blackout_just_arrived = false;
  for (const auto& stimulus : stimuli_) {
    if (stimulus.kind == AiSensoryStimulusKind::Blackout) {
      blackout_active = true;
      if (stimulus.age_s <= dt + 1e-4) {
        blackout_just_arrived = true;
      }
    }
  }

  board_.target_freshness_s += dt;

  // 2) Collect alive hostile bots sorted deterministically by entity_id.
  std::vector<const CharacterProxyState*> bots;
  bots.reserve(combatants.size());
  for (const auto& c : combatants) {
    if (c.alive && c.team_id != 0 && c.entity_id != local_player_id) {
      bots.push_back(&c);
    }
  }
  std::sort(bots.begin(), bots.end(),
            [](const CharacterProxyState* a, const CharacterProxyState* b) {
              return a->entity_id < b->entity_id;
            });

  if (board_.target_freshness_s > kSharedTargetTimeoutS || bots.empty()) {
    board_.has_shared_target = false;
  }

  const EntityId first_speaker_id =
      bots.empty() ? kInvalidEntityId : bots.front()->entity_id;
  const BotTacticalRole first_speaker_role =
      bots.empty() ? BotTacticalRole::Rifleman : assignSquadRole(0, bots.size());

  // 3) Environmental dark/blackout callout (emitted before contact callouts so
  // chronologically newer sightings take precedence as latestCalloutText).
  if ((!prev_dark && dark_environment) || blackout_just_arrived) {
    emitCallout(first_speaker_id, first_speaker_role, "POWER OUT! FLASHLIGHTS ON!");
  }

  // 4) Target acquisition (strictly disabled in Safe Zone or when player is dead).
  const bool player_targetable = player_alive && !player_in_safe_zone;
  if (!player_targetable) {
    board_.has_shared_target = false;
    board_.target_in_cover = false;
    board_.suppression_pressure = 0.0;
    board_.target_freshness_s = 999.0;
  } else {
    const Vec3 player_chest = player_pos + Vec3{0.0, kSquadPlayerEyeY, 0.0};
    const double effective_sight_range_m =
        dark_environment ? std::min(kSquadSightRangeM, 18.0) : kSquadSightRangeM;
    bool detected_by_los = false;
    for (const CharacterProxyState* bot : bots) {
      const Vec3 bot_eye = bot->position + Vec3{0.0, kSquadBotEyeY, 0.0};
      if (distance(bot->position, player_pos) <= effective_sight_range_m &&
          !segmentBlocked(world, bot_eye, player_chest, kCoverOccMask)) {
        detected_by_los = true;
        break;
      }
    }
    if (detected_by_los) {
      board_.has_shared_target = true;
      board_.shared_target_pos = player_pos;
      board_.target_freshness_s = 0.0;
      board_.target_in_cover = player_in_cover;
    }

    // Active sensory stimuli alert nearby bots and refresh shared target.
    for (const auto& stimulus : stimuli_) {
      bool nearby = bots.empty();
      for (const CharacterProxyState* bot : bots) {
        if (distance(bot->position, stimulus.position) <= stimulus.radius_m) {
          nearby = true;
          break;
        }
      }
      if (!nearby) {
        continue;
      }
      const bool targets_player_pos =
          distance(stimulus.position, player_pos) <= 2.5;
      board_.has_shared_target = true;
      board_.shared_target_pos = stimulus.position;
      board_.target_freshness_s = 0.0;
      board_.target_in_cover = player_in_cover && targets_player_pos;

      const bool fresh_stimulus = stimulus.age_s <= dt + 1e-4;
      if (fresh_stimulus && callout_cooldown_s_ <= 0.0) {
        if (stimulus.kind == AiSensoryStimulusKind::GlassShatter) {
          emitCallout(first_speaker_id, first_speaker_role,
                      "GLASS SHATTERED! CHECK WINDOWS!");
        } else if (stimulus.kind == AiSensoryStimulusKind::DoorBreach) {
          emitCallout(first_speaker_id, first_speaker_role,
                      "DOOR BREACHED! BREACH AND CLEAR!");
        } else if (stimulus.kind == AiSensoryStimulusKind::Gunshot) {
          emitCallout(first_speaker_id, first_speaker_role,
                      "GUNSHOT! CONTACT!");
        }
      }
    }

    // Player flashlight beam / laser dot detection extends detection range.
    const Vec3 look = normalized(player_look_dir, {0.0, 0.0, -1.0});
    bool light_detected = false;
    if ((player_flashlight_on || player_laser_on) && !bots.empty()) {
      for (const CharacterProxyState* bot : bots) {
        const Vec3 to_bot = bot->position - player_pos;
        const double dist = length(to_bot);
        if (dist <= 1e-4) {
          light_detected = true;
          break;
        }
        const Vec3 dir_to_bot = to_bot * (1.0 / dist);
        const bool aims_toward = dot(look, dir_to_bot) >= kLightAimDotThreshold;
        const bool in_dark_reach =
            dark_environment && (aims_toward || dist <= kLightDetectBaseRangeM) &&
            dist <= kLightDetectMaxRangeM;
        const bool in_lit_reach =
            !dark_environment &&
            (dist <= kLightDetectBaseRangeM ||
             (aims_toward && dist <= kLightDetectMaxRangeM));
        if (in_dark_reach || in_lit_reach) {
          light_detected = true;
          break;
        }
      }
    }
    if (light_detected) {
      board_.has_shared_target = true;
      board_.shared_target_pos = player_pos;
      board_.target_freshness_s = 0.0;
      board_.target_in_cover = player_in_cover;

      bool has_recent_beam = false;
      bool has_recent_laser = false;
      for (const auto& s : stimuli_) {
        if (s.age_s >= 0.2 || distance(s.position, player_pos) > 2.0) {
          continue;
        }
        if (s.kind == AiSensoryStimulusKind::LightBeam) {
          has_recent_beam = true;
        } else if (s.kind == AiSensoryStimulusKind::LaserDot) {
          has_recent_laser = true;
        }
      }
      if (player_flashlight_on && !has_recent_beam) {
        pushStimulus(AiSensoryStimulusKind::LightBeam, player_pos,
                     kLightDetectMaxRangeM);
      }
      if (player_laser_on && !has_recent_laser) {
        pushStimulus(AiSensoryStimulusKind::LaserDot, player_pos,
                     kLightDetectMaxRangeM);
      }

      emitCallout(first_speaker_id, first_speaker_role,
                  "LIGHT SPOTTED! CHECK SECTORS!");
    }
  }

  // 5) Assign complementary roles and emit per-bot directives.
  directives_.clear();
  directives_.reserve(bots.size());
  board_.suppressor_id = kInvalidEntityId;
  board_.flanker_id = kInvalidEntityId;
  board_.sniper_id = kInvalidEntityId;

  const bool flashlights_required = dark_environment || blackout_active;
  bool any_suppressing = false;

  for (std::size_t i = 0; i < bots.size(); ++i) {
    const CharacterProxyState& bot = *bots[i];
    const BotTacticalRole role = assignSquadRole(i, bots.size());
    if (role == BotTacticalRole::Suppressor &&
        board_.suppressor_id == kInvalidEntityId) {
      board_.suppressor_id = bot.entity_id;
    } else if (role == BotTacticalRole::Flanker &&
               board_.flanker_id == kInvalidEntityId) {
      board_.flanker_id = bot.entity_id;
    } else if (role == BotTacticalRole::Sniper &&
               board_.sniper_id == kInvalidEntityId) {
      board_.sniper_id = bot.entity_id;
    }

    SquadBotDirective dir{};
    dir.entity_id = bot.entity_id;
    dir.role = role;
    dir.look_target = board_.has_shared_target ? board_.shared_target_pos : player_pos;
    dir.flashlight_on = flashlights_required;

    const auto stagger_it = stagger_timers_.find(bot.entity_id);
    dir.stagger_remaining_s =
        (stagger_it != stagger_timers_.end()) ? std::max(0.0, stagger_it->second)
                                              : 0.0;
    const bool stunned = dir.stagger_remaining_s > 0.0;

    if (!stunned) {
      const Vec3 target_pos =
          board_.has_shared_target ? board_.shared_target_pos : player_pos;
      switch (role) {
        case BotTacticalRole::Suppressor: {
          if (board_.has_shared_target && player_in_cover && player_targetable) {
            dir.suppress_target = true;
            dir.look_target = board_.shared_target_pos;
            if (board_.suppression_pressure < kSuppressionMinImpulse - 0.02) {
              board_.suppression_pressure = kSuppressionMinImpulse;
            }
            const double blend = std::clamp(dt * 5.0, 0.0, 1.0);
            board_.suppression_pressure +=
                (kSuppressionMax - board_.suppression_pressure) * blend;
            board_.suppression_pressure =
                std::clamp(board_.suppression_pressure, 0.0, kSuppressionMax);
            any_suppressing = true;
            emitCallout(bot.entity_id, role, "PINNING COVER! FLANK LEFT!");
          } else {
            dir.suppress_target = false;
          }
          break;
        }
        case BotTacticalRole::Flanker: {
          if (player_targetable) {
            Vec3 to_target = target_pos - bot.position;
            to_target.y = 0.0;
            const Vec3 aim_dir = normalized(to_target, {0.0, 0.0, -1.0});
            const Vec3 right =
                normalized(cross(aim_dir, Vec3{0.0, 1.0, 0.0}), {1.0, 0.0, 0.0});
            Vec3 waypoint_pos = target_pos + right * kFlankLateralOffsetM;
            waypoint_pos.y = bot.position.y;
            Vec3 waypoint_neg = target_pos - right * kFlankLateralOffsetM;
            waypoint_neg.y = bot.position.y;

            const Vec3 bot_eye = bot.position + Vec3{0.0, kSquadBotEyeY, 0.0};
            const bool pos_blocked = segmentBlocked(
                world, bot_eye,
                waypoint_pos + Vec3{0.0, kSquadBotEyeY, 0.0}, kCoverOccMask);
            const bool neg_blocked = segmentBlocked(
                world, bot_eye,
                waypoint_neg + Vec3{0.0, kSquadBotEyeY, 0.0}, kCoverOccMask);
            bool choose_pos = true;
            if (pos_blocked && !neg_blocked) {
              choose_pos = false;
            } else if (pos_blocked && neg_blocked) {
              choose_pos = ((bot.entity_id & 1ULL) == 0ULL);
            }
            dir.has_waypoint = true;
            dir.move_waypoint = choose_pos ? waypoint_pos : waypoint_neg;
          }
          break;
        }
        case BotTacticalRole::Sniper: {
          if (board_.has_shared_target) {
            const Vec3 sniper_eye = bot.position + Vec3{0.0, kSquadBotEyeY, 0.0};
            const Vec3 target_chest =
                board_.shared_target_pos + Vec3{0.0, kSquadPlayerEyeY, 0.0};
            if (!segmentBlocked(world, sniper_eye, target_chest, kCoverOccMask)) {
              dir.scoping_glint = true;
              dir.look_target = board_.shared_target_pos;
            }
            const double horiz_dist =
                horizontalDistance(bot.position, board_.shared_target_pos);
            const bool elevated =
                bot.position.y >
                board_.shared_target_pos.y + kSniperElevationMarginM;
            if (horiz_dist <= kSniperPreferredDistM && !elevated &&
                player_targetable) {
              Vec3 away = bot.position - board_.shared_target_pos;
              away.y = 0.0;
              away = normalized(away, {0.0, 0.0, 1.0});
              Vec3 hold_pos =
                  board_.shared_target_pos + away * kSniperHoldDistM;
              hold_pos.y = bot.position.y;
              dir.has_waypoint = true;
              dir.move_waypoint = hold_pos;
            }
          }
          break;
        }
        case BotTacticalRole::Rifleman:
          break;
      }
    } else {
      // Staggered bots cannot shoot, suppress, scope, or follow flank routes.
      dir.suppress_target = false;
      dir.scoping_glint = false;
      dir.has_waypoint = false;
    }

    directives_.push_back(dir);
  }

  if (!any_suppressing) {
    board_.suppression_pressure =
        std::max(0.0, board_.suppression_pressure - dt * kSuppressionDecayRate);
  }
}

}  // namespace shooter::ai
