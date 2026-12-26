// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-16 mob / lair / beam / shockwave scene regression coverage:
// - All 7 unique-ability Mob silhouettes built as distinct articulated rigs,
// - 3 dynamic Lair nests (pulsing crystal / tendril mounds),
// - Hovering Kinetic debris, acid globs and bubbling acid pool discs,
// - Ability beams emitted through `fs::vfx::BeamArcPool`,
// - Seismic shockwaves spawned as pooled expanding rings,
// - Thermal (F9) pass forcing Phantom cloak opacity to 0.96 with FLIR emissive,
// - ZERO dynamic `fs::Light` objects added by `Mob3DRenderer`.
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "gameplay/wildlife_and_hunting.hpp"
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

/// Counts every drawable mesh below `obj` (rig body parts and glow lobes included).
std::size_t countMeshes(const fs::Object3D& obj) {
  std::size_t count = obj.isMesh() ? 1u : 0u;
  for (const auto& child : obj.children) {
    if (child) {
      count += countMeshes(*child);
    }
  }
  return count;
}

/// Visits every mesh material in the subtree (const-safe: `traverse` is non-const).
template <class Fn>
void forEachMaterial(const fs::Object3D& obj, Fn&& fn) {
  if (obj.isMesh()) {
    if (const auto* mesh = dynamic_cast<const fs::Mesh*>(&obj); mesh != nullptr && mesh->material) {
      fn(*mesh, *mesh->material);
    }
  }
  for (const auto& child : obj.children) {
    if (child) {
      forEachMaterial(*child, fn);
    }
  }
}

/// True for the Phantom silhouette materials that carry the optical cloak.
bool isPhantomCloakMaterial(const fs::Material& material) {
  if (!material.transparent) {
    return false;
  }
  if (material.name.rfind("phantom_", 0) != 0) {
    return false;
  }
  return material.name.find("glow") == std::string::npos &&
         material.name.find("aura") == std::string::npos;
}

/// Opacity of every Phantom cloak material on one rig.
std::vector<double> phantomCloakOpacities(const fs::Object3D& rig) {
  std::vector<double> out;
  forEachMaterial(rig, [&out](const fs::Mesh&, const fs::Material& material) {
    if (isPhantomCloakMaterial(material)) {
      out.push_back(material.opacity);
    }
  });
  return out;
}

/// Warmest emissive red channel among the Phantom cloak materials.
double phantomCloakEmissiveRed(const fs::Object3D& rig) {
  double red = -1.0;
  forEachMaterial(rig, [&red](const fs::Mesh&, const fs::Material& material) {
    if (!isPhantomCloakMaterial(material)) {
      return;
    }
    red = (red < 0.0) ? material.emissive.r : std::max(red, material.emissive.r);
  });
  return red;
}

/// First child of `root` whose instance name starts with `prefix`.
const fs::Object3D* findChildNamed(const fs::Object3D& root, const std::string& prefix) {
  for (const auto& child : root.children) {
    if (child && child->name.rfind(prefix, 0) == 0) {
      return child.get();
    }
  }
  return nullptr;
}

/**
 * Builds a fully populated Step-16 world: all 7 mob kinds, 3 lairs, hovering
 * Kinetic debris, acid globs, acid pools, ability beams and a seismic wave.
 */
struct Step16Fixture {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  MobsAndLairsSystem mobs;
  std::vector<std::uint32_t> mob_ids;

  void build() {
    const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
    assert(spec.bvh_triangle_count > 0u);
    assert(pe_scene.scene != nullptr);
    assert(pe_scene.mob_renderer.isInitialized());
    assert(pe_scene.scene->getObjectByName("step16_mob_lairs_root") != nullptr);

    mobs.clear();
    mobs.setSafeZoneGuard(Vec3{0.0, 0.0, 18.0}, 10.5);

    // Three distinct lairs: one nest per mob family.
    const std::uint32_t den = mobs.addLair(Vec3{-9.0, 0.0, -8.0}, MobKind::VoltPack,
                                          MobKind::Phantom, "PACK DEN");
    const std::uint32_t nest = mobs.addLair(Vec3{9.0, 0.0, -14.0}, MobKind::AcidHusk,
                                           MobKind::Kinetic, "SPORE NEST");
    const std::uint32_t altar = mobs.addLair(Vec3{0.0, 0.0, -26.0}, MobKind::PsyWeaver,
                                            MobKind::GravBehemoth, "PSY ALTAR");
    assert(mobs.lairs().size() == 3u);

    // One of every unmistakably distinct silhouette, spread across the arena.
    const MobKind kinds[kMobKindCount] = {MobKind::Phantom,   MobKind::Kinetic,
                                         MobKind::PsyWeaver, MobKind::VoltPack,
                                         MobKind::AcidHusk,  MobKind::AegisBreacher,
                                         MobKind::GravBehemoth};
    const std::uint32_t lair_pool[3] = {den, nest, altar};
    for (std::size_t i = 0; i < kMobKindCount; ++i) {
      const Vec3 pos{-12.0 + static_cast<double>(i) * 4.0, 0.0, -4.0 - static_cast<double>(i) * 2.5};
      const std::uint32_t id = mobs.spawnMob(kinds[i], pos, lair_pool[i % 3u]);
      assert(id != 0u);
      mob_ids.push_back(id);
    }
    assert(mobs.mobs().size() >= kMobKindCount);
  }

  /// Drives the gameplay simulation + renderer for `steps` fixed ticks.
  void advance(std::size_t steps, double& now_s, bool thermal_active = false) {
    for (std::size_t i = 0; i < steps; ++i) {
      now_s += kFixedDt;
      mobs.step(kFixedDt, Vec3{0.0, 0.0, 6.0}, Vec3{0.0, 0.0, -1.0}, true, false, true, false, 0.0,
                bvh);
      pe_scene.syncMobsAndLairs(mobs, thermal_active, now_s, kFixedDt);
    }
  }

  const fs::Object3D* mobRoot() {
    return pe_scene.scene->getObjectByName("step16_mob_lairs_root");
  }
};

void testAllSevenMobRigsAndLairs() {
  Step16Fixture fx;
  fx.build();

  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);

  // Cold pass: every silhouette is drawn, all 3 nests exist, no thermal overrides.
  fx.pe_scene.syncMobsAndLairs(fx.mobs, false, 0.0, kFixedDt);
  assert(fx.pe_scene.mob_renderer.activeMobRigCount() == 7u);
  assert(fx.pe_scene.mob_renderer.activeMobRigCount() == kMobKindCount);
  assert(fx.pe_scene.mob_renderer.lairMeshCount() == 3u);

  const fs::Object3D* mob_root = fx.mobRoot();
  assert(mob_root != nullptr);
  assert(mob_root->children.size() >= kMobKindCount);
  assert(finiteTransforms(*mob_root));

  // Every rig is unmistakably articulated: a body plus 2 limbs and glow clusters.
  std::size_t articulated_rigs = 0;
  for (const auto& child : mob_root->children) {
    if (!child || child->name.rfind("mob_rig_", 0) != 0) {
      continue;
    }
    const fs::Object3D* body = child->getObjectByName("mob_body");
    const fs::Object3D* limb_l = child->getObjectByName("mob_limb_l");
    const fs::Object3D* limb_r = child->getObjectByName("mob_limb_r");
    assert(body != nullptr);
    assert(limb_l != nullptr);
    assert(limb_r != nullptr);
    assert(!body->children.empty());
    assert(countMeshes(*child) >= 6u);
    ++articulated_rigs;
  }
  assert(articulated_rigs == kMobKindCount);

  // Layered nest mounds: each lair group carries a mound, core, ribs and tendrils.
  std::size_t nests = 0;
  for (const auto& child : mob_root->children) {
    if (!child || child->name.rfind("mob_lair_nest_", 0) != 0) {
      continue;
    }
    if (!child->visible) {
      continue;
    }
    assert(child->children.size() >= 4u);
    assert(child->children[0] != nullptr);
    assert(child->children[1] != nullptr);
    assert(child->children[2] != nullptr);
    assert(child->children[3] != nullptr);
    assert(child->children[1]->isMesh());
    assert(countMeshes(*child) >= 10u);
    assert(child->scale.y > 0.9);  // alive lairs keep their full height
    ++nests;
  }
  assert(nests == 3u);

  assert(collectLights(*fx.pe_scene.scene).size() == baseline.size());
  std::printf("[PASS] Test 1: 7 distinct articulated mob rigs + 3 lair nests rendered\n");
}

void testBeamsDebrisAcidAndShockwave(bool thermal_active, const char* label) {
  Step16Fixture fx;
  fx.build();

  const std::vector<const fs::Object3D*> baseline = collectLights(*fx.pe_scene.scene);
  double now = 0.0;

  // Let the gameplay layer author real beams (and a boss slam if it lands one).
  fx.advance(240, now, thermal_active);

  // If the apex boss has not slammed within that window, push one seismic ring
  // through the very same pooled path an authored wave uses.
  if (fx.pe_scene.mob_renderer.activeShockwaveCount() == 0u) {
    fx.pe_scene.mob_renderer.spawnShockwaveRing(Vec3{0.0, 0.0, -26.0}, 15.0, 0xf59e0b, 1.1);
    fx.pe_scene.syncMobsAndLairs(fx.mobs, thermal_active, now, kFixedDt);
  }

  // Beams: ability arcs plus living lair energy spines are always present.
  assert(fx.pe_scene.mob_renderer.activeBeamSegmentCount() > 0u);
  assert(fx.pe_scene.mob_renderer.activeShockwaveCount() > 0u);

  // Repeated syncs must not re-spawn already-seen wave ids (no ring leak).
  const std::size_t rings_before = fx.pe_scene.mob_renderer.activeShockwaveCount();
  assert(rings_before <= 16u);
  fx.pe_scene.syncMobsAndLairs(fx.mobs, thermal_active, now + kFixedDt, kFixedDt);
  assert(fx.pe_scene.mob_renderer.activeShockwaveCount() <= rings_before);

  // Kinetic debris and acid bodies are represented by meshes on the mob root.
  const fs::Object3D* mob_root = fx.mobRoot();
  assert(mob_root != nullptr);
  std::size_t debris_count = 0;
  std::size_t glob_count = 0;
  std::size_t pool_count = 0;
  for (const auto& child : mob_root->children) {
    if (!child) {
      continue;
    }
    if (child->name.rfind("kinetic_debris_", 0) == 0) {
      ++debris_count;
    } else if (child->name.rfind("acid_glob_", 0) == 0) {
      ++glob_count;
    } else if (child->name.rfind("acid_pool_", 0) == 0) {
      ++pool_count;
    }
  }
  assert(debris_count >= fx.mobs.kineticDebris().size());
  assert(glob_count >= fx.mobs.acidGlobs().size());
  assert(pool_count >= fx.mobs.acidPools().size());
  assert(finiteTransforms(*mob_root));

  // CRITICAL: no dynamic light may be introduced by the mob renderer.
  const std::vector<const fs::Object3D*> after = collectLights(*fx.pe_scene.scene);
  assert(after.size() == baseline.size());
  for (const fs::Object3D* light : after) {
    bool known = false;
    for (const fs::Object3D* prior : baseline) {
      if (prior == light) {
        known = true;
        break;
      }
    }
    assert(known);
  }

  std::printf("[PASS] Test 2 (%s): beams=%zu shockwave_rings=%zu debris=%zu globs=%zu pools=%zu, "
              "zero mob-driven fs::Light\n",
              label,
              fx.pe_scene.mob_renderer.activeBeamSegmentCount(),
              fx.pe_scene.mob_renderer.activeShockwaveCount(),
              debris_count,
              glob_count,
              pool_count);
}

void testThermalRevealsPhantom() {
  Step16Fixture fx;
  fx.build();

  // Cold pass: the cloak tracks `mob.cloak_alpha` inside [0.12 .. 1.0].
  fx.pe_scene.syncMobsAndLairs(fx.mobs, false, 0.0, kFixedDt);
  const fs::Object3D* mob_root = fx.mobRoot();
  assert(mob_root != nullptr);
  const fs::Object3D* phantom = findChildNamed(*mob_root, "mob_rig_phantom");
  assert(phantom != nullptr);

  const std::vector<double> cold = phantomCloakOpacities(*phantom);
  assert(cold.size() >= 3u);
  for (double opacity : cold) {
    assert(opacity >= 0.11 && opacity <= 1.0);
  }

  // Several cold frames settle the cloak toward its stealth value, never below 0.12.
  double now = 0.0;
  fx.advance(120, now, false);
  const std::vector<double> settled = phantomCloakOpacities(*phantom);
  assert(settled.size() == cold.size());
  for (double opacity : settled) {
    assert(opacity >= 0.11 && opacity <= 1.0);
  }

  // Thermal pass: the same materials are forced hot, near-solid and FLIR orange.
  fx.pe_scene.syncMobsAndLairs(fx.mobs, true, now, kFixedDt);
  const std::vector<double> hot = phantomCloakOpacities(*phantom);
  assert(hot.size() == cold.size());
  for (double opacity : hot) {
    assert(std::abs(opacity - 0.96) < 1e-9);
  }
  const double flir_red = phantomCloakEmissiveRed(*phantom);
  assert(flir_red > 0.5);

  // Back to the cold pass: translucency is restored toward the authored cloak alpha.
  double cloak_alpha = 1.0;
  for (const MobInstance& mob : fx.mobs.mobs()) {
    if (mob.kind == MobKind::Phantom) {
      cloak_alpha = mob.cloak_alpha;
      break;
    }
  }
  fx.pe_scene.syncMobsAndLairs(fx.mobs, false, now, kFixedDt);
  const std::vector<double> recovered = phantomCloakOpacities(*phantom);
  assert(recovered.size() == cold.size());
  for (double opacity : recovered) {
    assert(opacity >= 0.11 && opacity <= 1.0);
    if (cloak_alpha < 0.95) {
      assert(opacity < 0.96 - 1e-6);  // FLIR override is not sticky
    }
  }

  std::printf("[PASS] Test 3: Phantom cloak %.3f -> 0.960 -> %.3f (alpha %.2f) FLIR red %.2f\n",
              settled.front(), recovered.front(), cloak_alpha, flir_red);
}

void testDeathCollapseAndPrune() {
  Step16Fixture fx;
  fx.build();
  fx.pe_scene.syncMobsAndLairs(fx.mobs, false, 0.0, kFixedDt);
  assert(fx.pe_scene.mob_renderer.activeMobRigCount() == kMobKindCount);

  // Obliterate the pack with wide blasts, then let the corpses decay.
  for (const Vec3& center :
       {Vec3{-6.0, 0.0, -8.0}, Vec3{6.0, 0.0, -18.0}, Vec3{0.0, 0.0, -30.0}}) {
    fx.mobs.applyExplosion(center, 40.0, 9000.0, nullptr);
  }

  double now = 0.0;
  fx.advance(20, now, false);
  const fs::Object3D* mob_root = fx.mobRoot();
  assert(mob_root != nullptr);
  assert(finiteTransforms(*mob_root));

  // Past `death_age_s > 3.5` every corpse rig is pruned from the graph.
  fx.advance(420, now, false);
  std::size_t rig_children = 0;
  for (const auto& child : mob_root->children) {
    if (child && child->name.rfind("mob_rig_", 0) == 0) {
      ++rig_children;
    }
  }
  // Graph children and the rig map never drift apart (no orphaned pruned nodes).
  assert(rig_children == fx.pe_scene.mob_renderer.activeMobRigCount());

  // At most one rig per mob that is alive or still inside its 3.5 s corpse window.
  std::size_t renderable = 0;
  for (const MobInstance& mob : fx.mobs.mobs()) {
    if (mob.alive || mob.death_age_s <= 3.5) {
      ++renderable;
    }
  }
  assert(fx.pe_scene.mob_renderer.activeMobRigCount() <= renderable);
  assert(finiteTransforms(*mob_root));

  std::printf("[PASS] Test 4: dead rigs collapse and prune after 3.5 s (%zu rigs left)\n",
              fx.pe_scene.mob_renderer.activeMobRigCount());
}

void testBossCoresAndLairDestruction() {
  Step16Fixture fx;
  fx.build();

  // Pour AP fire into the boss weakpoint to force it toward Phase 3.
  for (int shot = 0; shot < 40; ++shot) {
    for (const MobInstance& mob : fx.mobs.mobs()) {
      if (mob.kind != MobKind::GravBehemoth || !mob.alive) {
        continue;
      }
      const Vec3 muzzle{mob.position.x, mob.position.y + 1.5, mob.position.z + 6.0};
      const Vec3 aim{mob.position.x + mob.weakpoint_offset.x,
                     mob.position.y + mob.weakpoint_offset.y,
                     mob.position.z + mob.weakpoint_offset.z};
      const Vec3 delta = aim - muzzle;
      const double len = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
      if (!(len > 1e-6)) {
        continue;
      }
      fx.mobs.applyBulletRay(muzzle, Vec3{delta.x / len, delta.y / len, delta.z / len}, len + 1.0,
                             400.0, AmmoType::AP, nullptr);
    }
  }

  // Level both side nests with a direct hit plus a breaching blast each.
  for (const Vec3& center : {Vec3{-9.0, 0.0, -8.0}, Vec3{9.0, 0.0, -14.0}}) {
    fx.mobs.applyBulletRay(Vec3{center.x, 3.0, center.z}, Vec3{0.0, -1.0, 0.0}, 6.0, 9000.0,
                           AmmoType::AP, nullptr);
    fx.mobs.applyExplosion(center, 8.0, 9000.0, nullptr);
  }

  double now = 0.0;
  fx.advance(150, now, false);

  const fs::Object3D* mob_root = fx.mobRoot();
  assert(mob_root != nullptr);

  // Each nest reports its destroyed state through `userData` and collapses accordingly.
  std::size_t collapsed = 0;
  std::size_t intact = 0;
  for (const auto& child : mob_root->children) {
    if (!child || child->name.rfind("mob_lair_nest_", 0) != 0) {
      continue;
    }
    const auto destroyed = child->userData.find("destroyed");
    assert(destroyed != child->userData.end());
    if (destroyed->second > 0.5) {
      assert(child->scale.y < 0.95);
      ++collapsed;
    } else if (child->visible) {
      assert(child->scale.y > 0.0);
      ++intact;
    }
  }
  assert(collapsed + intact >= 1u);
  assert(collapsed + intact <= 3u);
  assert(finiteTransforms(*mob_root));

  // The GravBehemoth rig keeps a live, pulsing core cluster plus its halo.
  if (const fs::Object3D* boss_rig = findChildNamed(*mob_root, "mob_rig_grav_behemoth");
      boss_rig != nullptr) {
    assert(countMeshes(*boss_rig) >= 10u);
    bool live_glow = false;
    forEachMaterial(*boss_rig, [&live_glow](const fs::Mesh&, const fs::Material& material) {
      if (material.emissiveIntensity > 0.0 && material.opacity > 0.05) {
        live_glow = true;
      }
    });
    assert(live_glow);
  }

  std::printf("[PASS] Test 5: boss shoulder cores + halo animated, %zu lair(s) collapsed, %zu intact\n",
              collapsed, intact);
}

void testSculptedMobGlbHotSwap() {
  Step16Fixture fx;
  fx.build();
  const std::string mobs_dir = std::string(SH_SOURCE_DIR) + "/assets/models/mobs";
  const std::size_t loaded = fx.pe_scene.loadMobModelsFromDir(mobs_dir);
  assert(loaded >= 8u);
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::Phantom));
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::AcidHusk));
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::GravBehemoth));
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::Kinetic));
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::PsyWeaver));
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::VoltPack));
  assert(fx.pe_scene.mob_renderer.hasMobGlb(MobKind::AegisBreacher));
  assert(fx.pe_scene.mob_renderer.hasLairGlb());

  const auto lights_before = collectLights(*fx.pe_scene.scene);
  MobsAndLairsSystem mobs;
  mobs.clear();
  mobs.spawnMob(MobKind::Phantom, {-3.5, 0.0, -7.0}, 0u);
  mobs.spawnMob(MobKind::AcidHusk, {4.0, 0.0, -8.0}, 0u);
  mobs.spawnMob(MobKind::GravBehemoth, {-4.0, 0.0, -12.0}, 0u);
  mobs.spawnMob(MobKind::Kinetic, {0.0, 0.0, -10.0}, 0u);
  mobs.spawnMob(MobKind::PsyWeaver, {2.5, 0.0, -14.0}, 0u);
  mobs.spawnMob(MobKind::VoltPack, {-2.5, 0.0, -9.0}, 0u);
  mobs.spawnMob(MobKind::AegisBreacher, {3.5, 0.0, -11.0}, 0u);
  mobs.addLair(Vec3{0.0, 0.0, -16.0}, MobKind::AcidHusk, MobKind::VoltPack, "SCULPTED NEST");
  fx.pe_scene.syncMobsAndLairs(mobs, false, 1.0, kFixedDt);
  fx.pe_scene.syncMobsAndLairs(mobs, true, 1.25, kFixedDt);

  assert(fx.pe_scene.mob_renderer.activeMobRigCount() == 7u);
  assert(fx.pe_scene.mob_renderer.lairMeshCount() >= 1u);
  assert(collectLights(*fx.pe_scene.scene) == lights_before);
  const fs::Object3D* mob_root = fx.mobRoot();
  assert(mob_root != nullptr);

  const fs::Object3D* husk_rig = findChildNamed(*mob_root, "mob_rig_acid_husk");
  assert(husk_rig != nullptr);
  const auto husk_glb_flag = husk_rig->userData.find("uses_glb");
  assert(husk_glb_flag != husk_rig->userData.end() && husk_glb_flag->second > 0.5);
  assert(countMeshes(*husk_rig) >= 5u);
  assert(finiteTransforms(*husk_rig));

  const fs::Object3D* boss_rig = findChildNamed(*mob_root, "mob_rig_grav_behemoth");
  assert(boss_rig != nullptr);
  const auto boss_glb_flag = boss_rig->userData.find("uses_glb");
  assert(boss_glb_flag != boss_rig->userData.end() && boss_glb_flag->second > 0.5);
  assert(countMeshes(*boss_rig) >= 10u);
  assert(finiteTransforms(*boss_rig));

  // Verify sculpted GLB emissive maps stay lit when hit_flash == 0.
  bool boss_live_glow = false;
  forEachMaterial(*boss_rig, [&boss_live_glow](const fs::Mesh&, const fs::Material& material) {
    if ((material.emissive.r + material.emissive.g + material.emissive.b) > 0.25 &&
        material.emissiveIntensity > 0.5) {
      boss_live_glow = true;
    }
  });
  assert(boss_live_glow);

  // Verify sculpted Kinetic GLB hot-swaps with orbiting shards + glowing cyclops eye.
  const fs::Object3D* kinetic_rig = findChildNamed(*mob_root, "mob_rig_kinetic");
  assert(kinetic_rig != nullptr);
  const auto kinetic_glb_flag = kinetic_rig->userData.find("uses_glb");
  assert(kinetic_glb_flag != kinetic_rig->userData.end() && kinetic_glb_flag->second > 0.5);
  assert(countMeshes(*kinetic_rig) >= 8u);
  assert(finiteTransforms(*kinetic_rig));
  bool kinetic_live_glow = false;
  forEachMaterial(*kinetic_rig, [&kinetic_live_glow](const fs::Mesh&, const fs::Material& material) {
    if ((material.emissive.r + material.emissive.g + material.emissive.b) > 0.25 &&
        material.emissiveIntensity > 0.5) {
      kinetic_live_glow = true;
    }
  });
  assert(kinetic_live_glow);

  // Verify sculpted PsyWeaver GLB hot-swaps with glowing magenta cranium + suppression ring.
  const fs::Object3D* psy_rig = findChildNamed(*mob_root, "mob_rig_psy_weaver");
  assert(psy_rig != nullptr);
  const auto psy_glb_flag = psy_rig->userData.find("uses_glb");
  assert(psy_glb_flag != psy_rig->userData.end() && psy_glb_flag->second > 0.5);
  assert(countMeshes(*psy_rig) >= 10u);
  assert(finiteTransforms(*psy_rig));
  bool psy_live_glow = false;
  forEachMaterial(*psy_rig, [&psy_live_glow](const fs::Mesh&, const fs::Material& material) {
    if ((material.emissive.r + material.emissive.g + material.emissive.b) > 0.25 &&
        material.emissiveIntensity > 0.5) {
      psy_live_glow = true;
    }
  });
  assert(psy_live_glow);

  // Verify sculpted VoltPack GLB hot-swaps with 4 articulated legs + glowing Tesla spires.
  const fs::Object3D* volt_rig = findChildNamed(*mob_root, "mob_rig_volt_pack");
  assert(volt_rig != nullptr);
  const auto volt_glb_flag = volt_rig->userData.find("uses_glb");
  assert(volt_glb_flag != volt_rig->userData.end() && volt_glb_flag->second > 0.5);
  assert(countMeshes(*volt_rig) >= 10u);
  assert(finiteTransforms(*volt_rig));
  bool volt_live_glow = false;
  forEachMaterial(*volt_rig, [&volt_live_glow](const fs::Mesh&, const fs::Material& material) {
    if ((material.emissive.r + material.emissive.g + material.emissive.b) > 0.25 &&
        material.emissiveIntensity > 0.5) {
      volt_live_glow = true;
    }
  });
  assert(volt_live_glow);

  // Verify sculpted AegisBreacher GLB hot-swaps with armored shield, visor slit and strobe bar.
  const fs::Object3D* aegis_rig = findChildNamed(*mob_root, "mob_rig_aegis_breacher");
  assert(aegis_rig != nullptr);
  const auto aegis_glb_flag = aegis_rig->userData.find("uses_glb");
  assert(aegis_glb_flag != aegis_rig->userData.end() && aegis_glb_flag->second > 0.5);
  assert(countMeshes(*aegis_rig) >= 10u);
  assert(finiteTransforms(*aegis_rig));
  bool aegis_live_glow = false;
  forEachMaterial(*aegis_rig, [&aegis_live_glow](const fs::Mesh&, const fs::Material& material) {
    if ((material.emissive.r + material.emissive.g + material.emissive.b) > 0.25 &&
        material.emissiveIntensity > 0.5) {
      aegis_live_glow = true;
    }
  });
  assert(aegis_live_glow);

  // Verify sculpted Phantom GLB hot-swaps cleanly with optical cloak FLIR reveal + cyan core.
  const fs::Object3D* phantom_rig = findChildNamed(*mob_root, "mob_rig_phantom");
  assert(phantom_rig != nullptr);
  const auto phantom_glb_flag = phantom_rig->userData.find("uses_glb");
  assert(phantom_glb_flag != phantom_rig->userData.end() && phantom_glb_flag->second > 0.5);
  assert(countMeshes(*phantom_rig) >= 7u);
  assert(finiteTransforms(*phantom_rig));
  const std::vector<double> phantom_thermal_ops = phantomCloakOpacities(*phantom_rig);
  assert(!phantom_thermal_ops.empty());
  for (double op : phantom_thermal_ops) {
    assert(op > 0.90);
  }
  assert(phantomCloakEmissiveRed(*phantom_rig) > 0.80);

  // Verify sculpted Anomaly Lair GLB hot-swaps cleanly with dynamic per-lair tinting.
  const fs::Object3D* lair_node = findChildNamed(*mob_root, "mob_lair_nest_0");
  assert(lair_node != nullptr);
  const auto lair_glb_flag = lair_node->userData.find("uses_glb");
  assert(lair_glb_flag != lair_node->userData.end() && lair_glb_flag->second > 0.5);
  assert(countMeshes(*lair_node) >= 5u);
  assert(finiteTransforms(*lair_node));
  bool lair_live_glow = false;
  forEachMaterial(*lair_node, [&lair_live_glow](const fs::Mesh&, const fs::Material& material) {
    if ((material.emissive.r + material.emissive.g + material.emissive.b) > 0.25 &&
        material.emissiveIntensity > 0.5) {
      lair_live_glow = true;
    }
  });
  assert(lair_live_glow);

  // Verify ALL 8/8 sculpted Natural Biome wildlife GLBs load and render cleanly with 0 lights.
  render::Wildlife3DRenderer w_renderer;
  w_renderer.init(fx.pe_scene.scene);
  const std::string wildlife_dir = std::string(SH_SOURCE_DIR) + "/assets/models/wildlife";
  const std::size_t w_loaded = w_renderer.loadWildlifeModelsFromDir(wildlife_dir);
  assert(w_loaded == kWildlifeKindCount);
  WildlifeAndHuntingSystem w_sys;
  w_sys.clear();
  w_sys.setSafeZoneGuard(Vec3{-9000.0, 0.0, -9000.0}, 1.0);
  const WildlifeKind w_kinds[kWildlifeKindCount] = {
      WildlifeKind::RoeDeer,  WildlifeKind::WildRam,   WildlifeKind::Capercaillie,
      WildlifeKind::FeralDog, WildlifeKind::Wolf,      WildlifeKind::WildBoar,
      WildlifeKind::BrownBear, WildlifeKind::ForestSpider};
  std::vector<std::uint32_t> w_ids;
  for (std::size_t i = 0; i < kWildlifeKindCount; ++i) {
    assert(w_renderer.hasWildlifeGlb(w_kinds[i]));
    const std::uint32_t wid =
        w_sys.spawnAnimal(w_kinds[i], Vec3{-10.0 + static_cast<double>(i) * 3.0, 0.0, -22.0}, 0u,
                          w_kinds[i] == WildlifeKind::FeralDog);
    assert(wid != 0u);
    w_ids.push_back(wid);
  }
  w_renderer.sync(w_sys, false, 1.0, kFixedDt);
  w_renderer.sync(w_sys, true, 1.25, kFixedDt);
  assert(w_renderer.activeAnimalRigCount() == kWildlifeKindCount);
  assert(collectLights(*fx.pe_scene.scene) == lights_before);
  for (std::uint32_t wid : w_ids) {
    const fs::Object3D* wrig = w_renderer.animalRigNode(wid);
    assert(wrig != nullptr);
    const auto wflag = wrig->userData.find("uses_glb");
    assert(wflag != wrig->userData.end() && wflag->second > 0.5);
    assert(countMeshes(*wrig) >= 10u);
    assert(finiteTransforms(*wrig));
  }

  std::printf("[PASS] Test 6: 8/8 sculpted Step-16 mob GLBs + 8/8 sculpted wildlife GLBs loaded and hot-swapped cleanly (0 lights added)\n");
}

#else

void testHeadlessFallback() {
  spatial::Bvh3D bvh;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, nullptr);
  assert(spec.bvh_triangle_count > 0u);

  MobsAndLairsSystem mobs;
  mobs.clear();
  assert(mobs.mobs().empty());
  assert(mobs.lairs().empty());

  std::printf("[PASS] Headless build: Step-16 arena BVH remains valid\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
#if SH_HAS_PROGRESSIVE_ENGINE
  testAllSevenMobRigsAndLairs();
  testBeamsDebrisAcidAndShockwave(false, "cold");
  testBeamsDebrisAcidAndShockwave(true, "thermal");
  testThermalRevealsPhantom();
  testDeathCollapseAndPrune();
  testBossCoresAndLairDestruction();
  testSculptedMobGlbHotSwap();
#else
  testHeadlessFallback();
#endif
  std::printf("[PASS] step16_mobs_render_test completed\n");
  return 0;
}
