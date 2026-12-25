// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "net/sim_loopback.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Step 17: Biomes, Seasons, World Geography & Playable Deep Rift Chasm
// ---------------------------------------------------------------------------

enum class BiomeKind : std::uint8_t {
  Natural = 0,
  Acid = 1,
  Electric = 2,
  Metallic = 3,
  Stone = 4,
  Arcane = 5,
  RiftChasm = 6,
};

inline constexpr std::size_t kBiomeKindCount = 7u;

enum class NaturalTerrainKind : std::uint8_t {
  None = 0,
  VillageHub = 1,
  Meadow = 2,
  PineForest = 3,
  DeepWoods = 4,
  Wetlands = 5,
};

enum class SeasonKind : std::uint8_t {
  Spring = 0,
  Summer = 1,
  Autumn = 2,
  Winter = 3,
};

inline constexpr std::size_t kSeasonKindCount = 4u;

[[nodiscard]] const char* biomeKindName(BiomeKind kind) noexcept;
[[nodiscard]] const char* biomeShortTag(BiomeKind kind) noexcept;
[[nodiscard]] std::uint32_t biomeAccentHex(BiomeKind kind) noexcept;
[[nodiscard]] const char* naturalTerrainName(NaturalTerrainKind terrain) noexcept;
[[nodiscard]] const char* seasonKindName(SeasonKind season) noexcept;

struct BiomeRegionDef {
  std::uint32_t region_id = 0;
  BiomeKind kind = BiomeKind::Natural;
  NaturalTerrainKind natural_terrain = NaturalTerrainKind::None;
  std::string label;
  Vec3 center{};
  double radius_m = 32.0;
  double blend_width_m = 10.0;
  double min_y = -100.0;
  double max_y = 100.0;
  int priority = 0;
  std::uint8_t recommended_squad = 1;
};

struct BiomeCombatModifiers {
  double gravity_scale = 1.0;             // 0.62 Arcane Campus, 0.78 Rift Chasm, 1.0 normal
  double stealth_visibility_scale = 1.0;  // <1 harder to spot (Summer woods/bushes), >1 easier (Winter/Steel)
  double footstep_noise_scale = 1.0;      // 1.38 Metallic steel, 1.18 Winter snow, 0.82 Natural moss
  double ricochet_chance_bonus = 0.0;     // +0.28 Stone quarry basalt
  double ap_penetration_bonus = 0.0;      // +0.25 Metallic thin steel sheets
  double reload_speed_scale = 1.0;        // 1.18 Arcane rift risk/reward haste
  double sprint_speed_scale = 1.0;        // 1.12 Arcane rift haste
  double thermal_contrast_bonus = 0.0;    // +0.35 Winter cold backdrop
  double hud_psy_interference = 0.0;      // [0..0.45] mild static in Arcane/Rift
  double hud_emp_interference = 0.0;      // [0..0.45] emp glitch in Electric
};

struct BiomeSample {
  BiomeKind dominant = BiomeKind::Natural;
  NaturalTerrainKind natural_terrain = NaturalTerrainKind::Meadow;
  std::array<double, kBiomeKindCount> weights{};
  std::string region_label = "PINE WOODS";
  double snow_cover = 0.0;  // [0..1], high in Winter natural/village, melts in Acid/Metallic/Rift
  bool in_village_safe_zone = false;
  bool in_rift_chasm = false;
  std::uint8_t recommended_squad = 1;
  BiomeCombatModifiers mods{};
};

struct EmpTransformer {
  std::uint32_t id = 0;
  Vec3 position{};
  double radius_m = 1.15;
  double blast_radius_m = 15.0;
  float hp = 45.0f;
  float max_hp = 45.0f;
  bool overloaded = false;
  double recharge_remaining_s = 0.0;
};

struct ArcanePortal {
  std::uint32_t id = 0;
  std::string label;
  Vec3 position{};
  Vec3 destination{};
  double trigger_radius_m = 2.4;
  double cooldown_s = 0.0;
  std::uint32_t color_hex = 0xc084fcu;
};

struct SporePod {
  std::uint32_t id = 0;
  Vec3 position{};
  double radius_m = 0.95;
  double cloud_radius_m = 6.5;
  float hp = 25.0f;
  float max_hp = 25.0f;
  bool burst = false;
  double regrow_remaining_s = 0.0;
};

struct RiftBossLairEntry {
  std::uint32_t lair_id = 0;
  std::string title;
  Vec3 position{};
  MobKind boss_kind = MobKind::GravBehemoth;
  MobKind escort_kind = MobKind::Kinetic;
  std::uint8_t recommended_squad = 6;
  bool cleared = false;
  std::uint32_t raid_bounty_credits = 2500;
};

struct BiomeWorldArcEvent {
  Vec3 start{};
  Vec3 end{};
  std::uint32_t color_hex = 0x38bdf8u;
  double duration_s = 0.35;
};

struct BiomeShotResult {
  bool hit = false;
  bool emp_triggered = false;
  bool spore_burst = false;
  Vec3 impact_pos{};
  std::string log_message;
};

struct BiomeTickOutput {
  BiomeSample player_sample{};
  bool biome_changed = false;
  bool teleported_player = false;
  Vec3 teleport_destination{};
  double environmental_damage = 0.0;
  std::string banner_warning;
  std::vector<BiomeWorldArcEvent> ambient_arcs;
  std::vector<Vec3> seismic_wave_origins;
  std::vector<std::string> log_messages;
};

/**
 * World geography, biome blending, seasonal modifiers, interactive biome
 * props (EMP transformers, arcane portals, spore pods), and deep Rift Chasm
 * raid encounter coordinator.
 */
class BiomeWorldSystem {
 public:
  BiomeWorldSystem();

  void clear();

  /** Creates the default open ~240x240m expedition geography and Rift Chasm. */
  void initDefaultWorldLayout();

  /** Populates biome-native lairs, roaming guards, Rift raid bosses, and hazards. */
  void populateMobsAndHazards(MobsAndLairsSystem& mobs, InteractiveWorldSystem& iworld);

  void setSeason(SeasonKind season) noexcept;
  void cycleSeason() noexcept;
  [[nodiscard]] SeasonKind season() const noexcept { return season_; }

  /** Locks biome sampling to a single preset (e.g. range map or map-editor preview). */
  void setForcedBiomeOverride(bool enabled, BiomeKind kind = BiomeKind::Natural) noexcept;
  [[nodiscard]] bool hasForcedBiomeOverride() const noexcept { return forced_override_; }
  [[nodiscard]] BiomeKind forcedBiomeOverride() const noexcept { return forced_biome_; }

  /** Evaluates blended biome weights, safety flags, snow cover, and combat modifiers. */
  [[nodiscard]] BiomeSample sampleAt(const Vec3& pos) const;

  /** Tests bullet ray against EMP transformers, spore pods, and optional mobs. */
  BiomeShotResult applyBulletRay(const Vec3& ray_origin,
                                 const Vec3& ray_dir,
                                 double max_t,
                                 double base_damage,
                                 MobsAndLairsSystem* mobs = nullptr,
                                 net::AuthoritativeCellWorld* world = nullptr);

  /** Advances ambient arcs, seismic pulses, portals, prop recharge/regrow, and lair clears. */
  BiomeTickOutput step(double dt_s,
                       const Vec3& player_pos,
                       bool player_alive,
                       bool interact_pressed,
                       MobsAndLairsSystem* mobs = nullptr);

  [[nodiscard]] const std::vector<BiomeRegionDef>& regions() const noexcept { return regions_; }
  [[nodiscard]] const std::vector<EmpTransformer>& empTransformers() const noexcept {
    return emp_transformers_;
  }
  [[nodiscard]] const std::vector<ArcanePortal>& arcanePortals() const noexcept {
    return arcane_portals_;
  }
  [[nodiscard]] const std::vector<SporePod>& sporePods() const noexcept { return spore_pods_; }
  [[nodiscard]] const std::vector<RiftBossLairEntry>& riftBossLairs() const noexcept {
    return rift_boss_lairs_;
  }

  [[nodiscard]] Vec3 villageSpawnPos() const noexcept { return {0.0, 0.0, 92.0}; }
  [[nodiscard]] Vec3 riftFloorCenter() const noexcept { return {0.0, -14.0, 0.0}; }
  [[nodiscard]] double riftChasmFloorY() const noexcept { return -14.0; }

 private:
  SeasonKind season_ = SeasonKind::Spring;
  bool forced_override_ = false;
  BiomeKind forced_biome_ = BiomeKind::Natural;
  bool has_last_biome_ = false;
  BiomeKind last_biome_ = BiomeKind::Natural;
  double elapsed_s_ = 0.0;
  double ambient_arc_timer_s_ = 0.25;
  double seismic_timer_s_ = 1.2;
  std::uint32_t arc_seed_ = 1;

  std::uint32_t next_region_id_ = 1;
  std::uint32_t next_transformer_id_ = 1;
  std::uint32_t next_portal_id_ = 1;
  std::uint32_t next_spore_id_ = 1;

  std::vector<BiomeRegionDef> regions_;
  std::vector<EmpTransformer> emp_transformers_;
  std::vector<ArcanePortal> arcane_portals_;
  std::vector<SporePod> spore_pods_;
  std::vector<RiftBossLairEntry> rift_boss_lairs_;
};

}  // namespace shooter::gameplay
