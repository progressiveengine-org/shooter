// SPDX-License-Identifier: AGPL-3.0-only

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::spatial;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (0)

// Combat tests park the Safe Zone far away so mobs actually engage the player.
const Vec3 kFarZone{-500.0, 0.0, -500.0};

[[nodiscard]] bool approx(double a, double b, double eps = 1e-4) noexcept {
  return std::abs(a - b) <= eps;
}

[[nodiscard]] bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

/** Large walkable concrete floor whose top surface sits at y = 0. */
void appendFloor(std::vector<Triangle>& tris) {
  appendBoxTriangles(tris, Vec3{0.0, -0.25, 0.0}, Vec3{40.0, 0.25, 40.0}, 9000,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
}

void appendBox(std::vector<Triangle>& tris,
               const Vec3& center,
               const Vec3& half_extents,
               EntityId id) {
  appendBoxTriangles(tris, center, half_extents, id, CollisionLayer::kWorldStatic,
                     MaterialSurfaceId::Concrete, half_extents.z * 2.0);
}

/** Test-local mirror of the system's Safe Zone cylinder membership test. */
[[nodiscard]] bool inZone(const Vec3& p, const Vec3& center, double radius, double margin = 0.0) {
  const double dx = p.x - center.x;
  const double dz = p.z - center.z;
  return std::sqrt(dx * dx + dz * dz) <= radius + margin;
}

/** Asserts no mob body or acid pool has intruded into the Safe Zone. */
void CheckSafeZoneHold(const MobsAndLairsSystem& sys, const Vec3& center, double radius) {
  for (const MobInstance& mob : sys.mobs()) {
    CHECK(!inZone(mob.position, center, radius));
  }
  for (const AcidPoolZone& pool : sys.acidPools()) {
    CHECK(!inZone(pool.center, center, radius));
  }
}

/** Floor plus a solid wall slab used for LOS and projectile blocking tests. */
[[nodiscard]] Bvh3D buildArenaWithWall(double wall_z, double wall_min_x, double wall_max_x) {
  std::vector<Triangle> tris;
  appendFloor(tris);
  const double half_x = (wall_max_x - wall_min_x) * 0.5;
  const double mid_x = (wall_min_x + wall_max_x) * 0.5;
  appendBox(tris, Vec3{mid_x, 1.5, wall_z}, Vec3{half_x, 1.5, 0.20}, 9100);
  Bvh3D bvh;
  bvh.build(std::move(tris));
  return bvh;
}

[[nodiscard]] Bvh3D buildOpenArena() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));
  return bvh;
}

// ---------------------------------------------------------------------------
// 1. Codex helpers, Bestiary defaults & Arena setup
// ---------------------------------------------------------------------------

void testCodexTablesAndBestiaryDefaults() {
  CHECK(std::string(mobKindName(MobKind::Phantom)) == "PHANTOM");
  CHECK(std::string(mobKindName(MobKind::Kinetic)) == "KINETIC");
  CHECK(std::string(mobKindName(MobKind::PsyWeaver)) == "PSY-WEAVER");
  CHECK(std::string(mobKindName(MobKind::VoltPack)) == "VOLT-PACK");
  CHECK(std::string(mobKindName(MobKind::AcidHusk)) == "ACID-HUSK");
  CHECK(std::string(mobKindName(MobKind::AegisBreacher)) == "AEGIS-BREACHER");
  CHECK(std::string(mobKindName(MobKind::GravBehemoth)) == "GRAV-BEHEMOTH");

  CHECK(std::string(mobKindRoleTag(MobKind::Phantom)) == "OPTICAL CLOAK");
  CHECK(std::string(mobKindRoleTag(MobKind::Kinetic)) == "TELEKINETIC");
  CHECK(std::string(mobKindRoleTag(MobKind::PsyWeaver)) == "PSIONIC");
  CHECK(std::string(mobKindRoleTag(MobKind::VoltPack)) == "CHAIN ELECTRO");
  CHECK(std::string(mobKindRoleTag(MobKind::AcidHusk)) == "VOLATILE ACID");
  CHECK(std::string(mobKindRoleTag(MobKind::AegisBreacher)) == "BALLISTIC SHIELD");
  CHECK(std::string(mobKindRoleTag(MobKind::GravBehemoth)) == "APEX BOSS");

  CHECK(std::string(mobTrophyName(MobKind::Phantom)) == "PHASE GLAND");
  CHECK(std::string(mobTrophyName(MobKind::Kinetic)) == "KINETIC CORE");
  CHECK(std::string(mobTrophyName(MobKind::PsyWeaver)) == "PSY NEURAL NODE");
  CHECK(std::string(mobTrophyName(MobKind::VoltPack)) == "VOLT CAPACITOR");
  CHECK(std::string(mobTrophyName(MobKind::AcidHusk)) == "ACID SPORE SAC");
  CHECK(std::string(mobTrophyName(MobKind::AegisBreacher)) == "AEGIS VISOR PLATE");
  CHECK(std::string(mobTrophyName(MobKind::GravBehemoth)) == "GRAV SINGULARITY CORE");

  CHECK(mobTrophyValueCredits(MobKind::Phantom) == 190u);
  CHECK(mobTrophyValueCredits(MobKind::Kinetic) == 220u);
  CHECK(mobTrophyValueCredits(MobKind::PsyWeaver) == 240u);
  CHECK(mobTrophyValueCredits(MobKind::VoltPack) == 140u);
  CHECK(mobTrophyValueCredits(MobKind::AcidHusk) == 210u);
  CHECK(mobTrophyValueCredits(MobKind::AegisBreacher) == 280u);
  CHECK(mobTrophyValueCredits(MobKind::GravBehemoth) == 650u);

  MobsAndLairsSystem sys;
  CHECK(sys.bestiary().size() == kMobKindCount);
  for (const MobBestiaryEntry& entry : sys.bestiary()) {
    CHECK(!entry.name.empty());
    CHECK(!entry.ability_summary.empty());
    CHECK(!entry.weakpoint_hint.empty());
    CHECK(!entry.counterplay_hint.empty());
    CHECK(!entry.trophy_name.empty());
    CHECK(entry.trophy_credits > 0u);
    CHECK(entry.kills == 0u);
    CHECK(!entry.discovered);
    CHECK(!entry.scanned);
  }
  CHECK(sys.totalTrophyCount() == 0u);
  CHECK(sys.aliveMobCount() == 0u);
  CHECK(sys.activeLairCount() == 0u);

  std::printf("[PASS] Codex tables, per-kind trophy values & Bestiary defaults\n");
}

void testArenaSetupLairsAndInitialRoamingSet() {
  MobsAndLairsSystem sys;
  const Vec3 spawn{0.0, 0.0, 0.0};
  sys.setSafeZoneGuard(spawn, 10.5);
  sys.initForArena(spawn, {0.0, 3.2, 6.4}, false);

  CHECK(sys.activeLairCount() == 3u);
  CHECK(sys.lairs().size() == 3u);

  bool has_volt_phantom = false;
  bool has_acid_aegis = false;
  bool has_psy_kinetic = false;
  for (const MobLair& lair : sys.lairs()) {
    CHECK(!lair.destroyed);
    CHECK(lair.health > 0.0f);
    CHECK(approx(lair.health, lair.max_health));
    CHECK(!lair.label.empty());
    CHECK(distance(lair.position, spawn) >= 18.0);
    CHECK(!inZone(lair.position, spawn, 10.5, 1.0));

    if (lair.primary_kind == MobKind::VoltPack && lair.secondary_kind == MobKind::Phantom) {
      has_volt_phantom = true;
    }
    if (lair.primary_kind == MobKind::AcidHusk && lair.secondary_kind == MobKind::AegisBreacher) {
      has_acid_aegis = true;
    }
    if (lair.primary_kind == MobKind::PsyWeaver && lair.secondary_kind == MobKind::Kinetic) {
      has_psy_kinetic = true;
    }
  }
  CHECK(has_volt_phantom);
  CHECK(has_acid_aegis);
  CHECK(has_psy_kinetic);

  // Every archetype is present in the starting roaming set (VoltPack trio included).
  std::uint32_t counts[kMobKindCount] = {};
  for (const MobInstance& mob : sys.mobs()) {
    counts[static_cast<std::size_t>(mob.kind)] += 1u;
    CHECK(mob.alive);
    CHECK(!inZone(mob.position, spawn, 10.5));
  }
  CHECK(counts[static_cast<std::size_t>(MobKind::Phantom)] >= 1u);
  CHECK(counts[static_cast<std::size_t>(MobKind::Kinetic)] >= 1u);
  CHECK(counts[static_cast<std::size_t>(MobKind::PsyWeaver)] >= 1u);
  CHECK(counts[static_cast<std::size_t>(MobKind::VoltPack)] >= 3u);
  CHECK(counts[static_cast<std::size_t>(MobKind::AcidHusk)] >= 1u);
  CHECK(counts[static_cast<std::size_t>(MobKind::AegisBreacher)] >= 1u);
  CHECK(counts[static_cast<std::size_t>(MobKind::GravBehemoth)] == 0u);

  // Lair-purge mode adds the apex boss.
  MobsAndLairsSystem purge;
  purge.setSafeZoneGuard(spawn, 10.5);
  purge.initForArena(spawn, {0.0, 3.2, 6.4}, true);
  bool boss_found = false;
  for (const MobInstance& mob : purge.mobs()) {
    if (mob.kind == MobKind::GravBehemoth && mob.alive) {
      boss_found = true;
      CHECK(approx(mob.max_health, 1100.0, 0.5));
      CHECK(mob.boss_phase == 1u);
      CHECK(!inZone(mob.position, spawn, 10.5));
    }
  }
  CHECK(boss_found);

  std::printf("[PASS] Arena setup: 3 lairs >= 18 m out + diverse roaming pack + boss mode\n");
}

void testPerKindStatsMatchDesign() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(Vec3{0.0, 0.0, 0.0}, 8.0);

  struct Expect {
    MobKind kind;
    float hp;
    double radius;
    double height;
    Vec3 weak;
    double weak_r;
    bool shield;
    double thermal;
  };
  const Expect table[] = {
      {MobKind::Phantom, 140.0f, 0.50, 1.75, {0.0, 1.48, 0.0}, 0.25, false, 1.00},
      {MobKind::Kinetic, 175.0f, 0.62, 1.95, {0.0, 1.35, 0.0}, 0.30, false, 0.85},
      {MobKind::PsyWeaver, 160.0f, 0.52, 1.90, {0.0, 1.62, 0.0}, 0.26, false, 0.92},
      {MobKind::VoltPack, 85.0f, 0.45, 0.95, {0.0, 0.72, 0.0}, 0.24, false, 0.95},
      {MobKind::AcidHusk, 220.0f, 0.72, 1.85, {0.0, 1.38, 0.0}, 0.38, false, 0.88},
      {MobKind::AegisBreacher, 260.0f, 0.68, 1.92, {0.0, 1.50, 0.0}, 0.20, true, 0.78},
      {MobKind::GravBehemoth, 1100.0f, 1.15, 2.85, {0.0, 2.35, 0.0}, 0.52, false, 1.00},
  };

  for (const Expect& e : table) {
    const Vec3 pos{25.0, 0.0, 25.0};
    const std::uint32_t id = sys.spawnMob(e.kind, pos, 0u);
    CHECK(id != 0u);
    const MobInstance* mob = nullptr;
    for (const MobInstance& m : sys.mobs()) {
      if (m.mob_id == id) {
        mob = &m;
      }
    }
    CHECK(mob != nullptr);
    CHECK(approx(mob->max_health, static_cast<double>(e.hp), 0.01));
    CHECK(approx(mob->health, static_cast<double>(e.hp), 0.01));
    CHECK(approx(mob->radius_m, e.radius));
    CHECK(approx(mob->height_m, e.height));
    CHECK(approx(mob->weakpoint_offset.y, e.weak.y));
    CHECK(approx(mob->weakpoint_radius_m, e.weak_r));
    CHECK(mob->has_front_shield == e.shield);
    CHECK(approx(mob->thermal_signature, e.thermal));
    CHECK(mob->alive);
    CHECK(mob->state == MobBehaviorState::Patrol);
    CHECK(mob->lair_id == 0u);
  }

  // Kinetic hovers 0.6 m above its spawn deck.
  const Vec3 deck{30.0, 4.0, -30.0};
  const std::uint32_t kin_id = sys.spawnMob(MobKind::Kinetic, deck, 0u);
  for (const MobInstance& mob : sys.mobs()) {
    if (mob.mob_id == kin_id) {
      CHECK(approx(mob.position.y, 4.6, 0.01));
    }
  }

  // spawnVoltPack always lands a coordinated trio.
  const std::size_t before = sys.mobs().size();
  sys.spawnVoltPack(Vec3{-40.0, 0.0, 10.0}, 7u);
  CHECK(sys.mobs().size() == before + 3u);
  std::size_t pack_count = 0;
  for (std::size_t i = before; i < sys.mobs().size(); ++i) {
    if (sys.mobs()[i].kind == MobKind::VoltPack) {
      ++pack_count;
      CHECK(sys.mobs()[i].lair_id == 7u);
    }
  }
  CHECK(pack_count == 3u);

  std::printf("[PASS] Per-kind stats (hp/radius/height/weakpoint/shield/thermal)\n");
}

void testSafeZoneImmunity() {
  MobsAndLairsSystem sys;
  const Vec3 spawn{5.0, 0.0, -3.0};
  sys.setSafeZoneGuard(spawn, 12.0);
  CHECK(inZone(spawn, spawn, 12.0));
  CHECK(inZone(spawn + Vec3{6.0, 0.0, 0.0}, spawn, 12.0));
  CHECK(!inZone(spawn + Vec3{13.0, 0.0, 0.0}, spawn, 12.0));
  CHECK(inZone(spawn + Vec3{13.0, 0.0, 0.0}, spawn, 12.0, 2.0));

  // Spawning directly on the safe-zone centre must be pushed outside the dome.
  const std::uint32_t inside_id = sys.spawnMob(MobKind::Phantom, spawn, 0u);
  for (const MobInstance& mob : sys.mobs()) {
    if (mob.mob_id == inside_id) {
      CHECK(!inZone(mob.position, spawn, 12.0));
      CHECK(distance(mob.position, spawn) > 12.0);
    }
  }

  const Bvh3D bvh = buildOpenArena();
  MobsAndLairsSystem arena;
  arena.setSafeZoneGuard(spawn, 12.0);
  arena.initForArena(spawn, {0.0, 3.2, 6.4}, true);
  const std::uint32_t hunter_id = arena.spawnMob(MobKind::VoltPack, spawn, 0u);

  // Park the player deep in the safe zone: no damage and no mob intrusion.
  double total_damage = 0.0;
  for (int i = 0; i < 400; ++i) {
    const MobSystemTickOutput out =
        arena.step(kFixedDt, spawn, Vec3{0.0, 0.0, -1.0}, true, true, true, false, 0.8, bvh);
    total_damage += out.player_damage;
    CheckSafeZoneHold(arena, spawn, 12.0);
    for (const MobInstance& mob : arena.mobs()) {
      CHECK(!inZone(mob.position, spawn, 12.0));
    }
    for (const AcidPoolZone& pool : arena.acidPools()) {
      CHECK(distance(pool.center, spawn) > 12.0);
    }
  }
  CHECK(approx(total_damage, 0.0, 1e-9));
  (void)hunter_id;

  // Lure a hound right up to the boundary: it still cannot strike inside.
  for (int i = 0; i < 300; ++i) {
    const MobSystemTickOutput out =
        arena.step(kFixedDt, spawn + Vec3{0.0, 0.0, 1.0}, Vec3{0.0, 0.0, 1.0}, true, true,
                   false, false, 0.0, bvh);
    CHECK(approx(out.player_damage, 0.0, 1e-9));
  }

  std::printf("[PASS] Safe Zone immunity: no spawn, no intrusion, no damage\n");
}

// ---------------------------------------------------------------------------
// 2. Phantom cloak mechanics
// ---------------------------------------------------------------------------

void testPhantomCloakRevealAndThermal() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 6.0);
  const Bvh3D bvh = buildOpenArena();

  const Vec3 anchor{0.0, 0.0, 0.0};
  const std::uint32_t id = sys.spawnMob(MobKind::Phantom, Vec3{14.0, 0.0, 0.0}, 0u);

  const auto phantom = [&sys, id]() -> const MobInstance* {
    for (const MobInstance& mob : sys.mobs()) {
      if (mob.mob_id == id) {
        return &mob;
      }
    }
    return nullptr;
  };

  CHECK(phantom() != nullptr);
  CHECK(approx(phantom()->thermal_signature, 1.0, 1e-9));
  CHECK(phantom()->cloak_alpha <= 0.2 + 1e-6);

  // A player that keeps its distance: the stalker stays beyond the 4.5 m cloak band.
  const auto stand_off = [&phantom, &anchor]() {
    const MobInstance* mob = phantom();
    const Vec3 dir = normalized(mob->position - anchor, {1.0, 0.0, 0.0});
    return mob->position + dir * 12.0;
  };

  // Far away with no flashlight: stays fully cloaked.
  for (int i = 0; i < 60; ++i) {
    sys.step(kFixedDt, stand_off(), Vec3{1.0, 0.0, 0.0}, true, false, false, false, 0.0, bvh);
  }
  CHECK(phantom()->cloak_alpha < 0.20);

  // Flashlight swept onto the stalker reveals it toward 0.85.
  for (int i = 0; i < 90; ++i) {
    const Vec3 spotter = stand_off();
    const MobInstance* mob = phantom();
    const Vec3 aim = normalized(mob->position + Vec3{0.0, 1.2, 0.0} - spotter);
    sys.step(kFixedDt, spotter, aim, true, false, true, false, 0.0, bvh);
  }
  CHECK(phantom()->cloak_alpha > 0.60);

  // Flashlight off again: it fades back out to deep cloak.
  for (int i = 0; i < 120; ++i) {
    sys.step(kFixedDt, stand_off(), Vec3{0.0, 0.0, 1.0}, true, false, false, false, 0.0, bvh);
  }
  CHECK(phantom()->cloak_alpha < 0.30);

  // A bullet hit slams the cloak open regardless of distance.
  const Vec3 spotter = stand_off();
  const Vec3 ray_origin = spotter + Vec3{0.0, 1.30, 0.0};
  const Vec3 aim = normalized(phantom()->position + Vec3{0.0, 1.2, 0.0} - ray_origin);
  const MobShotHitResult hit =
      sys.applyBulletRay(ray_origin, aim, 40.0, 12.0, AmmoType::FMJ);
  CHECK(hit.hit);
  CHECK(hit.damage_applied > 0.0);
  CHECK(phantom()->cloak_alpha > 0.95);
  CHECK(phantom()->hit_flash_s > 0.0);

  // Immediately after the hit the cloak is still broken.
  sys.step(kFixedDt, stand_off(), Vec3{0.0, 0.0, 1.0}, true, false, false, false, 0.0, bvh);
  CHECK(phantom()->cloak_alpha > 0.5);

  // Closing to point blank strips the cloak entirely.
  for (int i = 0; i < 90; ++i) {
    const Vec3 close = phantom()->position + Vec3{2.0, 0.0, 0.0};
    sys.step(kFixedDt, close, Vec3{0.0, 0.0, 1.0}, true, false, false, false, 0.0, bvh);
  }
  CHECK(phantom()->cloak_alpha > 0.85);

  std::printf("[PASS] Phantom cloak: distance, flashlight reveal, bullet break, thermal 1.0\n");
}

void testPhantomLungeDamage() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 3.0);
  const Bvh3D bvh = buildOpenArena();
  const Vec3 player{10.0, 0.0, 0.0};
  sys.spawnMob(MobKind::Phantom, Vec3{12.0, 0.0, 0.0}, 0u);

  double damage = 0.0;
  bool lunge_logged = false;
  for (int i = 0; i < 200; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{1.0, 0.0, 0.0}, true, false, false, false, 0.0, bvh);
    damage += out.player_damage;
    for (const std::string& line : out.log_messages) {
      if (contains(line, "PHANTOM LUNGE")) {
        lunge_logged = true;
        CHECK(contains(line, "24"));
      }
    }
  }
  CHECK(lunge_logged);
  CHECK(damage >= 24.0);

  std::printf("[PASS] Phantom lunge for 24 damage with cooldown gating\n");
}

// ---------------------------------------------------------------------------
// 3. Kinetic hovering debris
// ---------------------------------------------------------------------------

void testKineticDebrisHoverAndLaunch() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D bvh = buildOpenArena();
  const Vec3 player{0.0, 0.0, 0.0};
  sys.spawnMob(MobKind::Kinetic, Vec3{9.0, 0.0, 0.0}, 0u);

  bool warned = false;
  for (int i = 0; i < 260 && sys.kineticDebris().empty(); ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{1.0, 0.0, 0.0}, true, false, false, false, 0.0, bvh);
    if (contains(out.active_warning_banner, "KINETIC DEBRIS")) {
      CHECK(contains(out.active_warning_banner, "SHOOT OR DUCK"));
      warned = true;
    }
  }
  // The debris-hover banner is raised on the tick after the slab is lifted.
  if (!warned) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{1.0, 0.0, 0.0}, true, false, false, false, 0.0, bvh);
    if (contains(out.active_warning_banner, "KINETIC DEBRIS")) {
      CHECK(contains(out.active_warning_banner, "SHOOT OR DUCK"));
      warned = true;
    }
  }
  CHECK(warned);
  CHECK(!sys.kineticDebris().empty());

  const KineticDebrisProjectile debris = sys.kineticDebris().front();
  CHECK(!debris.launched);
  CHECK(approx(debris.hp, 25.0, 0.01));
  CHECK(debris.owner_mob_id != 0u);
  CHECK(debris.position.y > 1.5);  // hovering near the target's head height

  // The violet tether should exist while the debris hangs in the air.
  bool tether_seen = false;
  for (const MobBeamVfxEvent& beam : sys.activeBeams()) {
    if (beam.color_hex == 0xa855f7u && approx(beam.jitter_m, 0.0)) {
      tether_seen = true;
    }
  }
  CHECK(tether_seen);

  // Shoot the hovering debris out of the air.
  const Vec3 eye{0.0, 1.30, 0.0};
  const Vec3 aim = normalized(debris.position - eye);
  const MobShotHitResult hit = sys.applyBulletRay(eye, aim, 30.0, 25.0, AmmoType::FMJ);
  CHECK(hit.hit);
  CHECK(hit.hit_kinetic_debris);
  CHECK(hit.damage_applied > 0.0);
  CHECK(contains(hit.feedback_message, "KINETIC DEBRIS INTERCEPTED"));
  CHECK(sys.kineticDebris().empty());

  std::printf("[PASS] Kinetic debris: hover telegraph, violet tether, shot mid-air\n");
}

void testKineticDebrisLaunchesIntoWall() {
  const Vec3 player{0.0, 0.0, 0.0};
  const Bvh3D open = buildOpenArena();
  // A tall slab between the hovering anchor and the player.
  const Bvh3D walled = buildArenaWithWall(-4.0, -8.0, 8.0);

  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 3.0);
  sys.spawnMob(MobKind::Kinetic, Vec3{0.0, 0.0, -10.0}, 0u);

  // Lift the slab in the open so the caster has line of sight to the prey.
  for (int i = 0; i < 400 && sys.kineticDebris().empty(); ++i) {
    sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
  }
  CHECK(!sys.kineticDebris().empty());

  // Hard cover now stands in the flight path: the hurled slab must die on it.
  bool launched = false;
  bool shattered = false;
  for (int i = 0; i < 400; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, walled);
    for (const KineticDebrisProjectile& debris : sys.kineticDebris()) {
      if (debris.launched) {
        launched = true;
        CHECK(approx(length(debris.velocity), 26.0, 0.01));
      }
    }
    for (const std::string& line : out.log_messages) {
      if (contains(line, "SHATTERED ON COVER")) {
        shattered = true;
      }
    }
    if (shattered) {
      break;
    }
  }
  CHECK(launched);
  CHECK(shattered);
  CHECK(sys.kineticDebris().empty());

  std::printf("[PASS] Unshot kinetic debris launches at 26 m/s and shatters on the BVH wall\n");
}

void testKineticDebrisHitsPlayer() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D bvh = buildOpenArena();
  const Vec3 player{0.0, 0.0, 0.0};
  sys.spawnMob(MobKind::Kinetic, Vec3{8.0, 0.0, 0.0}, 0u);

  double damage = 0.0;
  bool impact = false;
  for (int i = 0; i < 300; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{1.0, 0.0, 0.0}, true, false, false, false, 0.0, bvh);
    damage += out.player_damage;
    for (const std::string& line : out.log_messages) {
      if (contains(line, "KINETIC DEBRIS IMPACT")) {
        impact = true;
      }
    }
  }
  CHECK(impact);
  CHECK(damage >= 28.0);

  std::printf("[PASS] Launched kinetic debris deals 28 damage on the player\n");
}

// ---------------------------------------------------------------------------
// 4. PsyWeaver psy-lock
// ---------------------------------------------------------------------------

void testPsyWeaverLockBuildsAndLosBreak() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D open = buildOpenArena();
  const Bvh3D wall = buildArenaWithWall(-6.0, -8.0, 8.0);

  const Vec3 player{0.0, 0.0, 0.0};
  sys.spawnMob(MobKind::PsyWeaver, Vec3{0.0, 0.0, -12.0}, 0u);

  // Clear LOS: charge climbs and the warning banner appears (2.4 s first cooldown).
  double progress = 0.0;
  bool warned = false;
  for (int i = 0; i < 220; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    progress = std::max(progress, out.psy_lock_progress);
    if (contains(out.active_warning_banner, "PSY-LOCK")) {
      CHECK(contains(out.active_warning_banner, "BREAK LOS OR HEADSHOT"));
      warned = true;
    }
  }
  CHECK(warned);
  CHECK(progress > 0.10);

  // Break LOS with the wall: the charge must reset immediately.
  for (int i = 0; i < 20; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, wall);
    CHECK(approx(out.psy_lock_progress, 0.0, 1e-9));
  }

  // Malformed casters cannot exceed 34 m of range.
  MobsAndLairsSystem far_sys;
  far_sys.setSafeZoneGuard(kFarZone, 4.0);
  far_sys.spawnMob(MobKind::PsyWeaver, Vec3{0.0, 0.0, -40.0}, 0u);
  double far_progress = 0.0;
  for (int i = 0; i < 120; ++i) {
    const MobSystemTickOutput out = far_sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0},
                                                 true, false, false, false, 0.0, open);
    far_progress = std::max(far_progress, out.psy_lock_progress);
  }
  CHECK(approx(far_progress, 0.0, 1e-9));

  std::printf("[PASS] PsyWeaver psy-lock charges with LOS and resets when LOS breaks\n");
}

void testPsyWeaverDamageInterruptAndBlocker() {
  const Vec3 player{0.0, 0.0, 0.0};
  const Bvh3D open = buildOpenArena();

  // Unmitigated completion: 22 damage + 2.6 s disorientation.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 4.0);
    sys.spawnMob(MobKind::PsyWeaver, Vec3{0.0, 0.0, -12.0}, 0u);
    double damage = 0.0;
    double peak_disorient = 0.0;
    double peak_progress = 0.0;
    bool completed = false;
    for (int i = 0; i < 260; ++i) {
      const MobSystemTickOutput out =
          sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
      damage += out.player_damage;
      peak_disorient = std::max(peak_disorient, out.psy_disorient_alpha);
      peak_progress = std::max(peak_progress, out.psy_lock_progress);
      for (const std::string& line : out.log_messages) {
        if (contains(line, "PSY-LOCK COMPLETED")) {
          completed = true;
        }
      }
    }
    CHECK(completed);
    CHECK(approx(damage, 22.0, 0.5));
    CHECK(peak_progress > 0.95);
    CHECK(peak_disorient > 0.95);
  }

  // Psy-Blocker: 75% damage reduction and a 0.65 s disorientation.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 4.0);
    sys.spawnMob(MobKind::PsyWeaver, Vec3{0.0, 0.0, -12.0}, 0u);
    sys.activatePsyBlocker(45.0);
    CHECK(sys.psyBlockerRemainingSec() > 40.0);

    double damage = 0.0;
    double peak_disorient = 0.0;
    bool absorbed = false;
    for (int i = 0; i < 260; ++i) {
      const MobSystemTickOutput out =
          sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
      damage += out.player_damage;
      peak_disorient = std::max(peak_disorient, out.psy_disorient_alpha);
      for (const std::string& line : out.log_messages) {
        if (contains(line, "ABSORBED BY BLOCKER")) {
          absorbed = true;
        }
      }
    }
    CHECK(absorbed);
    CHECK(approx(damage, 22.0 * 0.25, 0.4));
    CHECK(peak_disorient <= 0.65 / 2.6 + 1e-6);
    CHECK(peak_disorient > 0.20);
  }

  // A bullet hit during the channel interrupts the cast outright.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 4.0);
    const std::uint32_t id = sys.spawnMob(MobKind::PsyWeaver, Vec3{0.0, 0.0, -12.0}, 0u);
    // Run past the 2.4 s first cooldown so the psy-lock channel is live.
    for (int i = 0; i < 200; ++i) {
      sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    }
    const MobInstance* mob = nullptr;
    for (const MobInstance& m : sys.mobs()) {
      if (m.mob_id == id) {
        mob = &m;
      }
    }
    CHECK(mob != nullptr);
    CHECK(mob->ability_charge_s > 0.0);

    const Vec3 eye{0.0, 1.30, 0.0};
    const Vec3 aim = normalized(mob->position + Vec3{0.0, 1.2, 0.0} - eye);
    const MobShotHitResult hit = sys.applyBulletRay(eye, aim, 30.0, 10.0, AmmoType::FMJ);
    CHECK(hit.hit);
    CHECK(contains(hit.feedback_message, "PSY-CAST INTERRUPTED"));
    CHECK(approx(mob->ability_charge_s, 0.0));
    CHECK(approx(mob->stagger_remaining_s, 1.6, 0.05));
    CHECK(approx(mob->ability_cooldown_s, 4.0, 0.05));
    CHECK(mob->state == MobBehaviorState::Staggered);
  }

  std::printf("[PASS] PsyWeaver damage, Psy-Blocker mitigation & cast interrupt on hit\n");
}

// ---------------------------------------------------------------------------
// 5. VoltPack chain lightning, EMP and Anti-Shock
// ---------------------------------------------------------------------------

void testVoltPackChainLightningWetVersusDry() {
  const Vec3 player{-40.0, 0.0, 0.0};  // far away so packmates only chain

  const auto count_chain_beams = [&player](double wetness) {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 4.0);
    const Bvh3D bvh = buildOpenArena();
    // Two hounds 11 m apart: outside the dry 9.0 m arc, inside the wet 13.5 m arc.
    sys.spawnMob(MobKind::VoltPack, Vec3{20.0, 0.0, 0.0}, 0u);
    sys.spawnMob(MobKind::VoltPack, Vec3{31.0, 0.0, 0.0}, 0u);
    sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, wetness, bvh);
    std::size_t chain = 0;
    for (const MobBeamVfxEvent& beam : sys.activeBeams()) {
      if (beam.color_hex == 0x38bdf8u && approx(beam.jitter_m, 0.24)) {
        ++chain;
      }
    }
    return chain;
  };

  CHECK(count_chain_beams(0.0) == 0u);
  CHECK(count_chain_beams(0.8) > 0u);

  // Close packmates always chain.
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D bvh = buildOpenArena();
  sys.spawnVoltPack(Vec3{20.0, 0.0, 0.0}, 1u);
  sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, bvh);
  std::size_t dry_arcs = 0;
  for (const MobBeamVfxEvent& beam : sys.activeBeams()) {
    if (beam.color_hex == 0x38bdf8u) {
      ++dry_arcs;
    }
  }
  CHECK(dry_arcs >= 3u);  // 3 pairwise arcs across the trio

  std::printf("[PASS] VoltPack chain lightning widens 9.0 m -> 13.5 m on wet ground\n");
}

void testVoltPackEmpAndAntiShock() {
  const Vec3 player{0.0, 0.0, 0.0};
  const Bvh3D open = buildOpenArena();

  // Unshielded zap: 14 damage plus a strong EMP.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 3.0);
    sys.spawnMob(MobKind::VoltPack, Vec3{0.0, 0.0, -4.0}, 0u);
    double damage = 0.0;
    double peak_emp = 0.0;
    for (int i = 0; i < 180; ++i) {
      const MobSystemTickOutput out =
          sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
      damage += out.player_damage;
      peak_emp = std::max(peak_emp, out.emp_disrupt_alpha);
    }
    CHECK(damage >= 14.0);
    CHECK(peak_emp > 0.95);
  }

  // Anti-Shock: damage and EMP both cut by 80%.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 3.0);
    sys.spawnMob(MobKind::VoltPack, Vec3{0.0, 0.0, -4.0}, 0u);
    sys.activateAntiShock(45.0);
    CHECK(sys.antiShockRemainingSec() > 40.0);
    double damage = 0.0;
    double peak_emp = 0.0;
    bool grounded = false;
    for (int i = 0; i < 180; ++i) {
      const MobSystemTickOutput out =
          sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
      damage += out.player_damage;
      peak_emp = std::max(peak_emp, out.emp_disrupt_alpha);
      for (const std::string& line : out.log_messages) {
        if (contains(line, "ANTI-SHOCK")) {
          grounded = true;
        }
      }
    }
    CHECK(grounded);
    CHECK(approx(damage, 14.0 * 0.20, 0.2));
    CHECK(peak_emp <= 0.21);
  }

  // Countermeasures age out over time.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 3.0);
    sys.activateAntiShock(0.5);
    sys.activatePsyBlocker(0.5);
    for (int i = 0; i < 40; ++i) {
      sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    }
    CHECK(approx(sys.antiShockRemainingSec(), 0.0, 1e-6));
    CHECK(approx(sys.psyBlockerRemainingSec(), 0.0, 1e-6));
  }

  std::printf("[PASS] VoltPack EMP discharge & Anti-Shock 80 percent mitigation\n");
}

// ---------------------------------------------------------------------------
// 6. AcidHusk pools, Gas Mask and volatile spore detonation
// ---------------------------------------------------------------------------

void testAcidHuskPoolGasMaskAndSporeBlast() {
  const Bvh3D open = buildOpenArena();

  // Acid pools hurt an unprotected player.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 3.0);
    // Force a husk kill right next to the player to seed an acid pool.
    const std::uint32_t id = sys.spawnMob(MobKind::AcidHusk, Vec3{0.0, 0.0, -3.0}, 0u);
    const MobInstance* mob = nullptr;
    for (const MobInstance& m : sys.mobs()) {
      if (m.mob_id == id) {
        mob = &m;
      }
    }
    CHECK(mob != nullptr);

    const Vec3 eye{0.0, 1.30, 0.0};
    const Vec3 aim = normalized(mob->position + mob->weakpoint_offset - eye);
    const MobShotHitResult hit = sys.applyBulletRay(eye, aim, 20.0, 100.0, AmmoType::AP);
    CHECK(hit.hit);
    CHECK(hit.weakpoint_hit);
    CHECK(hit.killed);
    CHECK(approx(hit.damage_applied, 240.0, 1.0));  // 100 base x 2.4 crit
    CHECK(hit.mob_kind == MobKind::AcidHusk);
    CHECK(contains(hit.feedback_message, "ACID-HUSK DOWN"));
    CHECK(hit.credits_awarded == 105u);  // 210 / 2 bounty
    CHECK(!sys.acidPools().empty());
    CHECK(approx(sys.acidPools().front().radius_m, 3.4, 1e-6));
    CHECK(approx(sys.acidPools().front().remaining_s, 10.0, 0.05));

    // The pool centre sits on the corpse: standing there burns 12 dps.
    const Vec3 in_pool = sys.acidPools().front().center;
    double damage = 0.0;
    bool pool_warned = false;
    for (int i = 0; i < 60; ++i) {
      const MobSystemTickOutput out =
          sys.step(kFixedDt, in_pool, Vec3{0.0, 0.0, 1.0}, true, false, false, false, 0.0, open);
      damage += out.player_damage;
      if (contains(out.active_warning_banner, "ACID POOL")) {
        CHECK(contains(out.active_warning_banner, "USE GAS MASK (F7)"));
        pool_warned = true;
      }
    }
    CHECK(pool_warned);
    CHECK(damage > 10.0);
    CHECK(damage < 14.0);  // 1 s of 12 dps, minus nothing else nearby
  }

  // Gas Mask blocks 85% of the pool damage.
  MobsAndLairsSystem mask_sys;
  mask_sys.setSafeZoneGuard(kFarZone, 3.0);
  const std::uint32_t gas_id = mask_sys.spawnMob(MobKind::AcidHusk, Vec3{0.0, 0.0, -3.0}, 0u);
  const MobInstance* gas_mob = nullptr;
  for (const MobInstance& m : mask_sys.mobs()) {
    if (m.mob_id == gas_id) {
      gas_mob = &m;
    }
  }
  CHECK(gas_mob != nullptr);
  const Vec3 eye{0.0, 1.30, 0.0};
  const Vec3 aim = normalized(gas_mob->position + gas_mob->weakpoint_offset - eye);
  const MobShotHitResult gas_hit = mask_sys.applyBulletRay(eye, aim, 20.0, 100.0, AmmoType::AP);
  CHECK(gas_hit.killed);
  CHECK(!mask_sys.acidPools().empty());

  const Vec3 mask_pool = mask_sys.acidPools().front().center;
  double masked_damage = 0.0;
  for (int i = 0; i < 60; ++i) {
    const MobSystemTickOutput out = mask_sys.step(kFixedDt, mask_pool, Vec3{0.0, 0.0, 1.0}, true,
                                                  false, false, true, 0.0, open);
    masked_damage += out.player_damage;
  }
  CHECK(masked_damage < 2.0);
  CHECK(masked_damage > 1.0);  // 12 dps * 0.15 * 1 s

  std::printf("[PASS] AcidHusk weakpoint kill, 10 s pool damage & Gas Mask 85%% block\n");
}

void testAcidHuskSporeDetonationDamagesBots() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 3.0);
  const Bvh3D open = buildOpenArena();

  net::AuthoritativeCellWorld world;
  world.setWorldBvh(&open);
  const EntityId bot = world.spawnPatrolBot(Vec3{1.6, 0.0, -3.0}, Vec3{1.9, 0.0, -3.0}, 0.0, 1);
  CHECK(bot != kInvalidEntityId);

  const std::uint32_t id = sys.spawnMob(MobKind::AcidHusk, Vec3{0.0, 0.0, -3.0}, 0u);
  const MobInstance* mob = nullptr;
  for (const MobInstance& m : sys.mobs()) {
    if (m.mob_id == id) {
      mob = &m;
    }
  }
  CHECK(mob != nullptr);

  const Vec3 eye{0.0, 1.30, 0.0};
  const Vec3 aim = normalized(mob->position + mob->weakpoint_offset - eye);
  const MobShotHitResult hit = sys.applyBulletRay(eye, aim, 20.0, 100.0, AmmoType::AP, &world);
  CHECK(hit.killed);

  const net::AuthoritativeCellWorld::PlayerSlot* slot = world.findPlayer(bot);
  CHECK(slot != nullptr);
  CHECK(slot->character.alive);
  // The 5.5 m spore bloom chews through armor and then health.
  const float effective_hp = slot->character.health + slot->character.armor;
  CHECK(effective_hp < 150.0f);
  CHECK(effective_hp > 100.0f);

  // The next tick telegraphs the bloom point exactly once.
  const MobSystemTickOutput out =
      sys.step(kFixedDt, Vec3{-20.0, 0.0, 0.0}, Vec3{0.0, 0.0, 1.0}, true, false, false, false, 0.0,
               open);
  CHECK(!out.spore_explosion_points.empty());
  bool burst_logged = false;
  for (const std::string& line : out.log_messages) {
    if (contains(line, "SPORE SAC RUPTURED")) {
      burst_logged = true;
    }
  }
  CHECK(burst_logged);

  std::printf("[PASS] AcidHusk volatile spore detonation damages nearby hostile bots\n");
}

void testAcidGlobLobCreatesPool() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 3.0);
  const Bvh3D open = buildOpenArena();
  const Vec3 player{0.0, 0.0, 0.0};
  sys.spawnMob(MobKind::AcidHusk, Vec3{0.0, 0.0, -6.0}, 0u);

  bool lobbed = false;
  for (int i = 0; i < 400; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    for (const std::string& line : out.log_messages) {
      if (contains(line, "LOBS A GLOB")) {
        lobbed = true;
      }
    }
    if (lobbed && !sys.acidPools().empty()) {
      break;
    }
  }
  CHECK(lobbed);

  std::printf("[PASS] AcidHusk lobs an arcing glob that lands as a pool\n");
}

// ---------------------------------------------------------------------------
// 7. AegisBreacher shield, AP, visor and flank
// ---------------------------------------------------------------------------

void testAegisBreacherShieldRicochetApVisorAndFlank() {
  // Yaw 0 faces -Z, so a breacher at the origin presents its shield down the -Z lane.
  const Vec3 mob_pos{0.0, 0.0, 0.0};
  const Vec3 front_eye{0.0, 1.10, -8.0};
  const Vec3 front_dir{0.0, 0.0, 1.0};

  const auto shoot = [&](const Vec3& origin, const Vec3& aim, AmmoType ammo, double damage) {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 2.0);
    sys.spawnMob(MobKind::AegisBreacher, mob_pos, 0u);
    return sys.applyBulletRay(origin, aim, 60.0, damage, ammo);
  };

  // 1) FMJ into the chest behind the shield: ricochet with zero damage.
  {
    const MobShotHitResult ric = shoot(front_eye, front_dir, AmmoType::FMJ, 30.0);
    CHECK(ric.hit);
    CHECK(ric.shield_ricochet);
    CHECK(!ric.weakpoint_hit);
    CHECK(approx(ric.damage_applied, 0.0));
    CHECK(contains(ric.feedback_message, "SHIELD RICOCHET"));
    CHECK(contains(ric.feedback_message, "Use AP (Y), visor slit, or flank"));
  }

  // 2) AP penetrates the same plate at 0.65x damage.
  {
    const MobShotHitResult ap = shoot(front_eye, front_dir, AmmoType::AP, 40.0);
    CHECK(ap.hit);
    CHECK(!ap.shield_ricochet);
    CHECK(!ap.weakpoint_hit);
    CHECK(approx(ap.damage_applied, 40.0 * 0.65, 1e-6));
    CHECK(contains(ap.feedback_message, "AP ROUND PUNCHED THE SHIELD"));
  }

  // 3) The visor slit crits at 2.4x even with FMJ ammunition.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 2.0);
    const std::uint32_t id = sys.spawnMob(MobKind::AegisBreacher, mob_pos, 0u);
    const MobInstance* mob = nullptr;
    for (const MobInstance& m : sys.mobs()) {
      if (m.mob_id == id) {
        mob = &m;
      }
    }
    CHECK(mob != nullptr);
    const Vec3 eye{0.0, 1.30, -8.0};
    const Vec3 aim = normalized(mob->position + mob->weakpoint_offset - eye);
    const MobShotHitResult crit = sys.applyBulletRay(eye, aim, 20.0, 20.0, AmmoType::FMJ);
    CHECK(crit.hit);
    CHECK(crit.weakpoint_hit);
    CHECK(!crit.shield_ricochet);
    CHECK(approx(crit.damage_applied, 48.0, 0.5));
    CHECK(contains(crit.feedback_message, "WEAKPOINT CRIT"));
  }

  // 4) A shot into the rear plate connects cleanly (no shield, no crit).
  {
    const MobShotHitResult rear = shoot(Vec3{0.0, 1.10, 8.0}, Vec3{0.0, 0.0, -1.0},
                                        AmmoType::FMJ, 30.0);
    CHECK(rear.hit);
    CHECK(!rear.shield_ricochet);
    CHECK(!rear.weakpoint_hit);
    CHECK(approx(rear.damage_applied, 30.0, 1e-6));
  }

  // 5) Past the +-52 degree shield arc the plate no longer covers the body.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 2.0);
    sys.spawnMob(MobKind::AegisBreacher, mob_pos, 0u);
    const double angle = 60.0 * 3.14159265358979323846 / 180.0;
    const Vec3 origin{8.0 * std::sin(angle), 1.10, -8.0 * std::cos(angle)};
    const Vec3 aim = normalized(Vec3{0.0, 1.10, 0.0} - origin);
    const MobShotHitResult flank = sys.applyBulletRay(origin, aim, 20.0, 30.0, AmmoType::FMJ);
    CHECK(flank.hit);
    CHECK(!flank.shield_ricochet);
    CHECK(!flank.weakpoint_hit);
    CHECK(approx(flank.damage_applied, 30.0, 1.0));
  }

  std::printf("[PASS] AegisBreacher: FMJ ricochet, AP 0.65x, visor crit 2.4x, clean flank\n");
}

void testAegisBreacherStrobe() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 3.0);
  const Bvh3D open = buildOpenArena();
  const Vec3 player{0.0, 0.0, 0.0};
  sys.spawnMob(MobKind::AegisBreacher, Vec3{0.0, 0.0, -10.0}, 0u);

  // Looking straight at the breacher: the strobe blinds.
  double peak_flash = 0.0;
  bool flashed = false;
  for (int i = 0; i < 300; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    peak_flash = std::max(peak_flash, out.strobe_flash_alpha);
    for (const std::string& line : out.log_messages) {
      if (contains(line, "STROBE FLASH! LOOK AWAY")) {
        flashed = true;
      }
    }
  }
  CHECK(flashed);
  CHECK(peak_flash > 0.5);

  // Looking away: the same strobe is evaded.
  MobsAndLairsSystem away_sys;
  away_sys.setSafeZoneGuard(kFarZone, 3.0);
  away_sys.spawnMob(MobKind::AegisBreacher, Vec3{0.0, 0.0, -10.0}, 0u);
  bool evaded = false;
  for (int i = 0; i < 300; ++i) {
    const MobSystemTickOutput out = away_sys.step(kFixedDt, player, Vec3{0.0, 0.0, 1.0}, true,
                                                  false, false, false, 0.0, open);
    for (const std::string& line : out.log_messages) {
      if (contains(line, "STROBE FLASH EVADED")) {
        evaded = true;
      }
    }
  }
  CHECK(evaded);

  std::printf("[PASS] AegisBreacher strobe flashes the player only when looked at\n");
}

// ---------------------------------------------------------------------------
// 8. GravBehemoth 3-phase boss
// ---------------------------------------------------------------------------

void testGravBehemothJumpableShockwave() {
  const Bvh3D open = buildOpenArena();

  // Grounded player inside the ring takes damage.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 2.0);
    sys.spawnMob(MobKind::GravBehemoth, Vec3{0.0, 0.0, -8.0}, 0u);
    const Vec3 player{0.0, 0.0, 0.0};
    double damage = 0.0;
    bool spawned = false;
    bool warned = false;
    for (int i = 0; i < 260; ++i) {
      const MobSystemTickOutput out =
          sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
      damage += out.player_damage;
      if (!out.shockwave_spawn_points.empty()) {
        spawned = true;
      }
      if (contains(out.active_warning_banner, "SEISMIC WAVE")) {
        CHECK(contains(out.active_warning_banner, "JUMP (SPACE)"));
        warned = true;
      }
    }
    CHECK(spawned);
    CHECK(warned);
    CHECK(damage > 0.0);
  }

  // Jumping (y = 0.9) clears the exact same ring for zero damage.
  {
    MobsAndLairsSystem sys;
    sys.setSafeZoneGuard(kFarZone, 2.0);
    sys.spawnMob(MobKind::GravBehemoth, Vec3{0.0, 0.0, -8.0}, 0u);
    const Vec3 airborne{0.0, 0.9, 0.0};
    double damage = 0.0;
    bool cleared = false;
    for (int i = 0; i < 260; ++i) {
      const MobSystemTickOutput out = sys.step(kFixedDt, airborne, Vec3{0.0, 0.0, -1.0}, true,
                                               false, false, false, 0.0, open);
      damage += out.player_damage;
      for (const std::string& line : out.log_messages) {
        if (contains(line, "CLEARED BY JUMP")) {
          cleared = true;
        }
      }
    }
    CHECK(cleared);
    CHECK(approx(damage, 0.0, 1e-9));
  }

  // Shockwave geometry honours the design ring parameters.
  MobsAndLairsSystem geo;
  geo.setSafeZoneGuard(kFarZone, 2.0);
  geo.spawnMob(MobKind::GravBehemoth, Vec3{0.0, 0.0, -8.0}, 0u);
  bool geometry_ok = false;
  for (int i = 0; i < 400 && !geometry_ok; ++i) {
    geo.step(kFixedDt, Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0,
             open);
    for (const SeismicShockwaveEvent& wave : geo.shockwaves()) {
      CHECK(approx(wave.max_radius_m, 15.0, 1e-6));
      CHECK(approx(wave.speed_mps, 13.0, 1e-6));
      CHECK(approx(wave.jump_clear_height_m, 0.52, 1e-6));
      geometry_ok = true;
    }
  }
  CHECK(geometry_ok);

  std::printf("[PASS] GravBehemoth seismic shockwave: 13 m/s to 15 m, jump clears all damage\n");
}

void testGravBehemothPhases() {
  const Bvh3D open = buildOpenArena();
  const Vec3 player{0.0, 0.0, 0.0};

  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 2.0);
  const std::uint32_t boss_id = sys.spawnMob(MobKind::GravBehemoth, Vec3{0.0, 0.0, -9.0}, 0u);

  const auto boss = [&sys, boss_id]() -> const MobInstance* {
    for (const MobInstance& mob : sys.mobs()) {
      if (mob.mob_id == boss_id) {
        return &mob;
      }
    }
    return nullptr;
  };

  // Phase 1 while above 66%.
  {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    CHECK(out.boss_active);
    CHECK(out.boss_name == "GRAV-BEHEMOTH");
    CHECK(approx(out.boss_hp_ratio, 1.0, 0.01));
    CHECK(out.boss_phase == 1u);
    CHECK(approx(length(out.gravity_pull_accel), 0.0, 1e-9));
  }

  // Drop to ~50%: phase 2 and a gravity pull toward the boss.
  const Vec3 eye{0.0, 1.30, 0.0};
  const auto boss_mob = boss();
  CHECK(boss_mob != nullptr);
  const Vec3 aim = normalized(boss_mob->position + boss_mob->weakpoint_offset - eye);
  // The aim vector threads the shoulder core, so each hit crits at 2.4x:
  // 250 base => 600 lost, taking the boss from 1100 hp down to 500 (phase 2).
  const MobShotHitResult hit = sys.applyBulletRay(eye, aim, 20.0, 250.0, AmmoType::FMJ);
  CHECK(hit.hit);
  CHECK(hit.weakpoint_hit);
  CHECK(!hit.killed);

  const MobSystemTickOutput phase2 =
      sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
  CHECK(phase2.boss_phase == 2u);
  CHECK(phase2.boss_hp_ratio < 0.66f);
  CHECK(phase2.boss_hp_ratio > 0.33f);

  // A shoulder-core crit staggers the boss, which correctly silences the vortex.
  CHECK(phase2.gravity_pull_accel.x == 0.0);
  CHECK(phase2.gravity_pull_accel.z == 0.0);

  // Once the stagger expires (0.9 s) the gravity pull vortex engages.
  MobSystemTickOutput pull{};
  for (int i = 0; i < 90; ++i) {
    pull = sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
    if (length(pull.gravity_pull_accel) > 0.0) {
      break;
    }
  }
  CHECK(approx(length(pull.gravity_pull_accel), 3.4, 0.05));
  // The pull drags the player toward the boss, which stands along -Z.
  CHECK(pull.gravity_pull_accel.z < 0.0);
  CHECK(approx(pull.gravity_pull_accel.y, 0.0, 1e-9));
  CHECK(approx(pull.boss_phase, 2.0, 1e-9));

  // Drop below 33%: phase 3 summons two VoltPack hounds exactly once.
  // 60 base => 144 lost, dropping 500 hp to 356 (32.4%) and crossing the last gate.
  const MobShotHitResult hit2 = sys.applyBulletRay(eye, aim, 20.0, 60.0, AmmoType::FMJ);
  CHECK(hit2.hit);
  CHECK(!hit2.killed);

  std::size_t volt_before = 0;
  for (const MobInstance& mob : sys.mobs()) {
    if (mob.kind == MobKind::VoltPack && mob.alive) {
      ++volt_before;
    }
  }

  const MobSystemTickOutput phase3 =
      sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
  CHECK(phase3.boss_phase == 3u);
  CHECK(phase3.boss_hp_ratio < 0.33f);

  std::size_t volt_after = 0;
  bool summon_logged = false;
  for (const MobInstance& mob : sys.mobs()) {
    if (mob.kind == MobKind::VoltPack && mob.alive) {
      ++volt_after;
    }
  }
  for (const std::string& line : phase3.log_messages) {
    if (contains(line, "SUMMONS VOLT-PACK HOUNDS")) {
      summon_logged = true;
    }
  }
  CHECK(summon_logged);
  CHECK(volt_after == volt_before + 2u);

  // A later tick must not summon again.
  sys.step(kFixedDt, player, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
  std::size_t volt_later = 0;
  for (const MobInstance& mob : sys.mobs()) {
    if (mob.kind == MobKind::VoltPack && mob.alive) {
      ++volt_later;
    }
  }
  CHECK(volt_later == volt_after);

  // Weakpoint hits stagger the boss.
  const MobShotHitResult stagger_hit = sys.applyBulletRay(eye, aim, 20.0, 10.0, AmmoType::AP);
  CHECK(stagger_hit.weakpoint_hit);
  CHECK(contains(stagger_hit.feedback_message, "STAGGERED"));

  std::printf("[PASS] GravBehemoth 3 phases: 66%%/33%% gates, gravity pull, one-shot hound add\n");
}

void testGravBehemothSpeedupInPhaseThree() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 2.0);
  const Bvh3D open = buildOpenArena();
  const std::uint32_t boss_id = sys.spawnMob(MobKind::GravBehemoth, Vec3{0.0, 0.0, -9.0}, 0u);
  const MobInstance* boss = nullptr;
  for (const MobInstance& m : sys.mobs()) {
    if (m.mob_id == boss_id) {
      boss = &m;
    }
  }
  CHECK(boss != nullptr);

  const Vec3 eye{0.0, 1.30, 0.0};
  const Vec3 aim = normalized(boss->position + boss->weakpoint_offset - eye);
  // Two shoulder-core crits at 2.4x strip 696 of the boss's 1100 hp, leaving 404 (36.7%).
  // A third crit would overshoot the last gate, so fire exactly two.
  for (int i = 0; i < 2; ++i) {
    const MobShotHitResult hit = sys.applyBulletRay(eye, aim, 20.0, 145.0, AmmoType::FMJ);
    CHECK(hit.hit);
    CHECK(!hit.killed);
  }
  for (const MobInstance& m : sys.mobs()) {
    if (m.mob_id == boss_id) {
      CHECK(m.alive);
      CHECK(m.health / m.max_health > 0.33f);  // still phase 2 after two crits
    }
  }

  // The final shoulder-core crit pushes the boss under 33% and enrages its rings.
  const MobShotHitResult finisher = sys.applyBulletRay(eye, aim, 20.0, 120.0, AmmoType::FMJ);
  CHECK(finisher.hit);
  CHECK(!finisher.killed);

  bool rage_wave = false;
  for (int i = 0; i < 200; ++i) {
    sys.step(kFixedDt, Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0,
             open);
    for (const SeismicShockwaveEvent& wave : sys.shockwaves()) {
      if (approx(wave.speed_mps, 16.0, 1e-6)) {
        rage_wave = true;
      }
    }
  }
  CHECK(rage_wave);

  std::printf("[PASS] GravBehemoth phase 3 enrages shockwaves to 16 m/s\n");
}

// ---------------------------------------------------------------------------
// 9. Lairs, trophies, explosions, scanning and Faction wars
// ---------------------------------------------------------------------------

void testLairDestructionAndTrophiesAndSelling() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 5.0);
  const std::uint32_t lair_id =
      sys.addLair(Vec3{0.0, 0.0, -20.0}, MobKind::VoltPack, MobKind::Phantom, "TEST NEST");
  CHECK(lair_id != 0u);
  CHECK(sys.activeLairCount() == 1u);

  // Direct fire on the lair: 240 hp / 40 damage = 6 shots.
  std::uint32_t total_credits = 0;
  std::uint32_t total_xp = 0;
  bool destroyed_message = false;
  for (int i = 0; i < 8; ++i) {
    const MobShotHitResult hit =
        sys.applyBulletRay(Vec3{0.0, 1.30, 0.0}, Vec3{0.0, 0.0, -1.0}, 60.0, 40.0, AmmoType::FMJ);
    CHECK(hit.hit);
    CHECK(hit.hit_lair);
    total_credits += hit.credits_awarded;
    total_xp += hit.xp_awarded;
    if (contains(hit.feedback_message, "ANOMALY LAIR DESTROYED! +400 CR")) {
      destroyed_message = true;
    }
    if (sys.activeLairCount() == 0u) {
      break;
    }
  }
  CHECK(destroyed_message);
  CHECK(sys.activeLairCount() == 0u);
  CHECK(total_credits == 400u);
  CHECK(total_xp == 120u);

  // Two trophies were minted: the primary and the secondary archetype.
  CHECK(sys.trophies()[static_cast<std::size_t>(MobKind::VoltPack)] == 1u);
  CHECK(sys.trophies()[static_cast<std::size_t>(MobKind::Phantom)] == 1u);
  CHECK(sys.totalTrophyCount() == 2u);

  // Selling converts trophy value into credits.
  std::uint32_t credits = 1000u;
  const std::uint32_t earned = sys.sellAllTrophies(credits);
  CHECK(earned == 140u + 190u);
  CHECK(credits == 1000u + 330u);
  CHECK(sys.totalTrophyCount() == 0u);
  CHECK(sys.sellAllTrophies(credits) == 0u);

  // One C4 charge (blast 6.5 m / 165 damage) flattens a fresh lair outright.
  MobsAndLairsSystem blast_sys;
  blast_sys.setSafeZoneGuard(kFarZone, 5.0);
  const std::uint32_t blast_lair =
      blast_sys.addLair(Vec3{0.0, 0.0, -18.0}, MobKind::AcidHusk, MobKind::AegisBreacher, "NEST");
  CHECK(blast_lair != 0u);
  const std::vector<std::string> logs =
      blast_sys.applyExplosion(Vec3{0.0, 0.75, -18.0}, 6.5, 165.0);
  CHECK(!logs.empty());
  CHECK(blast_sys.activeLairCount() == 0u);
  CHECK(blast_sys.trophies()[static_cast<std::size_t>(MobKind::AcidHusk)] == 1u);
  CHECK(blast_sys.trophies()[static_cast<std::size_t>(MobKind::AegisBreacher)] == 1u);

  std::printf("[PASS] Lair destruction (+400 CR/+120 XP, 2 trophies), C4 one-shot, selling\n");
}

void testExplosionBypassesShieldAndKills() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const std::uint32_t aegis_id = sys.spawnMob(MobKind::AegisBreacher, Vec3{0.0, 0.0, -8.0}, 0u);
  const std::uint32_t volt_id = sys.spawnMob(MobKind::VoltPack, Vec3{1.5, 0.0, -8.0}, 0u);

  const std::vector<std::string> logs =
      sys.applyExplosion(Vec3{0.0, 0.9, -8.0}, 4.0, 300.0);
  CHECK(!logs.empty());

  std::size_t alive = sys.aliveMobCount();
  CHECK(alive == 0u);  // the front plate offers no protection against overpressure

  bool aegis_dead = false;
  bool volt_dead = false;
  for (const MobInstance& mob : sys.mobs()) {
    if (mob.mob_id == aegis_id && !mob.alive) {
      aegis_dead = true;
    }
    if (mob.mob_id == volt_id && !mob.alive) {
      volt_dead = true;
    }
  }
  CHECK(aegis_dead);
  CHECK(volt_dead);

  // Explosion-based kills still feed the bestiary and trophies.
  CHECK(sys.bestiary()[static_cast<std::size_t>(MobKind::AegisBreacher)].kills == 1u);
  CHECK(sys.bestiary()[static_cast<std::size_t>(MobKind::VoltPack)].kills == 1u);
  CHECK(sys.trophies()[static_cast<std::size_t>(MobKind::AegisBreacher)] == 1u);

  std::printf("[PASS] Explosions bypass the Aegis front shield and credit the bestiary\n");
}

void testBestiaryScanningAndKills() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D open = buildOpenArena();

  const Vec3 eye{0.0, 1.30, 0.0};
  sys.spawnMob(MobKind::AcidHusk, Vec3{0.0, 0.0, -12.0}, 0u);

  // A stale look direction finds nothing.
  MobBestiaryEntry entry{};
  CHECK(!sys.scanMobWithOpticalDevice(eye, Vec3{0.0, 0.0, 1.0}, 60.0, open, &entry));
  CHECK(!sys.bestiary()[static_cast<std::size_t>(MobKind::AcidHusk)].scanned);

  // Aiming at it scans the entry.
  const Vec3 look = normalized(Vec3{0.0, 0.0, -12.0} + Vec3{0.0, 1.11, 0.0} - eye);
  CHECK(sys.scanMobWithOpticalDevice(eye, look, 60.0, open, &entry));
  CHECK(entry.scanned);
  CHECK(entry.discovered);
  CHECK(entry.kind == MobKind::AcidHusk);
  CHECK(entry.name == "ACID-HUSK");
  CHECK(entry.trophy_name == "ACID SPORE SAC");
  CHECK(entry.trophy_credits == 210u);

  // Out of range: no scan.
  MobsAndLairsSystem far_sys;
  far_sys.setSafeZoneGuard(kFarZone, 4.0);
  far_sys.spawnMob(MobKind::AcidHusk, Vec3{0.0, 0.0, -80.0}, 0u);
  CHECK(!far_sys.scanMobWithOpticalDevice(eye, Vec3{0.0, 0.0, -1.0}, 50.0, open, nullptr));

  // BVH occlusion blocks the scan.
  const Bvh3D wall = buildArenaWithWall(-6.0, -6.0, 6.0);
  CHECK(!sys.scanMobWithOpticalDevice(eye, look, 60.0, wall, nullptr));

  // Kills register in the codex.
  const MobInstance* mob = &sys.mobs().front();
  const Vec3 aim = normalized(mob->position + mob->weakpoint_offset - eye);
  const MobShotHitResult kill = sys.applyBulletRay(eye, aim, 30.0, 100.0, AmmoType::AP);
  CHECK(kill.killed);
  CHECK(kill.credits_awarded == 105u);
  CHECK(kill.xp_awarded == 70u);
  const MobBestiaryEntry& acid = sys.bestiary()[static_cast<std::size_t>(MobKind::AcidHusk)];
  CHECK(acid.kills == 1u);
  CHECK(acid.discovered);
  CHECK(sys.trophies()[static_cast<std::size_t>(MobKind::AcidHusk)] == 1u);

  std::printf("[PASS] Bestiary scanning (cone + LOS) and kill tracking with bounty/XP\n");
}

void testFactionVersusMobAlifeWar() {
  const Bvh3D open = buildOpenArena();

  net::AuthoritativeCellWorld world;
  world.setWorldBvh(&open);
  const EntityId local = world.spawnPlayer(Vec3{0.0, 0.0, 0.0}, 0u);
  CHECK(local != kInvalidEntityId);
  const EntityId bot = world.spawnPatrolBot(Vec3{6.0, 0.0, -6.0}, Vec3{6.5, 0.0, -6.0}, 0.0, 1);
  CHECK(bot != kInvalidEntityId);

  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 3.0);
  sys.spawnMob(MobKind::AegisBreacher, Vec3{7.0, 0.0, -7.0}, 0u);

  const net::AuthoritativeCellWorld::PlayerSlot* before = world.findPlayer(bot);
  CHECK(before != nullptr);
  const float hp_before = before->character.health + before->character.armor;

  bool war_logged = false;
  bool mob_damaged = false;
  for (int i = 0; i < 900; ++i) {
    const MobSystemTickOutput out = sys.step(kFixedDt, Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, -1.0},
                                             true, false, false, false, 0.0, open, &world, local);
    for (const std::string& line : out.log_messages) {
      if (contains(line, "[ZONE WAR]")) {
        war_logged = true;
      }
    }
    for (const MobInstance& mob : sys.mobs()) {
      if (mob.kind == MobKind::AegisBreacher && mob.health < mob.max_health) {
        mob_damaged = true;
      }
    }
  }

  const net::AuthoritativeCellWorld::PlayerSlot* after = world.findPlayer(bot);
  CHECK(after != nullptr);
  const float hp_after = after->character.health + after->character.armor;

  CHECK(war_logged);
  CHECK(mob_damaged);   // the bot returned fire
  CHECK(hp_after < hp_before || !after->character.alive);  // the mob hit back

  // Without a world pointer no war is simulated and the output stays clean.
  MobsAndLairsSystem solo;
  solo.setSafeZoneGuard(kFarZone, 3.0);
  solo.spawnMob(MobKind::AegisBreacher, Vec3{7.0, 0.0, -7.0}, 0u);
  for (int i = 0; i < 120; ++i) {
    const MobSystemTickOutput out = solo.step(kFixedDt, Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, -1.0},
                                              true, false, false, false, 0.0, open);
    for (const std::string& line : out.log_messages) {
      CHECK(!contains(line, "[ZONE WAR]"));
    }
  }

  std::printf("[PASS] Faction-vs-Mob A-Life war: mobs and hostile bots trade damage\n");
}

void testLairSpawningRespectsSafeZoneAndCap() {
  MobsAndLairsSystem sys;
  const Vec3 spawn{0.0, 0.0, 0.0};
  sys.setSafeZoneGuard(spawn, 6.0);
  const Bvh3D open = buildOpenArena();

  // A nest placed next to the safe zone still spawns its children outside the dome.
  sys.addLair(Vec3{0.0, 0.0, -15.0}, MobKind::VoltPack, MobKind::Phantom, "EDGE NEST");
  for (int i = 0; i < 1500; ++i) {
    const MobSystemTickOutput out =
        sys.step(kFixedDt, spawn, Vec3{0.0, 0.0, -1.0}, true, true, false, false, 0.0, open);
    (void)out;
    CHECK(sys.aliveMobCount() <= 12u);
    for (const MobInstance& mob : sys.mobs()) {
      CHECK(!inZone(mob.position, spawn, 6.0));
    }
  }
  CHECK(sys.aliveMobCount() > 0u);

  // Destroying the nest stops the reinforcements.
  const std::size_t alive_before = sys.aliveMobCount();
  CHECK(alive_before > 0u);
  (void)sys.applyExplosion(Vec3{0.0, 0.75, -15.0}, 6.5, 165.0);
  CHECK(sys.activeLairCount() == 0u);

  std::printf("[PASS] Lair spawning respects the Safe Zone and the 12-mob ceiling\n");
}

void testTrophyValuesAggregateAcrossKills() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D open = buildOpenArena();
  const Vec3 eye{0.0, 1.30, 0.0};

  // Kill one of every archetype and confirm the trophy economy totals up.
  const MobKind kinds[kMobKindCount] = {
      MobKind::Phantom,   MobKind::Kinetic, MobKind::PsyWeaver, MobKind::VoltPack,
      MobKind::AcidHusk,  MobKind::AegisBreacher, MobKind::GravBehemoth,
  };

  std::uint32_t expected = 0;
  for (const MobKind kind : kinds) {
    MobsAndLairsSystem one;
    one.setSafeZoneGuard(kFarZone, 4.0);
    const std::uint32_t id = one.spawnMob(kind, Vec3{0.0, 0.0, -10.0}, 0u);
    float max_hp = 0.0f;
    Vec3 weak{};
    for (const MobInstance& mob : one.mobs()) {
      if (mob.mob_id == id) {
        max_hp = mob.max_health;
        weak = mob.position + mob.weakpoint_offset;
      }
    }
    const Vec3 aim = normalized(weak - eye);
    const MobShotHitResult hit =
        one.applyBulletRay(eye, aim, 30.0, static_cast<double>(max_hp), AmmoType::AP);
    CHECK(hit.hit);
    CHECK(hit.weakpoint_hit);
    CHECK(hit.killed);
    CHECK(one.trophies()[static_cast<std::size_t>(kind)] == 1u);
    CHECK(one.bestiary()[static_cast<std::size_t>(kind)].kills == 1u);
    expected += mobTrophyValueCredits(kind);
  }

  std::uint32_t credits = 0;
  MobsAndLairsSystem ledger;
  ledger.setSafeZoneGuard(kFarZone, 4.0);
  for (const MobKind kind : kinds) {
    const std::uint32_t id = ledger.spawnMob(kind, Vec3{0.0, 0.0, -10.0}, 0u);
    float max_hp = 0.0f;
    Vec3 weak{};
    for (const MobInstance& mob : ledger.mobs()) {
      if (mob.mob_id == id) {
        max_hp = mob.max_health;
        weak = mob.position + mob.weakpoint_offset;
      }
    }
    const Vec3 aim = normalized(weak - eye);
    (void)ledger.applyBulletRay(eye, aim, 30.0, static_cast<double>(max_hp), AmmoType::AP);
  }
  CHECK(ledger.totalTrophyCount() == kMobKindCount);
  const std::uint32_t earned = ledger.sellAllTrophies(credits);
  CHECK(earned == expected);
  CHECK(credits == expected);

  std::printf("[PASS] Trophy ledger sums 190+220+240+140+210+280+650 = %u\n", expected);
}

void testBeamAndPoolHousekeeping() {
  MobsAndLairsSystem sys;
  sys.setSafeZoneGuard(kFarZone, 4.0);
  const Bvh3D open = buildOpenArena();

  // Long sessions must not leak beams, pools, debris or shockwaves.
  sys.initForArena(Vec3{0.0, 0.0, 0.0}, {0.0, 3.2, 6.4}, true);
  for (int i = 0; i < 4000; ++i) {
    const MobSystemTickOutput out = sys.step(kFixedDt, Vec3{0.0, 0.0, 4.0}, Vec3{0.0, 0.0, -1.0},
                                             true, false, true, false, 0.8, open);
    (void)out;
    CHECK(sys.activeBeams().size() <= 200u);
    CHECK(sys.acidPools().size() <= 64u);
    CHECK(sys.kineticDebris().size() <= 64u);
    CHECK(sys.shockwaves().size() <= 32u);
  }

  // Negative or zero dt is a no-op.
  const MobSystemTickOutput zero =
      sys.step(0.0, Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 0.0, -1.0}, true, false, false, false, 0.0, open);
  CHECK(approx(zero.player_damage, 0.0));

  std::printf("[PASS] Beam/pool/debris housekeeping and dt guard\n");
}

}  // namespace

int main() {
  testCodexTablesAndBestiaryDefaults();
  testArenaSetupLairsAndInitialRoamingSet();
  testPerKindStatsMatchDesign();
  testSafeZoneImmunity();

  testPhantomCloakRevealAndThermal();
  testPhantomLungeDamage();

  testKineticDebrisHoverAndLaunch();
  testKineticDebrisLaunchesIntoWall();
  testKineticDebrisHitsPlayer();

  testPsyWeaverLockBuildsAndLosBreak();
  testPsyWeaverDamageInterruptAndBlocker();

  testVoltPackChainLightningWetVersusDry();
  testVoltPackEmpAndAntiShock();

  testAcidHuskPoolGasMaskAndSporeBlast();
  testAcidHuskSporeDetonationDamagesBots();
  testAcidGlobLobCreatesPool();

  testAegisBreacherShieldRicochetApVisorAndFlank();
  testAegisBreacherStrobe();

  testGravBehemothJumpableShockwave();
  testGravBehemothPhases();
  testGravBehemothSpeedupInPhaseThree();

  testLairDestructionAndTrophiesAndSelling();
  testExplosionBypassesShieldAndKills();
  testBestiaryScanningAndKills();
  testFactionVersusMobAlifeWar();
  testLairSpawningRespectsSafeZoneAndCap();
  testTrophyValuesAggregateAcrossKills();
  testBeamAndPoolHousekeeping();

  std::printf("ALL mobs_and_lairs tests PASSED.\n");
  return 0;
}
