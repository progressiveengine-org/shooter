// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "render/dungeon_prop_catalog.hpp"
#include "render/hero_entity_renderer.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Step 19: Multi-Level Subterranean Dungeon Framework & Tactical Building
// ---------------------------------------------------------------------------

enum class DungeonRoomTheme : std::uint8_t {
  GraniteAdit = 0,
  VitrifiedGallery = 1,
  AcidCollector = 2,
  CryoPocket = 3,
  TungstenArena = 4,
  IndustrialSubstation = 5,
  PipeMaze = 6,
  CryoVault = 7,
  SafeRoom = 8,
};

enum class DungeonHazardKind : std::uint8_t {
  Chasm = 0,
  AcidVat = 1,
  ElectricArc = 2,
  CryoPocket = 3,
  ThinIce = 4,
  SeismicVent = 5,
};

enum class DungeonTransitionKind : std::uint8_t {
  Lift = 0,
  LadderShaft = 1,
  LowGShaft = 2,
  ExtractionLift = 3,
};

enum class BuildableKind : std::uint8_t {
  TimberBridge = 0,    // Spans AcidVat / Chasm / ThinIce preventing damage
  GroundingPylon = 1,  // Measurably suppresses ElectricArc DPS & redirects arcs
  Barricade = 2,       // Blocks enemy projectiles and charging breachers
  BarrelStove = 3,     // Warms squad in -75 C Cryo pockets (halts hypothermia/drain)
  BaunameshRelay = 4,  // Restores subterranean radar/minimap & squad pings
};

inline constexpr std::size_t kBuildableKindCount = 5u;

enum class DungeonDifficultyTier : std::uint8_t {
  Normal = 0,
  Hard = 1,
  AnomalySurge = 2,
};

enum DungeonMutatorFlags : std::uint32_t {
  kMutatorNone = 0u,
  kMutatorReinforcedPacks = 1u << 0,
  kMutatorOverchargedHazards = 1u << 1,
  kMutatorDeepFreeze = 1u << 2,
  kMutatorHighYieldLoot = 1u << 3,
};

[[nodiscard]] std::uint32_t defaultMutatorsForTier(DungeonDifficultyTier tier) noexcept;
[[nodiscard]] std::string formatActiveMutatorsLabel(std::uint32_t mutator_mask);

struct BuildableSpec {
  BuildableKind kind = BuildableKind::TimberBridge;
  const char* key = "";
  const char* display_name = "";
  const char* counter_hint = "";
  Vec3 half_extents{1.2, 0.25, 2.8};
  float max_hp = 180.0f;
  std::uint32_t scrap_cost = 2;
  std::uint32_t electronics_cost = 0;
  double effect_radius_m = 6.0;
  double seismic_damage_mult = 1.0;
  double acid_damage_mult = 1.0;
  bool spans_hazard = false;
};

[[nodiscard]] const BuildableSpec& buildableSpec(BuildableKind kind) noexcept;
[[nodiscard]] const char* dungeonRoomThemeName(DungeonRoomTheme theme) noexcept;
[[nodiscard]] const char* dungeonHazardKindName(DungeonHazardKind kind) noexcept;
[[nodiscard]] const char* dungeonDifficultyName(DungeonDifficultyTier tier) noexcept;

struct DungeonPropPlacement {
  render::DungeonPropKind prop = render::DungeonPropKind::Boulder01;
  Vec3 position{};
  double yaw_rad = 0.0;
  double scale = 1.0;
};

struct RoomPlatformLedge {
  Vec3 center{};
  Vec3 half_extents{2.2, 0.20, 2.2};
  std::string label;
};

struct RoomNode {
  std::uint32_t room_id = 0;
  std::string name;
  DungeonRoomTheme theme = DungeonRoomTheme::GraniteAdit;
  Vec3 center{};
  Vec3 half_extents{10.0, 2.8, 10.0};
  bool is_safe_room = false;
  bool has_ceiling_beams = true;
  bool has_catwalk_grating = false;
  std::vector<std::uint32_t> connected_rooms;
  std::vector<DungeonPropPlacement> props;
  std::vector<RoomPlatformLedge> ledges;
};

struct AirlockDoor {
  std::uint32_t door_id = 0;
  std::string label = "BLAST AIRLOCK";
  Vec3 position{};
  Vec3 half_extents{2.2, 1.9, 0.35};
  double yaw_rad = 0.0;
  bool locked = true;
  std::uint32_t required_switch_id = 0;
  bool requires_hold_breach = false;
  double breach_duration_s = 6.0;
  double breach_progress_s = 0.0;
  double open_progress = 0.0;  // [0..1]
  bool is_open = false;
};

struct PowerSwitch {
  std::uint32_t switch_id = 0;
  std::string label = "BULKHEAD POWER SWITCH";
  Vec3 position{};
  double interact_radius_m = 3.0;
  bool activated = false;
  std::uint32_t unlocks_door_id = 0;
  std::uint32_t unlocks_transition_id = 0;
};

struct DungeonHazardZone {
  std::uint32_t hazard_id = 0;
  DungeonHazardKind kind = DungeonHazardKind::AcidVat;
  std::string label;
  Vec3 center{};
  Vec3 half_extents{4.0, 1.5, 4.0};
  double dps = 16.0;
  double ambient_temp_c = 10.0;       // -75.0 for CryoPocket
  double arc_period_s = 2.6;          // ElectricArc discharge cadence
  double arc_timer_s = 0.0;
  double ice_integrity = 1.0;         // ThinIce cracks down toward 0.0 under weight
  bool ice_broken = false;
  bool requires_gas_mask = false;
  bool active = true;
};

struct SquadCheckpoint {
  std::uint32_t checkpoint_id = 0;
  std::string label = "SQUAD SAFE CHECKPOINT";
  Vec3 position{};
  double radius_m = 4.2;
  bool activated = false;
  bool has_builtin_stove = false;
  double heal_per_s = 18.0;
};

struct LootCache {
  std::uint32_t cache_id = 0;
  std::string label = "EXPEDITION SUPPLY CACHE";
  Vec3 position{};
  double interact_radius_m = 2.8;
  bool opened = false;
  bool is_secret_blueprint = false;
  std::uint32_t reward_credits = 350;
  std::uint32_t scrap_parts = 4;
  std::uint32_t electronics_parts = 2;
  std::string blueprint_name;
};

struct DungeonEnemySpawnSpec {
  bool is_hero_entity = false;
  MobKind mob_kind = MobKind::Kinetic;
  render::HeroEntityKind hero_kind = render::HeroEntityKind::CorruptedFactoryBot;
  Vec3 position{};
  double yaw_rad = 0.0;
  float max_hp = 160.0f;
  bool is_boss = false;
  std::string callsign;
};

struct EncounterWave {
  std::uint32_t wave_id = 0;
  std::string title;
  Vec3 trigger_center{};
  double trigger_radius_m = 10.0;
  bool triggered = false;
  bool cleared = false;
  std::vector<DungeonEnemySpawnSpec> spawns;
  std::uint32_t trigger_on_breach_door_id = 0;
};

struct DungeonAllyUnit {
  render::HeroEntityKind kind = render::HeroEntityKind::UnionMech;
  Vec3 position{};
  double yaw_rad = 0.0;
  double scale = 1.0;
  std::string callsign;
};

struct VerticalTransition {
  std::uint32_t transition_id = 0;
  std::string label = "FLOOR SERVICE LIFT";
  DungeonTransitionKind kind = DungeonTransitionKind::Lift;
  std::uint32_t from_floor = 1;
  std::uint32_t to_floor = 2;
  Vec3 position{};
  double interact_radius_m = 3.2;
  bool unlocked = true;
  std::uint32_t required_switch_id = 0;
  bool requires_boss_defeated = false;
};

struct FloorLayout {
  std::uint32_t floor_number = 1;
  std::string name;
  std::string subtitle;
  DungeonRoomTheme primary_theme = DungeonRoomTheme::GraniteAdit;
  double floor_y_m = 0.0;
  double ceiling_height_m = 5.6;
  double ambient_temp_c = 12.0;
  double gravity_scale = 1.0;
  bool radar_jammed_by_depth = true;
  std::uint32_t fog_color_hex = 0x161b22u;
  double fog_density = 0.018;
  Vec3 spawn_pos{};
  double spawn_yaw_rad = 0.0;
  std::vector<RoomNode> rooms;
  std::vector<AirlockDoor> airlocks;
  std::vector<PowerSwitch> switches;
  std::vector<DungeonHazardZone> hazards;
  std::vector<SquadCheckpoint> checkpoints;
  std::vector<LootCache> loot_caches;
  std::vector<EncounterWave> waves;
  std::vector<VerticalTransition> transitions;
  std::vector<DungeonAllyUnit> allies;
};

struct DungeonDefinition {
  std::string dungeon_id;
  std::string title;
  std::string description;
  std::uint8_t recommended_squad = 4;
  std::vector<FloorLayout> floors;
};

struct BuiltStructure {
  std::uint32_t structure_id = 0;
  std::uint32_t floor_number = 1;
  BuildableKind kind = BuildableKind::TimberBridge;
  Vec3 position{};
  double yaw_rad = 0.0;
  Vec3 half_extents{1.2, 0.25, 2.8};
  float hp = 180.0f;
  float max_hp = 180.0f;
  bool destroyed = false;
  double age_s = 0.0;
  double damage_flash_s = 0.0;
};

struct BuildGhostPreview {
  bool active = false;
  BuildableKind kind = BuildableKind::TimberBridge;
  Vec3 position{};
  double yaw_rad = 0.0;
  bool valid = false;
  bool has_support = false;
  bool enough_resources = true;
  std::string reason;
};

struct DungeonElectricArcVfx {
  Vec3 start{};
  Vec3 end{};
  bool grounded_to_pylon = false;
  std::uint32_t color_hex = 0x38bdf8u;
  double remaining_s = 0.28;
};

struct DungeonActiveEnemy {
  std::uint32_t enemy_id = 0;
  std::uint32_t wave_id = 0;
  bool is_hero_entity = false;
  MobKind mob_kind = MobKind::Kinetic;
  render::HeroEntityKind hero_kind = render::HeroEntityKind::CorruptedFactoryBot;
  std::string callsign;
  Vec3 position{};
  Vec3 home_pos{};
  double yaw_rad = 0.0;
  float hp = 160.0f;
  float max_hp = 160.0f;
  bool alive = true;
  bool is_boss = false;
  std::uint8_t boss_phase = 1;
  double anim_phase_rad = 0.0;
  double attack_timer_s = 1.5;
  double attack_telegraph = 0.0;
  double hit_flash_s = 0.0;
};

struct DungeonTickInput {
  Vec3 player_pos{};
  double player_yaw_rad = 0.0;
  bool gas_mask_equipped = false;
  double gas_mask_filter_ratio = 1.0;
  bool player_grounded = true;
  bool interact_pressed = false;
  double dt_s = kFixedDt;
};

struct DungeonTickOutput {
  double player_damage = 0.0;
  double chasm_damage = 0.0;
  double acid_damage = 0.0;
  double electric_damage = 0.0;
  double cryo_damage = 0.0;
  double thin_ice_damage = 0.0;
  double heal_amount = 0.0;
  double local_temp_c = 12.0;
  double core_body_temp_c = 37.0;
  double suit_battery_ratio = 1.0;
  double gravity_scale = 1.0;
  double emp_disrupt_alpha = 0.0;
  double acid_vignette_alpha = 0.0;
  double cryo_vignette_alpha = 0.0;
  double radar_signal_strength = 0.0;
  bool radar_online = false;
  bool supported_by_bridge = false;
  bool warmed_by_stove = false;
  bool shielded_by_pylon = false;
  bool floor_changed = false;
  std::uint32_t active_floor_number = 1;
  Vec3 respawn_or_teleport_pos{};
  bool teleport_player = false;
  bool extracted_success = false;
  bool boss_active = false;
  std::string boss_name;
  float boss_hp_ratio = 0.0f;
  std::uint8_t boss_phase = 1;
  std::string interact_prompt;
  std::string warning_banner;
  std::vector<DungeonElectricArcVfx> arcs;
  std::vector<Vec3> seismic_wave_origins;
  std::vector<std::string> log_messages;
};

struct DungeonShotResult {
  bool hit = false;
  bool hit_enemy = false;
  bool hit_barricade = false;
  bool killed = false;
  bool boss_phase_changed = false;
  std::uint8_t new_boss_phase = 1;
  std::uint32_t target_id = 0;
  Vec3 hit_point{};
  double damage_applied = 0.0;
  std::uint32_t credits_awarded = 0;
  std::string trophy_dropped;
  std::string message;
};

/**
 * Extensible Step-19 Multi-Level Co-op Dungeon & Anomalous-Physics Tactical
 * Building simulation engine. Supports multi-floor layouts, switches, blast
 * airlocks, hazards, checkpoints, loot caches, vertical transitions, encounter
 * waves, and all 5 physically verified tactical buildables.
 */
class DungeonSystem {
 public:
  void loadDungeon(DungeonDefinition def,
                   DungeonDifficultyTier tier = DungeonDifficultyTier::Normal,
                   std::uint32_t start_floor = 1,
                   std::uint32_t custom_mutators_override = 0u,
                   bool use_custom_mutators = false);
  void clear();

  [[nodiscard]] bool isActive() const noexcept { return active_; }
  [[nodiscard]] const DungeonDefinition& definition() const noexcept { return def_; }
  [[nodiscard]] DungeonDifficultyTier difficultyTier() const noexcept { return tier_; }
  [[nodiscard]] std::uint32_t activeMutators() const noexcept { return active_mutators_; }
  [[nodiscard]] std::uint32_t extraPackSpawnsPerWave() const noexcept;
  [[nodiscard]] double effectiveHazardScale() const noexcept;
  [[nodiscard]] double effectiveRewardScale() const noexcept;
  [[nodiscard]] std::uint32_t currentFloorNumber() const noexcept { return current_floor_; }
  [[nodiscard]] const FloorLayout* currentFloor() const noexcept;
  [[nodiscard]] FloorLayout* currentFloorMut() noexcept;

  bool transitionToFloor(std::uint32_t target_floor, Vec3* out_spawn_pos = nullptr);

  // --- Resource bank for tactical building ---
  void setResources(std::uint32_t scrap, std::uint32_t electronics) noexcept {
    scrap_parts_ = scrap;
    electronics_parts_ = electronics;
  }
  void addResources(std::uint32_t scrap, std::uint32_t electronics) noexcept {
    scrap_parts_ += scrap;
    electronics_parts_ += electronics;
  }
  [[nodiscard]] std::uint32_t scrapParts() const noexcept { return scrap_parts_; }
  [[nodiscard]] std::uint32_t electronicsParts() const noexcept { return electronics_parts_; }
  [[nodiscard]] std::uint32_t totalCreditsEarned() const noexcept { return total_credits_earned_; }
  [[nodiscard]] double runElapsedSec() const noexcept { return run_elapsed_s_; }

  // --- Interactive Tactical Building (Ghost Preview, Support, Placement & Destructibility) ---
  void setBuildMode(bool enabled) noexcept { ghost_.active = enabled; }
  [[nodiscard]] bool buildModeActive() const noexcept { return ghost_.active; }
  void selectBuildable(BuildableKind kind) noexcept { ghost_.kind = kind; }
  void cycleBuildable(int delta) noexcept;
  [[nodiscard]] BuildableKind selectedBuildable() const noexcept { return ghost_.kind; }

  /** Computes color-coded ghost preview (valid=green, invalid=red) with support validation. */
  BuildGhostPreview updateGhostPreview(const Vec3& player_pos,
                                       double player_yaw_rad,
                                       double reach_m = 4.6);
  [[nodiscard]] const BuildGhostPreview& ghostPreview() const noexcept { return ghost_; }

  /** Places the currently previewed structure (or an explicit pose) if validation passes. */
  std::uint32_t tryPlaceSelected(std::string* out_reason = nullptr);
  std::uint32_t tryPlaceAt(BuildableKind kind,
                           const Vec3& pos,
                           double yaw_rad,
                           std::string* out_reason = nullptr);

  /** Applies seismic blast damage to built structures on the active floor. */
  std::size_t applySeismicWaveDamage(const Vec3& origin,
                                     double radius_m,
                                     float base_damage);

  // --- Physical combat & movement queries against built Barricades & Bridges ---
  [[nodiscard]] bool rayBlockedByBarricade(const Vec3& ray_origin,
                                           const Vec3& ray_end,
                                           Vec3* out_hit = nullptr,
                                           std::uint32_t* out_structure_id = nullptr) const;
  [[nodiscard]] bool resolveEntityBlockedByBarricade(const Vec3& from_pos,
                                                     Vec3& in_out_pos,
                                                     double entity_radius_m = 0.55) const;
  [[nodiscard]] bool damageStructure(std::uint32_t structure_id, float damage);
  [[nodiscard]] bool isSupportedByTimberBridge(const Vec3& pos) const noexcept;
  [[nodiscard]] double electricArcSuppressionFactor(const Vec3& pos,
                                                    Vec3* out_pylon_tip = nullptr) const noexcept;
  [[nodiscard]] double effectiveTemperatureC(const Vec3& pos,
                                             bool* out_warmed_by_stove = nullptr) const noexcept;
  [[nodiscard]] double computeRadarSignalStrength(const Vec3& pos) const noexcept;

  // --- Core per-tick simulation & weapon fire ---
  DungeonTickOutput step(const DungeonTickInput& input);
  DungeonShotResult fireShot(const Vec3& ray_origin,
                             const Vec3& ray_dir,
                             double max_range_m,
                             float base_damage,
                             bool armor_piercing = false);

  [[nodiscard]] const std::vector<BuiltStructure>& builtStructures() const noexcept {
    return structures_;
  }
  [[nodiscard]] const std::vector<DungeonActiveEnemy>& activeEnemies() const noexcept {
    return enemies_;
  }
  [[nodiscard]] const std::vector<DungeonElectricArcVfx>& recentArcs() const noexcept {
    return recent_arcs_;
  }
  [[nodiscard]] Vec3 activeCheckpointPos() const noexcept { return active_checkpoint_pos_; }
  [[nodiscard]] double coreBodyTempC() const noexcept { return core_body_temp_c_; }
  [[nodiscard]] double suitBatteryRatio() const noexcept { return suit_battery_ratio_; }
  [[nodiscard]] std::uint32_t enemiesKilled() const noexcept { return enemies_killed_; }
  [[nodiscard]] std::uint32_t bossesDefeatedCount() const noexcept { return bosses_defeated_; }
  [[nodiscard]] std::uint32_t lootCachesOpenedCount() const noexcept { return loot_caches_opened_; }
  [[nodiscard]] bool runCompleted() const noexcept { return run_completed_; }
  [[nodiscard]] std::uint32_t structuresBuiltCount() const noexcept { return structures_built_; }
  [[nodiscard]] const std::vector<std::string>& raidTrophies() const noexcept {
    return raid_trophies_;
  }
  [[nodiscard]] const std::vector<std::string>& collectedBlueprints() const noexcept {
    return collected_blueprints_;
  }
  [[nodiscard]] bool isPhase2ArcsActivated() const noexcept { return phase2_arcs_activated_; }
  [[nodiscard]] bool phase1MinionsSummoned() const noexcept { return phase1_minions_summoned_; }
  [[nodiscard]] bool isFloorBossDefeated() const noexcept;

 private:
  [[nodiscard]] bool isPointInsideAnyRoom(const FloorLayout& fl, const Vec3& pos) const noexcept;
  [[nodiscard]] bool isPointOverVoidHazard(const FloorLayout& fl, const Vec3& pos) const noexcept;
  [[nodiscard]] bool overlapsClosedAirlock(const FloorLayout& fl,
                                           const Vec3& pos,
                                           const Vec3& half_ext) const noexcept;
  [[nodiscard]] bool validatePlacement(BuildableKind kind,
                                       const Vec3& pos,
                                       double yaw_rad,
                                       bool& out_support,
                                       bool& out_resources,
                                       std::string& out_reason) const;
  void spawnFloorInitialState();
  void spawnWaveEnemies(EncounterWave& wave);

  bool active_ = false;
  DungeonDefinition def_{};
  DungeonDifficultyTier tier_ = DungeonDifficultyTier::Normal;
  std::uint32_t active_mutators_ = kMutatorNone;
  std::uint32_t current_floor_ = 1;
  std::uint32_t next_structure_id_ = 1;
  std::uint32_t next_enemy_id_ = 1;
  std::uint32_t scrap_parts_ = 24;
  std::uint32_t electronics_parts_ = 12;
  std::uint32_t total_credits_earned_ = 0;
  std::uint32_t enemies_killed_ = 0;
  std::uint32_t bosses_defeated_ = 0;
  std::uint32_t loot_caches_opened_ = 0;
  bool run_completed_ = false;
  std::uint32_t structures_built_ = 0;
  double run_elapsed_s_ = 0.0;
  double core_body_temp_c_ = 37.0;
  double suit_battery_ratio_ = 1.0;
  Vec3 active_checkpoint_pos_{};
  BuildGhostPreview ghost_{};
  std::vector<BuiltStructure> structures_;
  std::vector<DungeonActiveEnemy> enemies_;
  std::vector<DungeonElectricArcVfx> recent_arcs_;
  std::vector<std::string> raid_trophies_;
  std::vector<std::string> collected_blueprints_;
  bool phase1_minions_summoned_ = false;
  bool phase2_arcs_activated_ = false;
  bool phase3_enraged_announced_ = false;
};

/**
 * Builds the Step-19 2-Floor Subterranean Proving Shaft dungeon showcasing all
 * architectural room nodes, airlocks, power switches, hazards (chasm, acid vat,
 * electric arcs, -75 C cryo pocket, thin ice), vertical lift transition, and all
 * 5 anomalous-physics tactical buildables dressed with Phase-3 Poly Haven props.
 */
struct DungeonCodexRecord {
  std::string dungeon_id;
  std::string title;
  std::uint32_t runs_completed = 0;
  double best_clear_time_s = 0.0;
  DungeonDifficultyTier highest_tier_cleared = DungeonDifficultyTier::Normal;
  std::uint32_t total_enemies_killed = 0;
  std::uint32_t total_bosses_defeated = 0;
  std::uint32_t total_loot_opened = 0;
  std::uint32_t total_credits_earned = 0;
  std::vector<std::string> extracted_artifacts;
};

class DungeonCodexTracker {
 public:
  void recordCompletedRun(const DungeonSystem& sys);
  void clear() { records_.clear(); }
  [[nodiscard]] const DungeonCodexRecord* findRecord(const std::string& dungeon_id) const noexcept;
  [[nodiscard]] const std::vector<DungeonCodexRecord>& records() const noexcept {
    return records_;
  }
  [[nodiscard]] std::uint32_t totalRunsCompleted() const noexcept;
  [[nodiscard]] std::string formatHudSummary(const std::string& dungeon_id) const;
  [[nodiscard]] std::string serializeToString() const;
  void deserializeFromString(const std::string& data);

 private:
  std::vector<DungeonCodexRecord> records_;
};

[[nodiscard]] DungeonDefinition makeStep19ProvingDungeon();

}  // namespace shooter::gameplay
