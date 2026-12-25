// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/wildlife_and_hunting.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;

constexpr double kPi = 3.14159265358979323846;

// Wildlife tests park the Safe Zone far away so animals actually engage.
const Vec3 kFarZone{-900.0, 0.0, -900.0};

[[nodiscard]] bool near(double a, double b, double eps = 1e-6) noexcept {
  return std::fabs(a - b) <= eps;
}

[[nodiscard]] bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

[[nodiscard]] bool hasLogContaining(const std::vector<std::string>& logs,
                                    const std::string& needle) {
  for (const std::string& msg : logs) {
    if (msg.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] double horizontalDistance(const Vec3& a, const Vec3& b) noexcept {
  const double dx = a.x - b.x;
  const double dz = a.z - b.z;
  return std::sqrt(dx * dx + dz * dz);
}

[[nodiscard]] const WildlifeInstance* findAnimal(const WildlifeAndHuntingSystem& sys,
                                                 std::uint32_t animal_id) {
  for (const WildlifeInstance& animal : sys.animals()) {
    if (animal.animal_id == animal_id) {
      return &animal;
    }
  }
  return nullptr;
}

[[nodiscard]] WildlifeInstance* findAnimalMutable(WildlifeAndHuntingSystem& sys,
                                                  std::uint32_t animal_id) {
  for (WildlifeInstance& animal : sys.animals()) {
    if (animal.animal_id == animal_id) {
      return &animal;
    }
  }
  return nullptr;
}

[[nodiscard]] std::size_t countKind(const WildlifeAndHuntingSystem& sys, WildlifeKind kind) {
  std::size_t count = 0;
  for (const WildlifeInstance& animal : sys.animals()) {
    if (animal.kind == kind) {
      ++count;
    }
  }
  return count;
}

/** Runs `seconds` of simulation in 0.05 s ticks and returns the last output. */
WildlifeTickOutput runTicks(WildlifeAndHuntingSystem& sys,
                                          double seconds,
                                          const Vec3& player_pos,
                                          const Vec3& player_forward,
                                          SeasonKind season,
                                          bool crouched = false,
                                          double noise = 0.0) {
  WildlifeTickOutput last{};
  const double dt = 0.05;
  const int steps = static_cast<int>(std::lround(seconds / dt));
  for (int i = 0; i < steps; ++i) {
    last = sys.step(dt, player_pos, player_forward, true, crouched, noise, season, nullptr);
  }
  return last;
}

[[nodiscard]] Vec3 animalFoot(const WildlifeInstance& animal) noexcept {
  return animal.position + Vec3{0.0, animal.altitude_m, 0.0};
}

/** Unit direction that carries a shot from `from` exactly onto `to`. */
[[nodiscard]] Vec3 aimAt(const Vec3& from, const Vec3& to) noexcept {
  const Vec3 delta = to - from;
  const double len = length(delta);
  assert(len > 1e-6);
  return delta * (1.0 / len);
}

/**
 * Fires into the vital (neck/chest) sphere from 9 m in front of the animal so
 * the ray hits both the body silhouette and the weakpoint.
 */
[[nodiscard]] WildlifeShotResult shootVitals(WildlifeAndHuntingSystem& sys,
                                            const WildlifeInstance& animal,
                                            double base_damage,
                                            AmmoType ammo_type) {
  const Vec3 vital = animalFoot(animal) + animal.weakpoint_offset;
  const Vec3 from{vital.x, vital.y, vital.z - 9.0};
  return sys.applyBulletRay(from, aimAt(from, vital), 30.0, base_damage, ammo_type);
}

/** Fires low into the torso from `from`, deliberately missing the vital sphere. */
[[nodiscard]] WildlifeShotResult shootBodyFrom(WildlifeAndHuntingSystem& sys,
                                               const WildlifeInstance& animal,
                                               const Vec3& from,
                                               double base_damage,
                                               AmmoType ammo_type) {
  const Vec3 foot = animalFoot(animal);
  const Vec3 body{foot.x, foot.y + animal.height_m * 0.18, foot.z};
  return sys.applyBulletRay(from, aimAt(from, body), 30.0, base_damage, ammo_type);
}

/** Body shot delivered from the -Z side of the animal. */
[[nodiscard]] WildlifeShotResult shootBody(WildlifeAndHuntingSystem& sys,
                                          const WildlifeInstance& animal,
                                          double base_damage,
                                          AmmoType ammo_type) {
  const Vec3 foot = animalFoot(animal);
  const Vec3 from{foot.x, foot.y + animal.height_m * 0.18, foot.z - 9.0};
  return shootBodyFrom(sys, animal, from, base_damage, ammo_type);
}

// ---------------------------------------------------------------------------
// 1. Species metadata and biome-world population
// ---------------------------------------------------------------------------

void testSpeciesMetadataAndBiomePopulation() {
  assert(kWildlifeKindCount == 8u);

  const char* expected_names[kWildlifeKindCount] = {
      "ROE DEER", "WILD RAM", "CAPERCAILLIE", "FERAL DOG",
      "WOLF", "WILD BOAR", "BROWN BEAR", "FOREST SPIDER",
  };
  const char* expected_roles[kWildlifeKindCount] = {
      "PREY", "PREY", "GAME BIRD", "PACK PREDATOR",
      "PACK PREDATOR", "CHARGER", "APEX PREDATOR", "VENOM AMBUSH",
  };

  for (std::size_t i = 0; i < kWildlifeKindCount; ++i) {
    const WildlifeKind kind = static_cast<WildlifeKind>(i);
    assert(std::string(wildlifeKindName(kind)) == expected_names[i]);
    assert(std::string(wildlifeRoleTag(kind)) == expected_roles[i]);
    assert(std::string(wildlifeHabitatHint(kind)).size() > 6u);
    assert(std::string(wildlifeTrophyName(kind)).size() > 3u);
    assert(wildlifeBaseTrophyCredits(kind) > 0u);
    assert(wildlifeCarcassWeightKg(kind) > 0.0);
    assert(wildlifeTrophyWeightKg(kind) > 0.0);
  }

  // Bear claws are the heaviest detached trophy in the table (9.5 kg).
  assert(near(wildlifeTrophyWeightKg(WildlifeKind::BrownBear), 9.5));

  // Predator / prey classification.
  assert(wildlifeIsPrey(WildlifeKind::RoeDeer));
  assert(wildlifeIsPrey(WildlifeKind::WildRam));
  assert(wildlifeIsPrey(WildlifeKind::Capercaillie));
  assert(wildlifeIsPrey(WildlifeKind::WildBoar));
  assert(wildlifeIsPredator(WildlifeKind::FeralDog));
  assert(wildlifeIsPredator(WildlifeKind::Wolf));
  assert(wildlifeIsPredator(WildlifeKind::BrownBear));
  assert(wildlifeIsPredator(WildlifeKind::ForestSpider));
  assert(!wildlifeIsPredator(WildlifeKind::RoeDeer));
  assert(!wildlifeIsPrey(WildlifeKind::BrownBear));

  // Trophy quality grading curve.
  assert(std::string(trophyQualityName(TrophyQuality::Damaged)) == "DAMAGED");
  assert(std::string(trophyQualityName(TrophyQuality::Good)) == "GOOD");
  assert(std::string(trophyQualityName(TrophyQuality::Pristine)) == "PRISTINE");
  assert(near(trophyQualityMultiplier(TrophyQuality::Damaged), 0.55));
  assert(near(trophyQualityMultiplier(TrophyQuality::Good), 1.0));
  assert(near(trophyQualityMultiplier(TrophyQuality::Pristine), 1.5));

  // Encumbrance curve: flat to 8 kg, linear to 0.80 at 30+ kg.
  HuntingBag bag{};
  bag.total_weight_kg = 0.0;
  assert(near(bag.encumbranceSpeedScale(), 1.0));
  bag.total_weight_kg = 8.0;
  assert(near(bag.encumbranceSpeedScale(), 1.0));
  bag.total_weight_kg = 19.0;
  assert(near(bag.encumbranceSpeedScale(), 0.9, 1e-9));
  bag.total_weight_kg = 30.0;
  assert(near(bag.encumbranceSpeedScale(), 0.80));
  bag.total_weight_kg = 240.0;
  assert(near(bag.encumbranceSpeedScale(), 0.80));

  // Biome-driven population covers all eight species with their native groups.
  BiomeWorldSystem biomes;
  biomes.initDefaultWorldLayout();

  WildlifeAndHuntingSystem wildlife;
  wildlife.initForBiomeWorld(biomes);

  assert(countKind(wildlife, WildlifeKind::RoeDeer) == 4u);
  assert(countKind(wildlife, WildlifeKind::Capercaillie) == 3u);
  assert(countKind(wildlife, WildlifeKind::FeralDog) == 3u);
  assert(countKind(wildlife, WildlifeKind::Wolf) == 3u);
  assert(countKind(wildlife, WildlifeKind::WildBoar) == 2u);
  assert(countKind(wildlife, WildlifeKind::BrownBear) == 1u);
  assert(countKind(wildlife, WildlifeKind::ForestSpider) == 3u);
  assert(countKind(wildlife, WildlifeKind::WildRam) == 2u);
  assert(wildlife.animals().size() == 21u);
  assert(wildlife.aliveCount() == 21u);
  assert(wildlife.harvestableCarcassCount() == 0u);
  assert(wildlife.totalHarvestedCount() == 0u);

  // Exactly one alpha per social group and all group members share a pack id.
  const auto count_alphas = [&wildlife](WildlifeKind kind) {
    std::size_t alphas = 0;
    std::uint32_t pack = 0;
    bool mixed = false;
    for (const WildlifeInstance& animal : wildlife.animals()) {
      if (animal.kind != kind) {
        continue;
      }
      if (animal.is_pack_alpha) {
        ++alphas;
      }
      if (pack == 0u) {
        pack = animal.pack_id;
      } else if (pack != animal.pack_id) {
        mixed = true;
      }
    }
    assert(!mixed);
    return alphas;
  };
  assert(count_alphas(WildlifeKind::RoeDeer) == 1u);
  assert(count_alphas(WildlifeKind::FeralDog) == 1u);
  assert(count_alphas(WildlifeKind::Wolf) == 1u);
  assert(count_alphas(WildlifeKind::Capercaillie) == 1u);

  // No animal starts inside the Village Safe Zone or on the Deep Rift footprint.
  const Vec3 village = biomes.villageSpawnPos();
  for (const WildlifeInstance& animal : wildlife.animals()) {
    assert(horizontalDistance(animal.position, village) > 24.0);
    assert(horizontalDistance(animal.position, Vec3{0.0, 0.0, 0.0}) > 26.0);
    assert(animal.position.y >= 0.0);
  }

  // Species silhouettes and thermal signatures.
  for (const WildlifeInstance& animal : wildlife.animals()) {
    if (animal.kind == WildlifeKind::ForestSpider) {
      assert(animal.height_m < 0.6);
      assert(animal.radius_m < 0.6);
      assert(animal.thermal_signature < 0.35);
      assert(animal.state == WildlifeState::Ambush);
    } else if (animal.kind == WildlifeKind::BrownBear) {
      assert(animal.height_m > 2.0);
      assert(animal.radius_m > 0.75);
      assert(near(static_cast<double>(animal.max_health), 420.0));
      assert(animal.thermal_signature > 0.85);
    } else {
      assert(animal.thermal_signature > 0.85);
    }
    assert(animal.alive);
    assert(!animal.carcass_harvestable);
    assert(animal.health == animal.max_health);
    assert(animal.weakpoint_radius_m > 0.0);
  }

  // Codex starts undiscovered for every species but is fully described.
  for (const WildlifeCodexEntry& entry : wildlife.codex()) {
    assert(!entry.discovered);
    assert(!entry.spotted);
    assert(entry.kills == 0u);
    assert(entry.harvests == 0u);
    assert(entry.pristine_harvests == 0u);
    assert(entry.name == wildlifeKindName(entry.kind));
    assert(entry.role_tag == wildlifeRoleTag(entry.kind));
    assert(entry.trophy_name == wildlifeTrophyName(entry.kind));
    assert(entry.base_credits == wildlifeBaseTrophyCredits(entry.kind));
    assert(entry.behavior_summary.size() > 20u);
    assert(entry.hunting_hint.size() > 20u);
  }

  std::printf("[PASS] Test 1: 8 species metadata, biome herds/packs, zone exclusion verified\n");
}

// ---------------------------------------------------------------------------
// 2. Wind, scent cone and ghillie concealment
// ---------------------------------------------------------------------------

void testWindScentStealthAndGhillie() {
  // Wind helper maths: yaw 0 blows toward -Z (north), yaw pi blows toward +Z.
  WildlifeAndHuntingSystem wind;
  wind.setWind(0.0, 5.0);
  const Vec3 north = wind.windDirXZ();
  assert(near(north.x, 0.0) && near(north.z, -1.0));
  assert(near(wind.windSpeedMps(), 5.0));
  assert(wind.windCompassLabel() == "N");

  wind.setWind(kPi, 2.5);
  const Vec3 south = wind.windDirXZ();
  assert(near(south.x, 0.0) && near(south.z, 1.0));
  assert(wind.windCompassLabel() == "S");

  wind.setWind(-kPi * 0.5, 3.0);
  assert(wind.windCompassLabel() == "E");
  wind.setWind(kPi * 0.5, 3.0);
  assert(wind.windCompassLabel() == "W");

  // --- Downwind stalk: the hunter's scent is carried away from the deer. -----
  WildlifeAndHuntingSystem downwind;
  downwind.setSafeZoneGuard(kFarZone, 4.0);
  downwind.setWind(kPi, 3.0);  // blowing toward +Z, from the deer to the hunter
  const std::uint32_t calm_deer =
      downwind.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
  assert(downwind.isPlayerDownwindOf(Vec3{0.0, 0.0, 26.0}, Vec3{0.0, 0.0, 0.0}));
  const WildlifeTickOutput down_tick =
      downwind.step(0.05, Vec3{0.0, 0.0, 26.0}, {0.0, 0.0, -1.0}, true, true, 0.0,
                    SeasonKind::Summer, nullptr);
  assert(down_tick.wind_favorable_upwind);
  assert(down_tick.wind_compass_label == "S");
  assert(near(down_tick.wind_speed_mps, 3.0));
  const WildlifeInstance* deer = findAnimal(downwind, calm_deer);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Graze);

  // --- Upwind approach: the scent cone betrays the hunter and the deer bolts. -
  WildlifeAndHuntingSystem upwind;
  upwind.setSafeZoneGuard(kFarZone, 4.0);
  upwind.setWind(0.0, 3.0);  // blowing toward -Z, straight from hunter to deer
  const std::uint32_t spooked_deer =
      upwind.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
  assert(!upwind.isPlayerDownwindOf(Vec3{0.0, 0.0, 20.0}, Vec3{0.0, 0.0, 0.0}));
  const WildlifeTickOutput up_tick =
      upwind.step(0.05, Vec3{0.0, 0.0, 20.0}, {0.0, 0.0, -1.0}, true, true, 0.0,
                  SeasonKind::Summer, nullptr);
  assert(!up_tick.wind_favorable_upwind);
  deer = findAnimal(upwind, spooked_deer);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Flee);
  assert(hasLogContaining(up_tick.log_messages, "DEER"));

  // --- Ghillie suit cuts the visual and scent detection radius by 45 percent.
  // Downwind at 13 m the deer's 14.4 m visual cone still catches an uncovered
  // hunter, but the 45 percent ghillie cut drops that cone to 7.9 m.
  WildlifeAndHuntingSystem uncovered;
  uncovered.setSafeZoneGuard(kFarZone, 4.0);
  uncovered.setWind(kPi, 3.0);  // blowing toward +Z: hunter at +Z is downwind
  const std::uint32_t exposed_deer =
      uncovered.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
  uncovered.step(0.05, Vec3{0.0, 0.0, 13.0}, {0.0, 0.0, -1.0}, true, true, 0.0,
                 SeasonKind::Summer, nullptr);
  const WildlifeInstance* exposed = findAnimal(uncovered, exposed_deer);
  assert(exposed != nullptr);
  assert(exposed->state == WildlifeState::Flee);

  WildlifeAndHuntingSystem ghillie;
  ghillie.setSafeZoneGuard(kFarZone, 4.0);
  ghillie.setWind(kPi, 3.0);
  const std::uint32_t hidden_deer =
      ghillie.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
  ghillie.applyGhillieBuff(45.0);
  assert(near(ghillie.ghillieRemainingS(), 45.0));
  ghillie.step(0.05, Vec3{0.0, 0.0, 13.0}, {0.0, 0.0, -1.0}, true, true, 0.0,
               SeasonKind::Summer, nullptr);
  deer = findAnimal(ghillie, hidden_deer);
  assert(deer != nullptr);
  assert(deer->state != WildlifeState::Flee);
  assert(ghillie.ghillieRemainingS() < 45.0);

  // Once the suit wears off the same 13 m approach flushes the deer.
  const double remaining = ghillie.ghillieRemainingS();
  const WildlifeTickOutput expired =
      runTicks(ghillie, remaining + 1.0, Vec3{0.0, 0.0, 300.0}, {0.0, 0.0, -1.0},
               SeasonKind::Summer, true, 0.0);
  assert(near(expired.venom_intensity, 0.0));
  assert(near(ghillie.ghillieRemainingS(), 0.0));
  deer = findAnimal(ghillie, hidden_deer);
  assert(deer != nullptr);
  const Vec3 close_approach{deer->position.x, 0.0, deer->position.z + 13.0};
  ghillie.step(0.05, close_approach, {0.0, 0.0, -1.0}, true, true, 0.0,
               SeasonKind::Summer, nullptr);
  deer = findAnimal(ghillie, hidden_deer);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Flee);

  std::printf("[PASS] Test 2: wind compass, upwind spook, downwind stealth and ghillie verified\n");
}

// ---------------------------------------------------------------------------
// 3. Acoustic gunshot spook envelope
// ---------------------------------------------------------------------------

void testGunshotAcoustics() {
  const Vec3 origin{0.0, 0.0, 0.0};

  // Unsuppressed supersonic shot flushes a deer 44 m away (45 m envelope).
  WildlifeAndHuntingSystem loud;
  loud.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t a = loud.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 44.0});
  loud.notifyGunshot(origin, false, false);
  const WildlifeInstance* deer = findAnimal(loud, a);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Flee);

  // Suppressed plus subsonic at 22 m stays undetected (~13.6 m envelope).
  WildlifeAndHuntingSystem quiet;
  quiet.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t b = quiet.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 22.0});
  quiet.notifyGunshot(origin, true, true);
  deer = findAnimal(quiet, b);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Graze);

  // Suppressed supersonic still carries at 22 m (~24.75 m envelope).
  WildlifeAndHuntingSystem suppressed;
  suppressed.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t c =
      suppressed.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 22.0});
  suppressed.notifyGunshot(origin, true, false);
  deer = findAnimal(suppressed, c);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Flee);

  // A shot far outside the envelope never reaches the animal.
  WildlifeAndHuntingSystem distant;
  distant.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t d = distant.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 70.0});
  distant.notifyGunshot(origin, false, false);
  deer = findAnimal(distant, d);
  assert(deer != nullptr);
  assert(deer->state == WildlifeState::Graze);

  // A flushed game bird takes to the air rather than running.
  WildlifeAndHuntingSystem flock;
  flock.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t bird =
      flock.spawnAnimal(WildlifeKind::Capercaillie, Vec3{0.0, 0.0, 30.0});
  flock.notifyGunshot(origin, false, false);
  const WildlifeInstance* bird_state = findAnimal(flock, bird);
  assert(bird_state != nullptr);
  assert(bird_state->state == WildlifeState::Flight);

  std::printf("[PASS] Test 3: 44 m unsuppressed spook vs silent 22 m subsonic stalk verified\n");
}

// ---------------------------------------------------------------------------
// 4. Capercaillie 3D flight and mid-air wing shooting
// ---------------------------------------------------------------------------

void testCapercaillieFlightAndMidairKill() {
  WildlifeAndHuntingSystem wildlife;
  wildlife.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t bird_id =
      wildlife.spawnAnimal(WildlifeKind::Capercaillie, Vec3{0.0, 0.0, 0.0});
  const WildlifeInstance* bird = findAnimal(wildlife, bird_id);
  assert(bird != nullptr);
  assert(bird->state == WildlifeState::Graze);
  assert(near(bird->altitude_m, 0.0));

  // Startled bird bursts into a climbing 3D flight.
  wildlife.notifyGunshot(Vec3{0.0, 0.0, 3.0}, false, false);
  bird = findAnimal(wildlife, bird_id);
  assert(bird != nullptr);
  assert(bird->state == WildlifeState::Flight);

  const Vec3 watcher{0.0, 0.0, 130.0};
  runTicks(wildlife, 1.2, watcher, {0.0, 0.0, -1.0}, SeasonKind::Summer);
  bird = findAnimal(wildlife, bird_id);
  assert(bird != nullptr);
  assert(bird->state == WildlifeState::Flight);
  assert(bird->altitude_m > 4.0);
  assert(bird->altitude_m <= 11.5);
  assert(bird->wing_flap_phase_rad > 0.0);
  assert(length(bird->velocity) > 1.0);
  assert(horizontalDistance({bird->position.x, 0.0, bird->position.z},
                            Vec3{0.0, 0.0, 3.0}) > 4.0);

  // Wing-shoot the airborne bird: the vital sphere now sits above the deck.
  const WildlifeShotResult shot = shootVitals(wildlife, *bird, 40.0, AmmoType::FMJ);
  assert(shot.hit);
  assert(shot.killed);
  assert(shot.midair_kill);
  assert(shot.vital_hit);
  assert(shot.animal_id == bird_id);
  assert(shot.kind == WildlifeKind::Capercaillie);
  assert(shot.quality_if_killed == TrophyQuality::Pristine);
  assert(shot.xp_awarded > 0u);
  assert(contains(shot.feedback_message, "CAPERCAILLIE"));

  bird = findAnimal(wildlife, bird_id);
  assert(bird != nullptr);
  assert(!bird->alive);
  assert(bird->state == WildlifeState::Dead);
  assert(bird->carcass_harvestable);
  assert(near(bird->altitude_m, 0.0));
  assert(wildlife.aliveCount() == 0u);
  assert(wildlife.harvestableCarcassCount() == 1u);

  // A bird killed on the deck is never credited as a mid-air kill.
  WildlifeAndHuntingSystem grounded;
  grounded.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t g =
      grounded.spawnAnimal(WildlifeKind::Capercaillie, Vec3{0.0, 0.0, 0.0});
  const WildlifeInstance* g_bird = findAnimal(grounded, g);
  assert(g_bird != nullptr);
  const WildlifeShotResult ground_shot = shootVitals(grounded, *g_bird, 40.0, AmmoType::FMJ);
  assert(ground_shot.killed);
  assert(!ground_shot.midair_kill);
  assert(ground_shot.quality_if_killed == TrophyQuality::Pristine);

  std::printf("[PASS] Test 4: capercaillie 3D flight climb and mid-air wing shot verified\n");
}

// ---------------------------------------------------------------------------
// 5. Feral dog pack alpha morale break
// ---------------------------------------------------------------------------

void testFeralDogPackMoraleBreak() {
  // Hard-pack spawn places four dogs on a ring around the centre point.
  WildlifeAndHuntingSystem wildlife;
  wildlife.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t pack_id =
      wildlife.spawnPack(WildlifeKind::FeralDog, Vec3{0.0, 0.0, 0.0}, 4u);
  assert(pack_id != 0u);
  assert(wildlife.animals().size() == 4u);

  std::size_t alphas = 0;
  for (const WildlifeInstance& dog : wildlife.animals()) {
    assert(dog.kind == WildlifeKind::FeralDog);
    assert(dog.pack_id == pack_id);
    if (dog.is_pack_alpha) {
      ++alphas;
    }
  }
  assert(alphas == 1u);

  // A hand-placed pack keeps the firing lane clear for the alpha shot.
  WildlifeAndHuntingSystem lane;
  lane.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t lane_pack = 77u;
  const std::uint32_t alpha_id =
      lane.spawnAnimal(WildlifeKind::FeralDog, Vec3{0.0, 0.0, 0.0}, lane_pack, true);
  lane.spawnAnimal(WildlifeKind::FeralDog, Vec3{12.0, 0.0, 0.0}, lane_pack, false);
  lane.spawnAnimal(WildlifeKind::FeralDog, Vec3{14.0, 0.0, 0.0}, lane_pack, false);
  lane.spawnAnimal(WildlifeKind::FeralDog, Vec3{16.0, 0.0, 0.0}, lane_pack, false);
  assert(lane.animals().size() == 4u);

  const WildlifeInstance* alpha = findAnimal(lane, alpha_id);
  assert(alpha != nullptr);
  assert(alpha->is_pack_alpha);
  const WildlifeShotResult shot = shootVitals(lane, *alpha, 200.0, AmmoType::FMJ);
  assert(shot.hit);
  assert(shot.killed);
  assert(shot.animal_id == alpha_id);

  // Pack morale break: every surviving pack mate flees for 14 s.
  std::size_t flee_count = 0;
  for (const WildlifeInstance& dog : lane.animals()) {
    if (!dog.alive) {
      continue;
    }
    assert(dog.state == WildlifeState::Flee);
    assert(dog.state_timer_s > 13.0);
    assert(dog.aggro_target_animal_id == 0u);
    ++flee_count;
  }
  assert(flee_count == 3u);
  assert(lane.aliveCount() == 3u);
  assert(lane.harvestableCarcassCount() == 1u);

  // Wolves keep hunting when their alpha dies: only feral dogs break morale.
  WildlifeAndHuntingSystem wolves;
  wolves.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t wolf_pack = 88u;
  const std::uint32_t wolf_alpha_id =
      wolves.spawnAnimal(WildlifeKind::Wolf, Vec3{0.0, 0.0, 0.0}, wolf_pack, true);
  wolves.spawnAnimal(WildlifeKind::Wolf, Vec3{12.0, 0.0, 0.0}, wolf_pack, false);
  wolves.spawnAnimal(WildlifeKind::Wolf, Vec3{14.0, 0.0, 0.0}, wolf_pack, false);
  const WildlifeInstance* wolf_alpha = findAnimal(wolves, wolf_alpha_id);
  assert(wolf_alpha != nullptr);
  assert(shootVitals(wolves, *wolf_alpha, 400.0, AmmoType::FMJ).killed);
  for (const WildlifeInstance& wolf : wolves.animals()) {
    if (wolf.alive) {
      assert(wolf.state != WildlifeState::Flee);
    }
  }

  std::printf("[PASS] Test 5: feral dog alpha kill breaks pack morale into 14 s flee verified\n");
}

// ---------------------------------------------------------------------------
// 6. Wild boar telegraph, locked charge and overshoot stagger
// ---------------------------------------------------------------------------

void testWildBoarChargeAndOvershootStagger() {
  WildlifeAndHuntingSystem wildlife;
  wildlife.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t boar_id =
      wildlife.spawnAnimal(WildlifeKind::WildBoar, Vec3{0.0, 0.0, 0.0});

  Vec3 player{0.0, 0.0, 12.0};
  const Vec3 forward{0.0, 0.0, -1.0};

  // Detection starts the 0.85 s snort and paw-scrape telegraph.
  WildlifeTickOutput tick = wildlife.step(0.05, player, forward, true, false, 0.0,
                                          SeasonKind::Summer, nullptr);
  assert(contains(tick.warning_banner, "BOAR CHARGE"));
  assert(hasLogContaining(tick.log_messages, "BOAR"));
  WildlifeInstance* boar = findAnimalMutable(wildlife, boar_id);
  assert(boar != nullptr);
  assert(boar->state == WildlifeState::WindupCharge);
  assert(boar->state_timer_s > 0.7 && boar->state_timer_s <= 0.85);

  // The telegraph holds before the charge commits on a locked +Z line.
  bool saw_windup = false;
  bool saw_charge = false;
  for (int i = 0; i < 40 && !saw_charge; ++i) {
    wildlife.step(0.05, player, forward, true, false, 0.0, SeasonKind::Summer, nullptr);
    boar = findAnimalMutable(wildlife, boar_id);
    assert(boar != nullptr);
    if (boar->state == WildlifeState::WindupCharge) {
      saw_windup = true;
    }
    if (boar->state == WildlifeState::Charge) {
      saw_charge = true;
      assert(near(boar->charge_dir.x, 0.0, 1e-6));
      assert(near(boar->charge_dir.z, 1.0, 1e-6));
    }
  }
  assert(saw_windup);
  assert(saw_charge);

  // Sidestep hard: the locked line carries the boar past the hunter and the
  // overshoot throws it into a 1.6 s stagger instead of a hit.
  player = Vec3{5.2, 0.0, 12.0};
  bool staggered = false;
  double damage_taken = 0.0;
  for (int i = 0; i < 120 && !staggered; ++i) {
    const WildlifeTickOutput charge_tick =
        wildlife.step(0.05, player, forward, true, false, 0.0, SeasonKind::Summer, nullptr);
    damage_taken += charge_tick.player_damage;
    boar = findAnimalMutable(wildlife, boar_id);
    assert(boar != nullptr);
    if (boar->state == WildlifeState::Staggered) {
      staggered = true;
      assert(boar->state_timer_s > 1.4);
      assert(boar->position.z > 12.0);
    }
  }
  assert(staggered);
  assert(near(damage_taken, 0.0));

  // After the stagger the boar recovers out of Staggered.
  runTicks(wildlife, 2.4, Vec3{0.0, 0.0, 95.0}, forward, SeasonKind::Summer);
  boar = findAnimalMutable(wildlife, boar_id);
  assert(boar != nullptr);
  assert(boar->state != WildlifeState::Staggered);
  assert(boar->state != WildlifeState::Charge);

  // A hunter who stands his ground eats the full charge instead.
  WildlifeAndHuntingSystem charge_test;
  charge_test.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t hit_boar =
      charge_test.spawnAnimal(WildlifeKind::WildBoar, Vec3{0.0, 0.0, 0.0});
  assert(hit_boar != 0u);
  const Vec3 stand{0.0, 0.0, 10.0};
  double impact_damage = 0.0;
  Vec3 impact_knockback{};
  for (int i = 0; i < 160; ++i) {
    const WildlifeTickOutput impact =
        charge_test.step(0.05, stand, forward, true, false, 0.0, SeasonKind::Summer,
                         nullptr);
    impact_damage += impact.player_damage;
    impact_knockback += impact.knockback_impulse;
  }
  assert(impact_damage > 20.0);
  assert(lengthSq(impact_knockback) > 1.0);

  std::printf("[PASS] Test 6: boar 0.85 s telegraph, locked 11.2 m/s charge, overshoot stagger\n");
}

// ---------------------------------------------------------------------------
// 7. Brown bear threat display, de-escalation and maul
// ---------------------------------------------------------------------------

void testBrownBearThreatDisplayDeescalationAndMaul() {
  WildlifeAndHuntingSystem wildlife;
  wildlife.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t bear_id =
      wildlife.spawnAnimal(WildlifeKind::BrownBear, Vec3{0.0, 0.0, 0.0});
  const Vec3 forward{0.0, 0.0, -1.0};

  // Inside 15 m the bear rears up into a territorial threat display.
  WildlifeTickOutput tick = wildlife.step(0.05, Vec3{0.0, 0.0, 13.0}, forward, true, false,
                                          0.0, SeasonKind::Summer, nullptr);
  assert(contains(tick.warning_banner, "BEAR THREAT DISPLAY"));
  WildlifeInstance* bear = findAnimalMutable(wildlife, bear_id);
  assert(bear != nullptr);
  assert(bear->state == WildlifeState::ThreatDisplay);

  runTicks(wildlife, 0.6, Vec3{0.0, 0.0, 13.0}, forward, SeasonKind::Summer);
  bear = findAnimalMutable(wildlife, bear_id);
  assert(bear != nullptr);
  assert(bear->state == WildlifeState::ThreatDisplay);
  assert(bear->rear_up_ratio > 0.5);
  assert(bear->rear_up_ratio <= 1.0);

  // Backing out beyond 18 m without shooting calms the bear back to patrol.
  tick = wildlife.step(0.05, Vec3{0.0, 0.0, 26.0}, forward, true, false, 0.0,
                       SeasonKind::Summer, nullptr);
  bear = findAnimalMutable(wildlife, bear_id);
  assert(bear != nullptr);
  assert(bear->state == WildlifeState::Patrol);
  assert(hasLogContaining(tick.log_messages, "CALMS DOWN"));
  runTicks(wildlife, 1.0, Vec3{0.0, 0.0, 26.0}, forward, SeasonKind::Summer);
  bear = findAnimalMutable(wildlife, bear_id);
  assert(bear != nullptr);
  assert(bear->state == WildlifeState::Patrol);
  assert(bear->rear_up_ratio < 0.3);

  // Shooting the bear is a provocation: it commits to a charge and a maul.
  const Vec3 stand{bear->position.x, 0.0, bear->position.z + 8.0};
  const WildlifeShotResult shot = shootBodyFrom(wildlife, *bear, stand, 30.0,
                                                AmmoType::FMJ);
  assert(shot.hit);
  assert(!shot.killed);  // 420 HP soaks a single hunting round
  bear = findAnimalMutable(wildlife, bear_id);
  assert(bear != nullptr);
  assert(bear->state == WildlifeState::Charge);
  assert(near(static_cast<double>(bear->max_health), 420.0));

  // A provoked bear closes and mauls for heavy damage plus knockback.
  bool took_maul = false;
  for (int i = 0; i < 240 && !took_maul; ++i) {
    const WildlifeTickOutput maul =
        wildlife.step(0.05, stand, forward, true, false, 0.0, SeasonKind::Summer, nullptr);
    if (maul.player_damage > 0.0) {
      took_maul = true;
      assert(maul.player_damage >= 30.0);
      assert(lengthSq(maul.knockback_impulse) > 1.0);
      assert(contains(maul.warning_banner, "BEAR"));
    }
  }
  assert(took_maul);

  // Seasonal aggro: Autumn hyperphagia widens the threat radius, winter narrows it.
  WildlifeAndHuntingSystem autumn;
  autumn.setSafeZoneGuard(kFarZone, 4.0);
  autumn.spawnAnimal(WildlifeKind::BrownBear, Vec3{0.0, 0.0, 0.0});
  autumn.step(0.05, Vec3{0.0, 0.0, 17.0}, forward, true, false, 0.0, SeasonKind::Autumn,
              nullptr);
  assert(autumn.animals()[0].state == WildlifeState::ThreatDisplay);

  WildlifeAndHuntingSystem winter;
  winter.setSafeZoneGuard(kFarZone, 4.0);
  winter.spawnAnimal(WildlifeKind::BrownBear, Vec3{0.0, 0.0, 0.0});
  winter.step(0.05, Vec3{0.0, 0.0, 13.0}, forward, true, false, 0.0, SeasonKind::Winter,
              nullptr);
  assert(winter.animals()[0].state != WildlifeState::ThreatDisplay);

  std::printf("[PASS] Test 7: bear rear-up display, 18 m de-escalation, seasonal aggro, maul\n");
}

// ---------------------------------------------------------------------------
// 8. Forest spider cold ambush, venom DoT and cure
// ---------------------------------------------------------------------------

void testForestSpiderAmbushVenomAndCure() {
  WildlifeAndHuntingSystem wildlife;
  wildlife.setSafeZoneGuard(kFarZone, 4.0);
  const Vec3 forward{0.0, 0.0, -1.0};

  const std::uint32_t spider_id =
      wildlife.spawnAnimal(WildlifeKind::ForestSpider, Vec3{0.0, 0.0, 0.0});
  const WildlifeInstance* spider = findAnimal(wildlife, spider_id);
  assert(spider != nullptr);
  assert(spider->state == WildlifeState::Ambush);
  assert(near(spider->height_m, 0.48));
  assert(near(spider->radius_m, 0.48));
  assert(spider->thermal_signature < 0.35);

  // Lying still while the hunter is far away.
  runTicks(wildlife, 1.0, Vec3{0.0, 0.0, 24.0}, forward, SeasonKind::Summer);
  spider = findAnimal(wildlife, spider_id);
  assert(spider != nullptr);
  assert(spider->state == WildlifeState::Ambush);
  assert(near(spider->velocity.x, 0.0));
  assert(near(wildlife.venomIntensity(), 0.0));

  // Walking inside 9.5 m springs the ambush.
  WildlifeTickOutput tick = wildlife.step(0.05, Vec3{0.0, 0.0, 6.0}, forward, true, false,
                                          0.0, SeasonKind::Summer, nullptr);
  assert(hasLogContaining(tick.log_messages, "SPIDER"));
  spider = findAnimal(wildlife, spider_id);
  assert(spider != nullptr);
  assert(spider->state == WildlifeState::Attack);

  // The leap lands a venomous strike.
  bool venom_hit = false;
  for (int i = 0; i < 120 && !venom_hit; ++i) {
    tick = wildlife.step(0.05, Vec3{0.0, 0.0, 6.0}, forward, true, false, 0.0,
                         SeasonKind::Summer, nullptr);
    if (tick.venom_applied) {
      venom_hit = true;
    }
  }
  assert(venom_hit);
  assert(wildlife.venomIntensity() > 0.5);
  assert(wildlife.venomIntensity() <= 1.0);
  assert(contains(tick.warning_banner, "VENOM"));

  // Venom keeps ticking damage over time while the player runs.
  double venom_damage_total = 0.0;
  for (int i = 0; i < 20; ++i) {
    const WildlifeTickOutput poison =
        wildlife.step(0.05, Vec3{0.0, 0.0, 60.0}, forward, true, false, 0.0,
                      SeasonKind::Summer, nullptr);
    venom_damage_total += poison.venom_damage;
  }
  assert(venom_damage_total > 0.0);
  assert(wildlife.venomIntensity() > 0.0);

  // Medkit `[H]` clears the venom and grants a resistance window.
  assert(wildlife.venomIntensity() > 0.0);
  wildlife.cureVenom(12.0);
  assert(near(wildlife.venomIntensity(), 0.0));
  assert(near(wildlife.venomResistanceRemainingS(), 12.0));
  const WildlifeTickOutput cured =
      wildlife.step(0.05, Vec3{0.0, 0.0, 60.0}, forward, true, false, 0.0,
                    SeasonKind::Summer, nullptr);
  assert(near(cured.venom_damage, 0.0));
  assert(near(cured.venom_intensity, 0.0));
  assert(wildlife.venomResistanceRemainingS() < 12.0);

  // A hunter standing inside the Safe Zone never takes venom damage.
  WildlifeAndHuntingSystem sheltered;
  sheltered.setSafeZoneGuard(Vec3{0.0, 0.0, 0.0}, 30.0);
  sheltered.spawnAnimal(WildlifeKind::ForestSpider, Vec3{0.0, 0.0, 40.0});
  const WildlifeTickOutput safe_tick =
      sheltered.step(0.05, Vec3{0.0, 0.0, 0.0}, forward, true, false, 0.0,
                     SeasonKind::Summer, nullptr);
  assert(near(safe_tick.player_damage, 0.0));

  std::printf("[PASS] Test 8: spider cold ambush, venom DoT, cureVenom resistance verified\n");
}

// ---------------------------------------------------------------------------
// 9. Seasonal tracks and blood trails
// ---------------------------------------------------------------------------

void testSeasonalTracksAndBloodTrails() {
  const auto collect_tracks = [](SeasonKind season, std::vector<AnimalTrackPoint>& out) {
    WildlifeAndHuntingSystem wildlife;
    wildlife.setSafeZoneGuard(kFarZone, 4.0);
    wildlife.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
    wildlife.notifyGunshot(Vec3{0.0, 0.0, 2.0}, false, false);
    runTicks(wildlife, 3.0, Vec3{0.0, 0.0, 130.0}, {0.0, 0.0, -1.0}, season);
    for (const AnimalTrackPoint& track : wildlife.tracks()) {
      out.push_back(track);
    }
  };

  std::vector<AnimalTrackPoint> winter_tracks;
  std::vector<AnimalTrackPoint> summer_tracks;
  collect_tracks(SeasonKind::Winter, winter_tracks);
  collect_tracks(SeasonKind::Summer, summer_tracks);

  assert(!winter_tracks.empty());
  assert(!summer_tracks.empty());

  // Snow holds pad marks far longer and reads far easier than summer leaf litter.
  for (const AnimalTrackPoint& winter : winter_tracks) {
    assert(winter.visibility > 0.85);
    assert(winter.max_lifetime_s > 140.0);
    assert(winter.kind == WildlifeKind::RoeDeer);
    assert(!winter.is_blood);
    assert(winter.age_s >= 0.0);
  }
  for (const AnimalTrackPoint& summer : summer_tracks) {
    assert(summer.visibility < 0.6);
    assert(summer.max_lifetime_s < winter_tracks.front().max_lifetime_s);
    assert(summer.max_lifetime_s > 0.0);
  }
  assert(winter_tracks.front().visibility > summer_tracks.front().visibility + 0.25);

  // A wounded deer leaves a dense blood spoor that outlives normal pad marks.
  WildlifeAndHuntingSystem wounded;
  wounded.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t deer_id =
      wounded.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
  const WildlifeInstance* deer = findAnimal(wounded, deer_id);
  assert(deer != nullptr);
  const WildlifeShotResult shot = shootBody(wounded, *deer, 12.0, AmmoType::FMJ);
  assert(shot.hit);
  assert(!shot.killed);
  assert(!shot.feedback_message.empty());

  const WildlifeInstance* hit_deer = findAnimal(wounded, deer_id);
  assert(hit_deer != nullptr);
  assert(hit_deer->bleeding_s > 0.0);
  assert(hit_deer->hits_taken == 1u);

  runTicks(wounded, 1.5, Vec3{0.0, 0.0, 130.0}, {0.0, 0.0, -1.0}, SeasonKind::Summer);
  bool saw_blood = false;
  double blood_life = 0.0;
  double normal_life = 0.0;
  for (const AnimalTrackPoint& track : wounded.tracks()) {
    if (track.is_blood) {
      saw_blood = true;
      assert(track.visibility > 0.5);
      assert(track.max_lifetime_s > 80.0);
      blood_life = track.max_lifetime_s;
    } else if (normal_life == 0.0) {
      normal_life = track.max_lifetime_s;
    }
  }
  assert(saw_blood);
  if (normal_life > 0.0) {
    assert(blood_life > normal_life);
  }

  std::printf("[PASS] Test 9: winter snow tracks outlive summer sign, blood spoor verified\n");
}

// ---------------------------------------------------------------------------
// 10. Trophy grading, field dressing, encumbrance and village trade-in
// ---------------------------------------------------------------------------

void testTrophyGradingBagAndVillageSale() {
  // --- Clean one-shot vital kill -> Pristine ---------------------------------
  WildlifeAndHuntingSystem pristine;
  pristine.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t deer_id =
      pristine.spawnAnimal(WildlifeKind::RoeDeer, Vec3{0.0, 0.0, 0.0});
  const WildlifeInstance* deer = findAnimal(pristine, deer_id);
  assert(deer != nullptr);
  const WildlifeShotResult kill = shootVitals(pristine, *deer, 30.0, AmmoType::FMJ);
  assert(kill.hit);
  assert(kill.killed);
  assert(kill.vital_hit);
  assert(!kill.midair_kill);
  assert(kill.quality_if_killed == TrophyQuality::Pristine);
  assert(contains(kill.feedback_message, "PRISTINE"));
  assert(pristine.harvestableCarcassCount() == 1u);

  // Carcass prompt is only raised inside 3.2 m.
  const WildlifeTickOutput far_tick =
      pristine.step(0.05, Vec3{0.0, 0.0, 9.0}, {0.0, 0.0, -1.0}, true, false, 0.0,
                    SeasonKind::Summer, nullptr);
  assert(far_tick.field_dress_prompt.empty());
  assert(far_tick.nearest_carcass_id == 0u);
  const WildlifeTickOutput near_tick =
      pristine.step(0.05, Vec3{0.0, 0.0, 2.0}, {0.0, 0.0, -1.0}, true, false, 0.0,
                    SeasonKind::Summer, nullptr);
  assert(!near_tick.field_dress_prompt.empty());
  assert(contains(near_tick.field_dress_prompt, "FIELD-DRESS"));
  assert(near_tick.nearest_carcass_id == deer_id);

  // Field dressing populates the bag with a pristine trophy.
  const WildlifeFieldDressResult dressed =
      pristine.fieldDressNearestCarcass(Vec3{0.0, 0.0, 2.0});
  assert(dressed.success);
  assert(dressed.animal_id == deer_id);
  assert(dressed.kind == WildlifeKind::RoeDeer);
  assert(dressed.quality == TrophyQuality::Pristine);
  assert(dressed.credits_value == 225u);  // 150 base * 1.5
  assert(dressed.meat_gained == 6u);      // 4 * 1.5
  assert(dressed.hide_gained == 3u);      // 2 * 1.5
  assert(dressed.venom_glands_gained == 0u);
  assert(dressed.weight_kg > 10.0);

  assert(pristine.bag().items.size() == 1u);
  assert(pristine.bag().total_meat == 6u);
  assert(pristine.bag().total_hides == 3u);
  assert(pristine.bag().total_value_credits > 225u);
  assert(pristine.bag().encumbranceSpeedScale() < 1.0);
  assert(pristine.bag().encumbranceSpeedScale() > 0.9);
  assert(pristine.harvestableCarcassCount() == 0u);
  assert(pristine.totalHarvestedCount() == 1u);
  assert(pristine.codex()[static_cast<std::size_t>(WildlifeKind::RoeDeer)]
             .pristine_harvests == 1u);

  // The same carcass cannot be dressed twice.
  const WildlifeFieldDressResult again =
      pristine.fieldDressNearestCarcass(Vec3{0.0, 0.0, 2.0});
  assert(!again.success);
  assert(contains(again.feedback_message, "NO CARCASS"));

  // Village butcher pays out and clears the bag.
  std::uint32_t credits = 500u;
  std::uint32_t xp = 0u;
  std::string log;
  const std::uint32_t earned = pristine.sellHuntingHaulAtVillage(credits, &xp, &log);
  assert(earned > 0u);
  assert(credits == 500u + earned);
  assert(xp == earned / 5u);
  assert(!log.empty());
  assert(pristine.bag().items.empty());
  assert(pristine.bag().total_value_credits == 0u);
  assert(near(pristine.bag().total_weight_kg, 0.0));
  assert(near(pristine.bag().encumbranceSpeedScale(), 1.0));

  // Selling an empty bag earns nothing.
  std::uint32_t empty_credits = 100u;
  assert(pristine.sellHuntingHaulAtVillage(empty_credits) == 0u);
  assert(empty_credits == 100u);

  // --- Explosive kill -> Damaged (0.55x) ------------------------------------
  WildlifeAndHuntingSystem blasted;
  blasted.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t boar_id =
      blasted.spawnAnimal(WildlifeKind::WildBoar, Vec3{0.0, 0.0, 0.0});
  assert(blasted.applyExplosion(Vec3{0.0, 0.6, 0.0}, 8.0, 900.0) == 1u);
  const WildlifeInstance* boar = findAnimal(blasted, boar_id);
  assert(boar != nullptr);
  assert(!boar->alive);
  assert(boar->killed_by_explosive);
  const WildlifeFieldDressResult damaged =
      blasted.fieldDressNearestCarcass(Vec3{0.0, 0.0, 1.0});
  assert(damaged.success);
  assert(damaged.quality == TrophyQuality::Damaged);
  assert(damaged.credits_value == 132u);  // 240 base * 0.55 = 132
  assert(damaged.meat_gained == 3u);      // 6 * 0.55 = 3.3 -> 3
  assert(damaged.hide_gained == 1u);      // 3 * 0.55 = 1.65 -> 1
  assert(blasted.bag().encumbranceSpeedScale() <= 1.0);

  // Three or more body hits also degrade the trophy to Damaged.
  WildlifeAndHuntingSystem chipped;
  chipped.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t wolf_id =
      chipped.spawnAnimal(WildlifeKind::Wolf, Vec3{0.0, 0.0, 0.0});
  for (int i = 0; i < 5; ++i) {
    const WildlifeInstance* wolf = findAnimal(chipped, wolf_id);
    assert(wolf != nullptr);
    if (!wolf->alive) {
      break;
    }
    const WildlifeShotResult body_shot = shootBody(chipped, *wolf, 30.0, AmmoType::AP);
    if (body_shot.killed) {
      assert(body_shot.quality_if_killed == TrophyQuality::Damaged);
    }
  }
  const WildlifeInstance* wolf = findAnimal(chipped, wolf_id);
  assert(wolf != nullptr);
  assert(!wolf->alive);
  assert(wolf->hits_taken >= 3u);
  assert(chipped.fieldDressNearestCarcass(Vec3{0.0, 0.0, 1.0}).quality ==
         TrophyQuality::Damaged);

  // Venom gland harvest from the spider.
  WildlifeAndHuntingSystem spider_cull;
  spider_cull.setSafeZoneGuard(kFarZone, 4.0);
  spider_cull.spawnAnimal(WildlifeKind::ForestSpider, Vec3{0.0, 0.0, 0.0});
  assert(spider_cull.applyExplosion(Vec3{0.0, 0.25, 0.0}, 6.0, 900.0) == 1u);
  const WildlifeFieldDressResult gland =
      spider_cull.fieldDressNearestCarcass(Vec3{0.0, 0.0, 1.0});
  assert(gland.success);
  assert(gland.kind == WildlifeKind::ForestSpider);
  assert(gland.venom_glands_gained == 1u);
  assert(spider_cull.bag().total_venom_glands == 1u);

  std::printf("[PASS] Test 10: pristine/damaged grading, dressing, encumbrance, butcher sale\n");
}

// ---------------------------------------------------------------------------
// 11. Optics spotting and codex counters
// ---------------------------------------------------------------------------

void testOpticsAndCodex() {
  WildlifeAndHuntingSystem wildlife;
  wildlife.initForCompactArena(Vec3{0.0, 0.0, 0.0});
  assert(wildlife.animals().size() == 5u);  // 1 deer + 1 bird + 3 dogs

  // Nothing is tagged before optics are raised.
  for (const WildlifeInstance& animal : wildlife.animals()) {
    assert(near(animal.spotted_s, 0.0));
  }
  const std::size_t deer_index = static_cast<std::size_t>(WildlifeKind::RoeDeer);
  assert(!wildlife.codex()[deer_index].spotted);

  // Binocular sweep over the deer.
  std::uint32_t deer_id = 0;
  for (const WildlifeInstance& animal : wildlife.animals()) {
    if (animal.kind == WildlifeKind::RoeDeer) {
      deer_id = animal.animal_id;
    }
  }
  assert(deer_id != 0u);
  const WildlifeInstance* deer = findAnimal(wildlife, deer_id);
  assert(deer != nullptr);
  const Vec3 eye{deer->position.x, 1.55, deer->position.z + 18.0};
  std::string label;
  const std::uint32_t tagged =
      wildlife.spotWildlifeWithOptics(eye, {0.0, 0.0, -1.0}, 60.0, 0.30, &label);
  assert(tagged >= 1u);
  assert(contains(label, "ROE DEER"));
  deer = findAnimal(wildlife, deer_id);
  assert(deer != nullptr);
  assert(deer->spotted_s > 0.0);
  assert(wildlife.codex()[deer_index].spotted);
  assert(wildlife.codex()[deer_index].discovered);

  // Optics cone pointed the wrong way tags nothing.
  std::string reverse_label;
  assert(wildlife.spotWildlifeWithOptics(eye, {0.0, 0.0, 1.0}, 60.0, 0.10,
                                         &reverse_label) == 0u);
  assert(reverse_label.empty());

  // Kill and harvest drive the codex counters.
  deer = findAnimal(wildlife, deer_id);
  assert(deer != nullptr);
  const WildlifeShotResult kill = shootVitals(wildlife, *deer, 30.0, AmmoType::FMJ);
  assert(kill.killed);
  assert(wildlife.codex()[deer_index].kills == 1u);
  assert(wildlife.codex()[deer_index].discovered);

  deer = findAnimal(wildlife, deer_id);
  assert(deer != nullptr);
  assert(wildlife.fieldDressNearestCarcass(deer->position).success);
  assert(wildlife.codex()[deer_index].harvests == 1u);
  assert(wildlife.codex()[deer_index].pristine_harvests == 1u);
  assert(wildlife.codex()[deer_index].best_quality == TrophyQuality::Pristine);
  assert(wildlife.totalHarvestedCount() == 1u);

  // clear() rewinds all counters, the bag and the population.
  wildlife.clear();
  assert(wildlife.animals().empty());
  assert(wildlife.tracks().empty());
  assert(wildlife.bag().items.empty());
  assert(wildlife.totalHarvestedCount() == 0u);
  assert(wildlife.aliveCount() == 0u);
  assert(!wildlife.codex()[deer_index].discovered);
  assert(!wildlife.codex()[deer_index].spotted);

  std::printf("[PASS] Test 11: optics tagging, codex kill/harvest counters, arena reset\n");
}

// ---------------------------------------------------------------------------
// 12. Long-run stability: no animal escapes the world or the exclusion zones
// ---------------------------------------------------------------------------

void testLongRunStabilityAndZoneDiscipline() {
  BiomeWorldSystem biomes;
  biomes.initDefaultWorldLayout();
  biomes.setSeason(SeasonKind::Autumn);

  WildlifeAndHuntingSystem wildlife;
  wildlife.initForBiomeWorld(biomes);
  wildlife.setWind(kPi * 0.75, 6.0);

  const Vec3 village = biomes.villageSpawnPos();
  const Vec3 forward{1.0, 0.0, 0.0};
  int warnings = 0;
  for (int i = 0; i < 400; ++i) {
    const double t = static_cast<double>(i) * 0.1;
    const Vec3 player{30.0 * std::cos(t * 0.35), 0.0, 40.0 + 30.0 * std::sin(t * 0.35)};
    const WildlifeTickOutput tick =
        wildlife.step(0.1, player, forward, true, (i % 3) == 0, 0.55, SeasonKind::Autumn,
                      nullptr);
    if (!tick.warning_banner.empty()) {
      ++warnings;
    }
    assert(tick.player_damage >= 0.0);
    assert(tick.encumbrance_speed_scale > 0.0);
  }

  assert(wildlife.aliveCount() > 0u);
  for (const WildlifeInstance& animal : wildlife.animals()) {
    // Village dome and Rift footprint are never breached.
    assert(horizontalDistance(animal.position, village) > 24.0);
    assert(horizontalDistance(animal.position, Vec3{0.0, 0.0, 0.0}) > 26.0);
    assert(animal.position.y >= 0.0);
    assert(animal.position.x > -400.0 && animal.position.x < 400.0);
    assert(animal.position.z > -400.0 && animal.position.z < 400.0);
    assert(animal.health <= animal.max_health);
    assert(animal.health >= 0.0f);
    if (!animal.alive) {
      assert(animal.state == WildlifeState::Dead);
    }
  }

  // Tracks are bounded and age out on their own.
  assert(wildlife.tracks().size() <= 360u);
  for (const AnimalTrackPoint& track : wildlife.tracks()) {
    assert(track.age_s <= track.max_lifetime_s);
    assert(track.visibility > 0.0 && track.visibility <= 1.0);
  }

  // Threat banners stay reachable across a long session.
  for (int i = 0; i < 260; ++i) {
    const WildlifeTickOutput tick =
        wildlife.step(0.1, Vec3{34.0, 0.0, -30.0}, forward, true, false, 0.2,
                      SeasonKind::Winter, nullptr);
    if (!tick.warning_banner.empty()) {
      ++warnings;
    }
  }
  assert(warnings > 0);
  assert(wildlife.tracks().size() <= 360u);

  // A dead player flag stops damage while the ecology keeps ticking.
  const WildlifeTickOutput dead_tick =
      wildlife.step(0.1, Vec3{34.0, 0.0, -30.0}, forward, false, false, 0.2,
                    SeasonKind::Winter, nullptr);
  assert(near(dead_tick.player_damage, 0.0));

  std::printf("[PASS] Test 12: 60 s roaming stability, zone discipline, bounded tracks\n");
}

}  // namespace

int main() {
  testSpeciesMetadataAndBiomePopulation();
  testWindScentStealthAndGhillie();
  testGunshotAcoustics();
  testCapercaillieFlightAndMidairKill();
  testFeralDogPackMoraleBreak();
  testWildBoarChargeAndOvershootStagger();
  testBrownBearThreatDisplayDeescalationAndMaul();
  testForestSpiderAmbushVenomAndCure();
  testSeasonalTracksAndBloodTrails();
  testTrophyGradingBagAndVillageSale();
  testOpticsAndCodex();
  testLongRunStabilityAndZoneDiscipline();
  std::printf("[PASS] step18_wildlife_hunting_test completed\n");
  return 0;
}
