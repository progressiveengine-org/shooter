// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::ai {

enum class TacticalState : std::uint8_t {
  Patrol = 0,
  SeekCover = 1,
  PeekAndFire = 2,
  Suppress = 3,
  ReloadInCover = 4,
  Flank = 5,
};

struct CoverSpot {
  Vec3 position{};
  Vec3 peek_position{};
  Vec3 cover_normal{0.0, 0.0, 1.0};
  double score = 0.0;
  bool valid = false;
};

struct TacticalAgentMemory {
  EntityId entity_id = kInvalidEntityId;
  TacticalState state = TacticalState::Patrol;
  Vec3 home_pos{};
  Vec3 last_known_threat_pos{};
  bool has_threat = false;
  double threat_age_s = 999.0;
  CoverSpot active_cover{};
  double state_timer_s = 0.0;
  double burst_timer_s = 0.0;
  bool grenade_available = true;
  std::uint32_t seq_counter = 1;
};

/**
 * Clean-room tactical combat decision layer operating over `Bvh3D` cover queries
 * and outputting deterministic `InputCmd` ticks (decoupled from character locomotion
 * owned by `body-simulator`).
 */
class TacticalCombatBrain {
 public:
  /**
   * Evaluates candidate cover points around `agent_pos` against `threat_pos` using
   * `Bvh3D::anyHit` line-of-sight occlusion and returns the highest-scoring protected spot.
   */
  [[nodiscard]] static CoverSpot findBestCover(const Vec3& agent_pos,
                                               const Vec3& threat_pos,
                                               const spatial::Bvh3D& world,
                                               double search_radius_m = 16.0);

  /**
   * Produces the next fixed-tick `InputCmd` for an AI combatant based on its state,
   * weapon ammo, nearby threats, and `Bvh3D` line-of-sight / cover geometry.
   */
  [[nodiscard]] static InputCmd thinkTick(TacticalAgentMemory& mem,
                                          const CharacterProxyState& self,
                                          const weapons::WeaponState& weapon,
                                          const std::vector<CharacterProxyState>& all_characters,
                                          const spatial::Bvh3D& world,
                                          Tick current_tick,
                                          double dt_s);
};

// ---------------------------------------------------------------------------
// Clean-room FOSS A-Life (Offline + Online Persistent World Squad Simulation)
// Inspired by published open-world offline/online simulation architectures.
// ---------------------------------------------------------------------------

enum class FactionId : std::uint8_t {
  Neutral = 0,
  Stalker = 1,
  Duty = 2,
  Raider = 3,
};

enum class SquadGoal : std::uint8_t {
  HoldNode = 0,
  PatrolRoute = 1,
  AssaultNode = 2,
  Retreat = 3,
};

struct SmartTerrainNode {
  std::uint32_t id = 0;
  std::string name;
  Vec3 position{};
  double radius_m = 10.0;
  FactionId owner_faction = FactionId::Neutral;
  std::vector<std::uint32_t> neighbors;
};

struct ALifeSquad {
  std::uint32_t squad_id = 0;
  FactionId faction = FactionId::Neutral;
  SquadGoal goal = SquadGoal::HoldNode;
  std::uint32_t current_node = 0;
  std::uint32_t target_node = 0;
  Vec3 world_pos{};
  double travel_progress = 0.0;  // [0, 1] along edge current_node -> target_node
  double speed_mps = 3.2;
  int member_count = 3;
  double avg_combat_power = 1.0;
  double avg_health = 100.0;
  bool is_online = false;
  std::vector<EntityId> online_entity_ids;
};

struct ALifeEvent {
  double time_s = 0.0;
  std::string summary;
  std::uint32_t squad_a = 0;
  std::uint32_t squad_b = 0;
  std::uint32_t node_id = 0;
};

/**
 * Persistent world simulator advancing squads offline across a strategic graph
 * even far outside player range, and seamlessly transitioning squads between
 * offline statistical simulation and online 3D tactical combat with hysteresis.
 */
class ALifeWorldSimulator {
 public:
  void clear();
  std::uint32_t addNode(std::string name,
                        const Vec3& pos,
                        double radius_m = 10.0,
                        FactionId initial_owner = FactionId::Neutral);
  void connectBidirectional(std::uint32_t node_a, std::uint32_t node_b);

  std::uint32_t spawnSquad(FactionId faction,
                           std::uint32_t start_node,
                           int member_count = 3,
                           SquadGoal goal = SquadGoal::PatrolRoute);

  void setOnlineSwitchDistances(double switch_online_m, double switch_offline_m) noexcept;

  /** Keeps online A-Life squads from spawning inside or firing into a Safe Zone. */
  void setSafeZoneGuard(const Vec3& center, double radius_m) noexcept {
    safe_zone_guard_enabled_ = (radius_m > 0.0);
    safe_zone_center_ = center;
    safe_zone_radius_m_ = radius_m;
  }
  void clearSafeZoneGuard() noexcept { safe_zone_guard_enabled_ = false; }

  /**
   * Advances offline squad movement, node captures, offline faction skirmishes,
   * and evaluates online/offline transitions relative to `player_pos`.
   * When `online_world != nullptr`, materializes/dematerializes real entities and
   * drives online squad members via `TacticalCombatBrain`.
   */
  void step(double dt_s,
            const Vec3& player_pos,
            net::AuthoritativeCellWorld* online_world = nullptr,
            const spatial::Bvh3D* world_bvh = nullptr);

  [[nodiscard]] const std::vector<SmartTerrainNode>& nodes() const noexcept { return nodes_; }
  [[nodiscard]] const std::vector<ALifeSquad>& squads() const noexcept { return squads_; }
  [[nodiscard]] const std::vector<ALifeEvent>& recentEvents() const noexcept { return events_; }
  [[nodiscard]] std::size_t onlineSquadCount() const noexcept;
  [[nodiscard]] std::size_t offlineSquadCount() const noexcept;
  [[nodiscard]] std::uint64_t offlineSkirmishesResolved() const noexcept { return offline_skirmishes_; }

 private:
  double sim_time_s_ = 0.0;
  double switch_online_m_ = 60.0;
  double switch_offline_m_ = 75.0;  // Hysteresis gap prevents border flicker.
  bool safe_zone_guard_enabled_ = false;
  Vec3 safe_zone_center_{};
  double safe_zone_radius_m_ = 0.0;
  std::uint32_t next_node_id_ = 1;
  std::uint32_t next_squad_id_ = 1;
  std::uint64_t rng_state_ = 0xA11FE20261223ULL;
  std::uint64_t offline_skirmishes_ = 0;

  std::vector<SmartTerrainNode> nodes_;
  std::vector<ALifeSquad> squads_;
  std::vector<ALifeEvent> events_;
  std::unordered_map<EntityId, TacticalAgentMemory> online_brains_;

  [[nodiscard]] SmartTerrainNode* findNode(std::uint32_t id) noexcept;
  [[nodiscard]] const SmartTerrainNode* findNode(std::uint32_t id) const noexcept;
  double nextUniform01() noexcept;
  void resolveOfflineSkirmishes();
  void syncOnlineOffline(const Vec3& player_pos,
                         net::AuthoritativeCellWorld& world);
};

}  // namespace shooter::ai
