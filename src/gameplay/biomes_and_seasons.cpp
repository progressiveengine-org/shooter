// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/biomes_and_seasons.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr double kMaxStepDtS = 0.2;
constexpr double kAmbientArcPeriodS = 1.8;
constexpr double kSeismicPeriodS = 4.5;
constexpr double kPortalCooldownS = 3.5;
constexpr double kTransformerRechargeS = 35.0;
constexpr double kSporeRegrowS = 25.0;
constexpr double kMinRechargeS = 1e-6;

// Default expedition coordinates (shared with mob/hazard population).
constexpr double kVillageCenterX = 0.0;
constexpr double kVillageCenterZ = 88.0;
constexpr double kVillageRadiusM = 24.0;
constexpr double kRiftFloorY = -14.0;
constexpr double kNaturalSurfaceMinY = -2.0;
constexpr double kNaturalSurfaceMaxY = 80.0;

[[nodiscard]] constexpr std::size_t biomeIndex(BiomeKind kind) noexcept {
  return static_cast<std::size_t>(kind);
}

[[nodiscard]] bool biomeValid(BiomeKind kind) noexcept {
  return biomeIndex(kind) < kBiomeKindCount;
}

[[nodiscard]] bool intersectRaySphere(const Vec3& origin,
                                      const Vec3& unit_dir,
                                      const Vec3& center,
                                      double radius,
                                      double max_t,
                                      double& out_t) noexcept {
  if (!(radius > 0.0) || !(max_t >= 0.0)) {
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

[[nodiscard]] double unitHash01(std::uint32_t seed) noexcept {
  std::uint32_t h = seed * 0x9E3779B1u + 0x85EBCA77u;
  h ^= h >> 15;
  h *= 0x2545F491u;
  h ^= h >> 13;
  return static_cast<double>(h & 0x00FFFFFFu) / static_cast<double>(0x01000000u);
}

[[nodiscard]] BiomeCombatModifiers defaultBiomeMods(BiomeKind kind) noexcept {
  BiomeCombatModifiers m{};
  switch (kind) {
    case BiomeKind::Natural:
      m.gravity_scale = 1.0;
      m.stealth_visibility_scale = 1.0;
      m.footstep_noise_scale = 1.0;
      m.ricochet_chance_bonus = 0.0;
      m.ap_penetration_bonus = 0.0;
      m.reload_speed_scale = 1.0;
      m.sprint_speed_scale = 1.0;
      m.thermal_contrast_bonus = 0.0;
      m.hud_psy_interference = 0.0;
      m.hud_emp_interference = 0.0;
      break;
    case BiomeKind::Acid:
      m.gravity_scale = 1.0;
      m.stealth_visibility_scale = 1.08;
      m.footstep_noise_scale = 0.90;
      m.ricochet_chance_bonus = 0.0;
      m.ap_penetration_bonus = 0.0;
      m.reload_speed_scale = 0.96;
      m.sprint_speed_scale = 0.95;
      m.thermal_contrast_bonus = 0.12;
      m.hud_psy_interference = 0.05;
      m.hud_emp_interference = 0.04;
      break;
    case BiomeKind::Electric:
      m.gravity_scale = 1.0;
      m.stealth_visibility_scale = 1.05;
      m.footstep_noise_scale = 1.06;
      m.ricochet_chance_bonus = 0.06;
      m.ap_penetration_bonus = 0.0;
      m.reload_speed_scale = 1.0;
      m.sprint_speed_scale = 1.0;
      m.thermal_contrast_bonus = 0.10;
      m.hud_psy_interference = 0.0;
      m.hud_emp_interference = 0.28;
      break;
    case BiomeKind::Metallic:
      m.gravity_scale = 1.0;
      m.stealth_visibility_scale = 1.20;
      m.footstep_noise_scale = 1.38;
      m.ricochet_chance_bonus = 0.12;
      m.ap_penetration_bonus = 0.25;
      m.reload_speed_scale = 1.0;
      m.sprint_speed_scale = 1.0;
      m.thermal_contrast_bonus = 0.14;
      m.hud_psy_interference = 0.0;
      m.hud_emp_interference = 0.06;
      break;
    case BiomeKind::Stone:
      m.gravity_scale = 1.0;
      m.stealth_visibility_scale = 0.96;
      m.footstep_noise_scale = 1.04;
      m.ricochet_chance_bonus = 0.28;
      m.ap_penetration_bonus = 0.0;
      m.reload_speed_scale = 1.0;
      m.sprint_speed_scale = 0.98;
      m.thermal_contrast_bonus = -0.04;
      m.hud_psy_interference = 0.0;
      m.hud_emp_interference = 0.0;
      break;
    case BiomeKind::Arcane:
      m.gravity_scale = 0.62;
      m.stealth_visibility_scale = 0.96;
      m.footstep_noise_scale = 0.88;
      m.ricochet_chance_bonus = 0.0;
      m.ap_penetration_bonus = 0.0;
      m.reload_speed_scale = 1.18;
      m.sprint_speed_scale = 1.12;
      m.thermal_contrast_bonus = 0.06;
      m.hud_psy_interference = 0.34;
      m.hud_emp_interference = 0.08;
      break;
    case BiomeKind::RiftChasm:
      m.gravity_scale = 0.78;
      m.stealth_visibility_scale = 0.94;
      m.footstep_noise_scale = 0.92;
      m.ricochet_chance_bonus = 0.0;
      m.ap_penetration_bonus = 0.0;
      m.reload_speed_scale = 1.10;
      m.sprint_speed_scale = 1.06;
      m.thermal_contrast_bonus = 0.10;
      m.hud_psy_interference = 0.42;
      m.hud_emp_interference = 0.18;
      break;
  }
  return m;
}

[[nodiscard]] double seasonSnowBase(SeasonKind season) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return 0.04;
    case SeasonKind::Summer:
      return 0.0;
    case SeasonKind::Autumn:
      return 0.08;
    case SeasonKind::Winter:
      return 0.85;
  }
  return 0.0;
}

[[nodiscard]] double terrainSnowFactor(NaturalTerrainKind terrain) noexcept {
  switch (terrain) {
    case NaturalTerrainKind::VillageHub:
      return 0.78;
    case NaturalTerrainKind::Meadow:
      return 1.0;
    case NaturalTerrainKind::PineForest:
      return 0.96;
    case NaturalTerrainKind::DeepWoods:
      return 0.92;
    case NaturalTerrainKind::Wetlands:
      return 0.80;
    case NaturalTerrainKind::None:
      return 0.95;
  }
  return 1.0;
}

[[nodiscard]] double biomeSnowMeltFactor(BiomeKind kind) noexcept {
  switch (kind) {
    case BiomeKind::Natural:
      return 1.0;
    case BiomeKind::Acid:
      return 0.04;
    case BiomeKind::Electric:
      return 0.30;
    case BiomeKind::Metallic:
      return 0.12;
    case BiomeKind::Stone:
      return 0.42;
    case BiomeKind::Arcane:
      return 0.08;
    case BiomeKind::RiftChasm:
      return 0.0;
  }
  return 1.0;
}

[[nodiscard]] double seasonalNaturalStealth(SeasonKind season,
                                            NaturalTerrainKind terrain) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return (terrain == NaturalTerrainKind::PineForest ||
              terrain == NaturalTerrainKind::DeepWoods)
                 ? 0.88
                 : 0.92;
    case SeasonKind::Summer:
      return (terrain == NaturalTerrainKind::PineForest ||
              terrain == NaturalTerrainKind::DeepWoods ||
              terrain == NaturalTerrainKind::Wetlands)
                 ? 0.74
                 : 0.80;
    case SeasonKind::Autumn:
      return 0.88;
    case SeasonKind::Winter:
      return 1.08;
  }
  return 1.0;
}

[[nodiscard]] double seasonalNaturalFootstep(SeasonKind season) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return 0.86;
    case SeasonKind::Summer:
      return 0.82;
    case SeasonKind::Autumn:
      return 0.94;
    case SeasonKind::Winter:
      return 1.18;
  }
  return 1.0;
}

[[nodiscard]] BiomeCombatModifiers blendModifiers(
    const std::array<double, kBiomeKindCount>& weights,
    SeasonKind season,
    NaturalTerrainKind natural_terrain,
    double snow_cover) noexcept {
  BiomeCombatModifiers out{};
  out.gravity_scale = 0.0;
  out.stealth_visibility_scale = 0.0;
  out.footstep_noise_scale = 0.0;
  out.ricochet_chance_bonus = 0.0;
  out.ap_penetration_bonus = 0.0;
  out.reload_speed_scale = 0.0;
  out.sprint_speed_scale = 0.0;
  out.thermal_contrast_bonus = 0.0;
  out.hud_psy_interference = 0.0;
  out.hud_emp_interference = 0.0;

  double total = 0.0;
  for (std::size_t i = 0; i < kBiomeKindCount; ++i) {
    const double w = weights[i];
    if (w <= 0.0) {
      continue;
    }
    total += w;
    const BiomeKind kind = static_cast<BiomeKind>(i);
    BiomeCombatModifiers m = defaultBiomeMods(kind);
    if (kind == BiomeKind::Natural) {
      m.stealth_visibility_scale = seasonalNaturalStealth(season, natural_terrain);
      if (natural_terrain == NaturalTerrainKind::VillageHub) {
        m.stealth_visibility_scale = 1.0;
      }
      m.footstep_noise_scale = seasonalNaturalFootstep(season);
      if (season == SeasonKind::Winter) {
        const double snow_ratio = std::clamp(snow_cover / 0.70, 0.0, 1.0);
        m.thermal_contrast_bonus = 0.35 * snow_ratio;
      } else {
        m.thermal_contrast_bonus = 0.0;
      }
    }
    out.gravity_scale += m.gravity_scale * w;
    out.stealth_visibility_scale += m.stealth_visibility_scale * w;
    out.footstep_noise_scale += m.footstep_noise_scale * w;
    out.ricochet_chance_bonus += m.ricochet_chance_bonus * w;
    out.ap_penetration_bonus += m.ap_penetration_bonus * w;
    out.reload_speed_scale += m.reload_speed_scale * w;
    out.sprint_speed_scale += m.sprint_speed_scale * w;
    out.thermal_contrast_bonus += m.thermal_contrast_bonus * w;
    out.hud_psy_interference += m.hud_psy_interference * w;
    out.hud_emp_interference += m.hud_emp_interference * w;
  }

  if (total > 1e-12) {
    const double inv = 1.0 / total;
    out.gravity_scale *= inv;
    out.stealth_visibility_scale *= inv;
    out.footstep_noise_scale *= inv;
    out.ricochet_chance_bonus *= inv;
    out.ap_penetration_bonus *= inv;
    out.reload_speed_scale *= inv;
    out.sprint_speed_scale *= inv;
    out.thermal_contrast_bonus *= inv;
    out.hud_psy_interference *= inv;
    out.hud_emp_interference *= inv;
  } else {
    out = defaultBiomeMods(BiomeKind::Natural);
  }

  out.hud_psy_interference = std::clamp(out.hud_psy_interference, 0.0, 0.45);
  out.hud_emp_interference = std::clamp(out.hud_emp_interference, 0.0, 0.45);
  return out;
}

[[nodiscard]] double distanceHorizontal(const Vec3& a, const Vec3& b) noexcept {
  const double dx = a.x - b.x;
  const double dz = a.z - b.z;
  return std::sqrt(dx * dx + dz * dz);
}

}  // namespace

// ---------------------------------------------------------------------------
// String / Color Helpers
// ---------------------------------------------------------------------------

const char* biomeKindName(BiomeKind kind) noexcept {
  switch (kind) {
    case BiomeKind::Natural:
      return "Natural Overgrowth";
    case BiomeKind::Acid:
      return "Chemical Acid Basin";
    case BiomeKind::Electric:
      return "Power Grid Arc";
    case BiomeKind::Metallic:
      return "Steel Foundry";
    case BiomeKind::Stone:
      return "Basalt Quarry";
    case BiomeKind::Arcane:
      return "Arcane Rift Campus";
    case BiomeKind::RiftChasm:
      return "Deep Rift Chasm";
  }
  return "Natural Overgrowth";
}

const char* biomeShortTag(BiomeKind kind) noexcept {
  switch (kind) {
    case BiomeKind::Natural:
      return "NAT";
    case BiomeKind::Acid:
      return "ACD";
    case BiomeKind::Electric:
      return "ELC";
    case BiomeKind::Metallic:
      return "MTL";
    case BiomeKind::Stone:
      return "STN";
    case BiomeKind::Arcane:
      return "ARC";
    case BiomeKind::RiftChasm:
      return "RFT";
  }
  return "NAT";
}

std::uint32_t biomeAccentHex(BiomeKind kind) noexcept {
  switch (kind) {
    case BiomeKind::Natural:
      return 0x4ade80u;
    case BiomeKind::Acid:
      return 0x84cc16u;
    case BiomeKind::Electric:
      return 0x38bdf8u;
    case BiomeKind::Metallic:
      return 0x94a3b8u;
    case BiomeKind::Stone:
      return 0xd6a65du;
    case BiomeKind::Arcane:
      return 0xc084fcu;
    case BiomeKind::RiftChasm:
      return 0xf43f5eu;
  }
  return 0x4ade80u;
}

const char* naturalTerrainName(NaturalTerrainKind terrain) noexcept {
  switch (terrain) {
    case NaturalTerrainKind::None:
      return "OPEN FIELD";
    case NaturalTerrainKind::VillageHub:
      return "Village Safe Hub";
    case NaturalTerrainKind::Meadow:
      return "Meadow";
    case NaturalTerrainKind::PineForest:
      return "Pine Forest";
    case NaturalTerrainKind::DeepWoods:
      return "Deep Woods";
    case NaturalTerrainKind::Wetlands:
      return "Wetlands";
  }
  return "OPEN FIELD";
}

const char* seasonKindName(SeasonKind season) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return "Spring";
    case SeasonKind::Summer:
      return "Summer";
    case SeasonKind::Autumn:
      return "Autumn";
    case SeasonKind::Winter:
      return "Winter";
  }
  return "Spring";
}

// ---------------------------------------------------------------------------
// BiomeWorldSystem
// ---------------------------------------------------------------------------

BiomeWorldSystem::BiomeWorldSystem() { clear(); }

void BiomeWorldSystem::clear() {
  season_ = SeasonKind::Spring;
  forced_override_ = false;
  forced_biome_ = BiomeKind::Natural;
  has_last_biome_ = false;
  last_biome_ = BiomeKind::Natural;
  elapsed_s_ = 0.0;
  ambient_arc_timer_s_ = 0.25;
  seismic_timer_s_ = 1.2;
  arc_seed_ = 1;
  next_region_id_ = 1;
  next_transformer_id_ = 1;
  next_portal_id_ = 1;
  next_spore_id_ = 1;
  regions_.clear();
  emp_transformers_.clear();
  arcane_portals_.clear();
  spore_pods_.clear();
  rift_boss_lairs_.clear();
}

void BiomeWorldSystem::initDefaultWorldLayout() {
  clear();

  auto add_region = [this](BiomeKind kind,
                           NaturalTerrainKind natural_terrain,
                           const char* label,
                           const Vec3& center,
                           double radius_m,
                           double blend_width_m,
                           double min_y,
                           double max_y,
                           int priority,
                           std::uint8_t recommended_squad) {
    BiomeRegionDef def{};
    def.region_id = next_region_id_++;
    def.kind = kind;
    def.natural_terrain = natural_terrain;
    def.label = label;
    def.center = center;
    def.radius_m = radius_m;
    def.blend_width_m = blend_width_m;
    def.min_y = min_y;
    def.max_y = max_y;
    def.priority = priority;
    def.recommended_squad = recommended_squad;
    regions_.push_back(std::move(def));
  };

  // Natural dominant backdrop (~60% area): safe hub + natural terrains.
  add_region(BiomeKind::Natural, NaturalTerrainKind::VillageHub,
             "OAKRIDGE VILLAGE (SAFE HUB)", Vec3{0.0, 0.0, 88.0},
             24.0, 6.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 1, 1u);
  add_region(BiomeKind::Natural, NaturalTerrainKind::Meadow,
             "SUNLIT MEADOWS", Vec3{0.0, 0.0, 56.0},
             34.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 0, 1u);
  add_region(BiomeKind::Natural, NaturalTerrainKind::PineForest,
             "WEST PINE FOREST", Vec3{-48.0, 0.0, 58.0},
             44.0, 14.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 0, 1u);
  add_region(BiomeKind::Natural, NaturalTerrainKind::DeepWoods,
             "DEEP TIMBER RAVINE", Vec3{46.0, 0.0, -44.0},
             44.0, 14.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 0, 1u);
  add_region(BiomeKind::Natural, NaturalTerrainKind::Wetlands,
             "LOWLAND FEN", Vec3{38.0, 0.0, 68.0},
             32.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 0, 1u);

  // 5 anomalous tech/origin biomes radiating from the central Rift.
  add_region(BiomeKind::Electric, NaturalTerrainKind::None,
             "OLD POWER STATION", Vec3{-68.0, 0.0, -52.0},
             32.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 2, 3u);
  add_region(BiomeKind::Metallic, NaturalTerrainKind::None,
             "IRONWORKS FOUNDRY", Vec3{74.0, 0.0, 6.0},
             32.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 2, 3u);
  add_region(BiomeKind::Stone, NaturalTerrainKind::None,
             "BASALT QUARRY", Vec3{0.0, 0.0, -82.0},
             34.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 2, 4u);
  add_region(BiomeKind::Arcane, NaturalTerrainKind::None,
             "CAMPUS RIFT QUAD", Vec3{-76.0, 0.0, 12.0},
             32.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 2, 4u);
  add_region(BiomeKind::Acid, NaturalTerrainKind::None,
             "CHEM SETTLING BASIN", Vec3{62.0, 0.0, 58.0},
             30.0, 12.0, kNaturalSurfaceMinY, kNaturalSurfaceMaxY, 2, 3u);

  // Playable Physical Deep Rift Chasm at center (surface rim + deep abyss raid core).
  add_region(BiomeKind::RiftChasm, NaturalTerrainKind::None,
             "THE RIFT CHASM (RAID ABYSS)", Vec3{0.0, 0.0, 0.0},
             24.0, 8.0, -22.0, 6.0, 3, 6u);
  add_region(BiomeKind::RiftChasm, NaturalTerrainKind::None,
             "RIFT ABYSS - ENDGAME RAID", Vec3{0.0, -14.0, 0.0},
             38.0, 8.0, -24.0, -2.0, 4, 8u);

  // 3 EMP transformers inside the Power Station.
  const Vec3 transformer_positions[3] = {
      {-58.0, 0.0, -46.0},
      {-72.0, 0.0, -58.0},
      {-64.0, 0.0, -64.0},
  };
  for (const Vec3& pos : transformer_positions) {
    EmpTransformer tr{};
    tr.id = next_transformer_id_++;
    tr.position = pos;
    emp_transformers_.push_back(tr);
  }

  // 3 Arcane portals: bidirectional Campus pair + Rift Abyss extraction lift.
  auto add_portal = [this](const char* label,
                           const Vec3& pos,
                           const Vec3& dest,
                           std::uint32_t color_hex) {
    ArcanePortal p{};
    p.id = next_portal_id_++;
    p.label = label;
    p.position = pos;
    p.destination = dest;
    p.trigger_radius_m = 2.4;
    p.cooldown_s = 0.0;
    p.color_hex = color_hex;
    arcane_portals_.push_back(std::move(p));
  };
  add_portal("CAMPUS PAD A", Vec3{-64.0, 0.0, 6.0}, Vec3{-84.0, 5.2, 18.0}, 0xc084fcu);
  add_portal("CAMPUS FLOATING TERRACE B", Vec3{-84.0, 5.2, 18.0}, Vec3{-64.0, 0.0, 6.0}, 0x38bdf8u);
  add_portal("RIFT EXTRACTION LIFT", Vec3{0.0, -14.0, 26.0}, Vec3{0.0, 0.2, 33.0}, 0xf43f5eu);

  // 4 Spore pods inside Chemical Settling Basin.
  const Vec3 spore_positions[4] = {
      {56.0, 0.0, 52.0},
      {66.0, 0.0, 54.0},
      {60.0, 0.0, 66.0},
      {70.0, 0.0, 62.0},
  };
  for (const Vec3& pos : spore_positions) {
    SporePod pod{};
    pod.id = next_spore_id_++;
    pod.position = pos;
    spore_pods_.push_back(pod);
  }

  // 3 Rift Boss Lairs on the Deep Rift Abyss Floor (Y = -14.0).
  RiftBossLairEntry north_lair{};
  north_lair.lair_id = 1;
  north_lair.title = "GRAV-BEHEMOTH OVERLORD LAIR";
  north_lair.position = Vec3{0.0, kRiftFloorY, -24.0};
  north_lair.boss_kind = MobKind::GravBehemoth;
  north_lair.escort_kind = MobKind::Kinetic;
  north_lair.recommended_squad = 8;
  north_lair.raid_bounty_credits = 3000;
  rift_boss_lairs_.push_back(std::move(north_lair));

  RiftBossLairEntry west_lair{};
  west_lair.lair_id = 2;
  west_lair.title = "PSY-ARCHON COVEN LAIR";
  west_lair.position = Vec3{-22.0, kRiftFloorY, 8.0};
  west_lair.boss_kind = MobKind::PsyWeaver;
  west_lair.escort_kind = MobKind::Phantom;
  west_lair.recommended_squad = 6;
  west_lair.raid_bounty_credits = 2400;
  rift_boss_lairs_.push_back(std::move(west_lair));

  RiftBossLairEntry east_lair{};
  east_lair.lair_id = 3;
  east_lair.title = "VOLT-STORM ALPHA DEN";
  east_lair.position = Vec3{22.0, kRiftFloorY, 8.0};
  east_lair.boss_kind = MobKind::VoltPack;
  east_lair.escort_kind = MobKind::AegisBreacher;
  east_lair.recommended_squad = 6;
  east_lair.raid_bounty_credits = 2400;
  rift_boss_lairs_.push_back(std::move(east_lair));
}

void BiomeWorldSystem::populateMobsAndHazards(MobsAndLairsSystem& mobs,
                                              InteractiveWorldSystem& iworld) {
  // Ensure geography is initialized. If rift boss entries are empty, populate defaults.
  if (rift_boss_lairs_.empty()) {
    const bool had_regions = !regions_.empty();
    const SeasonKind prev_season = season_;
    if (!had_regions) {
      initDefaultWorldLayout();
    } else {
      auto add_boss = [this](const char* title,
                             const Vec3& pos,
                             MobKind boss,
                             MobKind escort,
                             std::uint8_t squad,
                             std::uint32_t bounty,
                             std::uint32_t id) {
        RiftBossLairEntry e{};
        e.lair_id = id;
        e.title = title;
        e.position = pos;
        e.boss_kind = boss;
        e.escort_kind = escort;
        e.recommended_squad = squad;
        e.raid_bounty_credits = bounty;
        rift_boss_lairs_.push_back(std::move(e));
      };
      add_boss("GRAV-BEHEMOTH OVERLORD LAIR", Vec3{0.0, kRiftFloorY, -24.0},
               MobKind::GravBehemoth, MobKind::Kinetic, 8u, 3000u, 1u);
      add_boss("PSY-ARCHON COVEN LAIR", Vec3{-22.0, kRiftFloorY, 8.0},
               MobKind::PsyWeaver, MobKind::Phantom, 6u, 2400u, 2u);
      add_boss("VOLT-STORM ALPHA DEN", Vec3{22.0, kRiftFloorY, 8.0},
               MobKind::VoltPack, MobKind::AegisBreacher, 6u, 2400u, 3u);
      season_ = prev_season;
    }
  }

  // Permanent Safe Zone guard at Village Hub so mobs never enter or strike spawn.
  mobs.setSafeZoneGuard(Vec3{kVillageCenterX, 0.0, kVillageCenterZ}, kVillageRadiusM);
  mobs.setMaxActiveMobs(28u);

  // --- Surface anomalous biome lairs + biome-native roaming guards ---
  // Power Station (NW): VoltPack / AegisBreacher
  {
    const std::uint32_t lid = mobs.addLair(
        Vec3{-68.0, 0.0, -52.0}, MobKind::VoltPack, MobKind::AegisBreacher,
        "POWER STATION ARC NEST");
    mobs.spawnVoltPack(Vec3{-64.0, 0.0, -50.0}, lid);
    mobs.spawnMob(MobKind::AegisBreacher, Vec3{-71.0, 0.0, -54.0}, lid);
    mobs.spawnMob(MobKind::VoltPack, Vec3{-66.0, 0.0, -57.0}, lid);
  }

  // Ironworks Foundry (E): AegisBreacher / VoltPack
  {
    const std::uint32_t lid = mobs.addLair(
        Vec3{74.0, 0.0, 6.0}, MobKind::AegisBreacher, MobKind::VoltPack,
        "IRONWORKS ARMORED NEST");
    mobs.spawnMob(MobKind::AegisBreacher, Vec3{72.0, 0.0, 8.0}, lid);
    mobs.spawnMob(MobKind::AegisBreacher, Vec3{77.0, 0.0, 4.0}, lid);
    mobs.spawnMob(MobKind::VoltPack, Vec3{70.0, 0.0, 2.0}, lid);
  }

  // Basalt Quarry (N): GravBehemoth / Kinetic
  {
    const std::uint32_t lid = mobs.addLair(
        Vec3{0.0, 0.0, -82.0}, MobKind::GravBehemoth, MobKind::Kinetic,
        "BASALT QUARRY TITAN NEST");
    mobs.spawnMob(MobKind::GravBehemoth, Vec3{2.0, 0.0, -80.0}, lid);
    mobs.spawnMob(MobKind::Kinetic, Vec3{-5.0, 0.0, -84.0}, lid);
    mobs.spawnMob(MobKind::Kinetic, Vec3{6.0, 0.0, -85.0}, lid);
  }

  // Campus Rift Quad (W): PsyWeaver / Kinetic
  {
    const std::uint32_t lid = mobs.addLair(
        Vec3{-76.0, 0.0, 12.0}, MobKind::PsyWeaver, MobKind::Kinetic,
        "CAMPUS PSYCHIC NEST");
    mobs.spawnMob(MobKind::PsyWeaver, Vec3{-74.0, 0.0, 10.0}, lid);
    mobs.spawnMob(MobKind::PsyWeaver, Vec3{-79.0, 0.0, 15.0}, lid);
    mobs.spawnMob(MobKind::Kinetic, Vec3{-71.0, 0.0, 14.0}, lid);
  }

  // Chemical Settling Basin (SE): AcidHusk / Phantom
  {
    const std::uint32_t lid = mobs.addLair(
        Vec3{62.0, 0.0, 58.0}, MobKind::AcidHusk, MobKind::Phantom,
        "CHEM BASIN SPORE NEST");
    mobs.spawnMob(MobKind::AcidHusk, Vec3{60.0, 0.0, 56.0}, lid);
    mobs.spawnMob(MobKind::AcidHusk, Vec3{65.0, 0.0, 61.0}, lid);
    mobs.spawnMob(MobKind::Phantom, Vec3{57.0, 0.0, 63.0}, lid);
  }

  // --- Deep Rift Chasm Raid Boss Lairs + Endgame Raid Bosses (Y = -14.0) ---
  for (RiftBossLairEntry& entry : rift_boss_lairs_) {
    const std::uint32_t lid =
        mobs.addLair(entry.position, entry.boss_kind, entry.escort_kind, entry.title);
    mobs.scaleLairHealth(lid, 2.5f);
    entry.lair_id = lid;
    entry.cleared = false;
    if (entry.boss_kind == MobKind::VoltPack) {
      mobs.spawnRaidBoss(MobKind::VoltPack, entry.position + Vec3{0.0, 0.0, -1.5}, lid, 3.2f, 1.25);
      mobs.spawnVoltPack(entry.position + Vec3{4.2, 0.0, 2.2}, lid);
    } else {
      const float raid_hp = (entry.boss_kind == MobKind::GravBehemoth) ? 2.8f : 3.0f;
      mobs.spawnRaidBoss(entry.boss_kind, entry.position + Vec3{0.0, 0.0, -1.5}, lid, raid_hp, 1.18);
    }
    mobs.spawnMob(entry.escort_kind, entry.position + Vec3{-3.2, 0.0, 2.6}, lid);
    mobs.spawnMob(entry.escort_kind, entry.position + Vec3{3.2, 0.0, 2.6}, lid);
  }

  // --- Biome-native hazards in InteractiveWorldSystem ---
  auto add_hazard = [&iworld](HazardKind kind,
                              const char* label,
                              const Vec3& center,
                              double radius_m,
                              double dps) {
    HazardZone hz{};
    hz.kind = kind;
    hz.label = label;
    hz.center = center;
    hz.radius_m = radius_m;
    hz.dps = dps;
    iworld.addHazard(hz);
  };

  // Chemical Settling Basin: ToxicGas pockets.
  add_hazard(HazardKind::ToxicGas, "CHEM BASIN TOXIC GAS",
             Vec3{56.0, 0.0, 52.0}, 5.0, 11.0);
  add_hazard(HazardKind::ToxicGas, "CHEM SETTLING FUMES",
             Vec3{66.0, 0.0, 56.0}, 5.5, 12.0);
  add_hazard(HazardKind::ToxicGas, "SPORE BASIN ACID MIST",
             Vec3{62.0, 0.0, 64.0}, 5.0, 11.0);

  // Old Power Station: ElectricAnomaly pockets.
  add_hazard(HazardKind::ElectricAnomaly, "POWER STATION TRANSFORMER ARC",
             Vec3{-64.0, 0.0, -52.0}, 4.5, 10.0);
  add_hazard(HazardKind::ElectricAnomaly, "POWER STATION PYLON FIELD",
             Vec3{-70.0, 0.0, -56.0}, 4.5, 10.0);

  // Deep Rift Chasm: Radiation vents (surface breach + abyss floor).
  add_hazard(HazardKind::Radiation, "RIFT SURFACE RADIATION VENT",
             Vec3{0.0, 0.0, 0.0}, 7.0, 14.0);
  add_hazard(HazardKind::Radiation, "RIFT ABYSS FLOOR RADIATION VENT",
             Vec3{0.0, kRiftFloorY, 12.0}, 6.0, 15.0);
  add_hazard(HazardKind::Radiation, "RIFT ABYSS NORTH RADIATION VENT",
             Vec3{-12.0, kRiftFloorY, -10.0}, 6.0, 15.0);
  add_hazard(HazardKind::Radiation, "RIFT ABYSS EAST RADIATION VENT",
             Vec3{14.0, kRiftFloorY, -8.0}, 6.0, 15.0);
}

void BiomeWorldSystem::setSeason(SeasonKind season) noexcept {
  if (static_cast<std::size_t>(season) < kSeasonKindCount) {
    season_ = season;
  }
}

void BiomeWorldSystem::cycleSeason() noexcept {
  const std::uint8_t next =
      static_cast<std::uint8_t>((static_cast<std::uint8_t>(season_) + 1u) %
                                static_cast<std::uint8_t>(kSeasonKindCount));
  season_ = static_cast<SeasonKind>(next);
}

void BiomeWorldSystem::setForcedBiomeOverride(bool enabled, BiomeKind kind) noexcept {
  forced_override_ = enabled;
  forced_biome_ = biomeValid(kind) ? kind : BiomeKind::Natural;
}

BiomeSample BiomeWorldSystem::sampleAt(const Vec3& pos) const {
  BiomeSample sample{};
  sample.weights.fill(0.0);

  if (forced_override_) {
    const std::size_t idx = biomeIndex(forced_biome_);
    sample.weights[idx] = 1.0;
    sample.dominant = forced_biome_;
    sample.region_label = biomeKindName(forced_biome_);
    sample.natural_terrain = (forced_biome_ == BiomeKind::Natural)
                                 ? NaturalTerrainKind::Meadow
                                 : NaturalTerrainKind::None;
    sample.in_village_safe_zone = false;
    sample.in_rift_chasm = (forced_biome_ == BiomeKind::RiftChasm);
    const double snow_base = seasonSnowBase(season_);
    const double t_factor =
        (forced_biome_ == BiomeKind::Natural) ? terrainSnowFactor(sample.natural_terrain) : 0.95;
    sample.snow_cover =
        std::clamp(snow_base * biomeSnowMeltFactor(forced_biome_) * t_factor, 0.0, 1.0);
    sample.recommended_squad =
        (forced_biome_ == BiomeKind::RiftChasm)
            ? 6u
            : (forced_biome_ == BiomeKind::Natural ? 1u : 3u);
    sample.mods = blendModifiers(sample.weights, season_, sample.natural_terrain, sample.snow_cover);
    return sample;
  }

  // Implicit Natural baseline; higher-priority biome zones smoothly override
  // lower-priority layers via priority-ordered alpha compositing.
  sample.weights[biomeIndex(BiomeKind::Natural)] = 1.0;

  std::vector<const BiomeRegionDef*> ordered;
  ordered.reserve(regions_.size());
  for (const BiomeRegionDef& region : regions_) {
    ordered.push_back(&region);
  }
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const BiomeRegionDef* a, const BiomeRegionDef* b) {
                     return a->priority < b->priority;
                   });

  for (const BiomeRegionDef* region_ptr : ordered) {
    const BiomeRegionDef& region = *region_ptr;
    if (pos.y < region.min_y || pos.y > region.max_y) {
      continue;
    }
    const double dist_h = distanceHorizontal(pos, region.center);
    double w = 0.0;
    if (dist_h <= region.radius_m) {
      w = 1.0;
    } else if (region.blend_width_m > 1e-6 && dist_h < region.radius_m + region.blend_width_m) {
      const double t = 1.0 - (dist_h - region.radius_m) / region.blend_width_m;
      w = t * t * (3.0 - 2.0 * t);
    }
    if (w <= 0.0) {
      continue;
    }
    const double rem = std::clamp(1.0 - w, 0.0, 1.0);
    for (double& pw : sample.weights) {
      pw *= rem;
    }
    sample.weights[biomeIndex(region.kind)] += w;
  }

  double total = 0.0;
  for (const double w : sample.weights) {
    total += w;
  }
  if (total > 1e-12) {
    for (double& w : sample.weights) {
      w /= total;
    }
  } else {
    sample.weights[biomeIndex(BiomeKind::Natural)] = 1.0;
  }

  // Dominant biome is the category with highest normalized weight.
  BiomeKind dominant = BiomeKind::Natural;
  double dominant_weight = -1.0;
  for (std::size_t i = 0; i < kBiomeKindCount; ++i) {
    const BiomeKind candidate = static_cast<BiomeKind>(i);
    const double w = sample.weights[i];
    if (w > dominant_weight + 1e-9 ||
        (std::abs(w - dominant_weight) <= 1e-9 &&
         static_cast<std::uint8_t>(candidate) > static_cast<std::uint8_t>(dominant))) {
      dominant_weight = w;
      dominant = candidate;
    }
  }
  sample.dominant = dominant;

  // Pick highest-scoring matching region of the dominant kind for metadata.
  const BiomeRegionDef* dominant_region = nullptr;
  double dominant_region_score = -1.0;
  for (const BiomeRegionDef& region : regions_) {
    if (region.kind != dominant) {
      continue;
    }
    if (pos.y < region.min_y || pos.y > region.max_y) {
      continue;
    }
    const double dist_h = distanceHorizontal(pos, region.center);
    if (dist_h >= region.radius_m + region.blend_width_m) {
      continue;
    }
    double w = 0.0;
    if (dist_h <= region.radius_m) {
      w = 1.0;
    } else if (region.blend_width_m > 1e-6) {
      const double t = 1.0 - (dist_h - region.radius_m) / region.blend_width_m;
      w = t * t * (3.0 - 2.0 * t);
    }
    const double prio_mult =
        std::pow(1.8, static_cast<double>(std::max(0, region.priority)));
    const double score = w * prio_mult;
    if (score > dominant_region_score + 1e-9 ||
        (std::abs(score - dominant_region_score) <= 1e-9 &&
         dominant_region != nullptr && region.priority > dominant_region->priority)) {
      dominant_region_score = score;
      dominant_region = &region;
    }
  }

  if (dominant_region != nullptr) {
    sample.region_label = dominant_region->label;
    sample.natural_terrain = (dominant == BiomeKind::Natural)
                                 ? dominant_region->natural_terrain
                                 : NaturalTerrainKind::None;
    sample.recommended_squad = dominant_region->recommended_squad;
  } else {
    sample.region_label = (dominant == BiomeKind::Natural)
                              ? "SUNLIT MEADOWS"
                              : biomeKindName(dominant);
    sample.natural_terrain = (dominant == BiomeKind::Natural)
                                 ? NaturalTerrainKind::Meadow
                                 : NaturalTerrainKind::None;
    sample.recommended_squad = 1u;
  }

  // Safe zone check around Village Hub.
  sample.in_village_safe_zone = false;
  if (pos.y >= -2.0 && pos.y <= 24.0 &&
      distanceHorizontal(pos, Vec3{kVillageCenterX, 0.0, kVillageCenterZ}) <= kVillageRadiusM) {
    sample.in_village_safe_zone = true;
  }

  sample.in_rift_chasm = (dominant == BiomeKind::RiftChasm);

  // Compute snow cover by seasonal baseline, terrain factor, and biome melt.
  const double snow_base = seasonSnowBase(season_);
  const double terrain_factor = terrainSnowFactor(sample.natural_terrain);
  double blended_snow = 0.0;
  for (std::size_t i = 0; i < kBiomeKindCount; ++i) {
    const BiomeKind kind = static_cast<BiomeKind>(i);
    const double factor =
        (kind == BiomeKind::Natural) ? terrain_factor : 0.95;
    blended_snow += sample.weights[i] * biomeSnowMeltFactor(kind) * factor;
  }
  sample.snow_cover = std::clamp(snow_base * blended_snow, 0.0, 1.0);

  sample.mods = blendModifiers(sample.weights, season_, sample.natural_terrain, sample.snow_cover);
  return sample;
}

BiomeShotResult BiomeWorldSystem::applyBulletRay(const Vec3& ray_origin,
                                                 const Vec3& ray_dir,
                                                 double max_t,
                                                 double base_damage,
                                                 MobsAndLairsSystem* mobs,
                                                 net::AuthoritativeCellWorld* world) {
  BiomeShotResult result{};
  if (!(max_t > 0.0) || !(base_damage > 0.0)) {
    return result;
  }
  const Vec3 dir = normalized(ray_dir);
  double best_t = max_t + 1.0;
  EmpTransformer* best_tr = nullptr;
  SporePod* best_pod = nullptr;

  // 1. Find closest EMP Transformer along the ray without mutating non-closest hits.
  for (EmpTransformer& tr : emp_transformers_) {
    if (tr.overloaded || tr.hp <= 0.0f) {
      continue;
    }
    const Vec3 center = tr.position + Vec3{0.0, tr.radius_m, 0.0};
    double hit_t = 0.0;
    if (intersectRaySphere(ray_origin, dir, center, tr.radius_m, max_t, hit_t) &&
        hit_t < best_t) {
      best_t = hit_t;
      best_tr = &tr;
      best_pod = nullptr;
    }
  }

  // 2. Check Spore Pods for an even closer intersection.
  for (SporePod& pod : spore_pods_) {
    if (pod.burst || pod.hp <= 0.0f) {
      continue;
    }
    const Vec3 center = pod.position + Vec3{0.0, pod.radius_m, 0.0};
    double hit_t = 0.0;
    if (intersectRaySphere(ray_origin, dir, center, pod.radius_m, max_t, hit_t) &&
        hit_t < best_t) {
      best_t = hit_t;
      best_pod = &pod;
      best_tr = nullptr;
    }
  }

  if (best_tr != nullptr) {
    best_tr->hp = std::max(0.0f, best_tr->hp - static_cast<float>(base_damage));
    result.hit = true;
    result.impact_pos = ray_origin + dir * best_t;
    if (best_tr->hp <= 0.0f) {
      best_tr->hp = 0.0f;
      best_tr->overloaded = true;
      best_tr->recharge_remaining_s = kTransformerRechargeS;
      result.emp_triggered = true;
      result.log_message =
          "[!] EMP TRANSFORMER OVERLOADED - 15m SHOCK BLAST (35s RECHARGE)";
      if (mobs != nullptr) {
        mobs->applyExplosion(best_tr->position, best_tr->blast_radius_m, 165.0, world);
      }
    } else {
      result.log_message = "[EMP] TRANSFORMER HIT - CONTINUE FIRE TO OVERLOAD";
    }
  } else if (best_pod != nullptr) {
    best_pod->hp = std::max(0.0f, best_pod->hp - static_cast<float>(base_damage));
    result.hit = true;
    result.impact_pos = ray_origin + dir * best_t;
    if (best_pod->hp <= 0.0f) {
      best_pod->hp = 0.0f;
      best_pod->burst = true;
      best_pod->regrow_remaining_s = kSporeRegrowS;
      result.spore_burst = true;
      result.log_message = "[!] SPORE POD RUPTURED - TOXIC CLOUD RELEASED (6.5m)";
      if (mobs != nullptr) {
        mobs->applyExplosion(best_pod->position, best_pod->cloud_radius_m, 75.0, world);
      }
    } else {
      result.log_message = "[SPORE] SPORE POD HIT - IMPACT VENTING";
    }
  }

  return result;
}

BiomeTickOutput BiomeWorldSystem::step(double dt_s,
                                       const Vec3& player_pos,
                                       bool player_alive,
                                       bool interact_pressed,
                                       MobsAndLairsSystem* mobs) {
  BiomeTickOutput out{};
  const double dt = std::clamp(dt_s, 0.0, kMaxStepDtS);
  elapsed_s_ += dt;

  // 1. Sample biome and track boundary transitions.
  out.player_sample = sampleAt(player_pos);
  if (!has_last_biome_) {
    last_biome_ = out.player_sample.dominant;
    has_last_biome_ = true;
    out.biome_changed = false;
  } else if (out.player_sample.dominant != last_biome_) {
    last_biome_ = out.player_sample.dominant;
    out.biome_changed = true;
    out.log_messages.push_back(
        std::string("[BIOME] ENTERED ") +
        biomeKindName(out.player_sample.dominant) + " - " +
        out.player_sample.region_label);
  }

  // 2. Contextual banner warning.
  if (out.player_sample.in_rift_chasm) {
    out.banner_warning =
        "[!] RIFT CHASM - ANOMALOUS GRAVITY / RADIATION / TIER-6+ RAID ZONE";
  } else if (out.player_sample.dominant == BiomeKind::Electric) {
    out.banner_warning = "[!] HIGH EMP FIELD - ELECTRONIC HUD INTERFERENCE";
  } else if (out.player_sample.dominant == BiomeKind::Arcane) {
    out.banner_warning = "[!] ARCANE RIFT FIELD - PSYCHIC STATIC / HASTE BUFF";
  } else if (out.player_sample.dominant == BiomeKind::Acid) {
    out.banner_warning = "[!] TOXIC ACID BASIN - WEAR GAS MASK (F7)";
  } else if (out.player_sample.in_village_safe_zone) {
    out.banner_warning = "[SAFE ZONE] OAKRIDGE VILLAGE - NO HOSTILE MOBS";
  }

  // 3. Environmental damage (Deep Rift radiation bleed + active spore cloud exposure).
  if (player_alive) {
    double env_dmg = 0.0;
    if (out.player_sample.in_rift_chasm && player_pos.y < -4.0) {
      env_dmg += 2.0 * dt;
    }
    for (const SporePod& pod : spore_pods_) {
      if (!pod.burst) {
        continue;
      }
      if (distance(player_pos, pod.position) <= pod.cloud_radius_m) {
        env_dmg += 6.0 * dt;
      }
    }
    out.environmental_damage = env_dmg;
  }

  // 4. Periodic overhead lightning arcs and Rift energy veins.
  ambient_arc_timer_s_ -= dt;
  if (ambient_arc_timer_s_ <= 0.0) {
    ambient_arc_timer_s_ = kAmbientArcPeriodS;
    ++arc_seed_;
    const double jitter_pylon = (unitHash01(arc_seed_ * 3u + 1u) - 0.5) * 0.8;

    // Power Station pylon lightning arcs.
    BiomeWorldArcEvent arc{};
    arc.start = Vec3{-58.0, 8.5 + jitter_pylon, -46.0};
    arc.end = Vec3{-72.0, 9.2, -58.0};
    arc.color_hex = 0x38bdf8u;
    arc.duration_s = 0.35;
    out.ambient_arcs.push_back(arc);

    arc.start = Vec3{-72.0, 9.2, -58.0};
    arc.end = Vec3{-64.0, 8.8 - jitter_pylon, -64.0};
    arc.color_hex = 0x38bdf8u;
    arc.duration_s = 0.35;
    out.ambient_arcs.push_back(arc);

    // Glowing Rift energy veins from the 5 anomalous hubs to the central Rift Chasm.
    const Vec3 hub_points[5] = {
        {-68.0, 2.8, -52.0},
        {74.0, 2.8, 6.0},
        {0.0, 2.8, -82.0},
        {-76.0, 2.8, 12.0},
        {62.0, 2.8, 58.0},
    };
    const std::uint32_t hub_colors[5] = {
        biomeAccentHex(BiomeKind::Electric),
        biomeAccentHex(BiomeKind::Metallic),
        biomeAccentHex(BiomeKind::Stone),
        biomeAccentHex(BiomeKind::Arcane),
        biomeAccentHex(BiomeKind::Acid),
    };
    const Vec3 rift_surface{0.0, 1.6, 0.0};
    for (int i = 0; i < 5; ++i) {
      BiomeWorldArcEvent vein{};
      vein.start = hub_points[i];
      vein.end = rift_surface;
      vein.color_hex = hub_colors[i];
      vein.duration_s = 0.45;
      out.ambient_arcs.push_back(vein);
    }

    // Deep Abyss energy veins linking the Rift core to its 3 raid alcoves.
    const Vec3 abyss_core{0.0, kRiftFloorY + 1.0, 0.0};
    const Vec3 abyss_alcoves[3] = {
        {0.0, kRiftFloorY + 2.6, -24.0},
        {-22.0, kRiftFloorY + 2.6, 8.0},
        {22.0, kRiftFloorY + 2.6, 8.0},
    };
    for (int i = 0; i < 3; ++i) {
      BiomeWorldArcEvent vein{};
      vein.start = abyss_core;
      vein.end = abyss_alcoves[i];
      vein.color_hex = biomeAccentHex(BiomeKind::RiftChasm);
      vein.duration_s = 0.50;
      out.ambient_arcs.push_back(vein);
    }
  }

  // 5. Periodic seismic shockwave origins in Stone Quarry and Rift Abyss.
  seismic_timer_s_ -= dt;
  if (seismic_timer_s_ <= 0.0) {
    seismic_timer_s_ = kSeismicPeriodS;
    const Vec3 quarry_origin{0.0, 0.0, -82.0};
    const Vec3 rift_origin{0.0, kRiftFloorY, 0.0};
    out.seismic_wave_origins.push_back(quarry_origin);
    out.seismic_wave_origins.push_back(rift_origin);
    if (distance(player_pos, quarry_origin) <= 55.0 ||
        distance(player_pos, rift_origin) <= 55.0) {
      out.log_messages.push_back(
          "[SEISMIC] TREMOR DETECTED - QUARRY / RIFT ABYSS");
    }
  }

  // 6. Portal cooldowns and player teleportation.
  for (ArcanePortal& portal : arcane_portals_) {
    if (portal.cooldown_s > 0.0) {
      portal.cooldown_s = std::max(0.0, portal.cooldown_s - dt);
    }
  }
  if (player_alive) {
    for (ArcanePortal& portal : arcane_portals_) {
      if (portal.cooldown_s > 1e-6) {
        continue;
      }
      const double dist = distance(player_pos, portal.position);
      const bool on_pad = dist <= portal.trigger_radius_m;
      const bool near_interact = interact_pressed && dist <= portal.trigger_radius_m * 1.6;
      if (on_pad || near_interact) {
        out.teleported_player = true;
        out.teleport_destination = portal.destination;
        portal.cooldown_s = kPortalCooldownS;
        // Also cool down destination pad to prevent bidirectional ping-pong.
        for (ArcanePortal& dest_portal : arcane_portals_) {
          if (distance(dest_portal.position, portal.destination) <= 2.0) {
            dest_portal.cooldown_s = kPortalCooldownS;
          }
        }
        out.log_messages.push_back(
            "[PORTAL] " + portal.label + " ACTIVATED - TELEPORTING");
        break;
      }
    }
  }

  // 7. Track cleared Rift Boss Lairs from MobsAndLairsSystem.
  if (mobs != nullptr) {
    const std::vector<MobLair>& lairs = mobs->lairs();
    for (RiftBossLairEntry& entry : rift_boss_lairs_) {
      if (entry.cleared || entry.lair_id == 0) {
        continue;
      }
      for (const MobLair& lair : lairs) {
        if (lair.lair_id == entry.lair_id && lair.destroyed) {
          entry.cleared = true;
          out.log_messages.push_back(
              "[RAID] CLEARED: " + entry.title + " (+" +
              std::to_string(entry.raid_bounty_credits) + " cr BOUNTY)");
          break;
        }
      }
    }
  }

  // 8. Recharge overloaded EMP transformers (35 s) and regrow burst spore pods (25 s).
  for (EmpTransformer& tr : emp_transformers_) {
    if (!tr.overloaded) {
      continue;
    }
    tr.recharge_remaining_s = std::max(0.0, tr.recharge_remaining_s - dt);
    if (tr.recharge_remaining_s <= kMinRechargeS) {
      tr.recharge_remaining_s = 0.0;
      tr.overloaded = false;
      tr.hp = tr.max_hp;
      out.log_messages.push_back(
          "[EMP] TRANSFORMER RECHARGED AND ARMED - POWER GRID ONLINE");
    }
  }
  for (SporePod& pod : spore_pods_) {
    if (!pod.burst) {
      continue;
    }
    pod.regrow_remaining_s = std::max(0.0, pod.regrow_remaining_s - dt);
    if (pod.regrow_remaining_s <= kMinRechargeS) {
      pod.regrow_remaining_s = 0.0;
      pod.burst = false;
      pod.hp = pod.max_hp;
      out.log_messages.push_back(
          "[SPORE] SPORE POD REGROWN IN CHEM SETTLING BASIN");
    }
  }

  return out;
}

}  // namespace shooter::gameplay
