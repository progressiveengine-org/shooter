// SPDX-License-Identifier: AGPL-3.0-only
#include <cmath>
#include <cstdio>
#include <string>

#include "gameplay/cryo_vault_dungeon.hpp"
#include "gameplay/dungeon_system.hpp"
#include "render/dungeon_3d_renderer.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

namespace {

int g_failures = 0;

void expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "[FAIL] %s\n", msg);
    ++g_failures;
  }
}

void stepSeveral(shooter::gameplay::DungeonSystem& sys,
                 const shooter::Vec3& pos,
                 int steps,
                 bool gas_mask = false,
                 bool interact_first = false,
                 shooter::gameplay::DungeonTickOutput* last_out = nullptr) {
  for (int i = 0; i < steps; ++i) {
    shooter::gameplay::DungeonTickInput in{};
    in.player_pos = pos;
    in.gas_mask_equipped = gas_mask;
    in.gas_mask_filter_ratio = gas_mask ? 1.0 : 0.0;
    in.interact_pressed = (interact_first && i == 0);
    in.dt_s = 0.20;
    auto out = sys.step(in);
    if (last_out != nullptr) {
      *last_out = out;
    }
  }
}

void killAllAliveEnemies(shooter::gameplay::DungeonSystem& sys) {
  for (int guard = 0; guard < 120; ++guard) {
    shooter::Vec3 target{};
    bool is_boss = false;
    bool found = false;
    for (const auto& e : sys.activeEnemies()) {
      if (e.alive) {
        target = e.position;
        is_boss = e.is_boss;
        found = true;
        break;
      }
    }
    if (!found) {
      break;
    }
    const shooter::Vec3 origin{target.x, target.y + (is_boss ? 1.65 : 1.05), target.z + 4.0};
    (void)sys.fireShot(origin, {0.0, 0.0, -1.0}, 30.0, 320.0f, true);
  }
}

void testFullThreeFloorCryoVaultProgression() {
  shooter::gameplay::DungeonSystem sys;
  sys.loadDungeon(shooter::gameplay::makeCryoVaultDungeon(),
                  shooter::gameplay::DungeonDifficultyTier::Normal, 1u);
  sys.setResources(60u, 30u);

  expect(sys.isActive(), "Cryo Vault dungeon activates cleanly");
  expect(sys.definition().dungeon_id == "underground_cryo_vault", "Cryo Vault dungeon_id matches");
  expect(sys.definition().floors.size() == 3u, "Cryo Vault has 3 playable floors");
  expect(sys.currentFloorNumber() == 1u, "Starts on Floor 1 Industrial Sub-Station");

  // --- FLOOR 1: Industrial Sub-Station (ElectricArc + GroundingPylon + Bots + Switches + Lift) ---
  {
    const auto* fl1 = sys.currentFloor();
    expect(fl1 != nullptr && fl1->primary_theme == shooter::gameplay::DungeonRoomTheme::IndustrialSubstation,
           "Floor 1 uses IndustrialSubstation theme");
    expect(!sys.activeEnemies().empty(), "Floor 1 spawns initial CorruptedFactoryBot + VoltPack wave");

    shooter::gameplay::DungeonTickOutput raw_arc{};
    stepSeveral(sys, {0.0, 0.0, -4.5}, 5, false, false, &raw_arc);
    expect(raw_arc.electric_damage > 0.0, "Floor 1 busbar ElectricArc deals damage without pylon");

    std::string reason;
    const std::uint32_t pylon_id = sys.tryPlaceAt(
        shooter::gameplay::BuildableKind::GroundingPylon, {2.5, 0.0, -4.5}, 0.0, &reason);
    expect(pylon_id > 0u, "GroundingPylon places cleanly beside busbar conduit");

    shooter::gameplay::DungeonTickOutput grounded_arc{};
    stepSeveral(sys, {0.0, 0.0, -4.5}, 5, false, false, &grounded_arc);
    expect(grounded_arc.shielded_by_pylon && grounded_arc.electric_damage < raw_arc.electric_damage * 0.25,
           "GroundingPylon measurably suppresses Floor 1 busbar ElectricArc damage");

    killAllAliveEnemies(sys);
    stepSeveral(sys, {-6.5, 0.0, 4.8}, 1, false, true);   // Loot Substation Engineer Crate
    stepSeveral(sys, {-6.8, 0.0, -14.5}, 1, false, true);  // Busbar bulkhead breaker
    stepSeveral(sys, {6.2, 0.0, -24.0}, 1, false, true);   // Tunnel lift power interlock

    shooter::gameplay::DungeonTickOutput lift1{};
    stepSeveral(sys, {0.0, 0.0, -28.0}, 1, false, true, &lift1);
    expect(lift1.floor_changed && sys.currentFloorNumber() == 2u,
           "Floor 1 service lift transitions cleanly to Floor 2 Flooded Pipe Maze");
  }

  // --- FLOOR 2: Flooded Pipe Maze (AcidVat + TimberBridge + Safe Alcove + Valve Switches + Lift) ---
  {
    const auto* fl2 = sys.currentFloor();
    expect(fl2 != nullptr && fl2->primary_theme == shooter::gameplay::DungeonRoomTheme::PipeMaze,
           "Floor 2 uses PipeMaze theme");

    shooter::gameplay::DungeonTickOutput raw_acid{};
    stepSeveral(sys, {0.0, -20.0, 2.5}, 3, false, false, &raw_acid);
    expect(raw_acid.acid_damage > 0.0, "Floor 2 flooded coolant trench deals AcidVat damage");

    std::string reason;
    const std::uint32_t br_id = sys.tryPlaceAt(
        shooter::gameplay::BuildableKind::TimberBridge, {0.0, -20.0, 2.5}, 0.0, &reason);
    expect(br_id > 0u, "TimberBridge spans Floor 2 flooded coolant trench");

    shooter::gameplay::DungeonTickOutput bridged_acid{};
    stepSeveral(sys, {0.0, -20.0, 2.5}, 3, true, false, &bridged_acid);
    expect(bridged_acid.supported_by_bridge && bridged_acid.acid_damage == 0.0,
           "TimberBridge prevents Floor 2 AcidVat damage");

    // Visit West Squad Safe Alcove checkpoint & supply stash.
    shooter::gameplay::DungeonTickOutput safe_tick{};
    stepSeveral(sys, {-16.0, -20.0, -4.0}, 3, false, false, &safe_tick);
    expect(safe_tick.heal_amount > 0.0 && safe_tick.warmed_by_stove,
           "Pipe Maze Safe Alcove checkpoint heals and warms squad");
    stepSeveral(sys, {-17.6, -20.0, -6.2}, 1, false, true);

    killAllAliveEnemies(sys);
    stepSeveral(sys, {7.8, -20.0, -3.5}, 1, false, true);   // East coolant valve override
    stepSeveral(sys, {-6.4, -20.0, -23.0}, 1, false, true);  // Cryo lift interlock

    shooter::gameplay::DungeonTickOutput lift2{};
    stepSeveral(sys, {0.0, -20.0, -28.0}, 1, false, true, &lift2);
    expect(lift2.floor_changed && sys.currentFloorNumber() == 3u,
           "Floor 2 cryo lift transitions cleanly to Floor 3 Frozen Cryo Vault");
  }

  // --- FLOOR 3: Frozen Cryo Vault (-75 C, ThinIce, Yeti/Bots, Airlock Puzzle, Rare Artifact Vault) ---
  {
    const auto* fl3 = sys.currentFloor();
    expect(fl3 != nullptr && fl3->primary_theme == shooter::gameplay::DungeonRoomTheme::CryoVault,
           "Floor 3 uses CryoVault theme");

    // Verify -75 C Cryo Pocket + BarrelStove warming.
    shooter::gameplay::DungeonTickOutput cold_tick{};
    stepSeveral(sys, {0.0, -42.0, -1.0}, 4, false, false, &cold_tick);
    expect(cold_tick.local_temp_c <= -70.0 && cold_tick.cryo_damage > 0.0,
           "Floor 3 Frozen Cryo Vault enforces -75 C hypothermia damage");

    std::string reason;
    const std::uint32_t stove_id = sys.tryPlaceAt(
        shooter::gameplay::BuildableKind::BarrelStove, {2.0, -42.0, -1.0}, 0.0, &reason);
    expect(stove_id > 0u, "BarrelStove places inside Frozen Cryo Vault");
    shooter::gameplay::DungeonTickOutput warm_tick{};
    stepSeveral(sys, {0.0, -42.0, -1.0}, 3, false, false, &warm_tick);
    expect(warm_tick.warmed_by_stove && warm_tick.cryo_damage == 0.0 && warm_tick.local_temp_c >= 12.0,
           "BarrelStove warms squad inside -75 C Cryo Vault");

    // Verify ThinIce cracks without TimberBridge and is safe over TimberBridge.
    shooter::gameplay::DungeonTickOutput ice_tick{};
    stepSeveral(sys, {0.0, -42.0, 5.2}, 14, false, false, &ice_tick);
    expect(ice_tick.thin_ice_damage > 0.0, "Floor 3 ThinIce cracks and deals cold water damage");
    const std::uint32_t ice_br = sys.tryPlaceAt(
        shooter::gameplay::BuildableKind::TimberBridge, {0.0, -42.0, 5.2}, 0.0, &reason);
    expect(ice_br > 0u, "TimberBridge spans cracked Floor 3 ThinIce trench");
    shooter::gameplay::DungeonTickOutput ice_safe{};
    stepSeveral(sys, {0.0, -42.0, 5.2}, 3, false, false, &ice_safe);
    expect(ice_safe.supported_by_bridge && ice_safe.thin_ice_damage == 0.0,
           "TimberBridge protects operator over cracked ThinIce");

    // Verify CRYO WARDEN YETI mini-boss + PolarBear + CorruptedFactoryBot wave & defeat.
    bool saw_yeti_boss = false;
    bool saw_bot = false;
    for (const auto& e : sys.activeEnemies()) {
      if (e.is_boss && e.hero_kind == shooter::render::HeroEntityKind::Yeti) {
        saw_yeti_boss = true;
      }
      if (e.is_hero_entity && e.hero_kind == shooter::render::HeroEntityKind::CorruptedFactoryBot) {
        saw_bot = true;
      }
    }
    expect(saw_yeti_boss, "Floor 3 spawns CRYO WARDEN YETI boss");
    expect(saw_bot, "Floor 3 spawns CorruptedFactoryBot guardian");

    killAllAliveEnemies(sys);
    expect(sys.isFloorBossDefeated(), "CRYO WARDEN YETI boss defeated cleanly");
    expect(sys.bossesDefeatedCount() >= 1u, "Boss defeat counter increments");

    // Activate Cryo Seal Override switch & hold Vault Airlock breach (triggers ambush wave!).
    stepSeveral(sys, {-10.2, -42.0, -9.5}, 1, false, true);
    const std::size_t before_breach = sys.activeEnemies().size();
    stepSeveral(sys, {0.0, -42.0, -12.5}, 30, false, false);  // 6.0 s > 5.0 s hold breach
    expect(sys.activeEnemies().size() > before_breach,
           "Hold-the-line Vault Airlock breach spawns Yeti + Security Bot counterattack");
    expect(!fl3->airlocks.empty() && fl3->airlocks.front().is_open,
           "Rare Artifact Vault Airlock breaches open after hold timer");
    killAllAliveEnemies(sys);

    // Loot the Rare Artifact Vault (SUBZERO MAGNETIC CORE).
    stepSeveral(sys, {0.0, -42.0, -21.0}, 1, false, true);
    bool got_artifact = false;
    for (const auto& bp : sys.collectedBlueprints()) {
      if (bp == "SUBZERO MAGNETIC CORE") {
        got_artifact = true;
      }
    }
    expect(got_artifact, "Rare Artifact Vault awards SUBZERO MAGNETIC CORE");

    // Extract via Surface Extraction Lift!
    shooter::gameplay::DungeonTickOutput ext_out{};
    stepSeveral(sys, {0.0, -42.0, -28.0}, 1, false, true, &ext_out);
    expect(ext_out.extracted_success && sys.runCompleted(),
           "Surface Extraction Lift completes 3-floor Cryo Vault run");
  }
}

void testDifficultyMutatorsAndCodexStats() {
  using shooter::gameplay::DungeonCodexTracker;
  using shooter::gameplay::DungeonDifficultyTier;
  using shooter::gameplay::DungeonSystem;

  DungeonSystem norm_sys;
  DungeonSystem hard_sys;
  DungeonSystem surge_sys;
  norm_sys.loadDungeon(shooter::gameplay::makeCryoVaultDungeon(), DungeonDifficultyTier::Normal, 1u);
  hard_sys.loadDungeon(shooter::gameplay::makeCryoVaultDungeon(), DungeonDifficultyTier::Hard, 1u);
  surge_sys.loadDungeon(shooter::gameplay::makeCryoVaultDungeon(), DungeonDifficultyTier::AnomalySurge, 1u);

  // 1) Mutator masks & pack count scaling (Normal < Hard < AnomalySurge).
  expect(norm_sys.activeMutators() == shooter::gameplay::kMutatorNone, "Normal tier has 0 mutators");
  expect(hard_sys.activeMutators() != shooter::gameplay::kMutatorNone, "Hard tier enables mutators");
  expect((surge_sys.activeMutators() & shooter::gameplay::kMutatorDeepFreeze) != 0u,
         "Anomaly Surge enables DeepFreeze mutator");
  expect(norm_sys.activeEnemies().size() < hard_sys.activeEnemies().size(),
         "Hard tier scales encounter pack count above Normal");
  expect(hard_sys.activeEnemies().size() < surge_sys.activeEnemies().size(),
         "Anomaly Surge scales encounter pack count above Hard");
  expect(norm_sys.activeEnemies().front().max_hp < hard_sys.activeEnemies().front().max_hp &&
             hard_sys.activeEnemies().front().max_hp < surge_sys.activeEnemies().front().max_hp,
         "Enemy max HP strictly scales Normal < Hard < Anomaly Surge");

  // 2) Hazard DPS & DeepFreeze temperature scaling (Normal < Hard < AnomalySurge).
  shooter::gameplay::DungeonTickOutput n_hz{}, h_hz{}, s_hz{};
  stepSeveral(norm_sys, {0.0, 0.0, -4.5}, 4, false, false, &n_hz);
  stepSeveral(hard_sys, {0.0, 0.0, -4.5}, 4, false, false, &h_hz);
  stepSeveral(surge_sys, {0.0, 0.0, -4.5}, 4, false, false, &s_hz);
  expect(n_hz.electric_damage < h_hz.electric_damage && h_hz.electric_damage < s_hz.electric_damage,
         "Hazard DPS strictly scales Normal < Hard < Anomaly Surge");
  expect(s_hz.local_temp_c < n_hz.local_temp_c - 8.0,
         "Anomaly Surge DeepFreeze mutator lowers ambient floor temperature by 10 C");

  // 3) Loot table scaling (credits & scrap/electronics parts).
  const std::uint32_t n_scrap0 = norm_sys.scrapParts();
  const std::uint32_t h_scrap0 = hard_sys.scrapParts();
  const std::uint32_t s_scrap0 = surge_sys.scrapParts();
  stepSeveral(norm_sys, {-6.5, 0.0, 4.8}, 1, false, true);
  stepSeveral(hard_sys, {-6.5, 0.0, 4.8}, 1, false, true);
  stepSeveral(surge_sys, {-6.5, 0.0, 4.8}, 1, false, true);
  expect(norm_sys.totalCreditsEarned() < hard_sys.totalCreditsEarned() &&
             hard_sys.totalCreditsEarned() < surge_sys.totalCreditsEarned(),
         "Loot credit payouts strictly scale Normal < Hard < Anomaly Surge");
  expect((norm_sys.scrapParts() - n_scrap0) < (hard_sys.scrapParts() - h_scrap0) &&
             (hard_sys.scrapParts() - h_scrap0) < (surge_sys.scrapParts() - s_scrap0),
         "High-Yield Loot mutator scales bonus scrap parts Normal < Hard < Anomaly Surge");

  // 4) Run Timer & Dungeon Codex Tracker across multiple runs.
  DungeonCodexTracker codex;

  // Complete a slower Normal run on Floor 3 (~12.0s elapsed).
  norm_sys.transitionToFloor(3u);
  stepSeveral(norm_sys, {0.0, -42.0, 17.5}, 60);  // +12.0 s run timer
  killAllAliveEnemies(norm_sys);
  stepSeveral(norm_sys, {0.0, -42.0, -21.0}, 1, false, true);  // Artifact vault
  stepSeveral(norm_sys, {0.0, -42.0, -28.0}, 1, false, true);  // Extraction
  expect(norm_sys.runCompleted(), "Normal codex run completes");
  codex.recordCompletedRun(norm_sys);

  // Complete a faster Anomaly Surge run (~4.0s elapsed).
  surge_sys.transitionToFloor(3u);
  stepSeveral(surge_sys, {0.0, -42.0, 17.5}, 20);  // +4.0 s run timer
  killAllAliveEnemies(surge_sys);
  stepSeveral(surge_sys, {0.0, -42.0, -21.0}, 1, false, true);  // Artifact vault
  stepSeveral(surge_sys, {0.0, -42.0, -28.0}, 1, false, true);  // Extraction
  expect(surge_sys.runCompleted(), "Anomaly Surge codex run completes");
  codex.recordCompletedRun(surge_sys);

  const auto* rec = codex.findRecord("underground_cryo_vault");
  expect(rec != nullptr, "Codex stores record for underground_cryo_vault");
  if (rec != nullptr) {
    expect(rec->runs_completed == 2u, "Codex counts 2 completed runs");
    expect(rec->best_clear_time_s > 0.0 && rec->best_clear_time_s < norm_sys.runElapsedSec(),
           "Codex keeps the faster Anomaly Surge clear time as best_clear_time_s");
    expect(rec->highest_tier_cleared == DungeonDifficultyTier::AnomalySurge,
           "Codex tracks highest cleared tier (AnomalySurge)");
    expect(rec->total_bosses_defeated >= 2u, "Codex accumulates bosses defeated across runs");
    expect(rec->total_credits_earned >= norm_sys.totalCreditsEarned() + surge_sys.totalCreditsEarned(),
           "Codex accumulates total credits earned across runs");
    expect(!rec->extracted_artifacts.empty(), "Codex records extracted rare artifacts");
  }
  const std::string hud_sum = codex.formatHudSummary("underground_cryo_vault");
  expect(hud_sum.find("CODEX: 2 CLEARS") != std::string::npos,
         "Codex formats concise HUD summary string");

  // 4b) Codex serialize/deserialize round-trip persistence.
  const std::string serialized_codex = codex.serializeToString();
  DungeonCodexTracker restored_codex;
  restored_codex.deserializeFromString(serialized_codex);
  const auto* r_rec = restored_codex.findRecord("underground_cryo_vault");
  expect(r_rec != nullptr && r_rec->runs_completed == 2u &&
             r_rec->highest_tier_cleared == DungeonDifficultyTier::AnomalySurge &&
             !r_rec->extracted_artifacts.empty(),
         "Codex serializes and deserializes clear counts, highest tier, and rare artifacts");

  // 5) Custom mutator bitmask override on Normal tier (DeepFreeze + HighYieldLoot only).
  DungeonSystem custom_sys;
  const std::uint32_t custom_mask =
      shooter::gameplay::kMutatorDeepFreeze | shooter::gameplay::kMutatorHighYieldLoot;
  custom_sys.loadDungeon(shooter::gameplay::makeCryoVaultDungeon(),
                         DungeonDifficultyTier::Normal, 1u, custom_mask, true);
  expect(custom_sys.activeMutators() == custom_mask, "Custom mutator bitmask override applies cleanly");
  expect(custom_sys.extraPackSpawnsPerWave() == 0u,
         "Custom mutator without ReinforcedPacks keeps baseline enemy pack count");
  expect(custom_sys.effectiveTemperatureC({0.0, 0.0, 14.5}) < 0.0,
         "Custom DeepFreeze mutator drops Floor 1 temperature below 0 C");
  expect(custom_sys.effectiveRewardScale() > 1.10,
         "Custom HighYieldLoot mutator boosts reward multiplier above 1.0");
}

void testCryoVaultAllThreeFloorsRenderZeroDynamicLights() {
  shooter::gameplay::DungeonSystem sys;
  sys.loadDungeon(shooter::gameplay::makeCryoVaultDungeon(),
                  shooter::gameplay::DungeonDifficultyTier::AnomalySurge, 1u);

  for (std::uint32_t floor_num = 1u; floor_num <= 3u; ++floor_num) {
    expect(sys.transitionToFloor(floor_num), "Cryo Vault floor transition succeeds for render audit");
    shooter::spatial::Bvh3D bvh;
#if SH_HAS_PROGRESSIVE_ENGINE
    shooter::ShooterPeScene pe_scene;
    const shooter::ArenaGeometrySpec spec =
        shooter::render::buildDungeonFloorArena(sys, bvh, &pe_scene);
    expect(spec.bvh_triangle_count >= 40u, "Cryo Vault floor generates walkable BVH geometry");
    pe_scene.dungeon_renderer.sync(sys, &pe_scene.dungeon_props, 1.25);
    const shooter::render::DungeonRenderStats st = pe_scene.dungeon_renderer.stats();
    expect(st.floor_number == floor_num, "Renderer reports active Cryo Vault floor number");
    expect(st.static_arch_mesh_count >= 25u,
           "Cryo Vault floor constructs detailed 3D architecture meshes");
    expect(st.cc0_prop_instance_count + st.deferred_prop_count >= 12u,
           "Cryo Vault floor places Poly Haven CC0 dungeon prop slots");
    expect(st.dynamic_light_count == 0u && pe_scene.dungeon_renderer.countLightsUnderRoot() == 0u,
           "Cryo Vault 3D renderer adds strictly ZERO dynamic fs::Light objects");
    if (floor_num == 3u) {
      // Regression check: real Poly Haven rusty_metal/concrete world textures must NEVER
      // overwrite cryo_* glacier steel materials on Floor 3 Frozen Cryo Vault!
      pe_scene.loadPolyHavenTexturesFromDir(std::string(SH_SOURCE_DIR) + "/assets/textures");
      int leaked_cryo_maps = 0;
      int seen_cryo_mats = 0;
      pe_scene.scene->traverse([&](fs::Object3D& obj) {
        if (!obj.isMesh()) {
          return;
        }
        auto* m = dynamic_cast<fs::Mesh*>(&obj);
        if (m && m->material && m->material->name.rfind("cryo_", 0) == 0) {
          ++seen_cryo_mats;
          if (m->material->map != nullptr) {
            ++leaked_cryo_maps;
          }
        }
      });
      expect(seen_cryo_mats >= 4 && leaked_cryo_maps == 0,
             "CryoVault cryo_* materials stay immune to rusty_metal/concrete world-texture overrides");
    }
#else
    const std::size_t tris = shooter::render::rebuildDungeonCollisionBvh(sys, bvh);
    expect(tris >= 40u, "Cryo Vault floor generates non-trivial walkable BVH geometry");
#endif
  }
}

}  // namespace

int main() {
  testFullThreeFloorCryoVaultProgression();
  testDifficultyMutatorsAndCodexStats();
  testCryoVaultAllThreeFloorsRenderZeroDynamicLights();

  if (g_failures == 0) {
    std::printf("[PASS] step21_dungeons_replayability_test: all assertions passed!\n");
    return 0;
  }
  std::fprintf(stderr, "[FAIL] step21_dungeons_replayability_test: %d failure(s)\n", g_failures);
  return 1;
}
