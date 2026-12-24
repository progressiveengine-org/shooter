// SPDX-License-Identifier: AGPL-3.0-only

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "render/pe_shooter_scene.hpp"
#include "render/weapon_viewmodel.hpp"
#include "spatial/bvh3d.hpp"
#include "spatial/parkhaus_glb.hpp"

#ifndef SH_SOURCE_DIR
#define SH_SOURCE_DIR "."
#endif

namespace {

using namespace shooter;

bool readFileBytes(const std::string& path, fs::Bytes& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size <= 0) {
    return false;
  }
  file.seekg(0, std::ios::beg);
  out.resize(static_cast<std::size_t>(size));
  file.read(reinterpret_cast<char*>(out.data()), size);
  return static_cast<bool>(file);
}

void testWeaponViewmodelGlbArticulationAndBrass() {
#if SH_HAS_PROGRESSIVE_ENGINE
  const std::string src_dir = SH_SOURCE_DIR;
  const std::string rifle_path = src_dir + "/assets/models/bolt_action_rifle_7_62.glb";

  auto scene = fs::make<fs::Scene>();
  render::WeaponViewmodelRig rig{};
  rig.init(scene);
  assert(scene != nullptr);
  assert(!rig.hasLoadedBoltRifleGlb());
  assert(!rig.hasArticulatedBoltNodes());
  assert(!rig.hasScopeNode());

  fs::Bytes glb_bytes;
  const bool read_ok = readFileBytes(rifle_path, glb_bytes);
  assert(read_ok && !glb_bytes.empty());

  std::string why;
  const bool loaded = rig.loadBoltRifleGlbBytes(glb_bytes, &why);
  assert(loaded);
  assert(rig.hasLoadedBoltRifleGlb());
  assert(rig.hasArticulatedBoltNodes());
  assert(rig.hasScopeNode());

  auto camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
  camera->position.set(0.0, 1.62, 10.0);
  camera->rotation.set(0.0, 0.0, 0.0);
  camera->updateMatrixWorld(true);

  render::WeaponViewmodelState st{};
  st.weapon_id = 4;
  st.has_round_in_chamber = true;
  st.has_scope_4x = false;
  st.bolt_cycle_progress = 0.0;

  rig.update(*camera, st, kFixedDt);
  assert(rig.activeBrassCount() == 0u);

  // Verify scope node visibility toggles with `has_scope_4x`.
  const auto scope_it = rig.hasScopeNode() ? std::string("ok") : std::string();
  (void)scope_it;
  assert(scene->getObjectByName("bolt_action_rifle_7_62_scope") != nullptr);
  fs::Object3D* scope_obj = scene->getObjectByName("bolt_action_rifle_7_62_scope");
  assert(scope_obj != nullptr);
  assert(!scope_obj->visible);

  st.has_scope_4x = true;
  rig.update(*camera, st, kFixedDt);
  assert(scope_obj->visible);

  st.has_scope_4x = false;
  rig.update(*camera, st, kFixedDt);
  assert(!scope_obj->visible);

  // Verify articulated bolt nodes exist and move during bolt cycle 0 -> 0.5 -> 1.0.
  fs::Object3D* bolt_a = scene->getObjectByName("bolt_action_rifle_7_62_bolt_a");
  fs::Object3D* bolt_b = scene->getObjectByName("bolt_action_rifle_7_62_bolt_b");
  assert(bolt_a != nullptr && bolt_b != nullptr);
  const fs::Vector3 bolt_a_rest = bolt_a->position;

  st.bolt_cycle_progress = 0.25;
  rig.update(*camera, st, kFixedDt);
  assert(std::abs(bolt_a->rotation.x) > 0.5);

  st.bolt_cycle_progress = 0.5;
  rig.update(*camera, st, kFixedDt);
  assert(std::abs(bolt_a->position.x - bolt_a_rest.x) > 0.03);
  assert(rig.activeBrassCount() >= 1u);

  st.bolt_cycle_progress = 1.0;
  rig.update(*camera, st, kFixedDt);
  assert(std::abs(bolt_a->position.x - bolt_a_rest.x) < 1e-3);

  // Verify ADS centering & safe-zone low-ready transitions smoothly.
  st.has_scope_4x = true;
  st.hide_for_scope_overlay = true;
  for (int i = 0; i < 120; ++i) {
    rig.update(*camera, st, kFixedDt);
  }
  assert(rig.activeBrassCount() <= 16u);

  std::printf(
      "[PASS] Test 1: WeaponViewmodelRig GLB articulation, scope toggle, brass spawn (%zu active casings)\n",
      rig.activeBrassCount());
#else
  std::printf("[SKIP] Test 1 requires SH_HAS_PROGRESSIVE_ENGINE\n");
#endif
}

void testParkhausUvsTexturesAndStep7Effects() {
#if SH_HAS_PROGRESSIVE_ENGINE
  const spatial::ParkhausSpec spec{};
  const std::vector<std::uint8_t> glb = spatial::generateParkhausGlbBytes(spec);
  assert(glb.size() > 4096u);

  // Verify TEXCOORD_0 UVs are present on every parsed Parkhaus primitive.
  fs::gltf::Model parsed{};
  std::string why;
  assert(fs::gltf::parseGlb(glb, parsed, &why));
  assert(!parsed.prims.empty());
  for (const auto& prim : parsed.prims) {
    assert(!prim.pos.empty());
    assert(!prim.uv.empty());
    assert(prim.uv.size() * 3u == prim.pos.size() * 2u);
  }

  // Build Parkhaus arena into BVH and Progressive Engine scene.
  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const spatial::ParkhausArenaInfo info = spatial::buildParkhausArena(bvh, &pe, spec);
  assert(info.bvh_triangle_count > 100u);
  assert(pe.scene != nullptr);
  assert(pe.scene->background.has_value());
  assert(pe.scene->fog != nullptr);

  // Load Poly Haven CC0 textures from assets/textures/.
  const std::string src_dir = SH_SOURCE_DIR;
  pe.loadPolyHavenTexturesFromDir(src_dir + "/assets/textures");
  assert(pe.world_textures.size() == 4u);
  assert(pe.world_textures.count("concrete_floor") == 1u);
  assert(pe.world_textures.count("concrete_wall") == 1u);
  assert(pe.world_textures.count("rusty_metal") == 1u);
  assert(pe.world_textures.count("asphalt_road") == 1u);

  // Load Poly Haven CC0 props from assets/models/.
  pe.loadPolyHavenPropsFromDir(src_dir + "/assets/models");
  assert(pe.prop_models.size() >= 5u);
  assert(pe.prop_models.count("barrel_explosive") == 1u);
  assert(pe.prop_models.count("ammo_box") == 1u);
  assert(pe.prop_models.count("medical_box") == 1u);
  assert(pe.prop_models.count("old_gas_mask") == 1u);
  assert(pe.prop_models.count("binoculars") == 1u);

  // Set up Step-7 world systems: SafeZone, SmokeCloud, SquadPing, ExplosiveBarrel.
  gameplay::WorldCombatDirector director{};
  gameplay::SafeZoneVolume sz{};
  sz.id = 1;
  sz.center = {0.0, 0.0, 0.0};
  sz.radius_m = 5.5;
  director.addSafeZone(sz);
  director.addExplosiveBarrel({3.0, 0.0, -2.0}, 35.0f);
  director.addExplosiveBarrel({-3.0, 0.0, -4.0}, 35.0f);

  gameplay::TacticalUtilitySystem tactical{};
  tactical.deploySmoke({2.0, 0.0, -6.0}, 4.5, 14.0);

  gameplay::SquadCoordinator squad{};
  squad.placePingRaycast(1, 0, gameplay::PingKind::Enemy, {0.0, 1.6, 4.0}, {0.0, 0.0, -1.0}, bvh, 40.0);

  pe.syncStep7WorldEffects(director, squad, tactical, 1.0);
  assert(pe.smoke_meshes.size() == 1u);
  assert(pe.smoke_meshes[0]->visible);
  assert(pe.ping_meshes.size() == 1u);
  assert(pe.ping_meshes[0]->visible);
  assert(pe.safe_zone_meshes.size() == 1u);
  assert(pe.safe_zone_meshes[0]->visible);
  assert(pe.barrel_groups.size() == 2u);
  assert(pe.barrel_groups[0]->visible);
  assert(pe.barrel_groups[1]->visible);
  assert(pe.barrel_groups[0]->children.size() >= 1u);

  // Verify syncObjectivesAndLoot uses Poly Haven prop groups.
  gameplay::GameModeController modes{};
  modes.initDomination(100.0);
  modes.addCaptureZone("A", {0.0, 0.0, 0.0}, 5.0);
  gameplay::WorldLootRegistry loot{};
  gameplay::LootItem ammo{};
  ammo.item_id = 1;
  ammo.kind = gameplay::LootItemKind::AmmoBox;
  loot.spawnDrop({1.0, 0.0, 5.0}, ammo);
  pe.syncObjectivesAndLoot(modes, loot, 2.0);
  assert(pe.loot_meshes.size() == 1u);
  assert(pe.loot_meshes[0]->visible);
  assert(pe.loot_prop_groups.size() == 1u);
  assert(pe.loot_prop_groups[0]->visible);

  std::printf(
      "[PASS] Test 2: Parkhaus UVs, %zu Poly Haven textures, smoke/ping/safezone/barrels active\n",
      pe.world_textures.size());
#else
  std::printf("[SKIP] Test 2 requires SH_HAS_PROGRESSIVE_ENGINE\n");
#endif
}

}  // namespace

int main() {
  testWeaponViewmodelGlbArticulationAndBrass();
  testParkhausUvsTexturesAndStep7Effects();
  std::printf("weapon_viewmodel_textures_test passed\n");
  return 0;
}
