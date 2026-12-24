// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "ai/tactical_ai_alife.hpp"
#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/respawn_and_stealth.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "spatial/navmesh3d.h"
#endif

namespace shooter::gameplay {

/**
 * Permanent camp/spawn Safe Zone volume.
 * Players inside are invulnerable to combat damage, tactical AI bots refuse to
 * target or pursue inside the zone, and Stash banking is unlocked in Extraction.
 */
struct SafeZoneVolume {
  std::uint32_t id = 1;
  Vec3 center{};
  double radius_m = 6.5;
  double min_y = -2.0;
  double max_y = 6.0;
  bool stash_access = true;

  [[nodiscard]] bool contains(const Vec3& p) const noexcept {
    const double dx = p.x - center.x;
    const double dz = p.z - center.z;
    return p.y >= min_y && p.y <= max_y && (dx * dx + dz * dz) <= (radius_m * radius_m);
  }
};

struct ExplosiveBarrel {
  std::uint32_t id = 0;
  Vec3 position{};
  float health = 35.0f;
  float max_health = 35.0f;
  double blast_radius_m = 7.0;
  double max_damage = 125.0;
  bool exploded = false;
};

struct BreakableGlassPanel {
  std::uint32_t id = 0;
  Vec3 center{};
  Vec3 half_extents{0.1, 1.2, 2.0};
  bool shattered = false;
};

struct BarrelDetonationEvent {
  std::uint32_t barrel_id = 0;
  Vec3 position{};
  double blast_radius_m = 7.0;
  std::size_t entities_damaged = 0;
};

struct PlayerMatchStats {
  std::uint32_t kills = 0;
  std::uint32_t deaths = 0;
  std::uint32_t headshots = 0;
  std::uint32_t barrels_detonated = 0;
  double damage_dealt = 0.0;
  double respawn_timer_s = 0.0;
  bool in_safe_zone = false;
};

/**
 * Coordinates permanent Safe Zones, explosive red barrels (with chain-reaction
 * blast damage), breakable glass panels, and live `TacticalCombatBrain` AI bots
 * with death loot drops and Safe-Zone protection inside `AuthoritativeCellWorld`.
 */
class WorldCombatDirector {
 public:
  void clear();

  void addSafeZone(const SafeZoneVolume& zone);
  std::uint32_t addExplosiveBarrel(const Vec3& position, float hp = 35.0f);
  std::uint32_t addBreakableGlass(const Vec3& center, const Vec3& half_extents);
  void setCoverPoints(std::vector<Vec3> cover_points) { cover_points_ = std::move(cover_points); }
  void setStealthEnvironment(const StealthEnvironmentParams& params) noexcept {
    stealth_params_ = params;
  }
  [[nodiscard]] const StealthEnvironmentParams& stealthEnvironment() const noexcept {
    return stealth_params_;
  }

#if SH_HAS_PROGRESSIVE_ENGINE
  /** Builds a multi-floor Progressive Engine `NavMesh3D` from the world BVH. */
  void buildNavMeshFromBvh(const spatial::Bvh3D& bvh,
                           const Vec3& min_bounds,
                           const Vec3& max_bounds,
                           double cell_size_m = 1.8);
  [[nodiscard]] bool hasNavMesh() const noexcept { return !navmesh_.empty(); }
  [[nodiscard]] const fs::spatial::NavMesh3D& navMesh() const noexcept { return navmesh_; }
  [[nodiscard]] bool findNavPath(const Vec3& start,
                                 const Vec3& goal,
                                 std::vector<Vec3>& out_waypoints) const;
#endif

  /** Registers an enemy bot entity in `world` to be driven by `ai::TacticalCombatBrain`. */
  void registerTacticalBot(EntityId bot_id, const Vec3& home_pos);

  [[nodiscard]] bool isInsideAnySafeZone(const Vec3& pos) const noexcept;

  /**
   * Enforces permanent Safe Zone invulnerability for players inside a Safe Zone
   * (restoring pre-tick health/armor if damaged while inside).
   */
  void snapshotPreTickSafePlayers(const net::AuthoritativeCellWorld& world);
  void enforcePostTickSafeZoneProtection(net::AuthoritativeCellWorld& world);

  /**
   * Steps all registered live `TacticalCombatBrain` bots, submitting real `InputCmd`s
   * into `world` (cover seeking, peeking, reloading, smoke-aware LOS, Safe Zone
   * exclusion, and zero-aggression toward players standing in Safe Zones).
   */
  void stepTacticalBots(net::AuthoritativeCellWorld& world,
                        const spatial::Bvh3D& bvh,
                        const TacticalUtilitySystem* tactical_util,
                        double dt_s);

  /**
   * Processes ballistic impacts against explosive barrels (triggering chain-reaction
   * BVH-occluded blasts) and breakable glass panels, and spawns world loot drops
   * whenever an enemy bot transitions from alive -> dead.
   */
  void processCombatEffects(net::AuthoritativeCellWorld& world,
                            const spatial::Bvh3D& bvh,
                            WorldLootRegistry& loot_registry,
                            PlayerMatchStats& local_stats,
                            EntityId local_player_id,
                            std::vector<BarrelDetonationEvent>& out_barrel_blasts);

  /** Respawns `player_id` safely inside the first Safe Zone (or `fallback_pos`). */
  bool respawnPlayerInSafeZone(net::AuthoritativeCellWorld& world,
                               EntityId player_id,
                               const Vec3& fallback_pos) const;

  [[nodiscard]] const std::vector<SafeZoneVolume>& safeZones() const noexcept { return safe_zones_; }
  [[nodiscard]] const std::vector<ExplosiveBarrel>& barrels() const noexcept { return barrels_; }
  [[nodiscard]] const std::vector<BreakableGlassPanel>& glassPanels() const noexcept {
    return glass_panels_;
  }
  [[nodiscard]] std::size_t activeTacticalBotCount() const noexcept { return bot_brains_.size(); }

 private:
  struct SavedVitals {
    float health = 100.0f;
    float armor = 50.0f;
    bool alive = true;
  };

  struct BotEntry {
    ai::TacticalCombatBrain brain{};
    Vec3 home_pos{};
    std::uint32_t input_seq = 1;
    bool was_alive = true;
    bool loot_dropped = false;
    std::vector<Vec3> nav_waypoints;
    std::size_t nav_waypoint_idx = 0;
    double nav_repath_timer_s = 0.0;
  };

  std::uint32_t next_barrel_id_ = 1;
  std::uint32_t next_glass_id_ = 1;
  std::uint32_t loot_rng_counter_ = 1;
  StealthEnvironmentParams stealth_params_{};
  std::vector<SafeZoneVolume> safe_zones_;
  std::vector<ExplosiveBarrel> barrels_;
  std::vector<BreakableGlassPanel> glass_panels_;
  std::vector<Vec3> cover_points_;
  std::unordered_map<EntityId, SavedVitals> pre_tick_safe_vitals_;
  std::unordered_map<EntityId, BotEntry> bot_brains_;
#if SH_HAS_PROGRESSIVE_ENGINE
  fs::spatial::Bvh3D pe_nav_bvh_{};
  fs::spatial::NavMesh3D navmesh_{};
#endif

  void detonateBarrelRecursive(std::size_t idx,
                               net::AuthoritativeCellWorld& world,
                               const spatial::Bvh3D& bvh,
                               PlayerMatchStats& local_stats,
                               std::vector<BarrelDetonationEvent>& out_blasts);
};

}  // namespace shooter::gameplay
