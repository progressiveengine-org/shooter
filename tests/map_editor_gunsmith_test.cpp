// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/map_editor_and_gunsmith.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::weapons;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testGunsmithInspectRotation() {
  GunsmithInspectState state{};
  state.orbit_yaw_rad = 3.0;
  state.orbit_pitch_rad = 0.9;
  state.zoom = 1.15;

  // Pitch clamps strictly to [-1.05, 1.05].
  state.dragRotate(0.2, 0.5);
  assert(nearlyEqual(state.orbit_pitch_rad, 1.05));
  state.dragRotate(0.0, -5.0);
  assert(nearlyEqual(state.orbit_pitch_rad, -1.05));

  // Yaw wraps cleanly around [-pi, pi].
  state.dragRotate(4.0, 0.0);
  assert(state.orbit_yaw_rad >= -3.14159265358979323846 &&
         state.orbit_yaw_rad <= 3.14159265358979323846);

  // Reset returns default inspect framing and preserves zoom reset.
  state.resetView();
  assert(nearlyEqual(state.orbit_yaw_rad, 0.45));
  assert(nearlyEqual(state.orbit_pitch_rad, 0.12));
  assert(nearlyEqual(state.zoom, 1.0));

  std::printf("[PASS] GunsmithInspectState dragRotate wrap, pitch clamp, and resetView\n");
}

void testGunsmithStatsAndHardpoints() {
  const WeaponSpec base = presetCarbine556();
  std::vector<AttachmentKind> attachments;

  const GunsmithStatBars stock_bars = evaluateGunsmithStats(base, attachments);
  assert(nearlyEqual(stock_bars.stealth_norm, 0.22));
  assert(stock_bars.mag_capacity == base.mag_capacity);
  assert(stock_bars.damage_norm > 0.0 && stock_bars.damage_norm <= 1.0);
  assert(stock_bars.rpm_norm > 0.0 && stock_bars.rpm_norm <= 1.0);
  assert(stock_bars.accuracy_norm > 0.0 && stock_bars.accuracy_norm <= 1.0);
  assert(stock_bars.control_norm > 0.0 && stock_bars.control_norm <= 1.0);

  // Slot 0: MUZZLE suppressor toggle dramatically increases stealth_norm.
  assert(cycleGunsmithHardpoint(0, attachments) == "MUZZLE: SUPPRESSOR ON");
  assert(attachments.size() == 1u);
  assert(attachments[0] == AttachmentKind::Suppressor);
  const GunsmithStatBars suppressed_bars = evaluateGunsmithStats(base, attachments);
  assert(nearlyEqual(suppressed_bars.stealth_norm, 0.92));
  assert(suppressed_bars.stealth_norm - stock_bars.stealth_norm > 0.5);
  assert(cycleGunsmithHardpoint(0, attachments) == "MUZZLE: STOCK");
  assert(attachments.empty());

  // Slot 2: UNDERBARREL vertical grip increases control_norm.
  assert(cycleGunsmithHardpoint(2, attachments).find("UNDERBARREL") == 0u);
  const GunsmithStatBars grip_bars = evaluateGunsmithStats(base, attachments);
  assert(grip_bars.control_norm > stock_bars.control_norm);
  assert(grip_bars.accuracy_norm > stock_bars.accuracy_norm);
  assert(cycleGunsmithHardpoint(2, attachments).find("UNDERBARREL") == 0u);
  assert(attachments.empty());

  // Slot 3: MAGAZINE extended mag increases mag_capacity by 15.
  assert(cycleGunsmithHardpoint(3, attachments).find("MAGAZINE") == 0u);
  const GunsmithStatBars ext_mag_bars = evaluateGunsmithStats(base, attachments);
  assert(ext_mag_bars.mag_capacity == base.mag_capacity + 15u);
  assert(cycleGunsmithHardpoint(3, attachments).find("MAGAZINE") == 0u);
  assert(attachments.empty());

  // Slot 1: OPTIC cycles None -> RedDotOptic -> Scope4x -> None without duplicates.
  assert(cycleGunsmithHardpoint(1, attachments) == "OPTIC: RED DOT");
  assert(attachments.size() == 1u);
  assert(attachments[0] == AttachmentKind::RedDotOptic);
  const GunsmithStatBars reddot_bars = evaluateGunsmithStats(base, attachments);
  assert(reddot_bars.accuracy_norm > stock_bars.accuracy_norm);

  assert(cycleGunsmithHardpoint(1, attachments) == "OPTIC: 4X SCOPE");
  assert(attachments.size() == 1u);
  assert(attachments[0] == AttachmentKind::Scope4x);
  const GunsmithStatBars scope_bars = evaluateGunsmithStats(base, attachments);
  assert(scope_bars.accuracy_norm > reddot_bars.accuracy_norm);

  assert(cycleGunsmithHardpoint(1, attachments) == "OPTIC: IRON SIGHTS");
  assert(attachments.empty());

  // Slot 4: RAIL LASER toggles cleanly without duplicates.
  assert(cycleGunsmithHardpoint(4, attachments).find("LASER SIGHT ON") != std::string::npos);
  assert(attachments.size() == 1u);
  assert(attachments[0] == AttachmentKind::LaserSight);
  const GunsmithStatBars laser_bars = evaluateGunsmithStats(base, attachments);
  assert(laser_bars.accuracy_norm > stock_bars.accuracy_norm);

  assert(cycleGunsmithHardpoint(4, attachments).find("LASER SIGHT OFF") != std::string::npos);
  assert(attachments.empty());

  // Verify multi-pellet damage scaling on shotgun preset stays bounded [0.08, 1.0].
  const WeaponSpec shotgun = presetShotgun12g();
  const GunsmithStatBars shotgun_bars = evaluateGunsmithStats(shotgun, {});
  assert(shotgun_bars.damage_norm >= 0.08 && shotgun_bars.damage_norm <= 1.0);
  assert(shotgun_bars.damage_norm > evaluateGunsmithStats(base, {}).damage_norm);

  std::printf("[PASS] evaluateGunsmithStats and cycleGunsmithHardpoint\n");
}

void testScenarioPropNamesAndBrush() {
  assert(std::string(scenarioPropKindName(ScenarioPropKind::ExplosiveBarrel)) ==
         "EXPLOSIVE BARREL");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::VaultFence)) == "VAULT FENCE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::SupplyCrate)) == "SUPPLY CRATE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::GroundWeapon)) == "GROUND WEAPON");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::HazardPocket)) ==
         "HAZARD POCKET");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::BotSpawn)) == "BOT SPAWN");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::SafeZoneAnchor)) == "SAFE ZONE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::InteractiveDoor)) ==
         "SECURITY DOOR");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::SecurityCamera)) ==
         "SECURITY CAMERA");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::AutoTurret)) ==
         "AUTO TURRET");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::AirdropPad)) ==
         "AIRDROP PAD");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::TacticalWindow)) ==
         "WINDOW COVER");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::Ladder)) == "LADDER");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::Zipline)) == "ZIPLINE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::MobLair)) == "MOB LAIR");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::MobPhantom)) == "MOB PHANTOM");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::MobKineticPsy)) ==
         "MOB KINETIC/PSY");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::MobHeavyBoss)) ==
         "MOB BEHEMOTH");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::BiomeAnchor)) == "BIOME ANCHOR");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::EmpTransformer)) == "EMP TRANSFORMER");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::ArcanePortal)) == "ARCANE PORTAL");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::RiftBossLair)) == "RIFT BOSS LAIR");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::WildlifePreyZone)) ==
         "WILDLIFE PREY ZONE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::WildlifePredatorDen)) ==
         "PREDATOR DEN");

  // Step-18 wildlife brushes occupy the two trailing enum slots.
  assert(static_cast<int>(ScenarioPropKind::RiftBossLair) == 21);
  assert(static_cast<int>(ScenarioPropKind::WildlifePreyZone) == 22);
  assert(static_cast<int>(ScenarioPropKind::WildlifePredatorDen) == 23);

  ScenarioMapEditor editor;
  assert(editor.activeBrush() == ScenarioPropKind::ExplosiveBarrel);
  for (int i = 1; i <= 24; ++i) {
    editor.cycleBrush();
    assert(static_cast<int>(editor.activeBrush()) == (i % 24));
  }
  assert(editor.activeBrush() == ScenarioPropKind::ExplosiveBarrel);

  // Brushes 12..21 are individually selectable and round-trip cleanly.
  const auto ladder_kind = static_cast<ScenarioPropKind>(12u);
  const auto zipline_kind = static_cast<ScenarioPropKind>(13u);
  assert(ladder_kind == ScenarioPropKind::Ladder);
  assert(zipline_kind == ScenarioPropKind::Zipline);
  editor.setBrush(ScenarioPropKind::Ladder);
  assert(editor.activeBrush() == ScenarioPropKind::Ladder);
  editor.setBrush(ScenarioPropKind::Zipline);
  assert(editor.activeBrush() == ScenarioPropKind::Zipline);
  editor.setBrush(ScenarioPropKind::MobLair);
  assert(editor.activeBrush() == ScenarioPropKind::MobLair);
  editor.setBrush(ScenarioPropKind::MobPhantom);
  assert(editor.activeBrush() == ScenarioPropKind::MobPhantom);
  editor.setBrush(ScenarioPropKind::MobKineticPsy);
  assert(editor.activeBrush() == ScenarioPropKind::MobKineticPsy);
  editor.setBrush(ScenarioPropKind::MobHeavyBoss);
  assert(editor.activeBrush() == ScenarioPropKind::MobHeavyBoss);
  editor.setBrush(ScenarioPropKind::BiomeAnchor);
  assert(editor.activeBrush() == ScenarioPropKind::BiomeAnchor);
  editor.setBrush(ScenarioPropKind::EmpTransformer);
  assert(editor.activeBrush() == ScenarioPropKind::EmpTransformer);
  editor.setBrush(ScenarioPropKind::ArcanePortal);
  assert(editor.activeBrush() == ScenarioPropKind::ArcanePortal);
  editor.setBrush(ScenarioPropKind::RiftBossLair);
  assert(editor.activeBrush() == ScenarioPropKind::RiftBossLair);
  editor.setBrush(ScenarioPropKind::WildlifePreyZone);
  assert(editor.activeBrush() == ScenarioPropKind::WildlifePreyZone);
  editor.setBrush(ScenarioPropKind::WildlifePredatorDen);
  assert(editor.activeBrush() == ScenarioPropKind::WildlifePredatorDen);

  // Every one of the 24 brushes is reachable through cycleBrush() in enum order
  // and reports a distinct, non-empty label.
  editor.setBrush(ScenarioPropKind::ExplosiveBarrel);
  std::vector<std::string> brush_labels;
  brush_labels.push_back(scenarioPropKindName(editor.activeBrush()));
  for (int i = 1; i <= 24; ++i) {
    editor.cycleBrush();
    const std::string label = scenarioPropKindName(editor.activeBrush());
    assert(!label.empty());
    assert(label != "UNKNOWN PROP");
    if (i < 24) {
      assert(std::find(brush_labels.begin(), brush_labels.end(), label) ==
             brush_labels.end());
      brush_labels.push_back(label);
    }
  }
  assert(editor.activeBrush() == ScenarioPropKind::ExplosiveBarrel);
  assert(brush_labels.size() == 24u);

  std::printf(
      "[PASS] scenarioPropKindName and cycleBrush wrapping across all 24 prop kinds\n");
}

void testScenarioMapEditorRoundtripAndErrors() {
  ScenarioMapEditor editor;
  editor.clear();
  editor.setEnabled(true);
  assert(editor.isEnabled());
  assert(editor.objectCount() == 0u);

  PlacedScenarioObject removed{};
  assert(!editor.undoLast(&removed));

  struct Expected {
    ScenarioPropKind kind;
    Vec3 pos;
    double yaw;
    std::uint16_t subtype;
    std::string label;
  };

  const std::vector<Expected> expected = {
      {ScenarioPropKind::ExplosiveBarrel, {2.0, 0.0, -3.5}, 0.25, 1, "barrel_a"},
      {ScenarioPropKind::VaultFence, {-4.5, 0.0, 6.25}, 1.5707963267948966, 2,
       "fence \"north\"\\gate"},
      {ScenarioPropKind::SupplyCrate, {0.75, 0.05, 1.25}, -0.5, 3, "crate_main"},
      {ScenarioPropKind::GroundWeapon, {1.5, 0.15, -2.0}, 0.7853981633974483, 3, "dmr_drop"},
      {ScenarioPropKind::HazardPocket, {8.25, 0.0, 4.0}, -1.25, 2, "hazard_east"},
      {ScenarioPropKind::BotSpawn, {-7.0, 0.0, -8.0}, 3.1415926535897932, 4, "spawn_west"},
      {ScenarioPropKind::SafeZoneAnchor, {10.0, 0.1, -10.0}, 0.0, 0, "safe_zone_alpha"},
      {ScenarioPropKind::InteractiveDoor, {5.5, 0.0, 3.75}, 1.0, 7, "door_main\nline2"},
      {ScenarioPropKind::Ladder, {-6.5, 0.0, -9.0}, 0.5, 4, "ladder_west"},
      {ScenarioPropKind::MobLair, {-8.0, 0.0, 7.5}, 0.25, 1, "lair_alpha"},
      {ScenarioPropKind::MobPhantom, {6.25, 0.0, -5.5}, -0.5, 2, "phantom_nest"},
      {ScenarioPropKind::MobKineticPsy, {-3.5, 0.0, 2.25}, 1.5, 3, "kinetic_psy_yard"},
      {ScenarioPropKind::MobHeavyBoss, {12.0, 0.0, 12.0}, 3.0, 4, "behemoth_throne"},
      {ScenarioPropKind::Zipline, {4.5, 2.4, 3.5}, -0.75, 12, "zip_courtyard"},
  };

  std::vector<PlacedScenarioObject> placed;
  for (const Expected& exp : expected) {
    const PlacedScenarioObject obj =
        editor.placeAt(exp.kind, exp.pos, exp.yaw, exp.subtype, exp.label);
    placed.push_back(obj);
  }
  assert(editor.objectCount() == 14u);

  // Undo last object and re-place to verify undoLast semantics.
  assert(editor.undoLast(&removed));
  assert(removed.object_id == placed.back().object_id);
  assert(removed.kind == ScenarioPropKind::Zipline);
  assert(removed.label == expected.back().label);
  assert(editor.objectCount() == 13u);

  const PlacedScenarioObject re_added =
      editor.placeAt(expected.back().kind,
                     expected.back().pos,
                     expected.back().yaw,
                     expected.back().subtype,
                     expected.back().label);
  placed.back() = re_added;
  assert(editor.objectCount() == 14u);

  // Roundtrip toJson -> fromJson losslessly.
  const std::string map_json = editor.toJson("sector_7_arena");
  assert(map_json.find("\"version\": 1") != std::string::npos);
  assert(map_json.find("\"map_name\": \"sector_7_arena\"") != std::string::npos);
  assert(map_json.find("\"objects\": [") != std::string::npos);
  assert(map_json.find("\"mob_lair\"") != std::string::npos);
  assert(map_json.find("\"mob_phantom\"") != std::string::npos);
  assert(map_json.find("\"mob_kinetic_psy\"") != std::string::npos);
  assert(map_json.find("\"mob_heavy_boss\"") != std::string::npos);

  ScenarioMapEditor loaded;
  loaded.clear();
  std::string why;
  assert(loaded.fromJson(map_json, &why));
  assert(why.empty());
  assert(loaded.objectCount() == editor.objectCount());

  for (std::size_t i = 0; i < placed.size(); ++i) {
    const PlacedScenarioObject& a = placed[i];
    const PlacedScenarioObject& b = loaded.objects()[i];
    assert(a.object_id == b.object_id);
    assert(a.kind == b.kind);
    assert(nearlyEqual(a.position.x, b.position.x, 1e-6));
    assert(nearlyEqual(a.position.y, b.position.y, 1e-6));
    assert(nearlyEqual(a.position.z, b.position.z, 1e-6));
    assert(nearlyEqual(a.yaw_rad, b.yaw_rad, 1e-6));
    assert(a.subtype == b.subtype);
    assert(a.label == b.label);
  }

  // Deterministic output: re-serializing loaded map produces identical JSON.
  assert(loaded.toJson("sector_7_arena") == map_json);

  // next_id_ was advanced past max_id so newly placed objects never collide.
  const std::uint32_t max_id_before = placed.back().object_id;
  const PlacedScenarioObject next_obj =
      loaded.placeAt(ScenarioPropKind::BotSpawn, {1.0, 0.0, 1.0});
  assert(next_obj.object_id == max_id_before + 1u);

  // Malformed JSON rejection with clear error message and no state corruption.
  ScenarioMapEditor guard;
  guard.placeAt(ScenarioPropKind::SafeZoneAnchor, {0.0, 0.0, 0.0}, 0.0, 0, "keep_me");
  const std::size_t guard_count_before = guard.objectCount();

  const std::vector<std::string> bad_inputs = {
      "",
      "{",
      "{\"version\": 1, \"objects\": [",
      "[]",
      "{\"version\": 1}",
      "{\"version\": 2, \"objects\": []}",
      "{\"version\": 1, \"objects\": [{\"id\": 1, \"kind\": \"not_a_prop\", \"x\": 0, \"y\": 0, "
      "\"z\": 0}]}",
      "{\"version\": 1, \"objects\": [{\"id\": 1, \"kind\": \"bot_spawn\", \"x\": \"bad\", "
      "\"y\": 0, \"z\": 0}]}",
      "{\"version\": 1, \"objects\": [{\"id\": 0, \"kind\": \"bot_spawn\", \"x\": 0, \"y\": 0, "
      "\"z\": 0}]}",
      "{\"version\": 1, \"objects\": [{\"id\": 1, \"kind\": 24, \"x\": 0, \"y\": 0, "
      "\"z\": 0}]}",
      "{\"version\": 1, \"objects\": [{\"id\": 1, \"kind\": 999, \"x\": 0, \"y\": 0, "
      "\"z\": 0}]}",
  };

  for (const std::string& bad : bad_inputs) {
    std::string err;
    assert(!guard.fromJson(bad, &err));
    assert(!err.empty());
    assert(guard.objectCount() == guard_count_before);
  }

  std::printf("[PASS] ScenarioMapEditor place, undo, JSON roundtrip, and error rejection\n");
}

/**
 * Step 18: the two wildlife brushes serialize with stable symbolic keys, survive
 * a numeric payload round-trip, and stay strictly inside the new kind bounds.
 */
void testWildlifeBrushesJsonRoundtrip() {
  ScenarioMapEditor editor;
  editor.clear();
  editor.setBrush(ScenarioPropKind::WildlifePreyZone);

  const PlacedScenarioObject prey = editor.placeAt(
      ScenarioPropKind::WildlifePreyZone, {14.25, 0.0, -6.5}, 0.375, 3, "prey_meadow_north");
  const PlacedScenarioObject den = editor.placeAt(
      ScenarioPropKind::WildlifePredatorDen, {-9.75, 0.0, 12.25}, -1.25, 1, "predator_den_west");
  assert(prey.kind == ScenarioPropKind::WildlifePreyZone);
  assert(den.kind == ScenarioPropKind::WildlifePredatorDen);
  assert(editor.objectCount() == 2u);

  // Pretty JSON uses the readable symbolic keys.
  const std::string map_json = editor.toJson("wildlife_sector");
  assert(map_json.find("\"wildlife_prey_zone\"") != std::string::npos);
  assert(map_json.find("\"wildlife_predator_den\"") != std::string::npos);

  ScenarioMapEditor loaded;
  std::string why;
  assert(loaded.fromJson(map_json, &why));
  assert(why.empty());
  assert(loaded.objectCount() == 2u);
  assert(loaded.objects()[0].kind == ScenarioPropKind::WildlifePreyZone);
  assert(loaded.objects()[1].kind == ScenarioPropKind::WildlifePredatorDen);
  assert(nearlyEqual(loaded.objects()[0].position.x, 14.25));
  assert(nearlyEqual(loaded.objects()[1].position.z, 12.25));
  assert(loaded.objects()[0].label == "prey_meadow_north");
  assert(loaded.objects()[1].label == "predator_den_west");
  assert(loaded.toJson("wildlife_sector") == map_json);

  // Compact share payload round-trips identically.
  const std::string compact = editor.exportCompactJson("wildlife_sector");
  assert(compact.find('\n') == std::string::npos);
  assert(compact.find("\"wildlife_prey_zone\"") != std::string::npos);
  ScenarioMapEditor compact_loaded;
  std::size_t compact_count = 0u;
  assert(compact_loaded.importScenarioJson(compact, &compact_count, &why));
  assert(compact_count == 2u);
  assert(compact_loaded.objects()[0].kind == ScenarioPropKind::WildlifePreyZone);
  assert(compact_loaded.objects()[1].kind == ScenarioPropKind::WildlifePredatorDen);

  // Numeric payloads 22 and 23 now resolve to the wildlife brushes...
  const std::string numeric =
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":22,\"x\":0,\"y\":0,\"z\":0},"
      "{\"id\":2,\"kind\":23,\"x\":1,\"y\":0,\"z\":1}]}";
  ScenarioMapEditor numeric_loaded;
  std::size_t numeric_count = 0u;
  assert(numeric_loaded.importScenarioJson(numeric, &numeric_count, &why));
  assert(numeric_count == 2u);
  assert(numeric_loaded.objects()[0].kind == ScenarioPropKind::WildlifePreyZone);
  assert(numeric_loaded.objects()[1].kind == ScenarioPropKind::WildlifePredatorDen);

  // ...while 24 (one past the last kind) is still rejected without corruption.
  ScenarioMapEditor guard;
  guard.placeAt(ScenarioPropKind::WildlifePreyZone, {0.0, 0.0, 0.0}, 0.0, 0, "keep_me");
  std::string err;
  assert(!guard.fromJson(
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":24,\"x\":0,\"y\":0,\"z\":0}]}", &err));
  assert(!err.empty());
  assert(guard.objectCount() == 1u);
  assert(guard.objects()[0].kind == ScenarioPropKind::WildlifePreyZone);

  std::printf("[PASS] Step-18 wildlife brush JSON roundtrip and kind bounds\n");
}

}  // namespace

int main() {
  testGunsmithInspectRotation();
  testGunsmithStatsAndHardpoints();
  testScenarioPropNamesAndBrush();
  testScenarioMapEditorRoundtripAndErrors();
  testWildlifeBrushesJsonRoundtrip();
  std::printf("map_editor_gunsmith_test passed\n");
  return 0;
}
