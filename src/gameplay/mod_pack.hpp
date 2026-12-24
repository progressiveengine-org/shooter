// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "gameplay/inventory_and_modes.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::gameplay {

struct ModPackRules {
  double domination_score_limit = 100.0;
  double extraction_hold_seconds = 5.0;
  double default_aoi_radius_m = 120.0;
  double max_carry_weight_kg = 35.0;
};

struct ModPackLootEntry {
  LootItemKind kind = LootItemKind::AmmoBox;
  std::uint16_t subtype = 0;
  std::uint16_t quantity = 1;
  std::uint32_t value_credits = 100;
  double weight_kg = 0.5;
  std::string label;
};

/**
 * Data-driven gameplay pack loaded from JSON (weapons, loot table, and mode
 * rules) with deterministic FNV-1a manifest hashing for server/client sync.
 */
struct ModPack {
  std::string pack_id = "core_default";
  std::string version = "1.0.0";
  ModPackRules rules{};
  std::vector<weapons::WeaponSpec> weapons;
  std::vector<ModPackLootEntry> loot_table;
  std::uint64_t manifest_hash = 0;
};

class ModPackLoader {
 public:
  /** Builds the canonical built-in core gameplay pack. */
  [[nodiscard]] static ModPack makeDefaultPack();

  /** Computes deterministic FNV-1a 64-bit hash over canonical serialized pack JSON. */
  [[nodiscard]] static std::uint64_t computeManifestHash(const ModPack& pack);

  /** Serializes a `ModPack` to clean human-editable JSON. */
  [[nodiscard]] static std::string toJson(const ModPack& pack);

  /** Parses and validates a `ModPack` from JSON text. */
  [[nodiscard]] static bool fromJson(const std::string& json_text,
                                     ModPack& out_pack,
                                     std::string* why = nullptr);

  [[nodiscard]] static bool loadFromFile(const std::string& path,
                                         ModPack& out_pack,
                                         std::string* why = nullptr);

  [[nodiscard]] static bool saveToFile(const std::string& path,
                                       const ModPack& pack,
                                       std::string* why = nullptr);
};

}  // namespace shooter::gameplay
