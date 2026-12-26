// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/dungeon_system.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace shooter::gameplay {

namespace {

constexpr double kPi = 3.14159265358979323846;

constexpr std::array<BuildableSpec, kBuildableKindCount> kBuildableSpecs = {{
    {
        BuildableKind::TimberBridge,
        "timber_bridge",
        "TIMBER BRIDGE",
        "Spans Chasms, Acid Vats & Thin Ice",
        Vec3{1.35, 0.16, 3.10},
        210.0f,
        3u,
        0u,
        3.2,
        1.15,
        0.55,
        true,
    },
    {
        BuildableKind::GroundingPylon,
        "grounding_pylon",
        "GROUNDING PYLON",
        "Suppresses & Redirects Electric Arcs (8m)",
        Vec3{0.55, 1.30, 0.55},
        160.0f,
        2u,
        2u,
        8.2,
        1.0,
        0.85,
        false,
    },
    {
        BuildableKind::Barricade,
        "barricade",
        "TACTICAL BARRICADE",
        "Blocks Hostile Fire & Charging Breachers",
        Vec3{1.45, 0.72, 0.42},
        320.0f,
        3u,
        0u,
        1.8,
        1.30,
        0.80,
        false,
    },
    {
        BuildableKind::BarrelStove,
        "barrel_stove",
        "BARREL STOVE",
        "Warms Squad Inside -75 C Cryo Pockets (7.5m)",
        Vec3{0.42, 0.50, 0.42},
        190.0f,
        2u,
        1u,
        7.5,
        0.95,
        0.90,
        false,
    },
    {
        BuildableKind::BaunameshRelay,
        "baunamesh_relay",
        "BAUNAMESH RELAY",
        "Restores Subterranean Radar & Minimap (30m)",
        Vec3{0.48, 1.35, 0.48},
        140.0f,
        1u,
        2u,
        30.0,
        1.25,
        1.0,
        false,
    },
}};

[[nodiscard]] double distXZ(const Vec3& a, const Vec3& b) noexcept {
  const double dx = a.x - b.x;
  const double dz = a.z - b.z;
  return std::sqrt(dx * dx + dz * dz);
}

[[nodiscard]] bool pointInBoxXZ(const Vec3& p,
                                const Vec3& c,
                                const Vec3& half_ext,
                                double pad = 0.0) noexcept {
  return std::abs(p.x - c.x) <= (half_ext.x + pad) &&
         std::abs(p.z - c.z) <= (half_ext.z + pad);
}

[[nodiscard]] bool pointInRotatedBoxXZ(const Vec3& p,
                                       const Vec3& c,
                                       const Vec3& half_ext,
                                       double yaw_rad,
                                       double pad = 0.0) noexcept {
  const double dx = p.x - c.x;
  const double dz = p.z - c.z;
  const double cs = std::cos(-yaw_rad);
  const double sn = std::sin(-yaw_rad);
  const double lx = dx * cs - dz * sn;
  const double lz = dx * sn + dz * cs;
  return std::abs(lx) <= (half_ext.x + pad) &&
         std::abs(lz) <= (half_ext.z + pad);
}

[[nodiscard]] bool segmentHitsObb(const Vec3& p0,
                                  const Vec3& p1,
                                  const Vec3& center,
                                  const Vec3& half_ext,
                                  double yaw_rad,
                                  Vec3* out_hit) noexcept {
  const double cs = std::cos(-yaw_rad);
  const double sn = std::sin(-yaw_rad);
  auto to_local = [&](const Vec3& w) -> Vec3 {
    const double dx = w.x - center.x;
    const double dy = w.y - (center.y + half_ext.y);
    const double dz = w.z - center.z;
    return Vec3{dx * cs - dz * sn, dy, dx * sn + dz * cs};
  };
  const Vec3 a = to_local(p0);
  const Vec3 b = to_local(p1);
  const Vec3 d{b.x - a.x, b.y - a.y, b.z - a.z};

  double tmin = 0.0;
  double tmax = 1.0;
  const double axes_a[3] = {a.x, a.y, a.z};
  const double axes_d[3] = {d.x, d.y, d.z};
  const double axes_h[3] = {half_ext.x, half_ext.y, half_ext.z};
  for (int i = 0; i < 3; ++i) {
    if (std::abs(axes_d[i]) < 1e-8) {
      if (axes_a[i] < -axes_h[i] || axes_a[i] > axes_h[i]) {
        return false;
      }
    } else {
      double t1 = (-axes_h[i] - axes_a[i]) / axes_d[i];
      double t2 = (axes_h[i] - axes_a[i]) / axes_d[i];
      if (t1 > t2) {
        std::swap(t1, t2);
      }
      tmin = std::max(tmin, t1);
      tmax = std::min(tmax, t2);
      if (tmin > tmax) {
        return false;
      }
    }
  }
  if (out_hit != nullptr) {
    *out_hit = Vec3{p0.x + (p1.x - p0.x) * tmin,
                    p0.y + (p1.y - p0.y) * tmin,
                    p0.z + (p1.z - p0.z) * tmin};
  }
  return true;
}

[[nodiscard]] double difficultyHpMult(DungeonDifficultyTier tier) noexcept {
  switch (tier) {
    case DungeonDifficultyTier::Normal:
      return 1.0;
    case DungeonDifficultyTier::Hard:
      return 1.45;
    case DungeonDifficultyTier::AnomalySurge:
      return 1.90;
  }
  return 1.0;
}

[[nodiscard]] double difficultyHazardMult(DungeonDifficultyTier tier) noexcept {
  switch (tier) {
    case DungeonDifficultyTier::Normal:
      return 1.0;
    case DungeonDifficultyTier::Hard:
      return 1.35;
    case DungeonDifficultyTier::AnomalySurge:
      return 1.75;
  }
  return 1.0;
}

[[nodiscard]] double difficultyRewardMult(DungeonDifficultyTier tier) noexcept {
  switch (tier) {
    case DungeonDifficultyTier::Normal:
      return 1.0;
    case DungeonDifficultyTier::Hard:
      return 1.50;
    case DungeonDifficultyTier::AnomalySurge:
      return 2.25;
  }
  return 1.0;
}

}  // namespace

const BuildableSpec& buildableSpec(BuildableKind kind) noexcept {
  const std::size_t idx = static_cast<std::size_t>(kind);
  return kBuildableSpecs[(idx < kBuildableSpecs.size()) ? idx : 0u];
}

const char* dungeonRoomThemeName(DungeonRoomTheme theme) noexcept {
  switch (theme) {
    case DungeonRoomTheme::GraniteAdit:
      return "GRANITE ADIT";
    case DungeonRoomTheme::VitrifiedGallery:
      return "VITRIFIED GALLERY";
    case DungeonRoomTheme::AcidCollector:
      return "ACID COLLECTOR";
    case DungeonRoomTheme::CryoPocket:
      return "CRYO POCKET";
    case DungeonRoomTheme::TungstenArena:
      return "TUNGSTEN ARENA";
    case DungeonRoomTheme::IndustrialSubstation:
      return "INDUSTRIAL SUBSTATION";
    case DungeonRoomTheme::PipeMaze:
      return "FLOODED PIPE MAZE";
    case DungeonRoomTheme::CryoVault:
      return "FROZEN CRYO VAULT";
    case DungeonRoomTheme::SafeRoom:
      return "SQUAD SAFE ROOM";
  }
  return "SUBTERRANEAN CHAMBER";
}

const char* dungeonHazardKindName(DungeonHazardKind kind) noexcept {
  switch (kind) {
    case DungeonHazardKind::Chasm:
      return "GRANITE CHASM";
    case DungeonHazardKind::AcidVat:
      return "CORROSIVE ACID VAT";
    case DungeonHazardKind::ElectricArc:
      return "PLASMA-ELECTRIC ARC";
    case DungeonHazardKind::CryoPocket:
      return "-75 C CRYO POCKET";
    case DungeonHazardKind::ThinIce:
      return "CRACKING THIN ICE";
    case DungeonHazardKind::SeismicVent:
      return "SEISMIC FAULT VENT";
  }
  return "ANOMALOUS HAZARD";
}

const char* dungeonDifficultyName(DungeonDifficultyTier tier) noexcept {
  switch (tier) {
    case DungeonDifficultyTier::Normal:
      return "NORMAL";
    case DungeonDifficultyTier::Hard:
      return "HARD";
    case DungeonDifficultyTier::AnomalySurge:
      return "ANOMALY SURGE";
  }
  return "NORMAL";
}

std::uint32_t defaultMutatorsForTier(DungeonDifficultyTier tier) noexcept {
  switch (tier) {
    case DungeonDifficultyTier::Normal:
      return kMutatorNone;
    case DungeonDifficultyTier::Hard:
      return kMutatorReinforcedPacks | kMutatorOverchargedHazards | kMutatorHighYieldLoot;
    case DungeonDifficultyTier::AnomalySurge:
      return kMutatorReinforcedPacks | kMutatorOverchargedHazards | kMutatorDeepFreeze |
             kMutatorHighYieldLoot;
  }
  return kMutatorNone;
}

std::string formatActiveMutatorsLabel(std::uint32_t mutator_mask) {
  if (mutator_mask == kMutatorNone) {
    return "STANDARD";
  }
  std::string out;
  auto append_tok = [&](const char* tok) {
    if (!out.empty()) {
      out += " | ";
    }
    out += tok;
  };
  if ((mutator_mask & kMutatorReinforcedPacks) != 0u) {
    append_tok("PACKS+");
  }
  if ((mutator_mask & kMutatorOverchargedHazards) != 0u) {
    append_tok("ARCS+");
  }
  if ((mutator_mask & kMutatorDeepFreeze) != 0u) {
    append_tok("CRYO-10C");
  }
  if ((mutator_mask & kMutatorHighYieldLoot) != 0u) {
    append_tok("LOOT+");
  }
  return out;
}

std::uint32_t DungeonSystem::extraPackSpawnsPerWave() const noexcept {
  if ((active_mutators_ & kMutatorReinforcedPacks) == 0u) {
    return 0u;
  }
  return (tier_ == DungeonDifficultyTier::AnomalySurge) ? 2u : 1u;
}

double DungeonSystem::effectiveHazardScale() const noexcept {
  const double base = difficultyHazardMult(tier_);
  return ((active_mutators_ & kMutatorOverchargedHazards) != 0u) ? (base * 1.15) : base;
}

double DungeonSystem::effectiveRewardScale() const noexcept {
  const double base = difficultyRewardMult(tier_);
  return ((active_mutators_ & kMutatorHighYieldLoot) != 0u) ? (base * 1.15) : base;
}

void DungeonSystem::loadDungeon(DungeonDefinition def,
                                DungeonDifficultyTier tier,
                                std::uint32_t start_floor,
                                std::uint32_t custom_mutators_override,
                                bool use_custom_mutators) {
  def_ = std::move(def);
  tier_ = tier;
  active_mutators_ =
      use_custom_mutators ? custom_mutators_override : defaultMutatorsForTier(tier);
  active_ = !def_.floors.empty();
  next_structure_id_ = 1u;
  next_enemy_id_ = 1u;
  scrap_parts_ = 28u;
  electronics_parts_ = 14u;
  total_credits_earned_ = 0u;
  enemies_killed_ = 0u;
  bosses_defeated_ = 0u;
  loot_caches_opened_ = 0u;
  run_completed_ = false;
  structures_built_ = 0u;
  run_elapsed_s_ = 0.0;
  core_body_temp_c_ = 37.0;
  suit_battery_ratio_ = 1.0;
  structures_.clear();
  enemies_.clear();
  recent_arcs_.clear();
  raid_trophies_.clear();
  collected_blueprints_.clear();
  phase1_minions_summoned_ = false;
  phase2_arcs_activated_ = false;
  phase3_enraged_announced_ = false;
  ghost_ = BuildGhostPreview{};
  if (!active_) {
    return;
  }
  current_floor_ = def_.floors.front().floor_number;
  for (const auto& fl : def_.floors) {
    if (fl.floor_number == start_floor) {
      current_floor_ = start_floor;
      break;
    }
  }
  spawnFloorInitialState();
}

void DungeonSystem::clear() {
  active_ = false;
  def_ = DungeonDefinition{};
  structures_.clear();
  enemies_.clear();
  recent_arcs_.clear();
  raid_trophies_.clear();
  collected_blueprints_.clear();
  phase1_minions_summoned_ = false;
  phase2_arcs_activated_ = false;
  phase3_enraged_announced_ = false;
  ghost_ = BuildGhostPreview{};
}

const FloorLayout* DungeonSystem::currentFloor() const noexcept {
  if (!active_) {
    return nullptr;
  }
  for (const auto& fl : def_.floors) {
    if (fl.floor_number == current_floor_) {
      return &fl;
    }
  }
  return def_.floors.empty() ? nullptr : &def_.floors.front();
}

FloorLayout* DungeonSystem::currentFloorMut() noexcept {
  if (!active_) {
    return nullptr;
  }
  for (auto& fl : def_.floors) {
    if (fl.floor_number == current_floor_) {
      return &fl;
    }
  }
  return def_.floors.empty() ? nullptr : &def_.floors.front();
}

void DungeonSystem::spawnFloorInitialState() {
  enemies_.clear();
  recent_arcs_.clear();
  phase1_minions_summoned_ = false;
  phase2_arcs_activated_ = false;
  phase3_enraged_announced_ = false;
  const FloorLayout* fl = currentFloor();
  if (fl == nullptr) {
    return;
  }
  active_checkpoint_pos_ = fl->spawn_pos;
  // Trigger any wave whose zone already encloses the floor entrance, or keep
  // waves armed for player proximity.
  if (FloorLayout* flm = currentFloorMut()) {
    for (auto& w : flm->waves) {
      if (w.triggered && !w.cleared) {
        spawnWaveEnemies(w);
      }
    }
  }
}

void DungeonSystem::spawnWaveEnemies(EncounterWave& wave) {
  const double hp_mult =
      difficultyHpMult(tier_) * (((active_mutators_ & kMutatorReinforcedPacks) != 0u) ? 1.10 : 1.0);
  for (const auto& sp : wave.spawns) {
    DungeonActiveEnemy e{};
    e.enemy_id = next_enemy_id_++;
    e.wave_id = wave.wave_id;
    e.is_hero_entity = sp.is_hero_entity;
    e.mob_kind = sp.mob_kind;
    e.hero_kind = sp.hero_kind;
    e.callsign = sp.callsign.empty()
                     ? (sp.is_hero_entity
                            ? std::string(render::heroEntityKindKey(sp.hero_kind))
                            : std::string(mobKindName(sp.mob_kind)))
                     : sp.callsign;
    e.position = sp.position;
    e.home_pos = sp.position;
    e.yaw_rad = sp.yaw_rad;
    e.max_hp = static_cast<float>(sp.max_hp * hp_mult);
    e.hp = e.max_hp;
    e.alive = true;
    e.is_boss = sp.is_boss;
    e.boss_phase = 1u;
    e.attack_timer_s = 1.6;
    enemies_.push_back(std::move(e));
  }

  // Step 21 Reinforced Packs mutator: scale enemy pack count on Hard (+1) and Anomaly Surge (+2)!
  const std::uint32_t extra = extraPackSpawnsPerWave();
  if (extra > 0u && !wave.spawns.empty()) {
    const FloorLayout* fl = currentFloor();
    const DungeonEnemySpawnSpec& anchor = wave.spawns.front();
    for (std::uint32_t ri = 0u; ri < extra; ++ri) {
      const double side = (ri % 2u == 0u) ? -1.0 : 1.0;
      const double step_m = 3.2 + 0.8 * static_cast<double>(ri / 2u);
      Vec3 cand{anchor.position.x + side * step_m, anchor.position.y,
                anchor.position.z - 0.9 * static_cast<double>(ri + 1u)};
      if (fl != nullptr && (!isPointInsideAnyRoom(*fl, cand) || isPointOverVoidHazard(*fl, cand))) {
        cand = Vec3{anchor.position.x + side * 1.6, anchor.position.y, anchor.position.z};
      }
      const bool cryo_floor = (fl != nullptr && fl->ambient_temp_c <= -20.0);
      DungeonActiveEnemy rein{};
      rein.enemy_id = next_enemy_id_++;
      rein.wave_id = wave.wave_id;
      if (cryo_floor) {
        // Diversify sub-zero surge packs (Phantom + Corrupted Bot) so boss Yeti stands unmistakably unique!
        rein.is_hero_entity = (ri % 2u == 0u);
        rein.hero_kind = render::HeroEntityKind::CorruptedFactoryBot;
        rein.mob_kind = MobKind::Phantom;
      } else {
        rein.is_hero_entity = (ri % 2u == 0u);
        rein.mob_kind = MobKind::VoltPack;
        rein.hero_kind = render::HeroEntityKind::CorruptedFactoryBot;
      }
      rein.callsign =
          std::string(tier_ == DungeonDifficultyTier::AnomalySurge ? "SURGE ESCORT #"
                                                                   : "HARD ESCORT #") +
          std::to_string(ri + 1u);
      rein.position = cand;
      rein.home_pos = cand;
      rein.yaw_rad = anchor.yaw_rad;
      rein.max_hp = static_cast<float>(165.0 * hp_mult);
      rein.hp = rein.max_hp;
      rein.alive = true;
      rein.is_boss = false;
      rein.boss_phase = 1u;
      rein.attack_timer_s = 1.6;
      enemies_.push_back(std::move(rein));
    }
  }
}

bool DungeonSystem::transitionToFloor(std::uint32_t target_floor, Vec3* out_spawn_pos) {
  if (!active_) {
    return false;
  }
  for (const auto& fl : def_.floors) {
    if (fl.floor_number == target_floor) {
      current_floor_ = target_floor;
      spawnFloorInitialState();
      if (out_spawn_pos != nullptr) {
        *out_spawn_pos = fl.spawn_pos;
      }
      return true;
    }
  }
  return false;
}

void DungeonSystem::cycleBuildable(int delta) noexcept {
  int idx = static_cast<int>(ghost_.kind) + delta;
  const int n = static_cast<int>(kBuildableKindCount);
  while (idx < 0) {
    idx += n;
  }
  ghost_.kind = static_cast<BuildableKind>(idx % n);
}

bool DungeonSystem::isPointInsideAnyRoom(const FloorLayout& fl, const Vec3& pos) const noexcept {
  for (const auto& r : fl.rooms) {
    if (pointInBoxXZ(pos, r.center, r.half_extents, 0.25)) {
      return true;
    }
  }
  return false;
}

bool DungeonSystem::isPointOverVoidHazard(const FloorLayout& fl, const Vec3& pos) const noexcept {
  for (const auto& hz : fl.hazards) {
    if (!hz.active) {
      continue;
    }
    if (hz.kind == DungeonHazardKind::Chasm || hz.kind == DungeonHazardKind::AcidVat) {
      if (pointInBoxXZ(pos, hz.center, hz.half_extents, -0.15)) {
        return true;
      }
    }
  }
  return false;
}

bool DungeonSystem::overlapsClosedAirlock(const FloorLayout& fl,
                                          const Vec3& pos,
                                          const Vec3& half_ext) const noexcept {
  for (const auto& d : fl.airlocks) {
    if (d.is_open) {
      continue;
    }
    const double pad = std::max(half_ext.x, half_ext.z) * 0.55;
    if (pointInRotatedBoxXZ(pos, d.position, d.half_extents, d.yaw_rad, pad)) {
      return true;
    }
  }
  return false;
}

bool DungeonSystem::isSupportedByTimberBridge(const Vec3& pos) const noexcept {
  for (const auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_ ||
        st.kind != BuildableKind::TimberBridge) {
      continue;
    }
    if (pointInRotatedBoxXZ(pos, st.position, st.half_extents, st.yaw_rad, 0.35)) {
      return true;
    }
  }
  return false;
}

bool DungeonSystem::validatePlacement(BuildableKind kind,
                                      const Vec3& pos,
                                      double yaw_rad,
                                      bool& out_support,
                                      bool& out_resources,
                                      std::string& out_reason) const {
  const FloorLayout* fl = currentFloor();
  if (fl == nullptr) {
    out_support = false;
    out_resources = false;
    out_reason = "NO ACTIVE DUNGEON FLOOR";
    return false;
  }
  const BuildableSpec& spec = buildableSpec(kind);
  out_resources =
      (scrap_parts_ >= spec.scrap_cost && electronics_parts_ >= spec.electronics_cost);

  if (!isPointInsideAnyRoom(*fl, pos)) {
    out_support = false;
    out_reason = "OUTSIDE SUBTERRANEAN CHAMBER";
    return false;
  }
  if (overlapsClosedAirlock(*fl, pos, spec.half_extents)) {
    out_support = false;
    out_reason = "BLOCKED BY AIRLOCK BULKHEAD";
    return false;
  }

  // Check support: bridges anchor onto at least one solid bank edge at either end;
  // other structures need solid floor or an already-placed TimberBridge beneath them.
  if (spec.spans_hazard) {
    const double fwd_x = -std::sin(yaw_rad);
    const double fwd_z = -std::cos(yaw_rad);
    const Vec3 end_a{pos.x + fwd_x * spec.half_extents.z, pos.y,
                     pos.z + fwd_z * spec.half_extents.z};
    const Vec3 end_b{pos.x - fwd_x * spec.half_extents.z, pos.y,
                     pos.z - fwd_z * spec.half_extents.z};
    const bool anchor_a = isPointInsideAnyRoom(*fl, end_a) && !isPointOverVoidHazard(*fl, end_a);
    const bool anchor_b = isPointInsideAnyRoom(*fl, end_b) && !isPointOverVoidHazard(*fl, end_b);
    const bool anchor_c = !isPointOverVoidHazard(*fl, pos);
    out_support = anchor_a || anchor_b || anchor_c;
  } else {
    const bool over_void = isPointOverVoidHazard(*fl, pos);
    out_support = !over_void || isSupportedByTimberBridge(pos);
  }

  if (!out_support) {
    out_reason = spec.spans_hazard ? "NEEDS SOLID LEDGE ANCHOR" : "UNSUPPORTED OVER CHASM/ACID";
    return false;
  }
  if (!out_resources) {
    out_reason = "NEED SCRAP / ELECTRONICS";
    return false;
  }
  for (const auto& existing : structures_) {
    if (existing.destroyed || existing.floor_number != current_floor_) {
      continue;
    }
    if (existing.kind == kind && distXZ(existing.position, pos) < 1.15) {
      out_reason = "TOO CLOSE TO EXISTING STRUCTURE";
      return false;
    }
  }
  out_reason = "READY TO BUILD";
  return true;
}

BuildGhostPreview DungeonSystem::updateGhostPreview(const Vec3& player_pos,
                                                    double player_yaw_rad,
                                                    double reach_m) {
  const FloorLayout* fl = currentFloor();
  const double clamped_reach = std::clamp(reach_m, 1.5, 6.5);
  const double fwd_x = -std::sin(player_yaw_rad);
  const double fwd_z = -std::cos(player_yaw_rad);
  const double floor_y = (fl != nullptr) ? fl->floor_y_m : player_pos.y;
  ghost_.position = Vec3{player_pos.x + fwd_x * clamped_reach,
                         floor_y,
                         player_pos.z + fwd_z * clamped_reach};
  ghost_.yaw_rad = player_yaw_rad;

  // Magnetic bridge-snap assist: when aiming a TimberBridge near a Chasm, AcidVat,
  // or ThinIce trench, cleanly center the span over the trench and align perpendicular
  // to its banks so tactical bridging in live 3D gameplay snaps onto the anchor pads.
  if (fl != nullptr && ghost_.kind == BuildableKind::TimberBridge) {
    double best_dist = 1e9;
    Vec3 snapped_pos = ghost_.position;
    double snapped_yaw = ghost_.yaw_rad;
    bool did_snap = false;
    for (const auto& hz : fl->hazards) {
      if (!hz.active) {
        continue;
      }
      if (hz.kind != DungeonHazardKind::Chasm &&
          hz.kind != DungeonHazardKind::AcidVat &&
          hz.kind != DungeonHazardKind::ThinIce) {
        continue;
      }
      if (hz.half_extents.x >= hz.half_extents.z) {
        const double dz = std::abs(ghost_.position.z - hz.center.z);
        const double dx = std::abs(ghost_.position.x - hz.center.x);
        if (dx <= std::max(0.8, hz.half_extents.x - 0.6) &&
            dz <= hz.half_extents.z + 2.2 && dz < best_dist) {
          best_dist = dz;
          snapped_pos = Vec3{ghost_.position.x, floor_y, hz.center.z};
          snapped_yaw = 0.0;
          did_snap = true;
        }
      } else {
        const double dx = std::abs(ghost_.position.x - hz.center.x);
        const double dz = std::abs(ghost_.position.z - hz.center.z);
        if (dz <= std::max(0.8, hz.half_extents.z - 0.6) &&
            dx <= hz.half_extents.x + 2.2 && dx < best_dist) {
          best_dist = dx;
          snapped_pos = Vec3{hz.center.x, floor_y, ghost_.position.z};
          snapped_yaw = kPi * 0.5;
          did_snap = true;
        }
      }
    }
    if (did_snap) {
      ghost_.position = snapped_pos;
      ghost_.yaw_rad = snapped_yaw;
    }
  }

  ghost_.valid = validatePlacement(ghost_.kind, ghost_.position, ghost_.yaw_rad,
                                   ghost_.has_support, ghost_.enough_resources, ghost_.reason);
  return ghost_;
}

std::uint32_t DungeonSystem::tryPlaceSelected(std::string* out_reason) {
  return tryPlaceAt(ghost_.kind, ghost_.position, ghost_.yaw_rad, out_reason);
}

std::uint32_t DungeonSystem::tryPlaceAt(BuildableKind kind,
                                        const Vec3& pos,
                                        double yaw_rad,
                                        std::string* out_reason) {
  bool sup = false;
  bool res = false;
  std::string why;
  if (!validatePlacement(kind, pos, yaw_rad, sup, res, why)) {
    if (out_reason != nullptr) {
      *out_reason = why;
    }
    return 0u;
  }
  const FloorLayout* fl = currentFloor();
  const BuildableSpec& spec = buildableSpec(kind);
  scrap_parts_ -= spec.scrap_cost;
  electronics_parts_ -= spec.electronics_cost;

  BuiltStructure st{};
  st.structure_id = next_structure_id_++;
  st.floor_number = current_floor_;
  st.kind = kind;
  st.position = Vec3{pos.x, (fl != nullptr) ? fl->floor_y_m : pos.y, pos.z};
  st.yaw_rad = yaw_rad;
  st.half_extents = spec.half_extents;
  st.hp = spec.max_hp;
  st.max_hp = spec.max_hp;
  st.destroyed = false;
  structures_.push_back(st);
  ++structures_built_;
  if (out_reason != nullptr) {
    *out_reason = std::string("BUILT ") + spec.display_name;
  }
  return st.structure_id;
}

std::size_t DungeonSystem::applySeismicWaveDamage(const Vec3& origin,
                                                  double radius_m,
                                                  float base_damage) {
  std::size_t affected = 0u;
  for (auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_) {
      continue;
    }
    const double d = distXZ(st.position, origin);
    if (d <= radius_m) {
      const double falloff = std::clamp(1.0 - (d / std::max(0.5, radius_m)) * 0.65, 0.25, 1.0);
      const BuildableSpec& spec = buildableSpec(st.kind);
      const float dmg = static_cast<float>(base_damage * falloff * spec.seismic_damage_mult);
      st.hp = std::max(0.0f, st.hp - dmg);
      st.damage_flash_s = 0.45;
      if (st.hp <= 0.0f) {
        st.destroyed = true;
      }
      ++affected;
    }
  }
  return affected;
}

bool DungeonSystem::rayBlockedByBarricade(const Vec3& ray_origin,
                                          const Vec3& ray_end,
                                          Vec3* out_hit,
                                          std::uint32_t* out_structure_id) const {
  double best_dist2 = 1e18;
  bool any_hit = false;
  Vec3 best_pt{};
  std::uint32_t best_id = 0u;
  for (const auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_ ||
        st.kind != BuildableKind::Barricade) {
      continue;
    }
    Vec3 hit{};
    if (segmentHitsObb(ray_origin, ray_end, st.position, st.half_extents, st.yaw_rad, &hit)) {
      const double dx = hit.x - ray_origin.x;
      const double dy = hit.y - ray_origin.y;
      const double dz = hit.z - ray_origin.z;
      const double d2 = dx * dx + dy * dy + dz * dz;
      if (d2 < best_dist2) {
        best_dist2 = d2;
        best_pt = hit;
        best_id = st.structure_id;
        any_hit = true;
      }
    }
  }
  if (any_hit) {
    if (out_hit != nullptr) {
      *out_hit = best_pt;
    }
    if (out_structure_id != nullptr) {
      *out_structure_id = best_id;
    }
  }
  return any_hit;
}

bool DungeonSystem::resolveEntityBlockedByBarricade(const Vec3& from_pos,
                                                    Vec3& in_out_pos,
                                                    double entity_radius_m) const {
  bool blocked = false;
  for (const auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_ ||
        st.kind != BuildableKind::Barricade) {
      continue;
    }
    if (pointInRotatedBoxXZ(in_out_pos, st.position, st.half_extents, st.yaw_rad, entity_radius_m)) {
      in_out_pos.x = from_pos.x;
      in_out_pos.z = from_pos.z;
      blocked = true;
    }
  }
  return blocked;
}

bool DungeonSystem::damageStructure(std::uint32_t structure_id, float damage) {
  for (auto& st : structures_) {
    if (st.structure_id == structure_id && !st.destroyed) {
      st.hp = std::max(0.0f, st.hp - std::max(0.0f, damage));
      st.damage_flash_s = 0.35;
      if (st.hp <= 0.0f) {
        st.destroyed = true;
      }
      return true;
    }
  }
  return false;
}

double DungeonSystem::electricArcSuppressionFactor(const Vec3& pos,
                                                   Vec3* out_pylon_tip) const noexcept {
  double best_suppression = 0.0;
  for (const auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_ ||
        st.kind != BuildableKind::GroundingPylon) {
      continue;
    }
    const BuildableSpec& spec = buildableSpec(st.kind);
    const double d = distXZ(pos, st.position);
    if (d <= spec.effect_radius_m) {
      const double s = (d <= spec.effect_radius_m * 0.72)
                           ? 1.0
                           : std::clamp(1.0 - (d - spec.effect_radius_m * 0.72) /
                                                  (spec.effect_radius_m * 0.28),
                                        0.85, 1.0);
      if (s > best_suppression) {
        best_suppression = s;
        if (out_pylon_tip != nullptr) {
          *out_pylon_tip = Vec3{st.position.x, st.position.y + 2.55, st.position.z};
        }
      }
    }
  }
  return best_suppression;
}

double DungeonSystem::effectiveTemperatureC(const Vec3& pos,
                                            bool* out_warmed_by_stove) const noexcept {
  const FloorLayout* fl = currentFloor();
  double temp_c = (fl != nullptr) ? fl->ambient_temp_c : 12.0;
  if (fl != nullptr) {
    for (const auto& hz : fl->hazards) {
      if (hz.active && hz.kind == DungeonHazardKind::CryoPocket &&
          pointInBoxXZ(pos, hz.center, hz.half_extents, 0.25)) {
        temp_c = std::min(temp_c, hz.ambient_temp_c);
      }
    }
  }
  if ((active_mutators_ & kMutatorDeepFreeze) != 0u) {
    temp_c -= 10.0;
  }
  bool warmed = false;
  // Built-in Safe Room stoves also provide warmth.
  if (fl != nullptr) {
    for (const auto& cp : fl->checkpoints) {
      if (cp.has_builtin_stove && distXZ(pos, cp.position) <= 7.0) {
        temp_c = std::max(temp_c, 18.0);
        warmed = true;
      }
    }
  }
  // Player-built BarrelStove warms any -75 C Cryo pocket up to safe +18 C!
  for (const auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_ ||
        st.kind != BuildableKind::BarrelStove) {
      continue;
    }
    const BuildableSpec& spec = buildableSpec(st.kind);
    const double d = distXZ(pos, st.position);
    if (d <= spec.effect_radius_m) {
      const double warmth = std::clamp(1.0 - (d / spec.effect_radius_m) * 0.35, 0.65, 1.0);
      const double stove_temp = -75.0 + 93.0 * warmth;
      temp_c = std::max(temp_c, std::max(14.0, stove_temp));
      warmed = true;
    }
  }
  if (out_warmed_by_stove != nullptr) {
    *out_warmed_by_stove = warmed;
  }
  return temp_c;
}

double DungeonSystem::computeRadarSignalStrength(const Vec3& pos) const noexcept {
  const FloorLayout* fl = currentFloor();
  if (fl == nullptr || !fl->radar_jammed_by_depth) {
    return 1.0;
  }
  double best = 0.0;
  for (const auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_ ||
        st.kind != BuildableKind::BaunameshRelay) {
      continue;
    }
    const BuildableSpec& spec = buildableSpec(st.kind);
    const double d = distXZ(pos, st.position);
    if (d <= spec.effect_radius_m) {
      const double sig = std::clamp(1.0 - (d / spec.effect_radius_m) * 0.25, 0.75, 1.0);
      best = std::max(best, sig);
    }
  }
  return best;
}

bool DungeonSystem::isFloorBossDefeated() const noexcept {
  bool had_boss = false;
  for (const auto& e : enemies_) {
    if (e.is_boss) {
      had_boss = true;
      if (e.alive) {
        return false;
      }
    }
  }
  if (had_boss) {
    return true;
  }
  const FloorLayout* fl = currentFloor();
  if (fl == nullptr) {
    return true;
  }
  for (const auto& w : fl->waves) {
    for (const auto& sp : w.spawns) {
      if (sp.is_boss && !w.cleared) {
        return false;
      }
    }
  }
  return true;
}

DungeonTickOutput DungeonSystem::step(const DungeonTickInput& input) {
  DungeonTickOutput out{};
  FloorLayout* fl = currentFloorMut();
  if (fl == nullptr) {
    return out;
  }
  const double dt = std::clamp(input.dt_s, 0.0, 0.25);
  const double hz_mult = effectiveHazardScale();
  const bool overcharged = ((active_mutators_ & kMutatorOverchargedHazards) != 0u);
  run_elapsed_s_ += dt;
  out.active_floor_number = current_floor_;
  out.gravity_scale = fl->gravity_scale;

  // Age temporary electric arcs.
  for (auto it = recent_arcs_.begin(); it != recent_arcs_.end();) {
    it->remaining_s -= dt;
    if (it->remaining_s <= 0.0) {
      it = recent_arcs_.erase(it);
    } else {
      ++it;
    }
  }

  // Update placed structures: acid vat corrosion & damage flashes.
  for (auto& st : structures_) {
    if (st.destroyed || st.floor_number != current_floor_) {
      continue;
    }
    st.age_s += dt;
    st.damage_flash_s = std::max(0.0, st.damage_flash_s - dt);
    const BuildableSpec& spec = buildableSpec(st.kind);
    for (const auto& hz : fl->hazards) {
      if (hz.active && hz.kind == DungeonHazardKind::AcidVat &&
          pointInBoxXZ(st.position, hz.center, hz.half_extents, 0.15)) {
        // Acid slowly corrodes structures sitting directly over/in acid vats.
        const float acid_dmg = static_cast<float>(4.5 * spec.acid_damage_mult * hz_mult * dt);
        st.hp = std::max(0.0f, st.hp - acid_dmg);
        if (st.hp <= 0.0f) {
          st.destroyed = true;
          out.log_messages.push_back(std::string("[BUILD] ") + spec.display_name +
                                     " CORRODED BY ACID VAT!");
        }
      }
    }
  }

  // Evaluate bridge support, temperature, and radar relay coverage.
  out.supported_by_bridge = isSupportedByTimberBridge(input.player_pos);
  out.local_temp_c = effectiveTemperatureC(input.player_pos, &out.warmed_by_stove);
  out.radar_signal_strength = computeRadarSignalStrength(input.player_pos);
  out.radar_online = (out.radar_signal_strength >= 0.5);

  // Cryo hypothermia & suit battery physics (-75 C Cryo pockets).
  if (out.local_temp_c < -15.0) {
    const double cold_severity = std::clamp((-out.local_temp_c - 15.0) / 60.0, 0.15, 1.0);
    core_body_temp_c_ = std::max(30.0, core_body_temp_c_ - (0.85 * cold_severity * hz_mult * dt));
    suit_battery_ratio_ = std::max(0.0, suit_battery_ratio_ - (0.045 * cold_severity * hz_mult * dt));
    out.cryo_damage = 8.5 * cold_severity * hz_mult * dt;
    out.cryo_vignette_alpha = std::clamp(0.35 + 0.55 * cold_severity, 0.0, 0.92);
    if (out.warning_banner.empty()) {
      out.warning_banner = "[! -75 C CRYO POCKET ! BUILD BARREL STOVE]";
    }
  } else {
    const double warm_rate = out.warmed_by_stove ? 2.4 : 0.65;
    core_body_temp_c_ = std::min(37.0, core_body_temp_c_ + warm_rate * dt);
    if (out.warmed_by_stove) {
      suit_battery_ratio_ = std::min(1.0, suit_battery_ratio_ + 0.06 * dt);
    }
  }
  out.core_body_temp_c = core_body_temp_c_;
  out.suit_battery_ratio = suit_battery_ratio_;

  // Evaluate all active floor hazards against player + buildables.
  for (auto& hz : fl->hazards) {
    if (!hz.active) {
      continue;
    }
    const bool inside = pointInBoxXZ(input.player_pos, hz.center, hz.half_extents, 0.0);
    switch (hz.kind) {
      case DungeonHazardKind::Chasm: {
        if (inside && !out.supported_by_bridge) {
          out.chasm_damage += hz.dps * hz_mult * dt;
          if (out.warning_banner.empty()) {
            out.warning_banner = "[! DEEP CHASM ! BUILD TIMBER BRIDGE TO CROSS]";
          }
        }
        break;
      }
      case DungeonHazardKind::AcidVat: {
        if (inside && !out.supported_by_bridge) {
          const double mask_scale =
              (hz.requires_gas_mask && input.gas_mask_equipped && input.gas_mask_filter_ratio > 0.02)
                  ? 0.35
                  : 1.0;
          out.acid_damage += hz.dps * mask_scale * hz_mult * dt;
          out.acid_vignette_alpha = std::max(out.acid_vignette_alpha, 0.72);
          if (out.warning_banner.empty()) {
            out.warning_banner = "[! ACID VAT ! BUILD TIMBER BRIDGE & USE GAS MASK (F7)]";
          }
        }
        break;
      }
      case DungeonHazardKind::ThinIce: {
        if (inside && !out.supported_by_bridge) {
          if (!hz.ice_broken) {
            const double crack_mult = overcharged ? 1.25 : 1.0;
            hz.ice_integrity =
                std::max(0.0, hz.ice_integrity - 0.55 * hz_mult * crack_mult * dt);
            if (hz.ice_integrity <= 0.0) {
              hz.ice_broken = true;
              out.log_messages.push_back("[HAZARD] THIN ICE CRACKED BENEATH YOU!");
            }
          }
          if (hz.ice_broken) {
            out.thin_ice_damage += hz.dps * hz_mult * dt;
            out.cryo_vignette_alpha = std::max(out.cryo_vignette_alpha, 0.85);
            if (out.warning_banner.empty()) {
              out.warning_banner = "[! CRACKED ICE ! BUILD TIMBER BRIDGE ACROSS]";
            }
          }
        }
        break;
      }
      case DungeonHazardKind::ElectricArc: {
        hz.arc_timer_s += dt;
        Vec3 pylon_tip{};
        const double sup = electricArcSuppressionFactor(hz.center, &pylon_tip);
        const double player_sup = electricArcSuppressionFactor(input.player_pos, &pylon_tip);
        const double eff_sup = std::max(sup, player_sup);
        if (eff_sup >= 0.5) {
          out.shielded_by_pylon = true;
        }
        const double eff_arc_period =
            overcharged ? std::max(0.85, hz.arc_period_s * 0.78) : hz.arc_period_s;
        if (hz.arc_timer_s >= eff_arc_period) {
          hz.arc_timer_s = 0.0;
          DungeonElectricArcVfx arc{};
          arc.start = Vec3{hz.center.x, fl->floor_y_m + fl->ceiling_height_m - 0.4, hz.center.z};
          if (eff_sup >= 0.5) {
            arc.end = pylon_tip;
            arc.grounded_to_pylon = true;
            arc.color_hex = 0x22d3eeu;
          } else {
            arc.end = inside ? Vec3{input.player_pos.x, input.player_pos.y + 1.1, input.player_pos.z}
                             : Vec3{hz.center.x, fl->floor_y_m + 0.1, hz.center.z};
            arc.grounded_to_pylon = false;
            arc.color_hex = 0x60a5fau;
          }
          out.arcs.push_back(arc);
          recent_arcs_.push_back(arc);
        }
        if (inside) {
          const double remaining_mult = std::clamp(1.0 - eff_sup, 0.0, 1.0);
          out.electric_damage += hz.dps * remaining_mult * hz_mult * dt;
          out.emp_disrupt_alpha = std::max(out.emp_disrupt_alpha, 0.65 * remaining_mult);
          if (remaining_mult > 0.2 && out.warning_banner.empty()) {
            out.warning_banner = "[! ELECTRIC ARC GALLERY ! BUILD GROUNDING PYLON]";
          }
        }
        break;
      }
      case DungeonHazardKind::CryoPocket: {
        // Already handled by effectiveTemperatureC above.
        break;
      }
      case DungeonHazardKind::SeismicVent: {
        hz.arc_timer_s += dt;
        const double eff_arc_period =
            overcharged ? std::max(0.85, hz.arc_period_s * 0.78) : hz.arc_period_s;
        if (hz.arc_timer_s >= eff_arc_period) {
          hz.arc_timer_s = 0.0;
          out.seismic_wave_origins.push_back(hz.center);
          applySeismicWaveDamage(hz.center, hz.half_extents.x + 4.0, 38.0f);
          if (inside) {
            out.player_damage += hz.dps * 0.45 * hz_mult;
          }
        }
        break;
      }
    }
  }

  out.player_damage += out.chasm_damage + out.acid_damage + out.electric_damage +
                       out.cryo_damage + out.thin_ice_damage;

  // Checkpoints (squad safe room healing & respawn anchor).
  for (auto& cp : fl->checkpoints) {
    if (distXZ(input.player_pos, cp.position) <= cp.radius_m) {
      if (!cp.activated) {
        cp.activated = true;
        active_checkpoint_pos_ = cp.position;
        out.log_messages.push_back("[CHECKPOINT] ACTIVATED " + cp.label);
      }
      out.heal_amount += cp.heal_per_s * dt;
    }
  }

  // Interactive Power Switches, Airlocks, Loot Caches & Vertical Transitions.
  for (auto& sw : fl->switches) {
    if (!sw.activated && distXZ(input.player_pos, sw.position) <= sw.interact_radius_m) {
      out.interact_prompt = "[E] ACTIVATE " + sw.label;
      if (input.interact_pressed) {
        sw.activated = true;
        out.log_messages.push_back("[POWER] " + sw.label + " ENGAGED!");
        for (auto& d : fl->airlocks) {
          if (d.door_id == sw.unlocks_door_id) {
            d.locked = false;
            if (!d.requires_hold_breach) {
              d.is_open = true;
            }
          }
        }
        for (auto& tr : fl->transitions) {
          if (tr.transition_id == sw.unlocks_transition_id) {
            tr.unlocked = true;
          }
        }
      }
    }
  }

  for (auto& d : fl->airlocks) {
    if (!d.locked && d.requires_hold_breach && !d.is_open) {
      if (distXZ(input.player_pos, d.position) <= 4.5) {
        d.breach_progress_s = std::min(d.breach_duration_s, d.breach_progress_s + dt);
        const int pct = static_cast<int>((d.breach_progress_s / std::max(0.1, d.breach_duration_s)) * 100.0);
        out.interact_prompt = "HOLD AIRLOCK BREACH: " + std::to_string(pct) + "%";
        // Trigger any hold-the-line ambush waves tied to this blast airlock!
        for (auto& w : fl->waves) {
          if (!w.triggered && w.trigger_on_breach_door_id == d.door_id) {
            w.triggered = true;
            spawnWaveEnemies(w);
            out.log_messages.push_back("[BREACH AMBUSH] " + w.title + " - HOLD THE AIRLOCK!");
          }
        }
        if (d.breach_progress_s >= d.breach_duration_s) {
          d.is_open = true;
          out.log_messages.push_back("[AIRLOCK] " + d.label + " BREACHED OPEN!");
        }
      }
    }
    const double target = d.is_open ? 1.0 : 0.0;
    if (d.open_progress < target) {
      d.open_progress = std::min(1.0, d.open_progress + dt * 1.4);
    } else if (d.open_progress > target) {
      d.open_progress = std::max(0.0, d.open_progress - dt * 1.4);
    }
  }

  for (auto& lc : fl->loot_caches) {
    if (!lc.opened && distXZ(input.player_pos, lc.position) <= lc.interact_radius_m) {
      if (out.interact_prompt.empty()) {
        out.interact_prompt = "[E] LOOT " + lc.label;
      }
      if (input.interact_pressed) {
        lc.opened = true;
        ++loot_caches_opened_;
        const std::uint32_t cr =
            static_cast<std::uint32_t>(lc.reward_credits * effectiveRewardScale());
        const bool high_yield = ((active_mutators_ & kMutatorHighYieldLoot) != 0u);
        const std::uint32_t bonus_scrap =
            high_yield ? ((tier_ == DungeonDifficultyTier::AnomalySurge) ? 4u : 2u) : 0u;
        const std::uint32_t bonus_elec =
            high_yield ? ((tier_ == DungeonDifficultyTier::AnomalySurge) ? 2u : 1u) : 0u;
        const std::uint32_t total_scrap = lc.scrap_parts + bonus_scrap;
        const std::uint32_t total_elec = lc.electronics_parts + bonus_elec;
        total_credits_earned_ += cr;
        scrap_parts_ += total_scrap;
        electronics_parts_ += total_elec;
        std::ostringstream oss;
        oss << "[LOOT] " << lc.label << " +" << cr << " CR +" << total_scrap
            << " SCRAP +" << total_elec << " ELEC";
        if (!lc.blueprint_name.empty()) {
          collected_blueprints_.push_back(lc.blueprint_name);
          oss << " [ARTIFACT: " << lc.blueprint_name << "]";
        }
        out.log_messages.push_back(oss.str());
      }
    }
  }

  // Trigger proximity encounter waves when player enters trigger zone.
  for (auto& w : fl->waves) {
    if (!w.triggered && w.trigger_on_breach_door_id == 0u &&
        distXZ(input.player_pos, w.trigger_center) <= w.trigger_radius_m) {
      w.triggered = true;
      spawnWaveEnemies(w);
      out.log_messages.push_back("[ENCOUNTER] " + w.title + " ENGAGED!");
    }
    if (w.triggered && !w.cleared) {
      bool any_alive = false;
      for (const auto& e : enemies_) {
        if (e.wave_id == w.wave_id && e.alive) {
          any_alive = true;
          break;
        }
      }
      if (!any_alive) {
        w.cleared = true;
        out.log_messages.push_back("[CLEARED] " + w.title);
      }
    }
  }

  // Update active dungeon enemies (movement, barricade blocking, boss phases, attacks).
  std::vector<DungeonActiveEnemy> spawned_reinforcements;
  for (auto& e : enemies_) {
    if (!e.alive) {
      continue;
    }
    e.anim_phase_rad += dt * 3.4;
    e.hit_flash_s = std::max(0.0, e.hit_flash_s - dt);
    const double dx = input.player_pos.x - e.position.x;
    const double dz = input.player_pos.z - e.position.z;
    const double dist = std::sqrt(dx * dx + dz * dz);
    if (dist > 0.05) {
      // Sculpted Phase-2 hero GLBs face -Z in local glTF coordinates; rotate to face player.
      e.yaw_rad = std::atan2(-dx, -dz);
    }

    // Move toward player while respecting unbridged Chasms/AcidVats, closed Airlocks,
    // safe arrival/checkpoint staging zones, arena leash bounds & tactical Barricades!
    bool player_in_safe_staging = (distXZ(input.player_pos, fl->spawn_pos) < 5.5);
    for (const auto& cp : fl->checkpoints) {
      if (cp.activated && distXZ(input.player_pos, cp.position) <= cp.radius_m) {
        player_in_safe_staging = true;
        break;
      }
    }
    if (dist > 2.6 && dist < 36.0) {
      const double speed = e.is_boss ? 2.4 : 2.9;
      const Vec3 prev = e.position;
      Vec3 next{e.position.x + (dx / dist) * speed * dt,
                e.position.y,
                e.position.z + (dz / dist) * speed * dt};
      const bool blocked_by_void =
          isPointOverVoidHazard(*fl, next) && !isSupportedByTimberBridge(next);
      const bool blocked_by_door =
          overlapsClosedAirlock(*fl, next, Vec3{0.6, 1.0, 0.6});
      const bool inside_room = isPointInsideAnyRoom(*fl, next);
      bool blocked_by_staging = (distXZ(next, fl->spawn_pos) < 6.8);
      if (!blocked_by_staging) {
        for (const auto& cp : fl->checkpoints) {
          if (cp.activated && distXZ(next, cp.position) < cp.radius_m + 2.2) {
            blocked_by_staging = true;
            break;
          }
        }
      }
      const double max_leash = e.is_boss ? 6.8 : 10.5;
      const bool exceeds_leash = (distXZ(next, e.home_pos) > max_leash);
      if (resolveEntityBlockedByBarricade(prev, next, e.is_boss ? 1.1 : 0.6)) {
        // Enemy slams the barricade instead of passing through it!
        Vec3 hit{};
        std::uint32_t bar_id = 0u;
        if (rayBlockedByBarricade(
                Vec3{e.position.x, e.position.y + 0.6, e.position.z},
                Vec3{input.player_pos.x, input.player_pos.y + 0.6, input.player_pos.z},
                &hit, &bar_id)) {
          damageStructure(bar_id, static_cast<float>(22.0 * hz_mult * dt));
        }
      } else if (inside_room && !blocked_by_void && !blocked_by_door &&
                 !blocked_by_staging && !exceeds_leash) {
        e.position = next;
      } else {
        // Patrol laterally along the chasm/arena rim menacingly within leash!
        const double sway_x = e.home_pos.x + std::sin(e.anim_phase_rad * 0.35) * 2.2;
        Vec3 patrol{e.position.x + std::clamp(sway_x - e.position.x, -speed * dt, speed * dt),
                    e.position.y, e.position.z};
        if (isPointInsideAnyRoom(*fl, patrol) &&
            (!isPointOverVoidHazard(*fl, patrol) || isSupportedByTimberBridge(patrol))) {
          e.position = patrol;
        }
      }
    } else if (!e.is_boss && dist <= 2.6 && !player_in_safe_staging) {
      e.attack_timer_s -= dt;
      e.attack_telegraph = std::clamp(1.0 - (e.attack_timer_s / 1.0), 0.0, 1.0);
      if (e.attack_timer_s <= 0.0) {
        e.attack_timer_s = 1.6;
        Vec3 bar_hit{};
        std::uint32_t bar_id = 0u;
        if (rayBlockedByBarricade(
                Vec3{e.position.x, e.position.y + 0.8, e.position.z},
                Vec3{input.player_pos.x, input.player_pos.y + 0.8, input.player_pos.z},
                &bar_hit, &bar_id)) {
          damageStructure(bar_id, 24.0f);
        } else {
          out.player_damage += 9.0 * hz_mult;
        }
      }
    }

    // Boss phase logic & telegraphed seismic/electric attacks!
    if (e.is_boss) {
      out.boss_active = true;
      out.boss_name = e.callsign;
      out.boss_hp_ratio = std::clamp(e.hp / std::max(1.0f, e.max_hp), 0.0f, 1.0f);
      const std::uint8_t target_phase =
          (out.boss_hp_ratio <= 0.35f) ? 3u : ((out.boss_hp_ratio <= 0.70f) ? 2u : 1u);
      if (target_phase > e.boss_phase) {
        e.boss_phase = target_phase;
      }

      // Phase 1 Raid Boss escort summon when carapace first takes damage.
      if (e.boss_phase == 1u && !phase1_minions_summoned_ &&
          e.hero_kind == render::HeroEntityKind::RiftLeviathan &&
          out.boss_hp_ratio < 0.94f) {
        phase1_minions_summoned_ = true;
        const double hp_mult = difficultyHpMult(tier_);
        DungeonActiveEnemy m1{};
        m1.enemy_id = next_enemy_id_++;
        m1.wave_id = e.wave_id;
        m1.is_hero_entity = true;
        m1.hero_kind = render::HeroEntityKind::CorruptedFactoryBot;
        m1.callsign = "RIFT ESCORT BOT";
        m1.position = Vec3{e.position.x - 5.2, e.position.y, e.position.z + 3.2};
        m1.home_pos = m1.position;
        m1.yaw_rad = e.yaw_rad;
        m1.max_hp = static_cast<float>(175.0 * hp_mult);
        m1.hp = m1.max_hp;
        m1.alive = true;
        spawned_reinforcements.push_back(std::move(m1));

        DungeonActiveEnemy m2{};
        m2.enemy_id = next_enemy_id_++;
        m2.wave_id = e.wave_id;
        m2.is_hero_entity = false;
        m2.mob_kind = MobKind::VoltPack;
        m2.callsign = "RIFT ESCORT HOUND";
        m2.position = Vec3{e.position.x + 5.2, e.position.y, e.position.z + 3.2};
        m2.home_pos = m2.position;
        m2.yaw_rad = e.yaw_rad;
        m2.max_hp = static_cast<float>(135.0 * hp_mult);
        m2.hp = m2.max_hp;
        m2.alive = true;
        spawned_reinforcements.push_back(std::move(m2));
        out.log_messages.push_back("[BOSS] " + e.callsign + " SUMMONED PHASE-1 ESCORTS!");
      }

      // Phase 2 transition: cover-shattering seismic wave + ignite dormant ElectricArc conduits!
      if (e.boss_phase >= 2u && !phase2_arcs_activated_) {
        phase2_arcs_activated_ = true;
        out.seismic_wave_origins.push_back(e.position);
        applySeismicWaveDamage(e.position, 24.0, 120.0f);
        for (auto& hz : fl->hazards) {
          if (hz.kind == DungeonHazardKind::ElectricArc && !hz.active) {
            hz.active = true;
            hz.arc_timer_s = hz.arc_period_s * 0.85;
          }
        }
        out.log_messages.push_back("[BOSS] " + e.callsign +
                                   " PHASE 2: SEISMIC SHATTER & PLASMA ARCS! BUILD PYLONS!");
      }

      // Phase 3 transition: enraged exposed-core vulnerability!
      if (e.boss_phase >= 3u && !phase3_enraged_announced_) {
        phase3_enraged_announced_ = true;
        out.seismic_wave_origins.push_back(e.position);
        applySeismicWaveDamage(e.position, 20.0, 95.0f);
        out.log_messages.push_back("[BOSS] " + e.callsign +
                                   " PHASE 3: EXPOSED CORE ENRAGE! FOCUS FIRE!");
      }

      out.boss_phase = e.boss_phase;
      e.attack_timer_s -= dt;
      e.attack_telegraph = std::clamp(1.0 - (e.attack_timer_s / 1.4), 0.0, 1.0);
      if (e.attack_timer_s <= 0.0) {
        e.attack_timer_s = (e.boss_phase == 3u) ? 2.1 : ((e.boss_phase == 2u) ? 2.8 : 3.4);
        if (e.boss_phase >= 2u) {
          out.seismic_wave_origins.push_back(e.position);
          applySeismicWaveDamage(e.position, 18.0, (e.boss_phase == 3u) ? 80.0f : 60.0f);

          // Mid-fight plasma-electric arc strike from Rift Leviathan (countered by GroundingPylon!).
          if (e.hero_kind == render::HeroEntityKind::RiftLeviathan) {
            Vec3 pylon_tip{};
            const double sup = electricArcSuppressionFactor(input.player_pos, &pylon_tip);
            DungeonElectricArcVfx boss_arc{};
            boss_arc.start = Vec3{e.position.x, e.position.y + 3.2, e.position.z};
            if (sup >= 0.5) {
              boss_arc.end = pylon_tip;
              boss_arc.grounded_to_pylon = true;
              boss_arc.color_hex = 0x22d3eeu;
              out.shielded_by_pylon = true;
            } else {
              boss_arc.end = Vec3{input.player_pos.x, input.player_pos.y + 1.2, input.player_pos.z};
              boss_arc.grounded_to_pylon = false;
              boss_arc.color_hex = 0xe879f9u;
              if (dist <= 26.0) {
                const double rem = std::clamp(1.0 - sup, 0.0, 1.0);
                out.electric_damage += 12.0 * rem * hz_mult;
                out.player_damage += 12.0 * rem * hz_mult;
                out.emp_disrupt_alpha = std::max(out.emp_disrupt_alpha, 0.55 * rem);
              }
            }
            out.arcs.push_back(boss_arc);
            recent_arcs_.push_back(boss_arc);
          }
        }
        if (dist <= 7.0) {
          Vec3 bar_hit{};
          std::uint32_t bar_id = 0u;
          if (rayBlockedByBarricade(
                  Vec3{e.position.x, e.position.y + 0.8, e.position.z},
                  Vec3{input.player_pos.x, input.player_pos.y + 0.8, input.player_pos.z},
                  &bar_hit, &bar_id)) {
            damageStructure(bar_id, 48.0f);
          } else {
            out.player_damage += 14.0 * hz_mult;
          }
        }
      }
    }
  }
  for (auto& spawned : spawned_reinforcements) {
    enemies_.push_back(std::move(spawned));
  }

  // Vertical transitions (floor lifts, ladders, extraction lift).
  for (const auto& tr : fl->transitions) {
    if (distXZ(input.player_pos, tr.position) <= tr.interact_radius_m) {
      const bool boss_ok = !tr.requires_boss_defeated || isFloorBossDefeated();
      if (!tr.unlocked) {
        out.interact_prompt = tr.label + " [UNPOWERED - FIND POWER SWITCH]";
      } else if (!boss_ok) {
        out.interact_prompt = tr.label + " [LOCKED - DEFEAT FLOOR BOSS]";
      } else {
        out.interact_prompt = "[E] USE " + tr.label;
        if (input.interact_pressed) {
          if (tr.kind == DungeonTransitionKind::ExtractionLift) {
            out.extracted_success = true;
            run_completed_ = true;
            const std::uint32_t bonus =
                static_cast<std::uint32_t>(1800.0 * effectiveRewardScale());
            total_credits_earned_ += bonus;
            out.log_messages.push_back("[EXTRACTION] RAID COMPLETE! +" + std::to_string(bonus) + " CR");
          } else {
            Vec3 next_spawn{};
            if (transitionToFloor(tr.to_floor, &next_spawn)) {
              out.floor_changed = true;
              out.active_floor_number = current_floor_;
              out.teleport_player = true;
              out.respawn_or_teleport_pos = next_spawn;
              out.log_messages.push_back("[LIFT] DESCENDED TO FLOOR " + std::to_string(current_floor_));
              return out;
            }
          }
        }
      }
    }
  }

  return out;
}

DungeonShotResult DungeonSystem::fireShot(const Vec3& ray_origin,
                                          const Vec3& ray_dir,
                                          double max_range_m,
                                          float base_damage,
                                          bool armor_piercing) {
  DungeonShotResult res{};
  const double len = std::sqrt(ray_dir.x * ray_dir.x + ray_dir.y * ray_dir.y + ray_dir.z * ray_dir.z);
  if (len < 1e-8) {
    return res;
  }
  const Vec3 dir{ray_dir.x / len, ray_dir.y / len, ray_dir.z / len};
  const Vec3 ray_end{ray_origin.x + dir.x * max_range_m,
                     ray_origin.y + dir.y * max_range_m,
                     ray_origin.z + dir.z * max_range_m};

  // First test barricades (so cover physically absorbs rounds).
  Vec3 bar_hit{};
  std::uint32_t bar_id = 0u;
  double bar_t = max_range_m + 1.0;
  if (rayBlockedByBarricade(ray_origin, ray_end, &bar_hit, &bar_id)) {
    const double dx = bar_hit.x - ray_origin.x;
    const double dy = bar_hit.y - ray_origin.y;
    const double dz = bar_hit.z - ray_origin.z;
    bar_t = std::sqrt(dx * dx + dy * dy + dz * dz);
  }

  // Test living dungeon enemies via bounding sphere.
  double best_t = bar_t;
  DungeonActiveEnemy* hit_enemy = nullptr;
  for (auto& e : enemies_) {
    if (!e.alive) {
      continue;
    }
    const double radius = e.is_boss ? 1.85 : 0.85;
    const Vec3 center{e.position.x, e.position.y + (e.is_boss ? 1.65 : 1.05), e.position.z};
    const Vec3 oc{ray_origin.x - center.x, ray_origin.y - center.y, ray_origin.z - center.z};
    const double b = oc.x * dir.x + oc.y * dir.y + oc.z * dir.z;
    const double c = oc.x * oc.x + oc.y * oc.y + oc.z * oc.z - radius * radius;
    const double disc = b * b - c;
    if (disc < 0.0) {
      continue;
    }
    const double t = -b - std::sqrt(disc);
    if (t >= 0.0 && t < best_t) {
      best_t = t;
      hit_enemy = &e;
    }
  }

  if (hit_enemy != nullptr) {
    res.hit = true;
    res.hit_enemy = true;
    res.target_id = hit_enemy->enemy_id;
    res.hit_point = Vec3{ray_origin.x + dir.x * best_t,
                         ray_origin.y + dir.y * best_t,
                         ray_origin.z + dir.z * best_t};
    // Phase-aware boss damage scaling: Phase 1 armored carapace (AP/weakpoint bypasses),
    // Phase 2 fractured armor, Phase 3 enraged exposed core (high vulnerability!).
    double mult = armor_piercing ? 1.25 : 1.0;
    if (hit_enemy->is_boss) {
      if (hit_enemy->boss_phase == 1u) {
        mult = armor_piercing ? 1.30 : 0.70;
      } else if (hit_enemy->boss_phase == 2u) {
        mult = armor_piercing ? 1.35 : 1.00;
      } else {
        mult = armor_piercing ? 1.55 : 1.35;
      }
    }
    const float dmg = static_cast<float>(base_damage * mult);
    const std::uint8_t old_phase = hit_enemy->boss_phase;
    hit_enemy->hp = std::max(0.0f, hit_enemy->hp - dmg);
    hit_enemy->hit_flash_s = 0.22;
    res.damage_applied = dmg;

    if (hit_enemy->is_boss && hit_enemy->hp > 0.0f) {
      const float ratio = hit_enemy->hp / std::max(1.0f, hit_enemy->max_hp);
      const std::uint8_t next_p = (ratio <= 0.35f) ? 3u : ((ratio <= 0.70f) ? 2u : 1u);
      if (next_p > old_phase) {
        hit_enemy->boss_phase = next_p;
        res.boss_phase_changed = true;
        res.new_boss_phase = next_p;
      }
    }
    if (hit_enemy->hp <= 0.0f) {
      hit_enemy->alive = false;
      res.killed = true;
      ++enemies_killed_;
      const bool is_raid_apex =
          (hit_enemy->is_boss && hit_enemy->hero_kind == render::HeroEntityKind::RiftLeviathan);
      const std::uint32_t bounty = static_cast<std::uint32_t>(
          (is_raid_apex ? 2400.0 : (hit_enemy->is_boss ? 1200.0 : 180.0)) *
          effectiveRewardScale());
      total_credits_earned_ += bounty;
      res.credits_awarded = bounty;
      if (hit_enemy->is_boss) {
        ++bosses_defeated_;
        const std::string trophy = is_raid_apex
                                       ? std::string("LEVIATHAN EQUATORIAL CORE")
                                       : (hit_enemy->callsign + " CORE TROPHY");
        raid_trophies_.push_back(trophy);
        res.trophy_dropped = trophy;
        // Unlock boss-gated extraction lifts immediately upon boss defeat.
        if (FloorLayout* flm = currentFloorMut()) {
          for (auto& tr : flm->transitions) {
            if (tr.requires_boss_defeated &&
                tr.kind == DungeonTransitionKind::ExtractionLift) {
              tr.unlocked = true;
            }
          }
        }
        res.message = "[RAID TROPHY] " + hit_enemy->callsign + " DEFEATED! DROPPED " +
                      trophy + " (+" + std::to_string(bounty) + " CR)";
      } else {
        res.message = "[DUNGEON] ELIMINATED " + hit_enemy->callsign + " +" +
                      std::to_string(bounty) + " CR";
      }
    }
    return res;
  }

  if (bar_id != 0u && bar_t <= max_range_m) {
    res.hit = true;
    res.hit_barricade = true;
    res.target_id = bar_id;
    res.hit_point = bar_hit;
    res.damage_applied = base_damage;
    damageStructure(bar_id, base_damage);
    res.message = "[BUILD] BARRICADE ABSORBED ROUND";
    return res;
  }

  return res;
}

DungeonDefinition makeStep19ProvingDungeon() {
  DungeonDefinition def{};
  def.dungeon_id = "step19_proving_shaft";
  def.title = "PROVING SHAFT";
  def.description =
      "Two-floor subterranean engineering dungeon testing multi-level shafts, "
      "power switches, blast airlocks, and all 5 anomalous-physics buildables.";
  def.recommended_squad = 4u;

  // --- FLOOR 1: Granite Adit + Electric Gallery + Chasm + Lift ---
  FloorLayout f1{};
  f1.floor_number = 1u;
  f1.name = "GRANITE ADIT";
  f1.subtitle = "Bridge the chasm, ground plasma arcs, and power the service lift";
  f1.primary_theme = DungeonRoomTheme::GraniteAdit;
  f1.floor_y_m = 0.0;
  f1.ceiling_height_m = 5.6;
  f1.ambient_temp_c = 11.0;
  f1.gravity_scale = 1.0;
  f1.radar_jammed_by_depth = true;
  f1.fog_color_hex = 0x161f29u;
  f1.fog_density = 0.015;
  f1.spawn_pos = Vec3{0.0, 0.0, 12.0};
  f1.spawn_yaw_rad = 0.0;

  RoomNode f1_entry{};
  f1_entry.room_id = 101u;
  f1_entry.name = "ADIT ENTRY CHAMBER";
  f1_entry.theme = DungeonRoomTheme::GraniteAdit;
  f1_entry.center = Vec3{0.0, 0.0, 10.0};
  f1_entry.half_extents = Vec3{11.0, 2.8, 9.0};
  f1_entry.connected_rooms = {102u};
  f1_entry.props = {
      {render::DungeonPropKind::RockFace01, {-9.2, 0.0, 9.8}, 0.45, 1.15},
      {render::DungeonPropKind::RockFace02, {9.2, 0.0, 9.4}, -0.55, 1.20},
      {render::DungeonPropKind::FloodLights, {-5.0, 0.0, 7.6}, 0.55, 1.0},
      {render::DungeonPropKind::PortableGenerator, {-6.4, 0.0, 8.2}, 0.35, 1.0},
      {render::DungeonPropKind::ConcreteRoadBarrier, {3.6, 0.0, 4.4}, 0.18, 1.0},
      {render::DungeonPropKind::ConcreteRoadBarrier02, {-3.8, 0.0, 4.2}, -0.15, 1.0},
      {render::DungeonPropKind::ModularPipes, {-9.5, 0.0, 6.2}, 1.57, 1.0},
      {render::DungeonPropKind::Barrel01, {6.8, 0.0, 6.8}, 0.0, 1.0},
      {render::DungeonPropKind::PropaneTank, {6.1, 0.0, 7.2}, 0.45, 1.0},
      {render::DungeonPropKind::WornMetalRack, {-8.6, 0.0, 11.4}, 1.57, 1.0},
      {render::DungeonPropKind::AmmoBox, {5.2, 0.0, 7.4}, 0.25, 1.0},
      {render::DungeonPropKind::IndustrialCagedSconce, {9.8, 2.6, 7.5}, -1.57, 1.0},
  };
  f1.rooms.push_back(std::move(f1_entry));

  RoomNode f1_chasm{};
  f1_chasm.room_id = 102u;
  f1_chasm.name = "FAULT CHASM & ARC GALLERY";
  f1_chasm.theme = DungeonRoomTheme::VitrifiedGallery;
  f1_chasm.center = Vec3{0.0, 0.0, -8.0};
  f1_chasm.half_extents = Vec3{11.0, 2.8, 10.0};
  f1_chasm.has_catwalk_grating = true;
  f1_chasm.connected_rooms = {101u, 103u};
  f1_chasm.props = {
      {render::DungeonPropKind::Boulder01, {-8.2, 0.0, -2.5}, 0.70, 1.1},
      {render::DungeonPropKind::ModularAirductRectangular01, {0.0, 4.4, -7.5}, 0.0, 1.0},
      {render::DungeonPropKind::OverheadCrane, {0.0, 0.4, -8.0}, 0.0, 0.82},
      {render::DungeonPropKind::UtilityBox01, {-8.8, 0.0, -12.5}, 1.57, 1.0},
      {render::DungeonPropKind::PowerBox01, {9.4, 1.2, -13.0}, -1.57, 1.0},
      {render::DungeonPropKind::ModularElectricCables, {9.3, 1.3, -11.4}, -1.57, 1.0},
      {render::DungeonPropKind::ConcreteRoadBarrier02, {-3.4, 0.0, -13.8}, 0.20, 1.0},
      {render::DungeonPropKind::Barrel01, {6.5, 0.0, -12.2}, 0.0, 1.0},
  };
  f1.rooms.push_back(std::move(f1_chasm));

  RoomNode f1_lift{};
  f1_lift.room_id = 103u;
  f1_lift.name = "SERVICE LIFT ANTECHAMBER";
  f1_lift.theme = DungeonRoomTheme::IndustrialSubstation;
  f1_lift.center = Vec3{0.0, 0.0, -26.0};
  f1_lift.half_extents = Vec3{9.0, 2.8, 8.5};
  f1_lift.connected_rooms = {102u};
  f1_lift.props = {
      {render::DungeonPropKind::ModularChainlinkFence, {-5.5, 0.0, -25.0}, 1.57, 1.0},
      {render::DungeonPropKind::WornMetalRack, {6.8, 0.0, -24.0}, -1.57, 1.0},
      {render::DungeonPropKind::FloodLights, {5.2, 0.0, -29.5}, -2.4, 1.0},
      {render::DungeonPropKind::CagedHangingLight, {0.0, 4.6, -26.0}, 0.0, 1.0},
      {render::DungeonPropKind::AmmoBox, {5.8, 0.0, -26.5}, 0.4, 1.0},
      {render::DungeonPropKind::MedicalBox, {5.0, 0.0, -26.2}, -0.3, 1.0},
  };
  f1.rooms.push_back(std::move(f1_lift));

  f1.hazards.push_back(DungeonHazardZone{
      1001u, DungeonHazardKind::Chasm, "COLLAPSED GRANITE CHASM",
      Vec3{0.0, 0.0, -1.5}, Vec3{9.5, 2.0, 2.4}, 32.0, 10.0, 3.0, 0.0, 1.0, false, false, true});
  f1.hazards.push_back(DungeonHazardZone{
      1002u, DungeonHazardKind::ElectricArc, "PLASMA-ELECTRIC ARC CONDUIT",
      Vec3{0.0, 0.0, -11.5}, Vec3{6.5, 2.5, 4.0}, 20.0, 12.0, 2.2, 1.6, 1.0, false, false, true});

  f1.switches.push_back(PowerSwitch{
      2001u, "FLOOR 1 LIFT BREAKER", Vec3{7.6, 0.0, -13.0}, 3.2, false, 3001u, 4001u});
  f1.airlocks.push_back(AirlockDoor{
      3001u, "LIFT BULKHEAD AIRLOCK", Vec3{0.0, 0.0, -18.0}, Vec3{2.8, 2.0, 0.4},
      0.0, true, 2001u, false, 4.0, 0.0, 0.0, false});
  f1.checkpoints.push_back(SquadCheckpoint{
      5001u, "ADIT ENTRY STAGING", Vec3{0.0, 0.0, 13.5}, 4.5, true, false, 15.0});
  f1.loot_caches.push_back(LootCache{
      6001u, "UNION ENGINEERING CRATE", Vec3{4.4, 0.0, 7.8}, 2.8, false, false,
      320u, 8u, 4u, ""});
  f1.transitions.push_back(VerticalTransition{
      4001u, "SHAFT LIFT TO FLOOR 2", DungeonTransitionKind::Lift,
      1u, 2u, Vec3{0.0, 0.0, -29.0}, 3.5, false, 2001u, false});

  EncounterWave f1_wave{};
  f1_wave.wave_id = 7001u;
  f1_wave.title = "ADIT AUTOMATON AMBUSH";
  f1_wave.trigger_center = Vec3{0.0, 0.0, 6.0};
  f1_wave.trigger_radius_m = 14.0;
  f1_wave.spawns = {
      {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
       Vec3{-3.4, 0.0, -7.8}, kPi, 190.0f, false, "CORRUPTED BOT-1"},
      {false, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
       Vec3{4.0, 0.0, -12.8}, kPi, 140.0f, false, "KINETIC STALKER"},
  };
  f1.waves.push_back(std::move(f1_wave));
  def.floors.push_back(std::move(f1));

  // --- FLOOR 2: Flooded Acid Vat + -75 C Cryo Pocket + Thin Ice + Extraction ---
  FloorLayout f2{};
  f2.floor_number = 2u;
  f2.name = "ACID & CRYO -75C";
  f2.subtitle = "Bridge acid & thin ice, warm squad with Barrel Stove, extract";
  f2.primary_theme = DungeonRoomTheme::CryoPocket;
  f2.floor_y_m = -18.0;
  f2.ceiling_height_m = 5.8;
  f2.ambient_temp_c = -6.0;
  f2.gravity_scale = 0.78;
  f2.radar_jammed_by_depth = true;
  f2.fog_color_hex = 0x132734u;
  f2.fog_density = 0.017;
  f2.spawn_pos = Vec3{0.0, -18.0, 12.0};
  f2.spawn_yaw_rad = 0.0;

  RoomNode f2_acid{};
  f2_acid.room_id = 201u;
  f2_acid.name = "ACID COLLECTOR BASIN";
  f2_acid.theme = DungeonRoomTheme::AcidCollector;
  f2_acid.center = Vec3{0.0, -18.0, 6.0};
  f2_acid.half_extents = Vec3{11.0, 2.9, 10.0};
  f2_acid.connected_rooms = {202u};
  f2_acid.props = {
      {render::DungeonPropKind::ModularIndustrialPipes01, {-9.0, -18.0, 7.5}, 1.57, 1.1},
      {render::DungeonPropKind::ModularPipes, {9.2, -18.0, 7.2}, -1.57, 1.0},
      {render::DungeonPropKind::FloodLights, {-5.2, -18.0, 7.4}, 0.45, 1.0},
      {render::DungeonPropKind::Barrel02, {6.8, -18.0, 7.5}, 0.0, 1.0},
      {render::DungeonPropKind::PropaneTank, {5.8, -18.0, 8.0}, 0.4, 1.0},
      {render::DungeonPropKind::OldGasMask, {-3.4, -18.0, 7.6}, 0.2, 1.0},
      {render::DungeonPropKind::OldMilitaryCrate, {4.2, -18.0, 8.4}, -0.35, 1.0},
      {render::DungeonPropKind::ModularAirductCircular01, {0.0, -13.6, 5.5}, 0.0, 1.0},
  };
  f2.rooms.push_back(std::move(f2_acid));

  RoomNode f2_cryo{};
  f2_cryo.room_id = 202u;
  f2_cryo.name = "SUBTERRANEAN -75 C CRYO POCKET";
  f2_cryo.theme = DungeonRoomTheme::CryoPocket;
  f2_cryo.center = Vec3{0.0, -18.0, -14.0};
  f2_cryo.half_extents = Vec3{12.0, 2.9, 11.0};
  f2_cryo.connected_rooms = {201u};
  f2_cryo.props = {
      {render::DungeonPropKind::Mountainside, {-9.8, -18.0, -16.0}, 0.65, 0.55},
      {render::DungeonPropKind::RockFace01, {9.5, -18.0, -14.5}, -0.60, 1.1},
      {render::DungeonPropKind::BarrelStove, {-5.4, -18.0, -21.0}, 0.25, 1.0},
      {render::DungeonPropKind::FloodLights, {5.5, -18.0, -21.5}, -2.3, 1.0},
      {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -13.5, -14.0}, 0.0, 1.0},
  };
  f2.rooms.push_back(std::move(f2_cryo));

  f2.hazards.push_back(DungeonHazardZone{
      2001u, DungeonHazardKind::AcidVat, "FLOODED ACID VAT",
      Vec3{0.0, -18.0, 2.5}, Vec3{9.0, 1.6, 2.4}, 22.0, 14.0, 3.0, 0.0, 1.0, false, true, true});
  f2.hazards.push_back(DungeonHazardZone{
      2002u, DungeonHazardKind::CryoPocket, "-75 C CRYO ANOMALY POCKET",
      Vec3{0.0, -18.0, -14.0}, Vec3{11.5, 2.8, 10.5}, 10.0, -75.0, 3.0, 0.0, 1.0, false, false, true});
  f2.hazards.push_back(DungeonHazardZone{
      2003u, DungeonHazardKind::ThinIce, "CRACKING SUBTERRANEAN ICE",
      Vec3{0.0, -18.0, -8.0}, Vec3{8.5, 1.2, 2.2}, 24.0, -75.0, 3.0, 0.0, 1.0, false, false, true});

  f2.checkpoints.push_back(SquadCheckpoint{
      5002u, "CRYO EXTRACTION SAFE PAD", Vec3{-5.4, -18.0, -21.0}, 4.0, false, true, 22.0});
  f2.loot_caches.push_back(LootCache{
      6002u, "CRYO VAULT BLUEPRINT CHEST", Vec3{4.2, -18.0, -19.5}, 2.8, false, true,
      650u, 6u, 5u, "GROUNDING COIL MK-II"});
  f2.transitions.push_back(VerticalTransition{
      4002u, "SURFACE EXTRACTION LIFT", DungeonTransitionKind::ExtractionLift,
      2u, 0u, Vec3{0.0, -18.0, -22.5}, 3.6, true, 0u, false});

  EncounterWave f2_wave{};
  f2_wave.wave_id = 7002u;
  f2_wave.title = "CRYO POCKET PREDATORS";
  f2_wave.trigger_center = Vec3{0.0, -18.0, 4.0};
  f2_wave.trigger_radius_m = 16.0;
  f2_wave.spawns = {
      {true, MobKind::Phantom, render::HeroEntityKind::Yeti,
       Vec3{-3.6, -18.0, -12.5}, kPi, 260.0f, false, "CRYO YETI"},
      {true, MobKind::Phantom, render::HeroEntityKind::PolarBear,
       Vec3{3.8, -18.0, -11.5}, kPi, 240.0f, false, "ARCTIC BEAR"},
  };
  f2.waves.push_back(std::move(f2_wave));
  def.floors.push_back(std::move(f2));

  return def;
}

void DungeonCodexTracker::recordCompletedRun(const DungeonSystem& sys) {
  if (!sys.isActive()) {
    return;
  }
  const std::string& id = sys.definition().dungeon_id;
  DungeonCodexRecord* rec = nullptr;
  for (auto& r : records_) {
    if (r.dungeon_id == id) {
      rec = &r;
      break;
    }
  }
  if (rec == nullptr) {
    DungeonCodexRecord fresh{};
    fresh.dungeon_id = id;
    fresh.title = sys.definition().title;
    records_.push_back(std::move(fresh));
    rec = &records_.back();
  }
  ++rec->runs_completed;
  const double elapsed = std::max(0.1, sys.runElapsedSec());
  if (rec->best_clear_time_s <= 0.0 || elapsed < rec->best_clear_time_s) {
    rec->best_clear_time_s = elapsed;
  }
  if (static_cast<std::uint8_t>(sys.difficultyTier()) >
      static_cast<std::uint8_t>(rec->highest_tier_cleared)) {
    rec->highest_tier_cleared = sys.difficultyTier();
  }
  rec->total_enemies_killed += sys.enemiesKilled();
  rec->total_bosses_defeated += sys.bossesDefeatedCount();
  rec->total_loot_opened += sys.lootCachesOpenedCount();
  rec->total_credits_earned += sys.totalCreditsEarned();

  auto add_unique = [&](const std::string& item) {
    if (item.empty()) {
      return;
    }
    if (std::find(rec->extracted_artifacts.begin(), rec->extracted_artifacts.end(), item) ==
        rec->extracted_artifacts.end()) {
      rec->extracted_artifacts.push_back(item);
    }
  };
  for (const auto& bp : sys.collectedBlueprints()) {
    add_unique(bp);
  }
  for (const auto& tr : sys.raidTrophies()) {
    add_unique(tr);
  }
}

const DungeonCodexRecord* DungeonCodexTracker::findRecord(
    const std::string& dungeon_id) const noexcept {
  for (const auto& r : records_) {
    if (r.dungeon_id == dungeon_id) {
      return &r;
    }
  }
  return nullptr;
}

std::uint32_t DungeonCodexTracker::totalRunsCompleted() const noexcept {
  std::uint32_t sum = 0u;
  for (const auto& r : records_) {
    sum += r.runs_completed;
  }
  return sum;
}

std::string DungeonCodexTracker::formatHudSummary(const std::string& dungeon_id) const {
  const DungeonCodexRecord* rec = findRecord(dungeon_id);
  if (rec == nullptr || rec->runs_completed == 0u) {
    return "CODEX: 0 CLEARS";
  }
  const int sec_total = static_cast<int>(std::lround(rec->best_clear_time_s));
  const int mm = sec_total / 60;
  const int ss = sec_total % 60;
  char buf[128];
  std::snprintf(buf, sizeof(buf), "CODEX: %u CLEAR%s | BEST %02d:%02d | %s | ART %zu",
                rec->runs_completed, (rec->runs_completed == 1u ? "" : "S"), mm, ss,
                dungeonDifficultyName(rec->highest_tier_cleared),
                rec->extracted_artifacts.size());
  return std::string(buf);
}

std::string DungeonCodexTracker::serializeToString() const {
  std::ostringstream oss;
  for (const auto& r : records_) {
    oss << r.dungeon_id << "|" << r.title << "|" << r.runs_completed << "|"
        << r.best_clear_time_s << "|" << static_cast<unsigned>(r.highest_tier_cleared) << "|"
        << r.total_enemies_killed << "|" << r.total_bosses_defeated << "|"
        << r.total_loot_opened << "|" << r.total_credits_earned << "|";
    for (std::size_t i = 0; i < r.extracted_artifacts.size(); ++i) {
      if (i > 0u) {
        oss << ",";
      }
      oss << r.extracted_artifacts[i];
    }
    oss << "\n";
  }
  return oss.str();
}

void DungeonCodexTracker::deserializeFromString(const std::string& data) {
  records_.clear();
  std::istringstream iss(data);
  std::string line;
  while (std::getline(iss, line)) {
    if (line.empty()) {
      continue;
    }
    std::vector<std::string> cols;
    std::size_t start = 0u;
    while (start <= line.size()) {
      const std::size_t bar = line.find('|', start);
      if (bar == std::string::npos) {
        cols.push_back(line.substr(start));
        break;
      }
      cols.push_back(line.substr(start, bar - start));
      start = bar + 1u;
    }
    if (cols.size() < 9u || cols[0].empty()) {
      continue;
    }
    DungeonCodexRecord rec{};
    rec.dungeon_id = cols[0];
    rec.title = cols[1];
    rec.runs_completed = static_cast<std::uint32_t>(std::strtoul(cols[2].c_str(), nullptr, 10));
    rec.best_clear_time_s = std::strtod(cols[3].c_str(), nullptr);
    const unsigned t_u = static_cast<unsigned>(std::strtoul(cols[4].c_str(), nullptr, 10));
    rec.highest_tier_cleared =
        (t_u >= 2u) ? DungeonDifficultyTier::AnomalySurge
                    : ((t_u == 1u) ? DungeonDifficultyTier::Hard : DungeonDifficultyTier::Normal);
    rec.total_enemies_killed = static_cast<std::uint32_t>(std::strtoul(cols[5].c_str(), nullptr, 10));
    rec.total_bosses_defeated = static_cast<std::uint32_t>(std::strtoul(cols[6].c_str(), nullptr, 10));
    rec.total_loot_opened = static_cast<std::uint32_t>(std::strtoul(cols[7].c_str(), nullptr, 10));
    rec.total_credits_earned = static_cast<std::uint32_t>(std::strtoul(cols[8].c_str(), nullptr, 10));
    if (cols.size() >= 10u && !cols[9].empty()) {
      std::size_t a_start = 0u;
      while (a_start <= cols[9].size()) {
        const std::size_t comma = cols[9].find(',', a_start);
        const std::string tok = (comma == std::string::npos)
                                    ? cols[9].substr(a_start)
                                    : cols[9].substr(a_start, comma - a_start);
        if (!tok.empty()) {
          rec.extracted_artifacts.push_back(tok);
        }
        if (comma == std::string::npos) {
          break;
        }
        a_start = comma + 1u;
      }
    }
    records_.push_back(std::move(rec));
  }
}

}  // namespace shooter::gameplay
