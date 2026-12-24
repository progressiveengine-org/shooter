// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "gameplay/mod_pack.hpp"

namespace {

using shooter::gameplay::LootItemKind;
using shooter::gameplay::ModPack;
using shooter::gameplay::ModPackLoader;

bool nearlyEqual(double a, double b, double eps = 1e-9) {
  return std::abs(a - b) <= eps;
}

void assertWeaponEqual(const shooter::weapons::WeaponSpec& a,
                       const shooter::weapons::WeaponSpec& b) {
  assert(a.weapon_id == b.weapon_id);
  assert(a.name == b.name);
  assert(a.caliber_id == b.caliber_id);
  assert(nearlyEqual(a.muzzle_velocity_mps, b.muzzle_velocity_mps));
  assert(nearlyEqual(a.projectile_mass_kg, b.projectile_mass_kg));
  assert(nearlyEqual(a.drag_coeff, b.drag_coeff));
  assert(nearlyEqual(a.base_damage, b.base_damage));
  assert(nearlyEqual(a.rpm, b.rpm));
  assert(a.mag_capacity == b.mag_capacity);
  assert(a.supports_chamber_round == b.supports_chamber_round);
  assert(a.fire_modes_mask == b.fire_modes_mask);
  assert(a.burst_count == b.burst_count);
  assert(nearlyEqual(a.equip_time_s, b.equip_time_s));
  assert(nearlyEqual(a.reload_tactical_s, b.reload_tactical_s));
  assert(nearlyEqual(a.reload_empty_s, b.reload_empty_s));
  assert(nearlyEqual(a.ads_in_time_s, b.ads_in_time_s));
  assert(nearlyEqual(a.ads_out_time_s, b.ads_out_time_s));
  assert(nearlyEqual(a.ads_fov_scale, b.ads_fov_scale));
  assert(nearlyEqual(a.recoil_pitch_rad, b.recoil_pitch_rad));
  assert(nearlyEqual(a.recoil_yaw_std_rad, b.recoil_yaw_std_rad));
  assert(nearlyEqual(a.recoil_recovery_rate, b.recoil_recovery_rate));
  assert(nearlyEqual(a.spread_hip_base_rad, b.spread_hip_base_rad));
  assert(nearlyEqual(a.spread_ads_base_rad, b.spread_ads_base_rad));
  assert(nearlyEqual(a.spread_move_penalty_rad, b.spread_move_penalty_rad));
  assert(nearlyEqual(a.spread_air_penalty_rad, b.spread_air_penalty_rad));
  assert(nearlyEqual(a.spread_crouch_factor, b.spread_crouch_factor));
  assert(nearlyEqual(a.spread_per_shot_rad, b.spread_per_shot_rad));
  assert(nearlyEqual(a.spread_max_bloom_rad, b.spread_max_bloom_rad));
  assert(nearlyEqual(a.spread_decay_rate, b.spread_decay_rate));
}

void testDefaultPackAndStableHash() {
  const ModPack p1 = ModPackLoader::makeDefaultPack();
  const ModPack p2 = ModPackLoader::makeDefaultPack();

  assert(p1.pack_id == "core_default");
  assert(p1.version == "1.0.0");
  assert(p1.weapons.size() == 3u);
  assert(p1.loot_table.size() == 6u);
  assert(p1.manifest_hash != 0u);
  assert(p1.manifest_hash == p2.manifest_hash);
  assert(p1.manifest_hash == ModPackLoader::computeManifestHash(p1));

  // Default weapons match built-in presets.
  assertWeaponEqual(p1.weapons[0], shooter::weapons::presetCarbine556());
  assertWeaponEqual(p1.weapons[1], shooter::weapons::presetPistol9mm());
  assertWeaponEqual(p1.weapons[2], shooter::weapons::presetDmr762());

  // Default loot entries present.
  assert(p1.loot_table[0].kind == LootItemKind::AmmoBox);
  assert(p1.loot_table[1].kind == LootItemKind::ArmorPlate);
  assert(p1.loot_table[2].kind == LootItemKind::Medkit);
  assert(p1.loot_table[3].kind == LootItemKind::Attachment);
  assert(p1.loot_table[4].kind == LootItemKind::Attachment);
  assert(p1.loot_table[5].kind == LootItemKind::ValuableIntel);

  // Hash is invariant even if manifest_hash field differs.
  ModPack modified_hash = p1;
  modified_hash.manifest_hash = 0xDEADBEEFULL;
  assert(ModPackLoader::computeManifestHash(modified_hash) == p1.manifest_hash);

  std::printf("[PASS] Default pack creation and deterministic manifest hash\n");
}

void testJsonRoundTrip() {
  const ModPack original = ModPackLoader::makeDefaultPack();
  const std::string json = ModPackLoader::toJson(original);
  assert(!json.empty());
  assert(json.find("\"manifest_hash\"") != std::string::npos);

  ModPack restored{};
  std::string why;
  assert(ModPackLoader::fromJson(json, restored, &why));
  assert(why.empty());

  assert(restored.pack_id == original.pack_id);
  assert(restored.version == original.version);
  assert(nearlyEqual(restored.rules.domination_score_limit,
                     original.rules.domination_score_limit));
  assert(nearlyEqual(restored.rules.extraction_hold_seconds,
                     original.rules.extraction_hold_seconds));
  assert(nearlyEqual(restored.rules.default_aoi_radius_m,
                     original.rules.default_aoi_radius_m));
  assert(nearlyEqual(restored.rules.max_carry_weight_kg,
                     original.rules.max_carry_weight_kg));
  assert(restored.weapons.size() == original.weapons.size());
  for (std::size_t i = 0; i < original.weapons.size(); ++i) {
    assertWeaponEqual(restored.weapons[i], original.weapons[i]);
  }
  assert(restored.loot_table.size() == original.loot_table.size());
  for (std::size_t i = 0; i < original.loot_table.size(); ++i) {
    assert(restored.loot_table[i].kind == original.loot_table[i].kind);
    assert(restored.loot_table[i].subtype == original.loot_table[i].subtype);
    assert(restored.loot_table[i].quantity == original.loot_table[i].quantity);
    assert(restored.loot_table[i].value_credits == original.loot_table[i].value_credits);
    assert(nearlyEqual(restored.loot_table[i].weight_kg, original.loot_table[i].weight_kg));
    assert(restored.loot_table[i].label == original.loot_table[i].label);
  }
  assert(restored.manifest_hash == original.manifest_hash);

  // Re-serialization produces byte-identical canonical JSON.
  assert(ModPackLoader::toJson(restored) == json);

  std::printf("[PASS] JSON toJson/fromJson round-trip preserves fields and manifest_hash\n");
}

void testTamperDetection() {
  ModPack pack = ModPackLoader::makeDefaultPack();
  const std::uint64_t baseline_hash = pack.manifest_hash;

  pack.weapons[0].base_damage += 12.0;
  const std::uint64_t tampered_hash = ModPackLoader::computeManifestHash(pack);
  assert(tampered_hash != baseline_hash);

  ModPack reparsed{};
  std::string why;
  assert(ModPackLoader::fromJson(ModPackLoader::toJson(pack), reparsed, &why));
  assert(reparsed.weapons[0].base_damage == pack.weapons[0].base_damage);
  assert(reparsed.manifest_hash == tampered_hash);
  assert(reparsed.manifest_hash != baseline_hash);

  std::printf("[PASS] Weapon stat modification changes manifest_hash\n");
}

void testInvalidJsonAndBoundsRejection() {
  ModPack out{};
  std::string why;

  // Malformed JSON.
  why.clear();
  assert(!ModPackLoader::fromJson("{ \"pack_id\": \"broken\", ", out, &why));
  assert(!why.empty());

  // Negative RPM rejected.
  std::string bad_rpm = ModPackLoader::toJson(ModPackLoader::makeDefaultPack());
  const std::string pos_rpm = "\"rpm\": 720";
  const std::size_t rpm_pos = bad_rpm.find(pos_rpm);
  assert(rpm_pos != std::string::npos);
  bad_rpm.replace(rpm_pos, pos_rpm.size(), "\"rpm\": -120");
  why.clear();
  assert(!ModPackLoader::fromJson(bad_rpm, out, &why));
  assert(why.find("rpm") != std::string::npos);

  // Zero magazine capacity rejected.
  std::string bad_mag = ModPackLoader::toJson(ModPackLoader::makeDefaultPack());
  const std::string pos_mag = "\"mag_capacity\": 30";
  const std::size_t mag_pos = bad_mag.find(pos_mag);
  assert(mag_pos != std::string::npos);
  bad_mag.replace(mag_pos, pos_mag.size(), "\"mag_capacity\": 0");
  why.clear();
  assert(!ModPackLoader::fromJson(bad_mag, out, &why));
  assert(why.find("mag_capacity") != std::string::npos);

  // Zero damage rejected.
  std::string bad_dmg = ModPackLoader::toJson(ModPackLoader::makeDefaultPack());
  const std::string pos_dmg = "\"base_damage\": 34";
  const std::size_t dmg_pos = bad_dmg.find(pos_dmg);
  assert(dmg_pos != std::string::npos);
  bad_dmg.replace(dmg_pos, pos_dmg.size(), "\"base_damage\": 0");
  why.clear();
  assert(!ModPackLoader::fromJson(bad_dmg, out, &why));
  assert(why.find("base_damage") != std::string::npos);

  std::printf("[PASS] Invalid JSON and out-of-range weapon stats rejected with diagnostics\n");
}

void testFileRoundTrip() {
  const char* tmp_path = "/tmp/test_m6_mod_pack.json";
  const ModPack original = ModPackLoader::makeDefaultPack();

  std::string why;
  assert(ModPackLoader::saveToFile(tmp_path, original, &why));

  ModPack loaded{};
  assert(ModPackLoader::loadFromFile(tmp_path, loaded, &why));
  assert(loaded.pack_id == original.pack_id);
  assert(loaded.version == original.version);
  assert(loaded.weapons.size() == original.weapons.size());
  assert(loaded.loot_table.size() == original.loot_table.size());
  assert(loaded.manifest_hash == original.manifest_hash);

  // Clean up temporary file.
  assert(std::remove(tmp_path) == 0);

  // Missing file returns false with diagnostic message.
  why.clear();
  assert(!ModPackLoader::loadFromFile(tmp_path, loaded, &why));
  assert(!why.empty());

  std::printf("[PASS] saveToFile/loadFromFile round-trip and cleanup\n");
}

}  // namespace

int main() {
  testDefaultPackAndStableHash();
  testJsonRoundTrip();
  testTamperDetection();
  testInvalidJsonAndBoundsRejection();
  testFileRoundTrip();
  std::printf("mod_pack_test passed\n");
  return 0;
}
