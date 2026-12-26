// SPDX-License-Identifier: AGPL-3.0-only
#include "render/dungeon_prop_catalog.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>

namespace shooter::render {

namespace {

constexpr std::array<DungeonPropMeta, kDungeonPropKindCount> kCatalog = {{
    // Cave / Rift granite & basalt formations (13)
    {DungeonPropKind::RockFace01, DungeonPropCategory::RockCavern, "rock_face_01", "rock_face_01.glb", 1.0},
    {DungeonPropKind::RockFace02, DungeonPropCategory::RockCavern, "rock_face_02", "rock_face_02.glb", 1.0},
    {DungeonPropKind::Mountainside, DungeonPropCategory::RockCavern, "mountainside", "mountainside.glb", 0.65},
    {DungeonPropKind::Boulder01, DungeonPropCategory::RockCavern, "boulder_01", "boulder_01.glb", 1.0},
    {DungeonPropKind::MoonRock01, DungeonPropCategory::RockCavern, "moon_rock_01", "moon_rock_01.glb", 5.5},
    {DungeonPropKind::MoonRock02, DungeonPropCategory::RockCavern, "moon_rock_02", "moon_rock_02.glb", 5.0},
    {DungeonPropKind::MoonRock03, DungeonPropCategory::RockCavern, "moon_rock_03", "moon_rock_03.glb", 6.5},
    {DungeonPropKind::MoonRock04, DungeonPropCategory::RockCavern, "moon_rock_04", "moon_rock_04.glb", 6.0},
    {DungeonPropKind::MoonRock05, DungeonPropCategory::RockCavern, "moon_rock_05", "moon_rock_05.glb", 7.0},
    {DungeonPropKind::MoonRock06, DungeonPropCategory::RockCavern, "moon_rock_06", "moon_rock_06.glb", 6.5},
    {DungeonPropKind::MoonRock07, DungeonPropCategory::RockCavern, "moon_rock_07", "moon_rock_07.glb", 6.5},
    {DungeonPropKind::Rock07, DungeonPropCategory::RockCavern, "rock_07", "rock_07.glb", 4.0},
    {DungeonPropKind::Rock09, DungeonPropCategory::RockCavern, "rock_09", "rock_09.glb", 5.0},
    // Subterranean industrial infrastructure & utilities (10)
    {DungeonPropKind::ModularIndustrialPipes01, DungeonPropCategory::IndustrialUtility, "modular_industrial_pipes_01", "modular_industrial_pipes_01.glb", 1.0},
    {DungeonPropKind::ModularPipes, DungeonPropCategory::IndustrialUtility, "modular_pipes", "modular_pipes.glb", 1.0},
    {DungeonPropKind::ModularAirductRectangular01, DungeonPropCategory::IndustrialUtility, "modular_airduct_rectangular_01", "modular_airduct_rectangular_01.glb", 1.0},
    {DungeonPropKind::ModularAirductCircular01, DungeonPropCategory::IndustrialUtility, "modular_airduct_circular_01", "modular_airduct_circular_01.glb", 1.0},
    {DungeonPropKind::ModularElectricCables, DungeonPropCategory::IndustrialUtility, "modular_electric_cables", "modular_electric_cables.glb", 1.0},
    {DungeonPropKind::OverheadCrane, DungeonPropCategory::IndustrialUtility, "overhead_crane", "overhead_crane.glb", 0.85},
    {DungeonPropKind::PowerBox01, DungeonPropCategory::IndustrialUtility, "power_box_01", "power_box_01.glb", 1.0},
    {DungeonPropKind::UtilityBox01, DungeonPropCategory::IndustrialUtility, "utility_box_01", "utility_box_01.glb", 1.0},
    {DungeonPropKind::UtilityBox02, DungeonPropCategory::IndustrialUtility, "utility_box_02", "utility_box_02.glb", 1.0},
    {DungeonPropKind::PortableGenerator, DungeonPropCategory::IndustrialUtility, "portable_generator", "portable_generator.glb", 1.0},
    // Industrial lighting fixtures (4)
    {DungeonPropKind::FloodLights, DungeonPropCategory::Lighting, "flood_lights", "flood_lights.glb", 1.0},
    {DungeonPropKind::CagedHangingLight, DungeonPropCategory::Lighting, "caged_hanging_light", "caged_hanging_light.glb", 1.0},
    {DungeonPropKind::HangingIndustrialLamp, DungeonPropCategory::Lighting, "hanging_industrial_lamp", "hanging_industrial_lamp.glb", 1.0},
    {DungeonPropKind::IndustrialCagedSconce, DungeonPropCategory::Lighting, "industrial_caged_sconce", "industrial_caged_sconce.glb", 1.0},
    // Barricades, containment & drums (8)
    {DungeonPropKind::ConcreteRoadBarrier, DungeonPropCategory::BarricadeDrum, "concrete_road_barrier", "concrete_road_barrier.glb", 1.0},
    {DungeonPropKind::ConcreteRoadBarrier02, DungeonPropCategory::BarricadeDrum, "concrete_road_barrier_02", "concrete_road_barrier_02.glb", 1.0},
    {DungeonPropKind::ModularChainlinkFence, DungeonPropCategory::BarricadeDrum, "modular_chainlink_fence", "modular_chainlink_fence.glb", 1.0},
    {DungeonPropKind::Barrel01, DungeonPropCategory::BarricadeDrum, "barrel_01", "barrel_01.glb", 1.0},
    {DungeonPropKind::Barrel02, DungeonPropCategory::BarricadeDrum, "barrel_02", "barrel_02.glb", 1.0},
    {DungeonPropKind::Barrel03, DungeonPropCategory::BarricadeDrum, "barrel_03", "barrel_03.glb", 1.0},
    {DungeonPropKind::PropaneTank, DungeonPropCategory::BarricadeDrum, "propane_tank", "propane_tank.glb", 1.0},
    {DungeonPropKind::BarrelStove, DungeonPropCategory::BarricadeDrum, "barrel_stove", "barrel_stove.glb", 1.0},
    // Loot caches, ladders & tactical expedition gear (13)
    {DungeonPropKind::AmmoBox, DungeonPropCategory::LootGear, "ammo_box", "ammo_box.glb", 1.0},
    {DungeonPropKind::OldMilitaryCrate, DungeonPropCategory::LootGear, "old_military_crate", "old_military_crate.glb", 1.0},
    {DungeonPropKind::MedicalBox, DungeonPropCategory::LootGear, "medical_box", "medical_box.glb", 1.0},
    {DungeonPropKind::MetalJerrycan, DungeonPropCategory::LootGear, "metal_jerrycan", "metal_jerrycan.glb", 1.0},
    {DungeonPropKind::WornMetalRack, DungeonPropCategory::LootGear, "worn_metal_rack", "worn_metal_rack.glb", 1.0},
    {DungeonPropKind::WoodenLadder, DungeonPropCategory::LootGear, "wooden_ladder", "wooden_ladder.glb", 1.0},
    {DungeonPropKind::OldGasMask, DungeonPropCategory::LootGear, "old_gas_mask", "old_gas_mask.glb", 1.0},
    {DungeonPropKind::BoltActionRifle762, DungeonPropCategory::LootGear, "bolt_action_rifle_7_62", "bolt_action_rifle_7_62.glb", 1.0},
    {DungeonPropKind::ServicePistol, DungeonPropCategory::LootGear, "service_pistol", "service_pistol.glb", 1.0},
    {DungeonPropKind::VintageRadioTransceiver, DungeonPropCategory::LootGear, "vintage_radio_transceiver", "vintage_radio_transceiver.glb", 1.0},
    {DungeonPropKind::MetalDetector, DungeonPropCategory::LootGear, "metal_detector", "metal_detector.glb", 1.0},
    {DungeonPropKind::PocketWatch, DungeonPropCategory::LootGear, "pocket_watch", "pocket_watch.glb", 1.0},
    {DungeonPropKind::VintagePocketWatch, DungeonPropCategory::LootGear, "vintage_pocket_watch", "vintage_pocket_watch.glb", 1.0},
}};

}  // namespace

const DungeonPropMeta& dungeonPropMeta(DungeonPropKind kind) noexcept {
  const std::size_t idx = static_cast<std::size_t>(kind);
  return kCatalog[(idx < kCatalog.size()) ? idx : 0u];
}

bool findDungeonPropByKey(const std::string& key, DungeonPropKind* out_kind) noexcept {
  for (const auto& entry : kCatalog) {
    if (key == entry.key) {
      if (out_kind != nullptr) {
        *out_kind = entry.kind;
      }
      return true;
    }
  }
  return false;
}

#if SH_HAS_PROGRESSIVE_ENGINE

bool DungeonPropLibrary::registerPropGlbBytes(DungeonPropKind kind,
                                              const fs::Bytes& glb_bytes,
                                              std::string* why) {
  if (glb_bytes.empty()) {
    if (why != nullptr) {
      *why = "empty dungeon prop GLB payload";
    }
    return false;
  }
  fs::gltf::HierarchyModel model;
  if (!fs::gltf::parseGlbHierarchy(glb_bytes, model, why)) {
    return false;
  }
  auto maker = [](const fs::MaterialParams& plain,
                  const fs::gltf::Material& gm) -> fs::MaterialPtr {
    fs::MaterialParams p = plain;
    p.shininess = std::clamp((1.0 - gm.roughness) * 90.0, 8.0, 110.0);
    return fs::phong(p);
  };
  fs::gltf::BuiltHierarchy built = fs::gltf::buildHierarchy(model, maker);
  if (!built.root) {
    if (why != nullptr) {
      *why = "buildHierarchy returned null root for dungeon prop GLB";
    }
    return false;
  }
  templates_[static_cast<std::uint8_t>(kind)] = std::move(built);
  return true;
}

bool DungeonPropLibrary::registerPropGlbBytesByKey(const std::string& key,
                                                   const fs::Bytes& glb_bytes,
                                                   std::string* why) {
  DungeonPropKind kind{};
  if (!findDungeonPropByKey(key, &kind)) {
    if (why != nullptr) {
      *why = "unknown dungeon prop key: " + key;
    }
    return false;
  }
  return registerPropGlbBytes(kind, glb_bytes, why);
}

std::size_t DungeonPropLibrary::loadAllFromDungeonPropsDir(
    const std::string& dungeon_props_dir) {
  if (dungeon_props_dir.empty()) {
    return 0u;
  }
  namespace fs_path = std::filesystem;
  std::error_code ec;
  if (!fs_path::exists(dungeon_props_dir, ec)) {
    return 0u;
  }
  std::size_t loaded = 0u;
  for (const auto& entry : kCatalog) {
    const fs_path::path p = fs_path::path(dungeon_props_dir) / entry.filename;
    if (!fs_path::is_regular_file(p, ec)) {
      continue;
    }
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) {
      continue;
    }
    const auto sz = in.tellg();
    if (sz <= 0) {
      continue;
    }
    fs::Bytes bytes(static_cast<std::size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), sz)) {
      continue;
    }
    if (registerPropGlbBytes(entry.kind, bytes, nullptr)) {
      ++loaded;
    }
  }
  return loaded;
}

bool DungeonPropLibrary::hasProp(DungeonPropKind kind) const noexcept {
  return templates_.find(static_cast<std::uint8_t>(kind)) != templates_.end();
}

std::shared_ptr<fs::Group> DungeonPropLibrary::instantiateProp(
    DungeonPropKind kind,
    const Vec3& position,
    double yaw_rad,
    double scale_multiplier,
    const std::string& instance_name) const {
  const auto it = templates_.find(static_cast<std::uint8_t>(kind));
  if (it == templates_.end() || !it->second.root) {
    return nullptr;
  }
  fs::gltf::BuiltHierarchy cloned =
      fs::gltf::cloneHierarchy(it->second, [](const std::string&) { return true; });
  if (!cloned.root) {
    return nullptr;
  }
  const DungeonPropMeta& meta = dungeonPropMeta(kind);
  auto wrapper = fs::make<fs::Group>();
  wrapper->name = instance_name.empty() ? std::string("dungeon_prop_") + meta.key : instance_name;
  wrapper->rotation.order(fs::Euler::YXZ);
  wrapper->position.set(position.x, position.y, position.z);
  wrapper->rotation.set(0.0, yaw_rad, 0.0);
  const double sc = std::clamp(meta.default_scale * scale_multiplier, 0.05, 16.0);
  wrapper->scale.set(sc, sc, sc);
  wrapper->userData["uses_glb"] = 1.0;
  wrapper->add(cloned.root);
  return wrapper;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
