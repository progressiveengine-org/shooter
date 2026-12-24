// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/safe_zone_and_world.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr double kBarrelRadiusM = 0.55;
constexpr double kBarrelHeightM = 1.05;
constexpr double kGlassAabbPaddingM = 0.15;
constexpr double kArmorAbsorption = 0.40;

thread_local std::unordered_map<const WorldCombatDirector*,
                                std::unordered_map<EntityId, ai::TacticalAgentMemory>>
    g_director_bot_memories;

[[nodiscard]] bool pointInBarrelCylinder(const Vec3& point,
                                         const Vec3& barrel_pos,
                                         double radius_m = kBarrelRadiusM,
                                         double height_m = kBarrelHeightM) noexcept {
  const double dx = point.x - barrel_pos.x;
  const double dz = point.z - barrel_pos.z;
  return (dx * dx + dz * dz) <= (radius_m * radius_m) &&
         point.y >= barrel_pos.y &&
         point.y <= (barrel_pos.y + height_m);
}

void applyDirectArmorDamage(CharacterProxyState& target, double raw_damage) noexcept {
  if (raw_damage <= 0.0 || !target.alive) {
    return;
  }
  double remaining = raw_damage;
  if (target.armor > 0.0f) {
    double absorbed = remaining * kArmorAbsorption;
    if (absorbed > static_cast<double>(target.armor)) {
      absorbed = static_cast<double>(target.armor);
    }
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

[[nodiscard]] bool blastSegmentOccluded(
    const spatial::Bvh3D& bvh,
    const Vec3& origin,
    const Vec3& target,
    const std::vector<ExplosiveBarrel>& barrels) {
  if (bvh.empty()) {
    return false;
  }
  const Vec3 delta = target - origin;
  const double dist = length(delta);
  if (dist <= 0.70) {
    return false;
  }
  RayQuery rq{};
  rq.origin = origin;
  rq.dir = delta * (1.0 / dist);
  rq.t_min = 0.70;
  rq.t_max = std::max(0.70, dist - 0.05);
  rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
  rq.backface_cull = false;
  if (!bvh.anyHit(rq)) {
    return false;
  }
  std::vector<RayHit> hits;
  bvh.raycastAll(rq, hits);
  for (const RayHit& hit : hits) {
    bool hit_barrel_skin = false;
    for (const ExplosiveBarrel& barrel : barrels) {
      if (pointInBarrelCylinder(hit.point, barrel.position, kBarrelRadiusM + 0.15,
                                kBarrelHeightM + 0.15)) {
        hit_barrel_skin = true;
        break;
      }
    }
    if (!hit_barrel_skin) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] LootItem makeBotLootItem(std::uint32_t roll) noexcept {
  LootItem item{};
  switch (roll % 5u) {
    case 0u:
      item.kind = LootItemKind::AmmoBox;
      item.subtype = 1;
      item.quantity = 30;
      item.value_credits = 120;
      item.label = "5.56 Ammo Box";
      break;
    case 1u:
      item.kind = LootItemKind::Medkit;
      item.subtype = 0;
      item.quantity = 1;
      item.value_credits = 180;
      item.label = "Field Medkit";
      break;
    case 2u:
      item.kind = LootItemKind::ArmorPlate;
      item.subtype = 0;
      item.quantity = 1;
      item.value_credits = 200;
      item.label = "Ceramic Armor Plate";
      break;
    case 3u:
      item.kind = LootItemKind::Attachment;
      item.subtype = static_cast<std::uint16_t>(AttachmentKind::RedDotOptic);
      item.quantity = 1;
      item.value_credits = 350;
      item.label = "Red Dot Optic";
      break;
    case 4u:
    default: {
      const std::uint16_t subtype = static_cast<std::uint16_t>((roll / 5u) % 2u);
      item.kind = LootItemKind::ValuableIntel;
      item.subtype = subtype;
      item.quantity = 1;
      item.value_credits = (subtype == 0u) ? 600u : 480u;
      item.label = (subtype == 0u) ? "Gas Mask Intel" : "Binoculars Intel";
      break;
    }
  }
  return item;
}

}  // namespace

void WorldCombatDirector::clear() {
  next_barrel_id_ = 1;
  next_glass_id_ = 1;
  loot_rng_counter_ = 1;
  safe_zones_.clear();
  barrels_.clear();
  glass_panels_.clear();
  cover_points_.clear();
  pre_tick_safe_vitals_.clear();
  bot_brains_.clear();
  g_director_bot_memories.erase(this);
#if SH_HAS_PROGRESSIVE_ENGINE
  pe_nav_bvh_.clear();
  navmesh_.clear();
#endif
}

void WorldCombatDirector::addSafeZone(const SafeZoneVolume& zone) {
  safe_zones_.push_back(zone);
}

std::uint32_t WorldCombatDirector::addExplosiveBarrel(const Vec3& position, float hp) {
  ExplosiveBarrel barrel{};
  barrel.id = next_barrel_id_++;
  barrel.position = position;
  barrel.max_health = std::max(1.0f, hp);
  barrel.health = barrel.max_health;
  barrel.blast_radius_m = 7.0;
  barrel.max_damage = 125.0;
  barrel.exploded = false;
  const std::uint32_t id = barrel.id;
  barrels_.push_back(barrel);
  return id;
}

std::uint32_t WorldCombatDirector::addBreakableGlass(
    const Vec3& center,
    const Vec3& half_extents) {
  BreakableGlassPanel panel{};
  panel.id = next_glass_id_++;
  panel.center = center;
  panel.half_extents = half_extents;
  panel.shattered = false;
  const std::uint32_t id = panel.id;
  glass_panels_.push_back(panel);
  return id;
}

void WorldCombatDirector::registerTacticalBot(EntityId bot_id, const Vec3& home_pos) {
  BotEntry entry{};
  entry.home_pos = home_pos;
  entry.was_alive = true;
  entry.loot_dropped = false;
  bot_brains_[bot_id] = std::move(entry);

  ai::TacticalAgentMemory& mem = g_director_bot_memories[this][bot_id];
  mem = ai::TacticalAgentMemory{};
  mem.entity_id = bot_id;
  mem.state = ai::TacticalState::Patrol;
  mem.home_pos = home_pos;
  mem.last_known_threat_pos = home_pos;
  mem.has_threat = false;
  mem.threat_age_s = 999.0;
  mem.grenade_available = true;
  mem.seq_counter = 1;
}

bool WorldCombatDirector::isInsideAnySafeZone(const Vec3& pos) const noexcept {
  for (const SafeZoneVolume& zone : safe_zones_) {
    if (zone.contains(pos)) {
      return true;
    }
  }
  return false;
}

#if SH_HAS_PROGRESSIVE_ENGINE
void WorldCombatDirector::buildNavMeshFromBvh(const spatial::Bvh3D& bvh,
                                              const Vec3& min_bounds,
                                              const Vec3& max_bounds,
                                              double cell_size_m) {
  const std::vector<spatial::Triangle>& src_tris = bvh.triangles();
  std::vector<fs::spatial::Triangle> pe_tris;
  pe_tris.reserve(src_tris.size());
  for (const spatial::Triangle& tri : src_tris) {
    fs::spatial::Triangle out{};
    out.v0 = fs::Vector3{tri.v0.x, tri.v0.y, tri.v0.z};
    out.v1 = fs::Vector3{tri.v1.x, tri.v1.y, tri.v1.z};
    out.v2 = fs::Vector3{tri.v2.x, tri.v2.y, tri.v2.z};
    out.objectId = static_cast<std::uint64_t>(tri.object_id);
    out.layerMask = tri.layer_mask;
    out.materialTag = static_cast<std::uint16_t>(tri.material);
    out.thicknessHint = tri.thickness_hint_m;
    pe_tris.push_back(out);
  }
  pe_nav_bvh_.build(std::move(pe_tris));

  fs::spatial::NavMeshConfig cfg{};
  cfg.cell_size_m = std::max(0.5, cell_size_m);
  const fs::Vector3 pe_min{min_bounds.x, min_bounds.y, min_bounds.z};
  const fs::Vector3 pe_max{max_bounds.x, max_bounds.y, max_bounds.z};
  navmesh_.buildFromBvh(pe_nav_bvh_, pe_min, pe_max, cfg);
}

bool WorldCombatDirector::findNavPath(const Vec3& start,
                                      const Vec3& goal,
                                      std::vector<Vec3>& out_waypoints) const {
  out_waypoints.clear();
  if (navmesh_.empty()) {
    return false;
  }
  std::vector<fs::Vector3> pe_path;
  const fs::Vector3 pe_start{start.x, start.y, start.z};
  const fs::Vector3 pe_goal{goal.x, goal.y, goal.z};
  if (!navmesh_.findPath(pe_start, pe_goal, pe_path, &pe_nav_bvh_)) {
    return false;
  }
  out_waypoints.reserve(pe_path.size());
  for (const fs::Vector3& pt : pe_path) {
    out_waypoints.push_back(Vec3{pt.x, pt.y, pt.z});
  }
  return !out_waypoints.empty();
}
#endif

void WorldCombatDirector::snapshotPreTickSafePlayers(
    const net::AuthoritativeCellWorld& world) {
  pre_tick_safe_vitals_.clear();
  if (safe_zones_.empty()) {
    return;
  }
  for (const auto& slot : world.players()) {
    if (isInsideAnySafeZone(slot.character.position)) {
      pre_tick_safe_vitals_[slot.character.entity_id] = SavedVitals{
          .health = slot.character.health,
          .armor = slot.character.armor,
          .alive = slot.character.alive,
      };
    }
  }
}

void WorldCombatDirector::enforcePostTickSafeZoneProtection(
    net::AuthoritativeCellWorld& world) {
  if (safe_zones_.empty()) {
    pre_tick_safe_vitals_.clear();
    return;
  }
  for (auto& slot : world.playersMut()) {
    const auto it = pre_tick_safe_vitals_.find(slot.character.entity_id);
    const bool was_safe = (it != pre_tick_safe_vitals_.end());
    const bool is_safe_now = isInsideAnySafeZone(slot.character.position);
    if (!was_safe && !is_safe_now) {
      continue;
    }
    if (was_safe) {
      const SavedVitals& saved = it->second;
      if (slot.character.health < saved.health ||
          slot.character.armor < saved.armor ||
          (!slot.character.alive && saved.alive)) {
        slot.character.health = saved.health;
        slot.character.armor = saved.armor;
        slot.character.alive = saved.alive;
        if (!slot.character.alive) {
          slot.character.velocity = {};
        }
      }
    } else if (!slot.character.alive) {
      // Player stepped into a Safe Zone on this tick and took lethal damage.
      slot.character.alive = true;
      slot.character.health = 100.0f;
      slot.character.armor = 50.0f;
      slot.character.velocity = {};
    }
  }
  pre_tick_safe_vitals_.clear();
}

void WorldCombatDirector::stepTacticalBots(net::AuthoritativeCellWorld& world,
                                           const spatial::Bvh3D& bvh,
                                           const TacticalUtilitySystem* tactical_util,
                                           double dt_s) {
  if (bot_brains_.empty()) {
    return;
  }

  // Disable simple hardcoded patrol override on registered bots so that
  // AuthoritativeCellWorld consumes our tactical InputCmds.
  for (auto& slot : world.playersMut()) {
    if (bot_brains_.find(slot.character.entity_id) != bot_brains_.end()) {
      slot.is_bot = false;
    }
  }

  // Include active smoke volumes as temporary occluders when evaluating LOS
  // inside TacticalCombatBrain::thinkTick.
  spatial::Bvh3D smoke_bvh;
  const spatial::Bvh3D* active_bvh = &bvh;
  if (tactical_util != nullptr && !tactical_util->smokeClouds().empty()) {
    std::vector<spatial::Triangle> tris = bvh.triangles();
    std::uint64_t smoke_obj_id = 900000ULL;
    bool added = false;
    for (const SmokeCloud& cloud : tactical_util->smokeClouds()) {
      if (cloud.current_radius_m < 1.0) {
        continue;
      }
      const double r = cloud.current_radius_m;
      spatial::appendBoxTriangles(tris, cloud.center, {r, r, r}, smoke_obj_id++,
                                  CollisionLayer::kWorldStatic,
                                  MaterialSurfaceId::Generic, 1.0);
      added = true;
    }
    if (added) {
      smoke_bvh.build(std::move(tris));
      active_bvh = &smoke_bvh;
    }
  }

  std::unordered_map<EntityId, const net::AuthoritativeCellWorld::PlayerSlot*> slot_by_id;
  slot_by_id.reserve(world.players().size());
  for (const auto& slot : world.players()) {
    slot_by_id[slot.character.entity_id] = &slot;
  }

  const Tick next_tick = world.currentTick() + 1u;

  // Opposing characters standing inside a Safe Zone are invisible to every
  // tactical bot: they never enter `all_chars`, so the brain can neither acquire
  // them as a threat nor turn toward / fire at the spawn camp.
  std::vector<CharacterProxyState> all_chars;
  all_chars.reserve(world.players().size());
  for (const auto& other_slot : world.players()) {
    const CharacterProxyState& other = other_slot.character;
    if (isInsideAnySafeZone(other.position)) {
      continue;
    }
    all_chars.push_back(other);
  }

  for (auto& [bot_id, entry] : bot_brains_) {
    const auto sit = slot_by_id.find(bot_id);
    if (sit == slot_by_id.end() || sit->second == nullptr) {
      continue;
    }
    const net::AuthoritativeCellWorld::PlayerSlot* slot = sit->second;
    const CharacterProxyState& self = slot->character;
    if (!self.alive) {
      continue;
    }

    const weapons::WeaponState& wstate =
        (slot->active_slot == 0u) ? slot->primary_weapon : slot->secondary_weapon;

    // Run TacticalCombatBrain over the un-modified world BVH, then audit LOS
    // against active smoke clouds when tactical_util is supplied.
    ai::TacticalAgentMemory& bot_memory = g_director_bot_memories[this][bot_id];
    if (bot_memory.has_threat && isInsideAnySafeZone(bot_memory.last_known_threat_pos)) {
      bot_memory.has_threat = false;
      bot_memory.threat_age_s = 999.0;
      bot_memory.active_cover = ai::CoverSpot{};
    }
    InputCmd cmd = ai::TacticalCombatBrain::thinkTick(
        bot_memory, self, wstate, all_chars, *active_bvh, next_tick, dt_s);
    cmd.sequence = entry.input_seq++;

    // Exclude players inside Safe Zones: find nearest eligible opposing entity
    // outside any Safe Zone and verify BVH + smoke LOS.
    const CharacterProxyState* nearest_target = nullptr;
    double nearest_dist_sq = 1e9 * 1e9;
    bool has_valid_target = false;
    for (const auto& other_slot : world.players()) {
      const CharacterProxyState& other = other_slot.character;
      if (!other.alive || other.entity_id == bot_id ||
          other.team_id == self.team_id) {
        continue;
      }
      if (isInsideAnySafeZone(other.position)) {
        continue;
      }
      has_valid_target = true;
      const double d_sq = lengthSq(other.position - self.position);
      if (d_sq < nearest_dist_sq) {
        nearest_dist_sq = d_sq;
        nearest_target = &other;
      }
    }

    if (!has_valid_target) {
      cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kFire);
      cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kThrowGrenade);
      cmd.move_forward = 0.0f;
      cmd.move_right = 0.0f;
    } else if (nearest_target != nullptr) {
      const Vec3 bot_eye =
          self.position + Vec3{0.0, (self.stance == Stance::Crouching) ? 1.15 : 1.62, 0.0};
      const Vec3 target_eye =
          nearest_target->position +
          Vec3{0.0, (nearest_target->stance == Stance::Crouching) ? 1.15 : 1.62, 0.0};
      const StealthDetectionResult det = StealthSensorModel::evaluate(
          bot_eye, target_eye, bvh, tactical_util, stealth_params_);
      const bool detectable = det.visually_detected || det.acoustically_detected;
      const bool has_los = det.visually_detected;
      if (!detectable || !has_los) {
        cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kFire);
        cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kThrowGrenade);
      }
    }

#if SH_HAS_PROGRESSIVE_ENGINE
    if (hasNavMesh()) {
      const double step_dt_nav = std::max(0.0, dt_s);
      entry.nav_repath_timer_s = std::max(0.0, entry.nav_repath_timer_s - step_dt_nav);
      bool has_desired_goal = false;
      Vec3 desired_goal{};
      const ai::TacticalAgentMemory& mem = g_director_bot_memories[this][bot_id];
      if (mem.state == ai::TacticalState::Flank && mem.active_cover.valid) {
        const Vec3 to_threat = mem.last_known_threat_pos - mem.active_cover.position;
        const Vec3 threat_dir =
            normalized({to_threat.x, 0.0, to_threat.z}, {0.0, 0.0, -1.0});
        const Vec3 right = cross(threat_dir, Vec3{0.0, 1.0, 0.0});
        const double side = ((bot_id & 1ULL) == 0ULL) ? 1.0 : -1.0;
        desired_goal = mem.active_cover.position + right * (side * 4.5) + threat_dir * 1.5;
        has_desired_goal = true;
      } else if (mem.active_cover.valid &&
                 (mem.state == ai::TacticalState::SeekCover ||
                  mem.state == ai::TacticalState::ReloadInCover ||
                  mem.state == ai::TacticalState::PeekAndFire)) {
        desired_goal = mem.active_cover.position;
        has_desired_goal = true;
      }

      const Vec3 goal_delta = desired_goal - self.position;
      const double goal_dist = length(goal_delta);
      if (has_desired_goal && goal_dist > 2.2) {
        if (entry.nav_repath_timer_s <= 0.0 || entry.nav_waypoints.empty() ||
            entry.nav_waypoint_idx >= entry.nav_waypoints.size()) {
          if (findNavPath(self.position, desired_goal, entry.nav_waypoints)) {
            entry.nav_waypoint_idx = 0;
            entry.nav_repath_timer_s = 0.8;
          } else {
            entry.nav_waypoints.clear();
            entry.nav_waypoint_idx = 0;
            entry.nav_repath_timer_s = 0.4;
          }
        }
        while (entry.nav_waypoint_idx < entry.nav_waypoints.size()) {
          const Vec3& wp = entry.nav_waypoints[entry.nav_waypoint_idx];
          const double horiz = std::hypot(wp.x - self.position.x, wp.z - self.position.z);
          const double vert = std::abs(wp.y - self.position.y);
          if (horiz <= 1.1 && vert <= 1.0) {
            ++entry.nav_waypoint_idx;
          } else {
            break;
          }
        }
        if (entry.nav_waypoint_idx < entry.nav_waypoints.size()) {
          const Vec3& wp = entry.nav_waypoints[entry.nav_waypoint_idx];
          const double yaw = static_cast<double>(cmd.yaw_rad);
          const double sy = std::sin(yaw);
          const double cy = std::cos(yaw);
          const Vec3 forward{-sy, 0.0, -cy};
          const Vec3 right{cy, 0.0, -sy};
          Vec3 to_wp = wp - self.position;
          to_wp.y = 0.0;
          const double to_wp_len = length(to_wp);
          if (to_wp_len > 1e-4) {
            const Vec3 dir = to_wp * (1.0 / to_wp_len);
            cmd.move_forward = static_cast<float>(std::clamp(dot(dir, forward), -1.0, 1.0));
            cmd.move_right = static_cast<float>(std::clamp(dot(dir, right), -1.0, 1.0));
          }
        } else {
          entry.nav_waypoints.clear();
          entry.nav_waypoint_idx = 0;
        }
      } else if (entry.nav_waypoints.size() > 0u) {
        entry.nav_waypoints.clear();
        entry.nav_waypoint_idx = 0;
      }
    }
#endif

    // Safety clamp: never walk into a Safe Zone or fire while entering/inside one.
    const double yaw = static_cast<double>(cmd.yaw_rad);
    const double sy = std::sin(yaw);
    const double cy = std::cos(yaw);
    const Vec3 forward{-sy, 0.0, -cy};
    const Vec3 right{cy, 0.0, -sy};
    const double move_speed = ((cmd.buttons & InputButton::kCrouch) != 0)
                                  ? 2.4
                                  : (((cmd.buttons & InputButton::kSprint) != 0)
                                         ? 7.0
                                         : 4.5);
    Vec3 wish =
        forward * std::clamp(static_cast<double>(cmd.move_forward), -1.0, 1.0) +
        right * std::clamp(static_cast<double>(cmd.move_right), -1.0, 1.0);
    const double wish_len = length(wish);
    if (wish_len > 1.0) {
      wish = wish * (1.0 / wish_len);
    }
    const double step_dt = std::max(0.0, dt_s);
    const Vec3 predicted_pos =
        self.position +
        Vec3{wish.x * move_speed * step_dt, 0.0, wish.z * move_speed * step_dt};

    if (isInsideAnySafeZone(predicted_pos) || isInsideAnySafeZone(self.position)) {
      cmd.move_forward = 0.0f;
      cmd.move_right = 0.0f;
      cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kFire);
      cmd.buttons &= static_cast<std::uint16_t>(~InputButton::kThrowGrenade);
    }

    world.submitInput(bot_id, cmd);
  }
}

void WorldCombatDirector::detonateBarrelRecursive(
    std::size_t idx,
    net::AuthoritativeCellWorld& world,
    const spatial::Bvh3D& bvh,
    PlayerMatchStats& local_stats,
    std::vector<BarrelDetonationEvent>& out_blasts) {
  if (idx >= barrels_.size()) {
    return;
  }
  ExplosiveBarrel& barrel = barrels_[idx];
  if (barrel.exploded) {
    return;
  }
  barrel.exploded = true;
  barrel.health = 0.0f;

  BarrelDetonationEvent ev{};
  ev.barrel_id = barrel.id;
  ev.position = barrel.position;
  ev.blast_radius_m = barrel.blast_radius_m;
  ev.entities_damaged = 0;

  const Vec3 blast_origin = barrel.position + Vec3{0.0, 0.55, 0.0};

  for (auto& slot : world.playersMut()) {
    CharacterProxyState& ch = slot.character;
    if (!ch.alive || isInsideAnySafeZone(ch.position)) {
      continue;
    }
    const Vec3 target_pt = ch.position + Vec3{0.0, 1.0, 0.0};
    const double dist = distance(blast_origin, target_pt);
    if (dist > barrel.blast_radius_m) {
      continue;
    }
    if (blastSegmentOccluded(bvh, blast_origin, target_pt, barrels_)) {
      continue;
    }
    const double falloff =
        std::clamp(1.0 - dist / std::max(1e-6, barrel.blast_radius_m), 0.0, 1.0);
    const double dmg = barrel.max_damage * std::pow(falloff, 1.5);
    if (dmg <= 0.0) {
      continue;
    }
    applyDirectArmorDamage(ch, dmg);
    ++ev.entities_damaged;
  }

  ++local_stats.barrels_detonated;
  out_blasts.push_back(ev);

  // Chain-detonate neighboring unexploded barrels within blast radius.
  for (std::size_t j = 0; j < barrels_.size(); ++j) {
    if (j == idx || barrels_[j].exploded) {
      continue;
    }
    const Vec3 other_pt = barrels_[j].position + Vec3{0.0, 0.55, 0.0};
    const double dist = distance(blast_origin, other_pt);
    if (dist > barrel.blast_radius_m) {
      continue;
    }
    if (blastSegmentOccluded(bvh, blast_origin, other_pt, barrels_)) {
      continue;
    }
    detonateBarrelRecursive(j, world, bvh, local_stats, out_blasts);
  }
}

void WorldCombatDirector::processCombatEffects(
    net::AuthoritativeCellWorld& world,
    const spatial::Bvh3D& bvh,
    WorldLootRegistry& loot_registry,
    PlayerMatchStats& local_stats,
    EntityId local_player_id,
    std::vector<BarrelDetonationEvent>& out_barrel_blasts) {
  for (const combat::ProjectileImpactEvent& impact : world.lastTickImpacts()) {
    if (!impact.hit_character) {
      for (std::size_t i = 0; i < barrels_.size(); ++i) {
        ExplosiveBarrel& barrel = barrels_[i];
        if (barrel.exploded) {
          continue;
        }
        if (pointInBarrelCylinder(impact.point, barrel.position)) {
          const double dmg =
              std::clamp(impact.impact_speed_mps * 0.105, 28.0, 92.0);
          barrel.health -= static_cast<float>(dmg);
          if (barrel.health <= 0.0f) {
            detonateBarrelRecursive(i, world, bvh, local_stats,
                                    out_barrel_blasts);
            break;
          }
        }
      }
    }

    for (BreakableGlassPanel& panel : glass_panels_) {
      if (panel.shattered) {
        continue;
      }
      const Vec3 pmin =
          panel.center - panel.half_extents -
          Vec3{kGlassAabbPaddingM, kGlassAabbPaddingM, kGlassAabbPaddingM};
      const Vec3 pmax =
          panel.center + panel.half_extents +
          Vec3{kGlassAabbPaddingM, kGlassAabbPaddingM, kGlassAabbPaddingM};
      if (impact.point.x >= pmin.x && impact.point.x <= pmax.x &&
          impact.point.y >= pmin.y && impact.point.y <= pmax.y &&
          impact.point.z >= pmin.z && impact.point.z <= pmax.z) {
        panel.shattered = true;
      }
    }

    if (impact.hit_character && local_player_id != kInvalidEntityId &&
        impact.owner_id == local_player_id) {
      local_stats.damage_dealt += impact.damage;
      if (impact.hit_zone == HitZone::Head) {
        ++local_stats.headshots;
      }
    }
  }

  const net::AuthoritativeCellWorld::PlayerSlot* local_slot =
      (local_player_id != kInvalidEntityId)
          ? world.findPlayer(local_player_id)
          : nullptr;
  if (local_slot != nullptr) {
    local_stats.in_safe_zone =
        isInsideAnySafeZone(local_slot->character.position);
    if (!local_slot->character.alive) {
      if (local_stats.respawn_timer_s <= 0.0) {
        ++local_stats.deaths;
        local_stats.respawn_timer_s = 1.0;
      }
    } else {
      local_stats.respawn_timer_s = 0.0;
    }
  }

  // Detect bot death transitions for kill attribution and loot drops.
  for (auto& [bot_id, entry] : bot_brains_) {
    if (!entry.was_alive) {
      continue;
    }
    const net::AuthoritativeCellWorld::PlayerSlot* slot = world.findPlayer(bot_id);
    if (slot == nullptr) {
      continue;
    }
    if (!slot->character.alive) {
      entry.was_alive = false;
      ++local_stats.kills;
      if (!entry.loot_dropped) {
        entry.loot_dropped = true;
        const std::uint32_t roll = loot_rng_counter_++;
        LootItem item = makeBotLootItem(roll);
        (void)loot_registry.spawnDrop(slot->character.position,
                                      std::move(item));
      }
    }
  }
}

bool WorldCombatDirector::respawnPlayerInSafeZone(
    net::AuthoritativeCellWorld& world,
    EntityId player_id,
    const Vec3& fallback_pos) const {
  for (auto& slot : world.playersMut()) {
    if (slot.character.entity_id != player_id) {
      continue;
    }
    const Vec3 spawn_pos =
        !safe_zones_.empty() ? safe_zones_[0].center : fallback_pos;
    slot.character.position = spawn_pos;
    slot.character.velocity = {};
    slot.character.health = 100.0f;
    slot.character.armor = 50.0f;
    slot.character.alive = true;
    slot.character.grounded = true;
    slot.primary_weapon.reserve_ammo =
        std::max<std::uint16_t>(slot.primary_weapon.reserve_ammo, 120u);
    slot.secondary_weapon.reserve_ammo =
        std::max<std::uint16_t>(slot.secondary_weapon.reserve_ammo, 60u);
    return true;
  }
  return false;
}

}  // namespace shooter::gameplay
