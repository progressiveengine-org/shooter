// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#endif

namespace shooter::render {

enum class DungeonPropCategory : std::uint8_t {
  RockCavern = 0,
  IndustrialUtility = 1,
  Lighting = 2,
  BarricadeDrum = 3,
  LootGear = 4,
};

enum class DungeonPropKind : std::uint8_t {
  // Cave / Rift granite & basalt formations (13)
  RockFace01 = 0,
  RockFace02 = 1,
  Mountainside = 2,
  Boulder01 = 3,
  MoonRock01 = 4,
  MoonRock02 = 5,
  MoonRock03 = 6,
  MoonRock04 = 7,
  MoonRock05 = 8,
  MoonRock06 = 9,
  MoonRock07 = 10,
  Rock07 = 11,
  Rock09 = 12,
  // Subterranean industrial infrastructure & utilities (10)
  ModularIndustrialPipes01 = 13,
  ModularPipes = 14,
  ModularAirductRectangular01 = 15,
  ModularAirductCircular01 = 16,
  ModularElectricCables = 17,
  OverheadCrane = 18,
  PowerBox01 = 19,
  UtilityBox01 = 20,
  UtilityBox02 = 21,
  PortableGenerator = 22,
  // Industrial lighting fixtures (4)
  FloodLights = 23,
  CagedHangingLight = 24,
  HangingIndustrialLamp = 25,
  IndustrialCagedSconce = 26,
  // Barricades, containment & drums (8)
  ConcreteRoadBarrier = 27,
  ConcreteRoadBarrier02 = 28,
  ModularChainlinkFence = 29,
  Barrel01 = 30,
  Barrel02 = 31,
  Barrel03 = 32,
  PropaneTank = 33,
  BarrelStove = 34,
  // Loot caches, ladders & tactical expedition gear (13)
  AmmoBox = 35,
  OldMilitaryCrate = 36,
  MedicalBox = 37,
  MetalJerrycan = 38,
  WornMetalRack = 39,
  WoodenLadder = 40,
  OldGasMask = 41,
  BoltActionRifle762 = 42,
  ServicePistol = 43,
  VintageRadioTransceiver = 44,
  MetalDetector = 45,
  PocketWatch = 46,
  VintagePocketWatch = 47,
};

inline constexpr std::size_t kDungeonPropKindCount = 48u;
inline constexpr std::size_t kDungeonPropMaxFileBytes = 350u * 1024u;

struct DungeonPropMeta {
  DungeonPropKind kind;
  DungeonPropCategory category;
  const char* key;
  const char* filename;
  double default_scale;
};

[[nodiscard]] const DungeonPropMeta& dungeonPropMeta(DungeonPropKind kind) noexcept;
[[nodiscard]] bool findDungeonPropByKey(const std::string& key,
                                        DungeonPropKind* out_kind) noexcept;

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Loads, caches, and clones all 48 Poly Haven CC0 subterranean dungeon props
 * (`assets/models/dungeon_props/*.glb`) with ZERO dynamic `fs::Light` objects.
 */
class DungeonPropLibrary {
 public:
  bool registerPropGlbBytes(DungeonPropKind kind,
                            const fs::Bytes& glb_bytes,
                            std::string* why = nullptr);

  bool registerPropGlbBytesByKey(const std::string& key,
                                 const fs::Bytes& glb_bytes,
                                 std::string* why = nullptr);

  /** Native helper loading all 48 CC0 GLBs from `<assets_models_dir>/dungeon_props/`. */
  std::size_t loadAllFromDungeonPropsDir(const std::string& dungeon_props_dir);

  [[nodiscard]] bool hasProp(DungeonPropKind kind) const noexcept;
  [[nodiscard]] std::size_t loadedPropCount() const noexcept { return templates_.size(); }

  /** Clones a loaded CC0 prop positioned/rotated/scaled in dungeon world coordinates. */
  [[nodiscard]] std::shared_ptr<fs::Group> instantiateProp(
      DungeonPropKind kind,
      const Vec3& position,
      double yaw_rad = 0.0,
      double scale_multiplier = 1.0,
      const std::string& instance_name = "") const;

  void clear() { templates_.clear(); }

 private:
  std::unordered_map<std::uint8_t, fs::gltf::BuiltHierarchy> templates_;
};

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
