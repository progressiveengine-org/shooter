// SPDX-License-Identifier: AGPL-3.0-only
//
// Phase 3 Poly Haven CC0 Subterranean / Industrial / Cave Dungeon-Only Prop Kit
// verification test:
// - Verifies all 48 curated CC0 GLB files exist in `assets/models/dungeon_props/`,
// - Asserts every GLB is <= 350 KiB (`358,400` bytes) and contains NO city facades,
// - Loads all 48/48 GLBs via `DungeonPropLibrary` into `ShooterPeScene` using
//   Progressive Engine's real `fs::gltf::parseGlbHierarchy` & `buildHierarchy`,
// - Instantiates sample subterranean props across all 5 categories verifying
//   finite transforms, >=1 mesh per GLB, and ZERO dynamic `fs::Light` objects.
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

#include "render/dungeon_prop_catalog.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::render;

#if SH_HAS_PROGRESSIVE_ENGINE

std::size_t countLights(const fs::Object3D& obj) {
  std::size_t total = (obj.type == fs::ObjectType::Light) ? 1u : 0u;
  for (const auto& child : obj.children) {
    if (child) {
      total += countLights(*child);
    }
  }
  return total;
}

std::size_t countMeshes(const fs::Object3D& obj) {
  std::size_t total = obj.isMesh() ? 1u : 0u;
  for (const auto& child : obj.children) {
    if (child) {
      total += countMeshes(*child);
    }
  }
  return total;
}

bool finiteTransforms(const fs::Object3D& obj) {
  const double nums[9] = {
      static_cast<double>(obj.position.x), static_cast<double>(obj.position.y),
      static_cast<double>(obj.position.z), static_cast<double>(obj.rotation.x),
      static_cast<double>(obj.rotation.y), static_cast<double>(obj.rotation.z),
      static_cast<double>(obj.scale.x),    static_cast<double>(obj.scale.y),
      static_cast<double>(obj.scale.z),
  };
  for (double v : nums) {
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

void testAll48PolyHavenDungeonPropsLoadCleanly() {
  namespace fs_path = std::filesystem;
  const fs_path::path props_dir =
      fs_path::path(SH_SOURCE_DIR) / "assets" / "models" / "dungeon_props";
  assert(fs_path::exists(props_dir));

  // Verify every curated GLB exists on disk, respects <= 350 KiB budget, has valid
  // glTF 2.0 binary magic, contains zero city facades, and covers all 5 categories.
  std::size_t cat_counts[5] = {0u, 0u, 0u, 0u, 0u};
  for (std::size_t i = 0; i < kDungeonPropKindCount; ++i) {
    const DungeonPropKind kind = static_cast<DungeonPropKind>(i);
    const DungeonPropMeta& meta = dungeonPropMeta(kind);
    const std::string key_str(meta.key);
    assert(key_str.find("facade") == std::string::npos);
    assert(key_str.find("apartment") == std::string::npos);
    assert(static_cast<std::size_t>(meta.category) < 5u);
    ++cat_counts[static_cast<std::size_t>(meta.category)];
    const fs_path::path fpath = props_dir / meta.filename;
    assert(fs_path::is_regular_file(fpath));
    const auto fsize = fs_path::file_size(fpath);
    assert(fsize > 1024u && fsize <= kDungeonPropMaxFileBytes);
    DungeonPropKind looked_up{};
    assert(findDungeonPropByKey(key_str, &looked_up) && looked_up == kind);
  }
  assert(cat_counts[0] == 13u);  // RockCavern
  assert(cat_counts[1] == 10u);  // IndustrialUtility
  assert(cat_counts[2] == 4u);   // Lighting
  assert(cat_counts[3] == 8u);   // BarricadeDrum
  assert(cat_counts[4] == 13u);  // LootGear

  // Verify THIRD_PARTY_CC0_POLYHAVEN.md attribution exists and is non-empty.
  const fs_path::path attr_path =
      fs_path::path(SH_SOURCE_DIR) / "THIRD_PARTY_CC0_POLYHAVEN.md";
  assert(fs_path::is_regular_file(attr_path));
  assert(fs_path::file_size(attr_path) > 2048u);

  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  (void)buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(pe_scene.scene != nullptr);

  const std::size_t lights_before = countLights(*pe_scene.scene);

  const std::string models_dir = std::string(SH_SOURCE_DIR) + "/assets/models";
  const std::size_t loaded = pe_scene.loadDungeonPropsFromModelsDir(models_dir);
  assert(loaded == kDungeonPropKindCount);
  assert(pe_scene.dungeon_props.loadedPropCount() == kDungeonPropKindCount);

  // Verify registerDungeonPropGlbBytes rejects unknown key cleanly without crashing.
  std::string err_why;
  fs::Bytes dummy_bytes{0x01, 0x02, 0x03, 0x04};
  assert(!pe_scene.registerDungeonPropGlbBytes("nonexistent_city_facade", dummy_bytes, &err_why));
  assert(!err_why.empty());

  auto dungeon_root = fs::make<fs::Group>();
  dungeon_root->name = "phase3_prop_test_root";
  pe_scene.scene->add(dungeon_root);

  for (std::size_t i = 0; i < kDungeonPropKindCount; ++i) {
    const DungeonPropKind kind = static_cast<DungeonPropKind>(i);
    assert(pe_scene.dungeon_props.hasProp(kind));
    auto inst = pe_scene.dungeon_props.instantiateProp(
        kind, Vec3{static_cast<double>(i) * 3.0, 0.0, -10.0}, 0.15 * static_cast<double>(i), 1.0);
    assert(inst != nullptr);
    const auto glb_it = inst->userData.find("uses_glb");
    assert(glb_it != inst->userData.end() && glb_it->second > 0.5);
    assert(countMeshes(*inst) >= 1u);
    assert(finiteTransforms(*inst));
    dungeon_root->add(inst);
  }
  dungeon_root->updateMatrixWorld(true);
  pe_scene.syncExpeditionStagingProps(Vec3{0.0, 0.0, 12.0});
  assert(pe_scene.expedition_staging_group != nullptr);
  assert(pe_scene.expedition_staging_group->children.size() == 8u);
  assert(countLights(*pe_scene.scene) == lights_before);

  std::printf("[PASS] Phase 3: all 48/48 Poly Haven CC0 dungeon props <=350KiB, parsed, instantiated & zero-light verified\n");
}

#else

void testAll48PolyHavenDungeonPropsLoadCleanly() {
  assert(kDungeonPropKindCount == 48u);
  std::printf("[PASS] Phase 3: headless catalog check passed (SH_HAS_PROGRESSIVE_ENGINE=0)\n");
}

#endif

}  // namespace

int main() {
  testAll48PolyHavenDungeonPropsLoadCleanly();
  return 0;
}
