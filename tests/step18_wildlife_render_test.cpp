// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-18 wildlife / ground-sign / carcass scene regression coverage:
// - All 8 distinct species silhouettes built as articulated procedural rigs
//   (RoeDeer, WildRam, Capercaillie, FeralDog, Wolf, WildBoar, BrownBear,
//   ForestSpider) with the exact authored pivot names,
// - Capercaillie 3D flight: root.y tracks `animal.position.y + altitude_m`,
//   wings flap rapidly (`wing_flap_phase_rad`) and tuck on the ground,
// - BrownBear ThreatDisplay rear-up: `body->rotation.x == -0.95 * ratio`,
// - ForestSpider cold-blooded FLIR stays dim/blue while warm mammals go hot,
// - Wounded quarry drops vivid crimson blood trails through the pooled decals,
// - Every unharvested carcass gets a pulsing warm-amber beacon ring and rolls
//   onto its side (`root.rotation.z == 1.45`),
// - Pack-alpha FeralDog is scaled up with a visible darker mane crest,
// - Optical tag chevrons appear only while `spotted_s > 0`,
// - ZERO dynamic `fs::Light` objects added by `Wildlife3DRenderer`.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/wildlife_and_hunting.hpp"
#include "render/biome_world_builder.hpp"
#include "render/pe_shooter_scene.hpp"
#include "render/wildlife_3d_renderer.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;

#if SH_HAS_PROGRESSIVE_ENGINE

/// Every `fs::Light` in the graph, so the renderer can prove it added none.
std::vector<const fs::Object3D*> collectLights(const fs::Object3D& obj) {
  std::vector<const fs::Object3D*> out;
  if (obj.type == fs::ObjectType::Light) {
    out.push_back(&obj);
  }
  for (const auto& child : obj.children) {
    if (child) {
      const std::vector<const fs::Object3D*> nested = collectLights(*child);
      out.insert(out.end(), nested.begin(), nested.end());
    }
  }
  return out;
}

/// Recursively checks every transform in the subtree is finite.
bool finiteTransforms(const fs::Object3D& obj) {
  const double numbers[9] = {static_cast<double>(obj.position.x),
                             static_cast<double>(obj.position.y),
                             static_cast<double>(obj.position.z),
                             static_cast<double>(obj.rotation.x),
                             static_cast<double>(obj.rotation.y),
                             static_cast<double>(obj.rotation.z),
                             static_cast<double>(obj.scale.x),
                             static_cast<double>(obj.scale.y),
                             static_cast<double>(obj.scale.z)};
  for (double v : numbers) {
    if (!std::isfinite(v)) {
      return false;
    }
  }
  for (const auto& child : obj.children) {
    if (child && !finiteTransforms(*child)) {
      return false;
    }
  }
  return true;
}

/// Counts every drawable mesh below `obj`.
std::size_t countMeshes(const fs::Object3D& obj) {
  std::size_t count = obj.isMesh() ? 1u : 0u;
  for (const auto& child : obj.children) {
    if (child) {
      count += countMeshes(*child);
    }
  }
  return count;
}

/// Visits every mesh material in the subtree.
template <class Fn>
void forEachMaterial(const fs::Object3D& obj, Fn&& fn) {
  if (obj.isMesh()) {
    if (const auto* mesh = dynamic_cast<const fs::Mesh*>(&obj);
        mesh != nullptr && mesh->material) {
      fn(*mesh, *mesh->material);
    }
  }
  for (const auto& child : obj.children) {
    if (child) {
      forEachMaterial(*child, fn);
    }
  }
}

/// First descendant (or self) with `name`.
const fs::Object3D* findNamed(const fs::Object3D& root, const std::string& name) {
  if (root.name == name) {
    return &root;
  }
  for (const auto& child : root.children) {
    if (child) {
      if (const fs::Object3D* hit = findNamed(*child, name); hit != nullptr) {
        return hit;
      }
    }
  }
  return nullptr;
}

/**
 * Mean emissive red-minus-blue across the rig's body materials.  Used to tell a
 * FLIR orange heat signature (positive) from the dim slate-blue of a
 * cold-blooded animal (negative).  The optical tag chevron is skipped because it
 * is deliberately re-tinted every frame.
 */
double warmth(const fs::Object3D& root) {
  double sum = 0.0;
  std::size_t count = 0;
  forEachMaterial(root, [&sum, &count](const fs::Mesh&, const fs::Material& material) {
    if (material.name.rfind("wildlife_tag_", 0) == 0) {
      return;
    }
    sum += material.emissive.r - material.emissive.b;
    ++count;
  });
  return (count == 0u) ? 0.0 : sum / static_cast<double>(count);
}

/**
 * Builds the Step-18 fixture: the Step-17 open world (for a valid scene graph and
 * ground) plus one of every wildlife species, spread along a clean meadow strip.
 */
struct Step18Fixture {
  spatial::Bvh3D bvh;
  BiomeWorldSystem biomes;
  ShooterPeScene pe_scene;
  WildlifeAndHuntingSystem wildlife;
  render::Wildlife3DRenderer renderer;
  std::vector<std::uint32_t> animal_ids;
  double now_s = 0.0;

  void build() {
    const ArenaGeometrySpec spec = buildBiomeWorldArena(bvh, &pe_scene, &biomes, nullptr);
    assert(spec.bvh_triangle_count > 500u);
    assert(pe_scene.scene != nullptr);

    renderer.init(pe_scene.scene);
    assert(renderer.isInitialized());
    assert(pe_scene.scene->getObjectByName("step18_wildlife_root") != nullptr);

    wildlife.clear();
    // Park the Village Safe Zone far away so no animal is clamped out of frame.
    wildlife.setSafeZoneGuard(Vec3{-9000.0, 0.0, -9000.0}, 1.0);

    const WildlifeKind kinds[kWildlifeKindCount] = {
        WildlifeKind::RoeDeer,   WildlifeKind::WildRam, WildlifeKind::Capercaillie,
        WildlifeKind::FeralDog,  WildlifeKind::Wolf,    WildlifeKind::WildBoar,
        WildlifeKind::BrownBear, WildlifeKind::ForestSpider};
    for (std::size_t i = 0; i < kWildlifeKindCount; ++i) {
      const Vec3 pos{-14.0 + static_cast<double>(i) * 4.0, 0.0, 44.0};
      const std::uint32_t id = wildlife.spawnAnimal(
          kinds[i], pos, 0u, kinds[i] == WildlifeKind::FeralDog);
      assert(id != 0u);
      animal_ids.push_back(id);
    }
    assert(wildlife.animals().size() == kWildlifeKindCount);
  }

  /// Steps the gameplay brain and re-syncs the renderer for `steps` fixed ticks.
  void advance(std::size_t steps,
               bool thermal_active = false,
               SeasonKind season = SeasonKind::Spring,
               double noise = 0.0,
               Vec3 player = Vec3{0.0, 0.0, 90.0}) {
    const Vec3 forward{0.0, 0.0, -1.0};
    for (std::size_t i = 0; i < steps; ++i) {
      now_s += kFixedDt;
      wildlife.step(kFixedDt, player, forward, true, false, noise, season, nullptr);
      renderer.sync(wildlife, thermal_active, now_s, kFixedDt);
    }
  }

  /// One render sync with no gameplay tick, after out-of-band state changes.
  void syncOnce(bool thermal_active = false) {
    now_s += kFixedDt;
    renderer.sync(wildlife, thermal_active, now_s, kFixedDt);
  }

  /// Spawns an animal far from the main group so ray shots hit it deterministically.
  std::uint32_t spawnIsolated(WildlifeKind kind, const Vec3& pos, bool alpha = false) {
    const std::uint32_t id = wildlife.spawnAnimal(kind, pos, 0u, alpha);
    assert(id != 0u);
    syncOnce();
    return id;
  }

  [[nodiscard]] const WildlifeInstance* findAnimal(std::uint32_t animal_id) const {
    for (const WildlifeInstance& animal : wildlife.animals()) {
      if (animal.animal_id == animal_id) {
        return &animal;
      }
    }
    return nullptr;
  }

  [[nodiscard]] const fs::Object3D* rig(std::uint32_t animal_id) const {
    return renderer.animalRigNode(animal_id);
  }
};

/// Id of the first animal of one species inside the fixture list.
[[nodiscard]] std::uint32_t idOfKind(const Step18Fixture& fx, WildlifeKind kind) {
  for (std::uint32_t id : fx.animal_ids) {
    if (const WildlifeInstance* animal = fx.findAnimal(id);
        animal != nullptr && animal->kind == kind) {
      return id;
    }
  }
  return 0u;
}

/// Fires a shot straight into an animal's vital sphere from 9 m away.
[[nodiscard]] WildlifeShotResult shootVitals(WildlifeAndHuntingSystem& sys,
                                             const WildlifeInstance& animal,
                                             double damage,
                                             AmmoType ammo) {
  const Vec3 base = animal.position + Vec3{0.0, animal.altitude_m, 0.0};
  const Vec3 vital = base + animal.weakpoint_offset;
  const Vec3 from{vital.x, vital.y, vital.z - 9.0};
  const Vec3 delta = vital - from;
  const double len = length(delta);
  assert(len > 1e-6);
  return sys.applyBulletRay(from, delta * (1.0 / len), len + 6.0, damage, ammo);
}

// ---------------------------------------------------------------------------
// Test 1: all eight species are distinct, articulated, correctly named rigs.
// ---------------------------------------------------------------------------
void testAllEightSpeciesRigs() {
  Step18Fixture fx;
  fx.build();
  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  fx.advance(2);

  assert(fx.renderer.activeAnimalRigCount() == 8u);
  assert(fx.renderer.activeAnimalRigCount() == kWildlifeKindCount);

  const std::shared_ptr<fs::Group> root = fx.renderer.root();
  assert(root != nullptr);
  assert(root->name == "step18_wildlife_root");

  const char* expected_tags[kWildlifeKindCount] = {"roe_deer",  "wild_ram", "capercaillie",
                                                   "feral_dog", "wolf",     "wild_boar",
                                                   "brown_bear", "forest_spider"};
  for (std::size_t i = 0; i < kWildlifeKindCount; ++i) {
    const std::uint32_t id = fx.animal_ids[i];
    const fs::Object3D* rig = fx.rig(id);
    assert(rig != nullptr);
    assert(rig->name ==
           std::string("wildlife_rig_") + expected_tags[i] + "_" + std::to_string(id));
    assert(finiteTransforms(*rig));

    // Every rig has a body pivot plus a rich, unmistakable mesh silhouette.
    const fs::Object3D* body = findNamed(*rig, "wildlife_body");
    assert(body != nullptr);
    assert(!body->children.empty());
    assert(countMeshes(*rig) >= 10u);
  }

  // Quadrupeds expose the four articulated leg pivots.
  for (WildlifeKind kind : {WildlifeKind::RoeDeer, WildlifeKind::WildRam,
                            WildlifeKind::FeralDog, WildlifeKind::Wolf,
                            WildlifeKind::WildBoar, WildlifeKind::BrownBear}) {
    const fs::Object3D* rig = fx.rig(idOfKind(fx, kind));
    assert(rig != nullptr);
    for (const char* leg : {"leg_fl", "leg_fr", "leg_rl", "leg_rr"}) {
      const fs::Object3D* pivot = findNamed(*rig, leg);
      assert(pivot != nullptr);
      assert(!pivot->children.empty());
    }
  }

  // The game bird carries both wings; the spider carries all eight legs.
  {
    const fs::Object3D* bird = fx.rig(idOfKind(fx, WildlifeKind::Capercaillie));
    assert(bird != nullptr);
    assert(findNamed(*bird, "wing_l") != nullptr);
    assert(findNamed(*bird, "wing_r") != nullptr);
    assert(findNamed(*bird, "wildlife_tail") != nullptr);

    const fs::Object3D* spider = fx.rig(idOfKind(fx, WildlifeKind::ForestSpider));
    assert(spider != nullptr);
    std::size_t spider_legs = 0;
    for (int side = 0; side < 2; ++side) {
      for (int i = 0; i < 4; ++i) {
        const std::string name =
            std::string("spider_leg_") + ((side == 0) ? "l" : "r") + std::to_string(i);
        if (findNamed(*spider, name) != nullptr) {
          ++spider_legs;
        }
      }
    }
    assert(spider_legs == 8u);
  }

  // CRITICAL: the wildlife renderer must introduce zero dynamic lights.
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());
  std::printf("[PASS] Test 1: 8 distinct articulated species rigs rendered, zero fs::Light\n");
}

// ---------------------------------------------------------------------------
// Test 2: capercaillie flight altitude, flapping wings and ground tuck.
// ---------------------------------------------------------------------------
void testCapercaillieFlightAndGroundTuck() {
  Step18Fixture fx;
  fx.build();
  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  const std::uint32_t bird_id = idOfKind(fx, WildlifeKind::Capercaillie);
  assert(bird_id != 0u);

  fx.advance(2);

  // On the ground both wings are tucked: a strong yaw fold and no altitude.
  const fs::Object3D* bird = fx.rig(bird_id);
  assert(bird != nullptr);
  const fs::Object3D* wing_l = findNamed(*bird, "wing_l");
  assert(wing_l != nullptr);
  assert(std::abs(static_cast<double>(wing_l->rotation.y)) > 1.0);
  const WildlifeInstance* grounded = fx.findAnimal(bird_id);
  assert(grounded != nullptr);
  assert(grounded->state != WildlifeState::Flight);
  assert(grounded->altitude_m < 0.05);

  // A gunshot inside the spook radius flushes the bird into 3D flight.
  fx.wildlife.notifyGunshot(Vec3{-12.0, 0.0, 44.0}, false, false);
  fx.advance(90);

  const WildlifeInstance* flying = fx.findAnimal(bird_id);
  assert(flying != nullptr);
  assert(flying->state == WildlifeState::Flight);
  assert(flying->altitude_m > 1.0);
  assert(flying->wing_flap_phase_rad > 0.0);

  // The rig root sits at `position.y + altitude_m` and pitches into the climb.
  bird = fx.rig(bird_id);
  assert(bird != nullptr);
  const double expected_y = flying->position.y + flying->altitude_m;
  assert(std::abs(static_cast<double>(bird->position.y) - expected_y) < 1e-6);
  // While airborne the root pitches into the velocity vector, nose-up on climb.
  const double pitch = static_cast<double>(bird->rotation.x);
  assert(pitch >= -0.17 && pitch <= 0.25);
  assert(finiteTransforms(*bird));

  // Wings beat rapidly: the flap phase drives a large roll swing while airborne.
  double min_roll = 1e9;
  double max_roll = -1e9;
  for (int i = 0; i < 30; ++i) {
    fx.advance(1);
    const fs::Object3D* flap_l = findNamed(*fx.rig(bird_id), "wing_l");
    assert(flap_l != nullptr);
    const double roll = static_cast<double>(flap_l->rotation.z);
    min_roll = std::min(min_roll, roll);
    max_roll = std::max(max_roll, roll);
  }
  assert(max_roll - min_roll > 0.6);
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());

  std::printf("[PASS] Test 2: capercaillie flight at %.2f m, wing roll %.2f..%.2f rad\n",
              expected_y, min_roll, max_roll);
}

// ---------------------------------------------------------------------------
// Test 3: brown bear rear-up during ThreatDisplay.
// ---------------------------------------------------------------------------
void testBrownBearRearUpThreatDisplay() {
  Step18Fixture fx;
  fx.build();
  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  const std::uint32_t bear_id = idOfKind(fx, WildlifeKind::BrownBear);
  assert(bear_id != 0u);
  const WildlifeInstance* bear = fx.findAnimal(bear_id);
  assert(bear != nullptr);
  const Vec3 bear_pos = bear->position;

  // Stand 12 m in front of the bear: inside the 15 m threat radius, outside the
  // 9 m maul radius, so the apex commits to its rear-up display.
  const Vec3 hunter{bear_pos.x, 0.0, bear_pos.z - 12.0};
  fx.advance(40, false, SeasonKind::Spring, 0.0, hunter);

  bear = fx.findAnimal(bear_id);
  assert(bear != nullptr);
  assert(bear->alive);
  assert(bear->state == WildlifeState::ThreatDisplay);
  assert(bear->rear_up_ratio > 0.5);

  const fs::Object3D* rig = fx.rig(bear_id);
  assert(rig != nullptr);
  const fs::Object3D* body = findNamed(*rig, "wildlife_body");
  assert(body != nullptr);
  // The authored rear-up is an exact blend: -0.95 rad at ratio 1.
  const double expected = -0.95 * bear->rear_up_ratio;
  assert(std::abs(static_cast<double>(body->rotation.x) - expected) < 1e-6);
  assert(static_cast<double>(body->rotation.x) < -0.4);
  // The silhouette also lifts off the floor while it stands up.
  assert(static_cast<double>(rig->position.y) > 0.05);
  // The forepaws leave the ground and paw the air.
  const fs::Object3D* paw = findNamed(*rig, "leg_fl");
  assert(paw != nullptr);
  assert(static_cast<double>(paw->position.y) > 0.7);
  assert(finiteTransforms(*rig));
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());

  std::printf("[PASS] Test 3: bear reared to body pitch %.2f rad (ratio %.2f), paws at %.2f m\n",
              static_cast<double>(body->rotation.x), bear->rear_up_ratio,
              static_cast<double>(paw->position.y));
}

// ---------------------------------------------------------------------------
// Test 4: FLIR separates warm mammals from the cold-blooded spider.
// ---------------------------------------------------------------------------
void testThermalFlirWarmVsColdBlooded() {
  Step18Fixture fx;
  fx.build();
  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  const std::uint32_t deer_id = idOfKind(fx, WildlifeKind::RoeDeer);
  const std::uint32_t wolf_id = idOfKind(fx, WildlifeKind::Wolf);
  const std::uint32_t spider_id = idOfKind(fx, WildlifeKind::ForestSpider);
  assert(deer_id != 0u && wolf_id != 0u && spider_id != 0u);

  // Cold pass: FLIR off, so no rig carries a baked heat emissive.
  fx.advance(2);
  const double deer_cold = warmth(*fx.rig(deer_id));
  const double spider_cold = warmth(*fx.rig(spider_id));
  assert(std::abs(deer_cold) < 0.15);
  assert(std::abs(spider_cold) < 0.15);

  const WildlifeInstance* spider = fx.findAnimal(spider_id);
  assert(spider != nullptr);
  assert(spider->thermal_signature < 0.35);
  const WildlifeInstance* deer = fx.findAnimal(deer_id);
  assert(deer != nullptr);
  assert(deer->thermal_signature >= 0.5);

  // Thermal pass: warm mammals glow hot, the cold-blooded spider stays cool.
  fx.advance(1, true);
  const double deer_hot = warmth(*fx.rig(deer_id));
  const double wolf_hot = warmth(*fx.rig(wolf_id));
  const double spider_hot = warmth(*fx.rig(spider_id));

  assert(deer_hot > deer_cold + 0.20);
  assert(wolf_hot > deer_cold + 0.20);
  // The spider reads dim and blue-shifted: FLIR must not hand its ambush away.
  assert(spider_hot < 0.0);
  assert(spider_hot <= spider_cold + 0.05);
  assert(deer_hot > spider_hot + 0.35);
  assert(wolf_hot > spider_hot + 0.35);

  const fs::Object3D* spider_rig = fx.rig(spider_id);
  assert(spider_rig != nullptr);
  bool spider_cool = true;
  forEachMaterial(*spider_rig, [&spider_cool](const fs::Mesh&, const fs::Material& material) {
    if (material.name.rfind("wildlife_tag_", 0) == 0) {
      return;
    }
    if (material.emissive.b < material.emissive.r) {
      spider_cool = false;
    }
  });
  assert(spider_cool);

  // A hit flash briefly brightens the torso material, even under FLIR.
  const std::uint32_t lone_deer =
      fx.spawnIsolated(WildlifeKind::RoeDeer, Vec3{70.0, 0.0, 100.0});
  fx.syncOnce(true);
  const double flash_before = warmth(*fx.rig(lone_deer));
  const WildlifeInstance* target = fx.findAnimal(lone_deer);
  assert(target != nullptr);
  const WildlifeShotResult wound = shootVitals(fx.wildlife, *target, 4.0, AmmoType::AP);
  assert(wound.hit);
  assert(wound.animal_id == lone_deer);
  assert(!wound.killed);
  fx.syncOnce(true);
  const double flash_after = warmth(*fx.rig(lone_deer));
  assert(flash_after > flash_before);

  // Reverting FLIR restores the authored palette exactly (the spider is never
  // hit, so no hit flash is mixed in).
  fx.syncOnce(false);
  const double restored = warmth(*fx.rig(spider_id));
  assert(std::abs(restored - spider_cold) < 1e-9);
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());

  std::printf("[PASS] Test 4: FLIR warm deer %.2f / wolf %.2f vs spider %.2f "
              "(cold deer %.2f, cold spider %.2f, flash %.2f -> %.2f)\n",
              deer_hot, wolf_hot, spider_hot, deer_cold, spider_cold, flash_before,
              flash_after);
}

// ---------------------------------------------------------------------------
// Test 5: ground sign, blood trails, carcass beacons and the side-roll.
// ---------------------------------------------------------------------------
void testTracksBloodTrailsAndCarcassBeacons() {
  Step18Fixture fx;
  fx.build();
  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  // Spook the herd with loud gunfire so the animals drop ground sign, then run
  // long enough in winter (crystal-clear sign) for a dense band of tracks.
  fx.wildlife.notifyGunshot(Vec3{-12.0, 0.0, 44.0}, false, false);
  fx.advance(200, false, SeasonKind::Winter, 0.7);
  assert(fx.renderer.activeTrackMeshCount() > 0u);
  assert(fx.renderer.activeTrackMeshCount() <= 96u);

  // A lone wounded deer drops vivid crimson blood spoor.
  const std::uint32_t prey_id =
      fx.spawnIsolated(WildlifeKind::RoeDeer, Vec3{70.0, 0.0, 100.0});
  const WildlifeInstance* prey = fx.findAnimal(prey_id);
  assert(prey != nullptr);
  const WildlifeShotResult wound = shootVitals(fx.wildlife, *prey, 2.0, AmmoType::AP);
  assert(wound.hit);
  assert(wound.animal_id == prey_id);
  assert(!wound.killed);
  fx.advance(210, false, SeasonKind::Winter, 0.0, Vec3{0.0, 0.0, 90.0});

  prey = fx.findAnimal(prey_id);
  assert(prey != nullptr);
  assert(prey->alive);
  assert(prey->bleeding_s > 0.0);
  assert(fx.renderer.activeBloodTrackCount() > 0u);
  assert(fx.renderer.activeBloodTrackCount() <= fx.renderer.activeTrackMeshCount());

  // Every visible decal sits just above the ground and resolves into either
  // earthy hoof / paw sign or vivid crimson blood spoor.
  std::size_t visible_tracks = 0;
  std::size_t blood_tinted = 0;
  for (const auto& child : fx.renderer.root()->children) {
    if (!child || !child->visible || child->name.rfind("wildlife_track_", 0) != 0) {
      continue;
    }
    const auto* mesh = dynamic_cast<const fs::Mesh*>(child.get());
    assert(mesh != nullptr);
    assert(mesh->material);
    assert(static_cast<double>(child->position.y) > 0.02);
    assert(static_cast<double>(child->position.y) < 0.20);
    ++visible_tracks;
    if (mesh->material->emissiveIntensity > 0.3 &&
        mesh->material->emissive.r > 2.0 * mesh->material->emissive.b) {
      ++blood_tinted;
    }
  }
  assert(visible_tracks == fx.renderer.activeTrackMeshCount());
  assert(blood_tinted > 0u);

  // A lone wolf killed cleanly leaves one harvestable carcass on its side with a
  // single pulsing warm-amber beacon ring.
  const std::uint32_t quarry_id =
      fx.spawnIsolated(WildlifeKind::Wolf, Vec3{-70.0, 0.0, 100.0});
  const WildlifeInstance* quarry = fx.findAnimal(quarry_id);
  assert(quarry != nullptr);
  const WildlifeShotResult kill = shootVitals(fx.wildlife, *quarry, 400.0, AmmoType::HP);
  assert(kill.hit);
  assert(kill.animal_id == quarry_id);
  assert(kill.killed);
  fx.advance(6);

  const WildlifeInstance* carcass = fx.findAnimal(quarry_id);
  assert(carcass != nullptr);
  assert(!carcass->alive);
  assert(carcass->carcass_harvestable);

  const fs::Object3D* carcass_rig = fx.rig(quarry_id);
  assert(carcass_rig != nullptr);
  assert(std::abs(static_cast<double>(carcass_rig->rotation.z) - 1.45) < 1e-5);  assert(finiteTransforms(*carcass_rig));

  assert(fx.renderer.activeCarcassRingCount() >= 1u);
  std::size_t visible_rings = 0;
  for (const auto& child : fx.renderer.root()->children) {
    if (!child || child->name.rfind("wildlife_carcass_ring_", 0) != 0) {
      continue;
    }
    if (!child->visible) {
      continue;
    }
    ++visible_rings;
    const auto* ring = dynamic_cast<const fs::Mesh*>(child.get());
    assert(ring != nullptr);
    assert(ring->material);
    // Warm amber: the harvest beacon never reads as a cold or blood marker.
    assert(ring->material->emissive.r > ring->material->emissive.b);
    assert(ring->material->opacity > 0.0);
    assert(static_cast<double>(ring->position.y) > 0.0);
  }
  assert(visible_rings == fx.renderer.activeCarcassRingCount());

  // Emptying the ecology prunes every rig, decal and beacon from the graph.
  fx.wildlife.clear();
  fx.syncOnce();
  assert(fx.rig(quarry_id) == nullptr);
  assert(fx.renderer.activeAnimalRigCount() == 0u);
  assert(fx.renderer.activeTrackMeshCount() == 0u);
  assert(fx.renderer.activeCarcassRingCount() == 0u);
  std::size_t leftovers = 0;
  for (const auto& child : fx.renderer.root()->children) {
    if (child && child->visible) {
      ++leftovers;
    }
  }
  assert(leftovers == 0u);
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());

  std::printf("[PASS] Test 5: %zu tracks (%zu blood), %zu carcass beacon(s), "
              "rig pruned once the ecology empties\n",
              visible_tracks, blood_tinted, visible_rings);
}

// ---------------------------------------------------------------------------
// Test 6: pack-alpha dog scaling / mane crest and the optical tag chevron.
// ---------------------------------------------------------------------------
void testAlphaDogAndOpticsTag() {
  Step18Fixture fx;
  fx.build();
  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  fx.advance(2);

  const std::uint32_t alpha_id = idOfKind(fx, WildlifeKind::FeralDog);
  assert(alpha_id != 0u);
  const WildlifeInstance* alpha = fx.findAnimal(alpha_id);
  assert(alpha != nullptr);
  assert(alpha->is_pack_alpha);

  const fs::Object3D* alpha_rig = fx.rig(alpha_id);
  assert(alpha_rig != nullptr);
  const double alpha_scale = static_cast<double>(alpha_rig->scale.x);
  assert(alpha_scale > 1.0);
  const fs::Object3D* mane = findNamed(*alpha_rig, "wildlife_mane");
  assert(mane != nullptr);
  assert(mane->visible);

  // A non-alpha spawn of the same species keeps the smaller frame and no crest.
  const std::uint32_t pup_id =
      fx.spawnIsolated(WildlifeKind::FeralDog, Vec3{-30.0, 0.0, 40.0}, false);
  const fs::Object3D* pup_rig = fx.rig(pup_id);
  assert(pup_rig != nullptr);
  assert(fx.renderer.activeAnimalRigCount() == 9u);
  const double pup_scale = static_cast<double>(pup_rig->scale.x);
  assert(pup_scale > 0.0);
  assert(pup_scale < alpha_scale);
  const fs::Object3D* pup_mane = findNamed(*pup_rig, "wildlife_mane");
  assert(pup_mane != nullptr);
  assert(!pup_mane->visible);

  // Optics tag: spotting with binoculars raises the emerald/amber chevron.
  const fs::Object3D* tag = findNamed(*alpha_rig, "wildlife_tag_marker");
  assert(tag != nullptr);
  assert(!tag->visible);

  const WildlifeInstance* probe = fx.findAnimal(alpha_id);
  assert(probe != nullptr);
  const Vec3 eye{probe->position.x, 1.6, probe->position.z + 14.0};
  const Vec3 look{0.0, 0.0, -1.0};
  const std::uint32_t spotted = fx.wildlife.spotWildlifeWithOptics(eye, look, 40.0, 0.35, nullptr);
  assert(spotted > 0u);
  fx.syncOnce();

  const fs::Object3D* tagged_rig = fx.rig(alpha_id);
  assert(tagged_rig != nullptr);
  const fs::Object3D* lit_tag = findNamed(*tagged_rig, "wildlife_tag_marker");
  assert(lit_tag != nullptr);
  assert(lit_tag->visible);
  assert(lit_tag->children.size() >= 2u);
  // The chevron floats above the animal, not inside its torso.
  assert(static_cast<double>(lit_tag->position.y) > 0.6);
  assert(finiteTransforms(*tagged_rig));
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());

  // Re-initialising on the same scene is idempotent and keeps a single root.
  fx.renderer.init(fx.pe_scene.scene);
  assert(fx.renderer.isInitialized());
  std::size_t wildlife_roots = 0;
  for (const auto& child : fx.pe_scene.scene->children) {
    if (child && child->name == "step18_wildlife_root") {
      ++wildlife_roots;
    }
  }
  assert(wildlife_roots == 1u);

  // Clearing releases every rig, decal and beacon and re-arms cleanly.
  fx.renderer.clear();
  assert(!fx.renderer.isInitialized());
  assert(fx.renderer.activeAnimalRigCount() == 0u);
  assert(fx.renderer.activeTrackMeshCount() == 0u);
  assert(fx.renderer.activeCarcassRingCount() == 0u);
  assert(fx.renderer.root() == nullptr);
  assert(fx.pe_scene.scene->getObjectByName("step18_wildlife_root") == nullptr);
  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());

  std::printf("[PASS] Test 6: alpha dog %.2fx with crest, optics tag chevron, clean teardown\n",
              alpha_scale);
}

#else

/// Headless build: the gameplay system must stay fully usable without a scene.
void testHeadlessFallback() {
  spatial::Bvh3D bvh;
  const ArenaGeometrySpec spec = buildBiomeWorldArena(bvh, nullptr);
  assert(spec.bvh_triangle_count > 500u);

  WildlifeAndHuntingSystem wildlife;
  wildlife.clear();
  assert(wildlife.animals().empty());
  assert(wildlife.tracks().empty());
  assert(wildlife.harvestableCarcassCount() == 0u);

  // All eight species remain spawnable without any Progressive Engine types.
  const WildlifeKind kinds[kWildlifeKindCount] = {
      WildlifeKind::RoeDeer,   WildlifeKind::WildRam, WildlifeKind::Capercaillie,
      WildlifeKind::FeralDog,  WildlifeKind::Wolf,    WildlifeKind::WildBoar,
      WildlifeKind::BrownBear, WildlifeKind::ForestSpider};
  for (std::size_t i = 0; i < kWildlifeKindCount; ++i) {
    assert(wildlife.spawnAnimal(kinds[i], Vec3{static_cast<double>(i) * 3.0, 0.0, 40.0}) != 0u);
  }
  assert(wildlife.animals().size() == kWildlifeKindCount);

  const WildlifeTickOutput tick =
      wildlife.step(kFixedDt, Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, -1.0}, true, false, 0.0,
                    SeasonKind::Winter, nullptr);
  assert(tick.wind_speed_mps > 0.0);
  assert(!tick.wind_compass_label.empty());
  assert(tick.encumbrance_speed_scale > 0.0);

  std::printf("[PASS] Headless build: Step-18 wildlife stays scene-independent\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
#if SH_HAS_PROGRESSIVE_ENGINE
  testAllEightSpeciesRigs();
  testCapercaillieFlightAndGroundTuck();
  testBrownBearRearUpThreatDisplay();
  testThermalFlirWarmVsColdBlooded();
  testTracksBloodTrailsAndCarcassBeacons();
  testAlphaDogAndOpticsTag();
#else
  testHeadlessFallback();
#endif
  std::printf("[PASS] step18_wildlife_render_test completed\n");
  return 0;
}
