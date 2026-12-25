// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "gameplay/vertical_and_breach.hpp"
#include "render/biome_world_builder.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

using namespace shooter;
using namespace shooter::gameplay;

namespace {

#if SH_HAS_PROGRESSIVE_ENGINE
std::size_t countLights(const fs::Object3D& obj) {
  std::size_t n = (obj.type == fs::ObjectType::Light) ? 1u : 0u;
  for (const auto& c : obj.children) {
    if (c) {
      n += countLights(*c);
    }
  }
  return n;
}
#endif

void testBiomeSamplingSeasonsAndModifiers() {
  BiomeWorldSystem biomes;
  biomes.initDefaultWorldLayout();

  // Village Safe Hub (South)
  const BiomeSample village = biomes.sampleAt(biomes.villageSpawnPos());
  assert(village.dominant == BiomeKind::Natural);
  assert(village.natural_terrain == NaturalTerrainKind::VillageHub);
  assert(village.in_village_safe_zone);
  assert(!village.in_rift_chasm);

  // 5 Anomalous tech/origin biomes
  assert(biomes.sampleAt({-68.0, 0.0, -52.0}).dominant == BiomeKind::Electric);
  assert(biomes.sampleAt({74.0, 0.0, 6.0}).dominant == BiomeKind::Metallic);
  assert(biomes.sampleAt({0.0, 0.0, -82.0}).dominant == BiomeKind::Stone);
  assert(biomes.sampleAt({-76.0, 0.0, 12.0}).dominant == BiomeKind::Arcane);
  assert(biomes.sampleAt({62.0, 0.0, 58.0}).dominant == BiomeKind::Acid);

  // Deep Rift Chasm (Y = -14m raid abyss)
  const BiomeSample abyss = biomes.sampleAt(biomes.riftFloorCenter());
  assert(abyss.dominant == BiomeKind::RiftChasm);
  assert(abyss.in_rift_chasm);
  assert(abyss.recommended_squad >= 6u);
  assert(abyss.mods.gravity_scale < 0.85);

  // Campus Arcane low gravity + haste risk/reward
  const BiomeSample campus = biomes.sampleAt({-76.0, 0.0, 12.0});
  assert(campus.mods.gravity_scale < 0.70);
  assert(campus.mods.reload_speed_scale > 1.10);
  assert(campus.mods.sprint_speed_scale > 1.05);

  // Quarry basalt ricochet & Foundry steel AP + loud footsteps
  assert(biomes.sampleAt({0.0, 0.0, -82.0}).mods.ricochet_chance_bonus > 0.20);
  const BiomeSample foundry = biomes.sampleAt({74.0, 0.0, 6.0});
  assert(foundry.mods.ap_penetration_bonus > 0.18);
  assert(foundry.mods.footstep_noise_scale > 1.25);

  // Seasons: Summer woods stealth vs Winter snow cover & anomalous snow melt
  biomes.setSeason(SeasonKind::Summer);
  const BiomeSample summer_woods = biomes.sampleAt({-48.0, 0.0, 58.0});
  assert(summer_woods.dominant == BiomeKind::Natural);
  assert(summer_woods.snow_cover < 0.05);
  assert(summer_woods.mods.stealth_visibility_scale < 0.85);

  biomes.setSeason(SeasonKind::Winter);
  const BiomeSample winter_woods = biomes.sampleAt({-48.0, 0.0, 58.0});
  const BiomeSample winter_acid = biomes.sampleAt({62.0, 0.0, 58.0});
  const BiomeSample winter_abyss = biomes.sampleAt(biomes.riftFloorCenter());
  assert(winter_woods.snow_cover > 0.60);
  assert(winter_woods.mods.thermal_contrast_bonus > 0.20);
  assert(winter_acid.snow_cover < 0.15);   // melts in Acid Basin
  assert(winter_abyss.snow_cover < 0.05);  // melts in Deep Rift Chasm

  // Season wrap-around
  biomes.cycleSeason();
  assert(biomes.season() == SeasonKind::Spring);

  std::printf("[PASS] Test 1: 7 biomes, 4 natural terrains, 4 seasons, and modifiers verified\n");
}

void testInteractiveBiomePropsAndRiftRaid() {
  BiomeWorldSystem biomes;
  biomes.initDefaultWorldLayout();
  MobsAndLairsSystem mobs;
  InteractiveWorldSystem iworld;
  biomes.populateMobsAndHazards(mobs, iworld);

  // 5 surface biome lairs + 3 deep Rift raid boss lairs = 8 lairs
  assert(mobs.lairs().size() >= 8u);
  assert(biomes.riftBossLairs().size() == 3u);
  assert(!iworld.hazards().empty());

  // Shoot an EMP transformer until overload -> triggers 15m shock blast
  assert(!biomes.empTransformers().empty());
  const Vec3 tr_pos = biomes.empTransformers()[0].position;
  const Vec3 ray_origin = tr_pos + Vec3{0.0, 1.15, 6.0};
  const Vec3 ray_dir{0.0, 0.0, -1.0};
  const BiomeShotResult emp_hit = biomes.applyBulletRay(ray_origin, ray_dir, 15.0, 60.0, &mobs);
  assert(emp_hit.hit);
  assert(emp_hit.emp_triggered);
  assert(biomes.empTransformers()[0].overloaded);

  // Shoot a SporePod in Acid Basin until rupture
  assert(!biomes.sporePods().empty());
  const Vec3 pod_pos = biomes.sporePods()[0].position;
  const BiomeShotResult spore_hit =
      biomes.applyBulletRay(pod_pos + Vec3{0.0, 0.95, 5.0}, {0.0, 0.0, -1.0}, 15.0, 40.0, &mobs);
  assert(spore_hit.hit);
  assert(spore_hit.spore_burst);
  assert(biomes.sporePods()[0].burst);

  // Step onto Rift Extraction Lift portal at (0, -14, 26) -> teleports to surface rim
  const BiomeTickOutput lift =
      biomes.step(0.05, {0.0, -14.0, 26.0}, true, true, &mobs);
  assert(lift.teleported_player);
  assert(lift.teleport_destination.y >= 0.0);

  // Advance enough time to verify ambient arcs and seismic waves fire cleanly
  bool saw_arcs = false;
  bool saw_seismic = false;
  for (int i = 0; i < 60; ++i) {
    const BiomeTickOutput tick = biomes.step(0.1, {0.0, -14.0, 0.0}, true, false, &mobs);
    if (!tick.ambient_arcs.empty()) {
      saw_arcs = true;
    }
    if (!tick.seismic_wave_origins.empty()) {
      saw_seismic = true;
    }
  }
  assert(saw_arcs);
  assert(saw_seismic);

  // Destroy a Rift Boss Lair and verify raid clear tracking
  const Vec3 north_boss = biomes.riftBossLairs()[0].position;
  mobs.applyExplosion(north_boss, 8.0, 5000.0, nullptr);
  const BiomeTickOutput post_raid = biomes.step(0.05, north_boss, true, false, &mobs);
  assert(biomes.riftBossLairs()[0].cleared);
  assert(!post_raid.log_messages.empty());

  std::printf("[PASS] Test 2: EMP transformers, spore pods, portals, and Deep Rift raid lairs verified\n");
}

void testOpenWorldBvhRiftCutoutAndSceneSync() {
  spatial::Bvh3D bvh;
  BiomeWorldSystem biomes;
  VerticalTraversalSystem vertical;

#if SH_HAS_PROGRESSIVE_ENGINE
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildBiomeWorldArena(bvh, &pe_scene, &biomes, &vertical);
#else
  const ArenaGeometrySpec spec = buildBiomeWorldArena(bvh, nullptr, &biomes, &vertical);
#endif

  assert(spec.bvh_triangle_count > 500u);
  assert(spec.arena_half_extent_m >= 100.0);
  assert(vertical.ladders().size() >= 4u);
  assert(vertical.ziplines().size() >= 3u);

  // Village spawn has solid surface ground at Y ~ 0.0
  RayQuery vq{};
  vq.origin = {0.0, 4.0, 92.0};
  vq.dir = {0.0, -1.0, 0.0};
  vq.t_max = 10.0;
  const RayHit village_hit = bvh.raycast(vq);
  assert(village_hit.hit);
  assert(std::abs(village_hit.point.y) < 0.25);

  // Center of Rift Chasm is PHYSICALLY OPEN downward: ray from Y = +4 drops to abyss floor Y ~ -14!
  RayQuery aq{};
  aq.origin = {6.0, 4.0, 6.0};
  aq.dir = {0.0, -1.0, 0.0};
  aq.t_max = 25.0;
  const RayHit abyss_hit = bvh.raycast(aq);
  assert(abyss_hit.hit);
  assert(abyss_hit.point.y < -12.5 && abyss_hit.point.y > -15.5);

#if SH_HAS_PROGRESSIVE_ENGINE
  assert(pe_scene.scene != nullptr);
  assert(pe_scene.dynamic_group != nullptr);
  const std::size_t lights_before = countLights(*pe_scene.scene);

  MobsAndLairsSystem mobs;
  InteractiveWorldSystem iworld;
  biomes.populateMobsAndHazards(mobs, iworld);
  pe_scene.initBiomeAtmosphere(biomes);
  assert(countLights(*pe_scene.scene) == lights_before);

  // Exercise all 4 seasons + surface and deep chasm positions with zero added lights.
  const SeasonKind seasons[4] = {
      SeasonKind::Spring, SeasonKind::Summer, SeasonKind::Autumn, SeasonKind::Winter};
  for (int i = 0; i < 4; ++i) {
    biomes.setSeason(seasons[i]);
    const Vec3 probe = (i % 2 == 0) ? Vec3{-68.0, 1.6, -52.0} : Vec3{0.0, -12.4, 0.0};
    const BiomeTickOutput tick = biomes.step(0.1, probe, true, false, &mobs);
    pe_scene.syncBiomesAndSeason(biomes, tick, probe, 1.0 + i * 0.5, 0.05, nullptr);
  }
  assert(countLights(*pe_scene.scene) == lights_before);
  assert(pe_scene.biome_visuals.transformer_groups.size() == biomes.empTransformers().size());
  assert(pe_scene.biome_visuals.portal_groups.size() == biomes.arcanePortals().size());
  assert(pe_scene.biome_visuals.spore_pod_groups.size() == biomes.sporePods().size());
#endif

  std::printf("[PASS] Test 3: Open-world 240m BVH, physical Y=-14m Rift cutout, and 0-light scene sync verified\n");
}

}  // namespace

int main() {
  testBiomeSamplingSeasonsAndModifiers();
  testInteractiveBiomePropsAndRiftRaid();
  testOpenWorldBvhRiftCutoutAndSceneSync();
  std::printf("[PASS] step17_biomes_world_test completed\n");
  return 0;
}
