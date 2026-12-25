// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-12 coverage: scenario map editor import/export share JSON (pretty + compact),
// the three new security/turret/airdrop brushes, the 20-joint weapon mount bridge,
// and the ecosystem link status contract shared with sibling repositories.
// Step-16 extends the brush palette to 18 kinds (mob lair / phantom / kinetic-psy / behemoth).
// Step-17 adds four biome brushes; Step-18 adds wildlife prey zones and predator dens (24 kinds).

#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "adapters/ecosystem_bridges.hpp"
#include "gameplay/dev_sandbox_and_anim.hpp"
#include "gameplay/map_editor_and_gunsmith.hpp"

// Mirrors the build switch so the link-status assertions compile without the flag set.
#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

namespace {

using namespace shooter;
using namespace shooter::adapters;
using namespace shooter::gameplay;

constexpr double kTolerance = 1e-9;

bool nearlyEqual(double a, double b, double eps = 1e-9) {
  return std::abs(a - b) <= eps;
}

bool isFiniteVec(const Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// ---------------------------------------------------------------------------
// Scenario map editor: all 24 prop kinds, brush cycling, readable names.
// ---------------------------------------------------------------------------

void testAllEighteenPropKindsAndBrushCycle() {
  // Names must cover every enum value with an unambiguous upper-case label.
  assert(std::string(scenarioPropKindName(ScenarioPropKind::ExplosiveBarrel)) ==
         "EXPLOSIVE BARREL");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::VaultFence)) == "VAULT FENCE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::SupplyCrate)) == "SUPPLY CRATE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::GroundWeapon)) == "GROUND WEAPON");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::HazardPocket)) == "HAZARD POCKET");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::BotSpawn)) == "BOT SPAWN");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::SafeZoneAnchor)) == "SAFE ZONE");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::InteractiveDoor)) ==
         "SECURITY DOOR");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::SecurityCamera)) ==
         "SECURITY CAMERA");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::AutoTurret)) == "AUTO TURRET");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::AirdropPad)) == "AIRDROP PAD");
  assert(std::string(scenarioPropKindName(ScenarioPropKind::TacticalWindow)) == "WINDOW COVER");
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

  // cycleBrush() must walk 0..23 and wrap back to ExplosiveBarrel after 24 steps.
  ScenarioMapEditor editor;
  assert(editor.activeBrush() == ScenarioPropKind::ExplosiveBarrel);
  for (int step = 1; step <= 24; ++step) {
    editor.cycleBrush();
    assert(static_cast<int>(editor.activeBrush()) == (step % 24));
  }
  assert(editor.activeBrush() == ScenarioPropKind::ExplosiveBarrel);

  // Every brush kind can be selected explicitly and placed.
  for (int raw_kind = 0; raw_kind <= 23; ++raw_kind) {
    const auto kind = static_cast<ScenarioPropKind>(static_cast<std::uint8_t>(raw_kind));
    editor.setBrush(kind);
    assert(editor.activeBrush() == kind);
    const PlacedScenarioObject placed = editor.placeAt(
        kind,
        Vec3{static_cast<double>(raw_kind) + 0.25, 0.0, -static_cast<double>(raw_kind) - 0.5},
        0.125 * static_cast<double>(raw_kind),
        static_cast<std::uint16_t>(raw_kind),
        std::string("prop_") + std::to_string(raw_kind));
    assert(placed.kind == kind);
    assert(placed.subtype == static_cast<std::uint16_t>(raw_kind));
  }
  assert(editor.objectCount() == 24u);

  // Step-12 brushes are individually addressable and keep their own labels.
  const PlacedScenarioObject cam =
      editor.placeAt(ScenarioPropKind::SecurityCamera, {12.0, 2.5, -4.0}, 0.75, 3, "cam_lobby");
  const PlacedScenarioObject turret =
      editor.placeAt(ScenarioPropKind::AutoTurret, {-6.5, 0.0, 8.25}, -1.5, 2, "turret_roof");
  const PlacedScenarioObject pad =
      editor.placeAt(ScenarioPropKind::AirdropPad, {0.0, 0.0, -18.0}, 0.0, 1, "pad_alpha");

  assert(cam.kind == ScenarioPropKind::SecurityCamera);
  assert(turret.kind == ScenarioPropKind::AutoTurret);
  assert(pad.kind == ScenarioPropKind::AirdropPad);
  assert(cam.position.y == 2.5);
  assert(cam.label == "cam_lobby");
  assert(turret.position.x == -6.5);
  assert(turret.label == "turret_roof");
  assert(pad.position.z == -18.0);
  assert(pad.label == "pad_alpha");
  assert(editor.objectCount() == 27u);

  // Step-15 brushes: steel ladders and tactical ziplines.
  const PlacedScenarioObject ladder =
      editor.placeAt(ScenarioPropKind::Ladder, {-6.5, 0.0, -9.0}, 0.5, 4, "ladder_west");
  const PlacedScenarioObject zipline =
      editor.placeAt(ScenarioPropKind::Zipline, {4.5, 2.4, 3.5}, -0.75, 3, "zip_courtyard");
  assert(ladder.kind == ScenarioPropKind::Ladder);
  assert(zipline.kind == ScenarioPropKind::Zipline);
  assert(ladder.label == "ladder_west");
  assert(zipline.label == "zip_courtyard");
  assert(nearlyEqual(ladder.position.y, 0.0, kTolerance));
  assert(nearlyEqual(zipline.position.y, 2.4, kTolerance));
  assert(editor.objectCount() == 29u);

  // Step-16 brushes: anomalous mob lairs and archetype spawners.
  const PlacedScenarioObject lair =
      editor.placeAt(ScenarioPropKind::MobLair, {-8.0, 0.0, 7.5}, 0.25, 1, "lair_alpha");
  const PlacedScenarioObject phantom =
      editor.placeAt(ScenarioPropKind::MobPhantom, {6.25, 0.0, -5.5}, -0.5, 2, "phantom_nest");
  const PlacedScenarioObject kin_psy =
      editor.placeAt(ScenarioPropKind::MobKineticPsy, {-3.5, 0.0, 2.25}, 1.5, 3, "kinetic_psy");
  const PlacedScenarioObject boss =
      editor.placeAt(ScenarioPropKind::MobHeavyBoss, {12.0, 0.0, 12.0}, 3.0, 4, "behemoth");
  assert(lair.kind == ScenarioPropKind::MobLair);
  assert(phantom.kind == ScenarioPropKind::MobPhantom);
  assert(kin_psy.kind == ScenarioPropKind::MobKineticPsy);
  assert(boss.kind == ScenarioPropKind::MobHeavyBoss);
  assert(lair.label == "lair_alpha");
  assert(phantom.label == "phantom_nest");
  assert(kin_psy.label == "kinetic_psy");
  assert(boss.label == "behemoth");
  assert(editor.objectCount() == 33u);

  // Step-18 brushes: wildlife prey zones and predator dens author the natural
  // forest food chain next to the anomalous mob lairs.
  const PlacedScenarioObject prey_zone = editor.placeAt(
      ScenarioPropKind::WildlifePreyZone, {14.25, 0.0, -6.5}, 0.375, 3, "prey_meadow");
  const PlacedScenarioObject predator_den = editor.placeAt(
      ScenarioPropKind::WildlifePredatorDen, {-9.75, 0.0, 12.25}, -1.25, 1, "den_west");
  assert(prey_zone.kind == ScenarioPropKind::WildlifePreyZone);
  assert(predator_den.kind == ScenarioPropKind::WildlifePredatorDen);
  assert(prey_zone.label == "prey_meadow");
  assert(predator_den.label == "den_west");
  assert(nearlyEqual(prey_zone.position.x, 14.25, kTolerance));
  assert(nearlyEqual(predator_den.position.z, 12.25, kTolerance));
  assert(editor.objectCount() == 35u);

  std::printf("[PASS] 24 scenario prop kinds, brush cycling, and Step-12..18 brush placement\n");
}

// ---------------------------------------------------------------------------
// Compact share JSON: single line, no newlines, lossless round-trip.
// ---------------------------------------------------------------------------

void testCompactJsonExportImportRoundtrip() {
  ScenarioMapEditor source;
  source.clear();

  struct Expected {
    ScenarioPropKind kind;
    Vec3 pos;
    double yaw;
    std::uint16_t subtype;
    std::string label;
  };

  // Coordinates are grid-aligned (0.25 m on XZ, 0.05 m on Y) so snapping is lossless.
  const std::vector<Expected> expected = {
      {ScenarioPropKind::ExplosiveBarrel, {1.25, 0.0, -3.5}, 0.25, 1, "barrel_a"},
      {ScenarioPropKind::VaultFence, {-4.5, 0.0, 6.25}, 1.5707963267948966, 2,
       "fence \"north\"\\gate"},
      {ScenarioPropKind::SupplyCrate, {0.75, 0.05, 1.25}, -0.5, 3, "crate_main"},
      {ScenarioPropKind::GroundWeapon, {1.5, 0.15, -2.0}, 0.7853981633974483, 5, "shotgun_drop"},
      {ScenarioPropKind::HazardPocket, {8.25, 0.0, 4.0}, -1.25, 2, "hazard_east"},
      {ScenarioPropKind::BotSpawn, {-7.0, 0.0, -8.0}, 3.1415926535897932, 4, "spawn_west"},
      {ScenarioPropKind::SafeZoneAnchor, {10.0, 0.1, -10.0}, 0.0, 0, "safe_zone_alpha"},
      {ScenarioPropKind::InteractiveDoor, {5.5, 0.0, 3.75}, 1.0, 7, "door_main\nline2"},
      {ScenarioPropKind::SecurityCamera, {3.25, 3.2, -6.5}, 2.25, 11, "cctv_atrium"},
      {ScenarioPropKind::AutoTurret, {-2.5, 0.0, 12.75}, -0.35, 12, "turret_north"},
      {ScenarioPropKind::AirdropPad, {0.0, 0.0, -18.0}, 0.5, 13, "pad_rooftop"},
      {ScenarioPropKind::Ladder, {-6.5, 0.0, -9.0}, 0.5, 4, "ladder_west"},
      {ScenarioPropKind::Zipline, {4.5, 2.4, 3.5}, -0.75, 3, "zip_courtyard"},
      {ScenarioPropKind::MobLair, {-8.0, 0.0, 7.5}, 0.25, 1, "lair_alpha"},
      {ScenarioPropKind::MobPhantom, {6.25, 0.0, -5.5}, -0.5, 2, "phantom_nest"},
      {ScenarioPropKind::MobKineticPsy, {-3.5, 0.0, 2.25}, 1.5, 3, "kinetic_psy"},
      {ScenarioPropKind::MobHeavyBoss, {12.0, 0.0, 12.0}, 3.0, 4, "behemoth"},
      {ScenarioPropKind::WildlifePreyZone, {14.25, 0.0, -6.5}, 0.375, 3, "prey_meadow"},
      {ScenarioPropKind::WildlifePredatorDen, {-9.75, 0.0, 12.25}, -1.25, 1, "den_west"},
  };

  for (const Expected& exp : expected) {
    source.placeAt(exp.kind, exp.pos, exp.yaw, exp.subtype, exp.label);
  }
  assert(source.objectCount() == expected.size());

  const std::string compact = source.exportCompactJson("sector_7_arena");
  assert(compact.find('\n') == std::string::npos);
  assert(compact.find('\r') == std::string::npos);
  assert(compact.rfind("{\"version\":1", 0u) == 0u);
  assert(compact.find("\"map_name\":\"sector_7_arena\"") != std::string::npos);
  assert(compact.find("\"security_camera\"") != std::string::npos);
  assert(compact.find("\"auto_turret\"") != std::string::npos);
  assert(compact.find("\"airdrop_pad\"") != std::string::npos);
  assert(compact.find("\"ladder\"") != std::string::npos);
  assert(compact.find("\"zipline\"") != std::string::npos);
  assert(compact.find("\"mob_lair\"") != std::string::npos);
  assert(compact.find("\"mob_phantom\"") != std::string::npos);
  assert(compact.find("\"mob_kinetic_psy\"") != std::string::npos);
  assert(compact.find("\"mob_heavy_boss\"") != std::string::npos);
  assert(compact.find("\"wildlife_prey_zone\"") != std::string::npos);
  assert(compact.find("\"wildlife_predator_den\"") != std::string::npos);

  // Deterministic: two exports of the same editor state are byte-identical.
  assert(source.exportCompactJson("sector_7_arena") == compact);

  // Empty maps still emit a valid single-line document.
  ScenarioMapEditor empty;
  const std::string empty_json = empty.exportCompactJson("empty_map");
  assert(empty_json == "{\"version\":1,\"map_name\":\"empty_map\",\"objects\":[]}");
  assert(empty_json.find('\n') == std::string::npos);

  // Round-trip through importScenarioJson.
  ScenarioMapEditor loaded;
  loaded.clear();
  std::size_t loaded_count = 0u;
  std::string why = "stale error text";
  assert(loaded.importScenarioJson(compact, &loaded_count, &why));
  assert(why.empty());
  assert(loaded_count == expected.size());
  assert(loaded.objectCount() == expected.size());

  for (std::size_t i = 0; i < expected.size(); ++i) {
    const PlacedScenarioObject& a = source.objects()[i];
    const PlacedScenarioObject& b = loaded.objects()[i];
    assert(a.object_id == b.object_id);
    assert(a.kind == b.kind);
    assert(b.kind == expected[i].kind);
    assert(nearlyEqual(a.position.x, b.position.x, kTolerance));
    assert(nearlyEqual(a.position.y, b.position.y, kTolerance));
    assert(nearlyEqual(a.position.z, b.position.z, kTolerance));
    assert(nearlyEqual(a.position.x, expected[i].pos.x, kTolerance));
    assert(nearlyEqual(a.position.y, expected[i].pos.y, kTolerance));
    assert(nearlyEqual(a.position.z, expected[i].pos.z, kTolerance));
    assert(nearlyEqual(a.yaw_rad, b.yaw_rad, kTolerance));
    assert(nearlyEqual(a.yaw_rad, expected[i].yaw, 1e-9));
    assert(a.subtype == b.subtype);
    assert(a.subtype == expected[i].subtype);
    assert(a.label == b.label);
    assert(a.label == expected[i].label);
  }

  // Compact payload survives a pretty re-serialize and a second compact export.
  assert(loaded.toJson("sector_7_arena").find("\"map_name\": \"sector_7_arena\"") !=
         std::string::npos);
  const std::string re_export = loaded.exportCompactJson("sector_7_arena");
  assert(re_export == compact);

  ScenarioMapEditor reloaded;
  std::size_t reloaded_count = 0u;
  assert(reloaded.importScenarioJson(re_export, &reloaded_count));
  assert(reloaded_count == expected.size());

  std::printf("[PASS] exportCompactJson (0 newlines) -> importScenarioJson lossless round-trip\n");
}


// ---------------------------------------------------------------------------
// Pretty JSON, compact JSON with surrounding whitespace, and numeric kinds.
// ---------------------------------------------------------------------------

void testPrettyAndCompactParsingVariants() {
  ScenarioMapEditor pretty;
  pretty.placeAt(ScenarioPropKind::SecurityCamera, {2.0, 1.5, -2.0}, 0.4, 1, "cam_pretty");
  pretty.placeAt(ScenarioPropKind::AutoTurret, {4.0, 0.0, -4.0}, -0.4, 2, "turret_pretty");
  const std::string pretty_json = pretty.toJson("pretty_map");
  assert(pretty_json.find('\n') != std::string::npos);

  ScenarioMapEditor from_pretty;
  std::size_t pretty_count = 0u;
  assert(from_pretty.importScenarioJson(pretty_json, &pretty_count));
  assert(pretty_count == 2u);
  assert(from_pretty.objects()[0].kind == ScenarioPropKind::SecurityCamera);
  assert(from_pretty.objects()[1].kind == ScenarioPropKind::AutoTurret);

  // Tolerates optional whitespace around ':' and ',' plus tabs and newlines.
  const std::string spaced =
      "{\n\t\"version\" : 1 ,\n\t\"map_name\" : \"spaced\" ,\n\t\"objects\" : [\n"
      "\t\t{ \"id\" : 1 , \"kind\" : \"security_camera\" , \"x\" : 1 , \"y\" : 2 , \"z\" : 3 ,"
      " \"yaw\" : 0.5 , \"subtype\" : 9 , \"label\" : \"cam_spaced\" } ,\n"
      "\t\t{ \"id\" : 2 , \"kind\" : \"airdrop_pad\" , \"x\" : -1 , \"y\" : 0 , \"z\" : -9 }\n"
      "\t]\n}\n";
  ScenarioMapEditor from_spaced;
  std::size_t spaced_count = 0u;
  assert(from_spaced.importScenarioJson(spaced, &spaced_count));
  assert(spaced_count == 2u);
  assert(from_spaced.objects()[0].kind == ScenarioPropKind::SecurityCamera);
  assert(from_spaced.objects()[0].label == "cam_spaced");
  assert(from_spaced.objects()[1].kind == ScenarioPropKind::AirdropPad);
  assert(from_spaced.objects()[1].yaw_rad == 0.0);
  assert(from_spaced.objects()[1].subtype == 0u);

  // Numeric enum kinds 0..23 are accepted (brush payload index form).
  std::string numeric = "{\"version\":1,\"objects\":[";
  for (int k = 0; k <= 23; ++k) {
    if (k != 0) {
      numeric += ",";
    }
    numeric += "{\"id\":" + std::to_string(k + 1) + ",\"kind\":" + std::to_string(k) +
               ",\"x\":0,\"y\":0,\"z\":0}";
  }
  numeric += "]}";
  ScenarioMapEditor from_numeric;
  std::size_t numeric_count = 0u;
  assert(from_numeric.importScenarioJson(numeric, &numeric_count));
  assert(numeric_count == 24u);
  for (int k = 0; k <= 23; ++k) {
    assert(static_cast<int>(from_numeric.objects()[static_cast<std::size_t>(k)].kind) == k);
  }

  std::printf("[PASS] fromJson accepts pretty, compact, spaced, and numeric-kind payloads\n");
}

// ---------------------------------------------------------------------------
// Malformed JSON rejection must not corrupt already placed objects.
// ---------------------------------------------------------------------------

void testMalformedJsonRejectionKeepsState() {
  ScenarioMapEditor guard;
  guard.placeAt(ScenarioPropKind::SafeZoneAnchor, {0.0, 0.0, 0.0}, 0.0, 0, "keep_me");
  guard.placeAt(ScenarioPropKind::AutoTurret, {4.0, 0.0, 4.0}, 0.5, 2, "keep_turret");
  const std::size_t count_before = guard.objectCount();
  assert(count_before == 2u);

  const std::vector<std::string> bad_inputs = {
      "",
      "   ",
      "{",
      "{\"version\":1,\"objects\":[",
      "{\"version\":1,\"objects\":[]} trailing",
      "[]",
      "null",
      "{\"version\":1}",
      "{\"version\":2,\"objects\":[]}",
      "{\"version\":1,\"objects\":{}}",
      "{\"version\":1,\"objects\":[42]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":\"not_a_prop\",\"x\":0,\"y\":0,\"z\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":24,\"x\":0,\"y\":0,\"z\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":-1,\"x\":0,\"y\":0,\"z\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":true,\"x\":0,\"y\":0,\"z\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":\"auto_turret\",\"x\":\"bad\",\"y\":0,"
      "\"z\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":0,\"kind\":\"auto_turret\",\"x\":0,\"y\":0,\"z\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":\"auto_turret\",\"x\":0,\"y\":0}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":\"security_camera\",\"x\":0,\"y\":0,"
      "\"z\":0,\"subtype\":70000}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":\"airdrop_pad\",\"x\":0,\"y\":0,\"z\":0,"
      "\"label\":5}]}",
      "{\"version\":1,\"objects\":[{\"id\":1,\"kind\":\"airdrop_pad\",\"x\":1e999,\"y\":0,"
      "\"z\":0}]}",
  };

  for (const std::string& bad : bad_inputs) {
    std::string err;
    std::size_t loaded = 123u;
    assert(!guard.importScenarioJson(bad, &loaded, &err));
    assert(!err.empty());
    assert(loaded == 0u);
    // Existing objects survive every rejected import untouched.
    assert(guard.objectCount() == count_before);
    assert(guard.objects()[0].label == "keep_me");
    assert(guard.objects()[1].label == "keep_turret");
    assert(guard.objects()[1].kind == ScenarioPropKind::AutoTurret);

    // fromJson() reports the same failure without touching state.
    std::string why_direct;
    assert(!guard.fromJson(bad, &why_direct));
    assert(!why_direct.empty());
    assert(guard.objectCount() == count_before);
  }

  // A later valid import still succeeds and replaces state cleanly.
  ScenarioMapEditor replacement;
  replacement.placeAt(ScenarioPropKind::AirdropPad, {1.0, 0.0, 1.0}, 0.0, 0, "only_pad");
  std::size_t replaced_count = 0u;
  std::string why;
  assert(guard.importScenarioJson(replacement.exportCompactJson("replacement"),
                                  &replaced_count,
                                  &why));
  assert(why.empty());
  assert(replaced_count == 1u);
  assert(guard.objectCount() == 1u);
  assert(guard.objects()[0].kind == ScenarioPropKind::AirdropPad);

  std::printf("[PASS] malformed JSON rejected with non-empty reason and no state corruption\n");
}

// ---------------------------------------------------------------------------
// 20-joint skeleton -> WeaponMountSlot world anchors across all stances.
// ---------------------------------------------------------------------------

struct BodyFrame {
  Vec3 forward{};
  Vec3 right{};
};

BodyFrame bodyFrame(double yaw_rad) {
  BodyFrame frame{};
  frame.forward = Vec3{-std::sin(yaw_rad), 0.0, -std::cos(yaw_rad)};
  frame.right = Vec3{std::cos(yaw_rad), 0.0, -std::sin(yaw_rad)};
  return frame;
}

// Expected anchor: torso/thorax joint plus the mount local offset rotated by yaw
// around +Y (local +X right, +Y up, -Z forward).
Vec3 expectedMountWorld(const Vec3& anchor, double yaw_rad, const WeaponMountTransform& xf) {
  const double c = std::cos(yaw_rad);
  const double s = std::sin(yaw_rad);
  return anchor + Vec3{
                      xf.local_offset.x * c + xf.local_offset.z * s,
                      xf.local_offset.y,
                      -xf.local_offset.x * s + xf.local_offset.z * c,
                  };
}

void testWeaponMountWorldPositions() {
  BodySimRigAdapter rig;
  ArticulatedPose20 pose{};
  pose.walk_phase_rad = 0.7;
  pose.walk_speed_norm = 0.6;
  pose.aim_elevation_rad = 0.25;
  pose.recoil_kick_rad = 0.05;
  pose.spine_pitch_rad = 0.06;
  rig.setArticulatedPose(pose);

  constexpr double kYaw = 0.83;
  // `CharacterProxyState::yaw_rad` is a float, so expectations must use the stored value.
  const double yaw = static_cast<double>(static_cast<float>(kYaw));
  const WeaponMountSlot slots[5] = {
      WeaponMountSlot::ActiveHands,
      WeaponMountSlot::BackLeft,
      WeaponMountSlot::BackRight,
      WeaponMountSlot::BackpackSide,
      WeaponMountSlot::ChestRig,
  };
  const Stance stances[3] = {Stance::Standing, Stance::Crouching, Stance::Prone};
  const char* stance_names[3] = {"Standing", "Crouching", "Prone"};

  const BodyFrame frame = bodyFrame(yaw);
  constexpr std::size_t kThoraxIndex = 2u;
  constexpr std::size_t kRightHandChainIndex = 9u;

  std::array<Vec3, 5> standing_mounts{};
  double standing_eye_y = 0.0;

  for (std::size_t s = 0; s < 3u; ++s) {
    CharacterProxyState state{};
    state.entity_id = 77u;
    state.position = {3.5, 0.0, -7.25};
    state.yaw_rad = static_cast<float>(kYaw);
    state.stance = stances[s];

    const auto joints = rig.computeJointPositions(state);
    for (const Vec3& p : joints) {
      assert(isFiniteVec(p));
    }
    assert(joints[kRightHandChainIndex].y > 0.0);

    std::array<Vec3, 5> mounts{};
    for (std::size_t i = 0; i < 5u; ++i) {
      mounts[i] = rig.computeWeaponMountWorldPos(state, slots[i]);
      assert(isFiniteVec(mounts[i]));
      // Repeated evaluation is deterministic.
      assert(distance(mounts[i], rig.computeWeaponMountWorldPos(state, slots[i])) == 0.0);
    }

    // ActiveHands rides the right-hand chain joint (index 9) with a zero local offset.
    assert(distance(mounts[0], joints[kRightHandChainIndex]) <= 1e-12);

    // Every holster socket is the thorax joint plus its rotated local offset.
    for (std::size_t i = 1; i < 5u; ++i) {
      const Vec3 want =
          expectedMountWorld(joints[kThoraxIndex], yaw, defaultMountTransform(slots[i]));
      assert(distance(mounts[i], want) <= 1e-12);
    }

    // Back Left and Back Right mirror each other across the torso mid-plane.
    const Vec3 back_left_rel = mounts[1] - joints[kThoraxIndex];
    const Vec3 back_right_rel = mounts[2] - joints[kThoraxIndex];
    const double back_left_lateral = dot(back_left_rel, frame.right);
    const double back_right_lateral = dot(back_right_rel, frame.right);
    assert(nearlyEqual(back_left_lateral, -0.18, 1e-12));
    assert(nearlyEqual(back_right_lateral, 0.18, 1e-12));
    assert(nearlyEqual(back_left_lateral + back_right_lateral, 0.0, 1e-12));
    assert(back_left_lateral * back_right_lateral < 0.0);
    // Both sit behind the thorax by the same depth and at the same height.
    assert(nearlyEqual(dot(back_left_rel, frame.forward), -0.19, 1e-12));
    assert(nearlyEqual(dot(back_right_rel, frame.forward), -0.19, 1e-12));
    assert(nearlyEqual(back_left_rel.y, back_right_rel.y, 1e-12));
    assert(nearlyEqual(mounts[1].y, mounts[2].y, 1e-12));

    // Chest rig sits in front of the thorax, slightly to the right.
    const Vec3 chest_rel = mounts[4] - joints[kThoraxIndex];
    assert(dot(chest_rel, frame.forward) > 0.20);
    assert(nearlyEqual(dot(chest_rel, frame.forward), 0.22, 1e-12));
    assert(nearlyEqual(dot(chest_rel, frame.right), 0.02, 1e-12));

    // Backpack side hangs outboard on the right side of the torso.
    const Vec3 pack_rel = mounts[3] - joints[kThoraxIndex];
    assert(nearlyEqual(dot(pack_rel, frame.right), 0.29, 1e-12));
    assert(dot(pack_rel, frame.forward) < 0.0);

    const double eye_y = rig.eyePosition(state).y;
    assert(std::isfinite(eye_y));

    if (s == 0u) {
      standing_mounts = mounts;
      standing_eye_y = eye_y;
      assert(standing_eye_y > 1.5);
    } else if (s == 2u) {
      // Prone keeps a low, still-usable eye line and drops every mount near the deck.
      assert(eye_y > 0.42 && eye_y < 0.56);
      assert(nearlyEqual(eye_y, 0.48, 1e-9));
      assert(nearlyEqual(eye_y, joints[4].y + 0.03, 1e-12));
      assert(eye_y < standing_eye_y - 0.9);
      for (std::size_t i = 0; i < 5u; ++i) {
        assert(mounts[i].y < standing_mounts[i].y);
        assert(mounts[i].y < 0.60);
      }
      // Lateral mount geometry is preserved: prone only lowers the body.
      const Vec3 prone_thorax = joints[kThoraxIndex];
      assert(nearlyEqual(dot(mounts[1] - prone_thorax, frame.right), -0.18, 1e-12));
      assert(nearlyEqual(dot(mounts[2] - prone_thorax, frame.right), 0.18, 1e-12));
      assert(dot(mounts[4] - prone_thorax, frame.forward) > 0.20);
    }

    std::printf("[PASS] weapon mounts (%s): hands=%.3f backL=%.3f backR=%.3f chest=%.3f eye=%.3f\n",
                stance_names[s],
                mounts[0].y,
                mounts[1].y,
                mounts[2].y,
                mounts[4].y,
                eye_y);
  }

  // Crouching lowers the eye below standing but keeps it above prone.
  CharacterProxyState crouch_state{};
  crouch_state.yaw_rad = static_cast<float>(kYaw);
  crouch_state.stance = Stance::Crouching;
  const double crouch_eye_y = rig.eyePosition(crouch_state).y;
  assert(crouch_eye_y > 0.56 && crouch_eye_y < standing_eye_y);

  // Yaw rotation is applied to the mount offsets (not just the anchor).
  CharacterProxyState yaw_a{};
  yaw_a.yaw_rad = 0.0f;
  CharacterProxyState yaw_b{};
  yaw_b.yaw_rad = 1.5707964f;
  const Vec3 chest_a = rig.computeWeaponMountWorldPos(yaw_a, WeaponMountSlot::ChestRig);
  const Vec3 chest_b = rig.computeWeaponMountWorldPos(yaw_b, WeaponMountSlot::ChestRig);
  assert(distance(chest_a, chest_b) > 0.1);
  const Vec3 thorax_a = rig.computeJointPositions(yaw_a)[kThoraxIndex];
  const Vec3 thorax_b = rig.computeJointPositions(yaw_b)[kThoraxIndex];
  assert(nearlyEqual(chest_a.x - thorax_a.x, 0.02, 1e-12));
  assert(nearlyEqual(chest_a.z - thorax_a.z, -0.22, 1e-12));
  assert(nearlyEqual(chest_b.x - thorax_b.x, -0.22, 1e-6));
  assert(nearlyEqual(chest_b.z - thorax_b.z, -0.02, 1e-6));

  std::printf("[PASS] computeWeaponMountWorldPos symmetry, chest-rig front bias, stance lowering\n");
}

// ---------------------------------------------------------------------------
// Ecosystem link status mirrors the compile-time bridge switches.
// ---------------------------------------------------------------------------

void testEcosystemLinkStatus() {
  const EcosystemLinkStatus status = queryEcosystemLinkStatus();

  assert(status.body_bridge_mode != nullptr);
  assert(status.material_bridge_mode != nullptr);

  const std::string body_mode(status.body_bridge_mode);
  const std::string material_mode(status.material_bridge_mode);
  assert(!body_mode.empty());
  assert(!material_mode.empty());

  assert(status.has_progressive_engine == (SH_HAS_PROGRESSIVE_ENGINE != 0));
  assert(status.has_body_simulator == (SH_HAS_BODY_SIMULATOR != 0));
  assert(status.has_material_simulator == (SH_HAS_MATERIAL_SIMULATOR != 0));

  assert(body_mode ==
         (status.has_body_simulator ? "LINKED_BODY_SIMULATOR" : "CLEAN_ROOM_PROXY_20"));
  assert(material_mode ==
         (status.has_material_simulator ? "LINKED_MATERIAL_SIMULATOR"
                                        : "CALIBRATED_SI_ADAPTER"));

  // Only the two documented bridge modes are ever reported.
  assert(body_mode == "LINKED_BODY_SIMULATOR" || body_mode == "CLEAN_ROOM_PROXY_20");
  assert(material_mode == "LINKED_MATERIAL_SIMULATOR" ||
         material_mode == "CALIBRATED_SI_ADAPTER");

  std::printf("[PASS] queryEcosystemLinkStatus engine=%d body=%s material=%s\n",
              status.has_progressive_engine ? 1 : 0,
              status.body_bridge_mode,
              status.material_bridge_mode);
}

}  // namespace

int main() {
  testAllEighteenPropKindsAndBrushCycle();
  testCompactJsonExportImportRoundtrip();
  testPrettyAndCompactParsingVariants();
  testMalformedJsonRejectionKeepsState();
  testWeaponMountWorldPositions();
  testEcosystemLinkStatus();
  std::printf("ecosystem_and_editor_io_test passed\n");
  return 0;
}
