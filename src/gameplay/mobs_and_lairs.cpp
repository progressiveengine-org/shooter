// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/mobs_and_lairs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kMaxStepDtS = 0.2;

// Shared body reference heights (Y-up, foot origin at ground contact).
constexpr double kPlayerChestHeightM = 1.30;
constexpr double kPlayerEyeHeightM = 1.55;
constexpr double kMobChestHeightFrac = 0.55;
constexpr double kMobEyeHeightFrac = 0.90;

// Safe Zone exclusion padding so a mob's body never clips the safe dome.
constexpr double kSafeZoneMobMarginM = 0.75;

constexpr std::uint32_t kWalkableMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
    CollisionLayer::kDrivable;

// --- Phantom (optical-cloak stalker) ---------------------------------------
constexpr double kPhantomCloakFarAlpha = 0.12;
constexpr double kPhantomRevealAlpha = 0.85;
constexpr double kPhantomCloakDistanceM = 4.5;
constexpr double kPhantomFlashlightRangeM = 18.0;
constexpr double kPhantomFlashlightDot = 0.80;
constexpr double kPhantomLungeRangeM = 2.6;
constexpr double kPhantomLungeDamage = 24.0;
constexpr double kPhantomLungeCooldownS = 2.2;
constexpr double kPhantomRetreatWindowS = 1.2;
constexpr double kPhantomCloakBreakS = 1.8;
constexpr double kCloakBlendPerS = 9.0;

// --- Kinetic (telekinetic debris hurler) -----------------------------------
constexpr double kKineticHoverM = 0.6;
constexpr double kKineticStandoffM = 9.0;
constexpr double kKineticDebrisChargeS = 1.25;
constexpr double kKineticDebrisSpeedMps = 26.0;
constexpr double kKineticDebrisPlayerDamage = 28.0;
constexpr double kKineticDebrisHp = 25.0f;
constexpr double kKineticDebrisShotRadiusM = 0.48;
constexpr double kKineticDebrisBodyRadiusM = 0.20;
constexpr double kKineticDebrisPlayerRadiusM = 0.55;
constexpr double kKineticDebrisLifetimeS = 7.0;
constexpr double kKineticRangeM = 30.0;
constexpr double kKineticCooldownS = 4.5;
constexpr double kKineticLiftForwardM = 2.4;
constexpr double kKineticLiftRiseM = 0.55;
constexpr double kKineticLiftLateralM = 0.35;

// --- PsyWeaver (psychic suppressor) ----------------------------------------
constexpr double kPsyLockDurationS = 1.80;
constexpr double kPsyLockRangeM = 34.0;
constexpr double kPsyLockDamage = 22.0;
constexpr double kPsyBlockerDamageScale = 0.25;
constexpr double kPsyDisorientS = 2.6;
constexpr double kPsyDisorientBlockedS = 0.65;
constexpr double kPsyCooldownS = 5.5;
constexpr double kPsyInterruptStaggerS = 1.6;
constexpr double kPsyInterruptCooldownS = 4.0;

// --- VoltPack (electro hound pack) -----------------------------------------
constexpr double kVoltChainRadiusM = 9.0;
constexpr double kVoltChainRadiusWetM = 13.5;
constexpr double kVoltZapRangeM = 6.5;
constexpr double kVoltZapDamage = 14.0;
constexpr double kVoltZapCooldownS = 2.0;
constexpr double kVoltEmpS = 2.2;
constexpr double kVoltAntiShockScale = 0.20;

// --- AcidHusk (volatile spore carrier) -------------------------------------
constexpr double kAcidRangeM = 26.0;
constexpr double kAcidGlobCooldownS = 3.6;
constexpr double kAcidGlobFlightS = 1.15;
constexpr double kAcidGlobRadiusM = 0.20;
constexpr double kAcidPoolRadiusM = 3.4;
constexpr double kAcidPoolLifetimeS = 10.0;
constexpr double kAcidPoolDps = 12.0;
constexpr double kAcidGasMaskScale = 0.15;
constexpr double kAcidSporeRadiusM = 5.5;
constexpr double kAcidSporeDamage = 45.0;
constexpr int kSporeChainDepthLimit = 2;

// --- AegisBreacher (ballistic shield + strobe) -----------------------------
constexpr double kAegisStrobeRangeM = 15.0;
constexpr double kAegisStrobeCooldownS = 6.5;
constexpr double kAegisStrobeWindupS = 0.9;
constexpr double kAegisStrobeFlashS = 1.6;
constexpr double kAegisStrobeLookDot = 0.45;
constexpr double kAegisShieldFrontDot = 0.615;  // approximately +-52 degrees
constexpr double kAegisApPenetrationScale = 0.65;

// --- GravBehemoth (3-phase apex boss) --------------------------------------
constexpr double kBossShockwaveCooldownS = 5.0;
constexpr double kBossShockwaveCooldownRageS = 3.0;
constexpr double kBossShockwaveDamage = 26.0;
constexpr double kBossWaveStartRadiusM = 0.6;
constexpr double kBossWaveMaxRadiusM = 15.0;
constexpr double kBossWaveSpeedMps = 13.0;
constexpr double kBossWaveRageSpeedMps = 16.0;
constexpr double kBossWaveJumpClearM = 0.52;
constexpr double kBossGravityPullAccel = 3.4;
constexpr double kBossGravityPullRangeM = 24.0;
constexpr double kBossFirstShockwaveDelayS = 2.0;
constexpr double kBossStaggerS = 0.9;

// --- Generic combat tuning -------------------------------------------------
constexpr double kWeakpointCritMultiplier = 2.4;
constexpr double kHitFlashS = 0.65;
constexpr double kLairBlastDamageScale = 2.2;
constexpr double kLairHitRadiusM = 1.15;
constexpr double kLairHitHeightM = 0.75;
constexpr std::uint32_t kLairDestroyCredits = 400u;
constexpr std::uint32_t kLairDestroyXp = 120u;
constexpr std::size_t kMaxActiveBeams = 96u;
constexpr std::uint32_t kBeamKineticColor = 0xa855f7u;
constexpr std::uint32_t kBeamPsyColor = 0xe879f9u;
constexpr std::uint32_t kBeamVoltColor = 0x38bdf8u;
constexpr std::uint32_t kBeamStrobeColor = 0xe0f2feu;

// --- Faction-vs-Mob A-Life wars --------------------------------------------
constexpr double kAlifeEngageRangeM = 18.0;
constexpr double kAlifeMobMeleeRangeM = 3.2;
constexpr double kAlifeMobMeleeDps = 12.0;
constexpr double kAlifeBotFireRangeM = 22.0;
constexpr double kAlifeBotDps = 8.0;
constexpr double kAlifeLogIntervalS = 6.0;

constexpr const char* kMobNames[kMobKindCount] = {
    "PHANTOM", "KINETIC", "PSY-WEAVER", "VOLT-PACK",
    "ACID-HUSK", "AEGIS-BREACHER", "GRAV-BEHEMOTH",
};

constexpr const char* kMobRoleTags[kMobKindCount] = {
    "OPTICAL CLOAK", "TELEKINETIC", "PSIONIC", "CHAIN ELECTRO",
    "VOLATILE ACID", "BALLISTIC SHIELD", "APEX BOSS",
};

constexpr const char* kMobTrophyNames[kMobKindCount] = {
    "PHASE GLAND", "KINETIC CORE", "PSY NEURAL NODE", "VOLT CAPACITOR",
    "ACID SPORE SAC", "AEGIS VISOR PLATE", "GRAV SINGULARITY CORE",
};

constexpr std::uint32_t kMobTrophyValues[kMobKindCount] = {
    190u, 220u, 240u, 140u, 210u, 280u, 650u,
};

constexpr std::uint32_t kMobKillXp[kMobKindCount] = {
    45u, 55u, 60u, 25u, 70u, 85u, 400u,
};

struct MobKindProfile {
  float max_health = 140.0f;
  double radius_m = 0.55;
  double height_m = 1.80;
  double hover_m = 0.0;
  Vec3 weakpoint_offset{0.0, 1.48, 0.0};
  double weakpoint_radius_m = 0.28;
  bool has_front_shield = false;
  double thermal_signature = 0.9;
  double speed_mps = 3.0;
  double initial_cooldown_s = 2.0;
};

constexpr MobKindProfile kProfiles[kMobKindCount] = {
    // Phantom: optical cloaking stalker with a faint silhouette and a hot core.
    {140.0f, 0.50, 1.75, 0.0, {0.0, 1.48, 0.0}, 0.25, false, 1.00, 5.6, 1.6},
    // Kinetic: hovering telekinetic that lifts debris into the air.
    {175.0f, 0.62, 1.95, 0.6, {0.0, 1.35, 0.0}, 0.30, false, 0.85, 2.8, 2.2},
    // PsyWeaver: psionic caster with a fragile cranium.
    {160.0f, 0.52, 1.90, 0.0, {0.0, 1.62, 0.0}, 0.26, false, 0.92, 2.4, 2.4},
    // VoltPack: small fast electro hound.
    {85.0f, 0.45, 0.95, 0.0, {0.0, 0.72, 0.0}, 0.24, false, 0.95, 6.2, 1.2},
    // AcidHusk: heavy spore carrier with a pulsating sac weakpoint.
    {220.0f, 0.72, 1.85, 0.0, {0.0, 1.38, 0.0}, 0.38, false, 0.88, 2.2, 2.6},
    // AegisBreacher: shielded breacher with a narrow visor slit.
    {260.0f, 0.68, 1.92, 0.0, {0.0, 1.50, 0.0}, 0.20, true, 0.78, 3.0, 3.2},
    // GravBehemoth: apex 3-phase boss with exposed shoulder cores.
    {1100.0f, 1.15, 2.85, 0.0, {0.0, 2.35, 0.0}, 0.52, false, 1.00, 2.0,
     kBossFirstShockwaveDelayS},
};

// Guards chained volatile spore detonations so a cluster cannot recurse forever.
thread_local int g_spore_chain_depth = 0;

[[nodiscard]] constexpr std::size_t kindIndex(MobKind kind) noexcept {
  return static_cast<std::size_t>(kind);
}

[[nodiscard]] constexpr bool kindValid(MobKind kind) noexcept {
  return kindIndex(kind) < kMobKindCount;
}

[[nodiscard]] const MobKindProfile& profileOf(MobKind kind) noexcept {
  return kProfiles[kindValid(kind) ? kindIndex(kind) : 0u];
}

[[nodiscard]] Vec3 yawForward(double yaw_rad) noexcept {
  return {-std::sin(yaw_rad), 0.0, -std::cos(yaw_rad)};
}

[[nodiscard]] double yawFromDirectionXZ(const Vec3& dir) noexcept {
  return std::atan2(-dir.x, -dir.z);
}

[[nodiscard]] Vec3 horizontal(const Vec3& v) noexcept { return {v.x, 0.0, v.z}; }

[[nodiscard]] Vec3 normalizeHorizontal(const Vec3& v,
                                       const Vec3& fallback = {0.0, 0.0, -1.0}) noexcept {
  return normalized(horizontal(v), fallback);
}

[[nodiscard]] double horizontalDistance(const Vec3& a, const Vec3& b) noexcept {
  const double dx = a.x - b.x;
  const double dz = a.z - b.z;
  return std::sqrt(dx * dx + dz * dz);
}

[[nodiscard]] Vec3 mobChest(const MobInstance& mob) noexcept {
  return mob.position + Vec3{0.0, mob.height_m * kMobChestHeightFrac, 0.0};
}

[[nodiscard]] Vec3 mobEye(const MobInstance& mob) noexcept {
  return mob.position + Vec3{0.0, mob.height_m * kMobEyeHeightFrac, 0.0};
}

[[nodiscard]] Vec3 playerChest(const Vec3& player_pos) noexcept {
  return player_pos + Vec3{0.0, kPlayerChestHeightM, 0.0};
}

[[nodiscard]] Vec3 playerEye(const Vec3& player_pos) noexcept {
  return player_pos + Vec3{0.0, kPlayerEyeHeightM, 0.0};
}

/** Deterministic hash noise so AI jitter never depends on wall-clock time. */
[[nodiscard]] double pseudoNoise(std::uint32_t a, std::uint32_t b) noexcept {
  std::uint32_t h = a * 0x9E3779B1u ^ (b + 0x85EBCA77u);
  h ^= h >> 15;
  h *= 0x2545F491u;
  h ^= h >> 13;
  return static_cast<double>(h & 0x00FFFFFFu) / static_cast<double>(0x01000000u);
}

[[nodiscard]] bool intersectRaySphere(const Vec3& origin,
                                      const Vec3& unit_dir,
                                      const Vec3& center,
                                      double radius,
                                      double max_t,
                                      double& out_t) noexcept {
  if (!(radius > 0.0) || !(max_t >= 0.0)) {
    return false;
  }
  const Vec3 oc = origin - center;
  const double b = dot(oc, unit_dir);
  const double c = dot(oc, oc) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) {
    return false;
  }
  const double sqrt_disc = std::sqrt(disc);
  double t = -b - sqrt_disc;
  if (t < 0.0) {
    t = -b + sqrt_disc;
  }
  if (t < 0.0 || t > max_t) {
    return false;
  }
  out_t = t;
  return true;
}

/** Ray versus a vertical body cylinder spanning `base.y .. base.y + height`. */
[[nodiscard]] bool intersectRayVerticalCylinder(const Vec3& origin,
                                                const Vec3& unit_dir,
                                                const Vec3& base,
                                                double radius,
                                                double height,
                                                double max_t,
                                                double& out_t) noexcept {
  if (!(radius > 0.0) || !(height > 0.0) || !(max_t >= 0.0)) {
    return false;
  }
  const double ox = origin.x - base.x;
  const double oz = origin.z - base.z;
  const double a = unit_dir.x * unit_dir.x + unit_dir.z * unit_dir.z;
  if (a < 1e-12) {
    if (ox * ox + oz * oz > radius * radius) {
      return false;
    }
    if (std::abs(unit_dir.y) < 1e-12) {
      return false;
    }
    const double t0 = (base.y - origin.y) / unit_dir.y;
    const double t1 = (base.y + height - origin.y) / unit_dir.y;
    const double lo = std::min(t0, t1);
    const double hi = std::max(t0, t1);
    const double t = (lo >= 0.0) ? lo : hi;
    if (t < 0.0 || t > max_t) {
      return false;
    }
    out_t = t;
    return true;
  }

  const double b = 2.0 * (ox * unit_dir.x + oz * unit_dir.z);
  const double c = ox * ox + oz * oz - radius * radius;
  const double disc = b * b - 4.0 * a * c;
  if (disc < 0.0) {
    return false;
  }
  const double sqrt_disc = std::sqrt(disc);
  const double roots[2] = {
      (-b - sqrt_disc) / (2.0 * a),
      (-b + sqrt_disc) / (2.0 * a),
  };
  for (const double t : roots) {
    if (t < 0.0 || t > max_t) {
      continue;
    }
    const double y = origin.y + unit_dir.y * t;
    if (y >= base.y && y <= base.y + height) {
      out_t = t;
      return true;
    }
  }
  return false;
}

/** Squared distance from point `p` to the segment `a .. b`. */
[[nodiscard]] double distancePointSegmentSq(const Vec3& p,
                                            const Vec3& a,
                                            const Vec3& b) noexcept {
  const Vec3 ab = b - a;
  const double ab_len_sq = lengthSq(ab);
  if (ab_len_sq <= 1e-12) {
    return lengthSq(p - a);
  }
  const double t = std::clamp(dot(p - a, ab) / ab_len_sq, 0.0, 1.0);
  return lengthSq(p - (a + ab * t));
}

[[nodiscard]] bool hasClearLineOfSight(const spatial::Bvh3D& bvh,
                                       const Vec3& from,
                                       const Vec3& to) noexcept {
  if (bvh.empty()) {
    return true;
  }
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (dist <= 1e-4) {
    return true;
  }
  RayQuery rq{};
  rq.origin = from;
  rq.dir = delta * (1.0 / dist);
  rq.t_min = 0.05;
  rq.t_max = std::max(0.05, dist - 0.05);
  rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
  rq.backface_cull = false;
  return !bvh.anyHit(rq);
}

/** Pushes `p` radially out of the Safe Zone cylinder until it clears `margin_m`. */
[[nodiscard]] Vec3 clampOutsideZone(const Vec3& p,
                                    const Vec3& center,
                                    double radius_m,
                                    double margin_m) noexcept {
  const double limit = radius_m + margin_m;
  const double dx = p.x - center.x;
  const double dz = p.z - center.z;
  const double dist = std::sqrt(dx * dx + dz * dz);
  if (dist >= limit) {
    return p;
  }
  Vec3 out = p;
  if (dist < 1e-6) {
    out.x = center.x + limit;
    out.z = center.z;
    return out;
  }
  const double scale = limit / dist;
  out.x = center.x + dx * scale;
  out.z = center.z + dz * scale;
  return out;
}

/** Slide-aware horizontal locomotion that respects BVH walls and the Safe Zone. */
void moveMobHorizontal(MobInstance& mob,
                       Vec3 delta,
                       const spatial::Bvh3D& bvh,
                       const Vec3& zone_center,
                       double zone_radius_m,
                       bool zone_enabled) noexcept {
  delta.y = 0.0;
  if (lengthSq(delta) > 1e-12) {
    if (bvh.empty()) {
      mob.position += delta;
    } else {
      Vec3 remaining = delta;
      const Vec3 probe_offset{0.0, std::max(0.60, mob.radius_m + 0.15), 0.0};
      for (int iter = 0; iter < 3; ++iter) {
        if (lengthSq(remaining) < 1e-12) {
          break;
        }
        const spatial::SphereSweepHit hit =
            bvh.sweepSphere(mob.position + probe_offset, remaining, mob.radius_m, kWalkableMask);
        if (!hit.hit) {
          mob.position += remaining;
          break;
        }
        const double safe_t = std::clamp(hit.t, 0.0, 1.0);
        mob.position += remaining * safe_t;
        Vec3 residual = remaining * (1.0 - safe_t);
        const double into_wall = dot(residual, hit.normal);
        if (into_wall < 0.0) {
          residual -= hit.normal * into_wall;
        }
        residual.y = 0.0;
        remaining = residual;
      }
    }
  }
  if (zone_enabled) {
    mob.position = clampOutsideZone(mob.position, zone_center, zone_radius_m, kSafeZoneMobMarginM);
  }
}

/** Applies damage to a live hostile bot with armor absorption. */
double damageWorldBot(net::AuthoritativeCellWorld* world,
                      EntityId bot_id,
                      double damage) noexcept {
  if (world == nullptr || bot_id == kInvalidEntityId || !(damage > 0.0)) {
    return 0.0;
  }
  for (auto& slot : world->playersMut()) {
    CharacterProxyState& ch = slot.character;
    if (ch.entity_id != bot_id || !ch.alive) {
      continue;
    }
    double remaining = damage;
    if (ch.armor > 0.0f) {
      const double absorbed = std::min(static_cast<double>(ch.armor), remaining);
      ch.armor -= static_cast<float>(absorbed);
      remaining -= absorbed;
    }
    ch.health -= static_cast<float>(remaining);
    if (ch.health <= 0.0f) {
      ch.health = 0.0f;
      ch.alive = false;
    }
    return damage;
  }
  return 0.0;
}

[[nodiscard]] bool isHostileBot(const CharacterProxyState& ch,
                                EntityId local_player_id) noexcept {
  return ch.alive && ch.team_id != 0 && ch.entity_id != local_player_id;
}

}  // namespace

// ---------------------------------------------------------------------------
// Codex name helpers
// ---------------------------------------------------------------------------

const char* mobKindName(MobKind kind) noexcept {
  return kindValid(kind) ? kMobNames[kindIndex(kind)] : "UNKNOWN";
}

const char* mobKindRoleTag(MobKind kind) noexcept {
  return kindValid(kind) ? kMobRoleTags[kindIndex(kind)] : "UNKNOWN";
}

const char* mobTrophyName(MobKind kind) noexcept {
  return kindValid(kind) ? kMobTrophyNames[kindIndex(kind)] : "UNKNOWN TROPHY";
}

std::uint32_t mobTrophyValueCredits(MobKind kind) noexcept {
  return kindValid(kind) ? kMobTrophyValues[kindIndex(kind)] : 0u;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

MobsAndLairsSystem::MobsAndLairsSystem() { clear(); }

void MobsAndLairsSystem::clear() {
  next_mob_id_ = 1;
  next_lair_id_ = 1;
  next_proj_id_ = 1;
  psy_disorient_s_ = 0.0;
  emp_disrupt_s_ = 0.0;
  strobe_flash_s_ = 0.0;
  psy_blocker_s_ = 0.0;
  anti_shock_s_ = 0.0;
  elapsed_s_ = 0.0;

  mobs_.clear();
  lairs_.clear();
  kinetic_debris_.clear();
  acid_globs_.clear();
  acid_pools_.clear();
  shockwaves_.clear();
  active_beams_.clear();
  trophies_.fill(0);

  initBestiaryDefaults();
}

void MobsAndLairsSystem::initBestiaryDefaults() {
  for (std::size_t i = 0; i < kMobKindCount; ++i) {
    MobBestiaryEntry& entry = bestiary_[i];
    entry.kind = static_cast<MobKind>(i);
    entry.name = mobKindName(entry.kind);
    entry.trophy_name = mobTrophyName(entry.kind);
    entry.trophy_credits = mobTrophyValueCredits(entry.kind);
    entry.kills = 0;
    entry.discovered = false;
    entry.scanned = false;
    entry.ability_summary.clear();
    entry.weakpoint_hint.clear();
    entry.counterplay_hint.clear();
  }

  MobBestiaryEntry& phantom = bestiary_[kindIndex(MobKind::Phantom)];
  phantom.ability_summary =
      "Bends light around its hull to fade to 12% opacity beyond 4.5 m, then sprints "
      "laterally and lunges for 24 damage inside 2.6 m before breaking contact.";
  phantom.weakpoint_hint =
      "PHASE GLAND on the spine at 1.48 m (0.25 m) - the only part that stays hot.";
  phantom.counterplay_hint =
      "Sweep it with the flashlight inside 18 m or flip Thermal (F9): its thermal "
      "signature reads 1.00 even while cloaked. Any bullet hit drops the cloak for 1.8 s.";

  MobBestiaryEntry& kinetic = bestiary_[kindIndex(MobKind::Kinetic)];
  kinetic.ability_summary =
      "Hovers 0.6 m off the deck, rips loose debris into the air on a violet tether, "
      "telegraphs for 1.25 s, then hurls it at 26 m/s for 28 damage.";
  kinetic.weakpoint_hint =
      "KINETIC CORE behind the collar at 1.35 m (0.30 m) - disrupt it before the throw.";
  kinetic.counterplay_hint =
      "Shoot the hovering debris out of the air (25 hp) and it shatters before launch. "
      "Duck behind hard cover - the hurled slab dies against walls.";

  MobBestiaryEntry& psy = bestiary_[kindIndex(MobKind::PsyWeaver)];
  psy.ability_summary =
      "Locks a psionic channel over 1.80 s with a magenta tether inside 34 m, then deals "
      "22 damage and 2.6 s of disorientation.";
  psy.weakpoint_hint =
      "PSY NEURAL NODE cranium at 1.62 m (0.26 m) - any hit there interrupts the cast.";
  psy.counterplay_hint =
      "Break line of sight and the lock resets instantly. A Psy-Blocker cuts damage by "
      "75% and disorientation to 0.65 s.";

  MobBestiaryEntry& volt = bestiary_[kindIndex(MobKind::VoltPack)];
  volt.ability_summary =
      "Hunts in threes, arcs chain lightning between packmates within 9.0 m (13.5 m on "
      "wet ground) and zaps for 14 damage plus a 2.2 s EMP inside 6.5 m.";
  volt.weakpoint_hint =
      "VOLT CAPACITOR on the back plate at 0.72 m (0.24 m) - it pops the arc network.";
  volt.counterplay_hint =
      "An Anti-Shock cuts zap damage and EMP by 80%. Split the pack: the arc needs the "
      "hounds within 9 m to jump.";

  MobBestiaryEntry& acid = bestiary_[kindIndex(MobKind::AcidHusk)];
  acid.ability_summary =
      "Lobs arcing acid globs that pool for 10 s (3.4 m, 12 damage per second) and "
      "ruptures into a 5.5 m volatile spore blast for 45 damage when killed.";
  acid.weakpoint_hint =
      "ACID SPORE SAC at 1.38 m (0.38 m), visibly pulsing - rupture it to kill cleanly.";
  acid.counterplay_hint =
      "A Gas Mask (F7) cuts pool damage by 85%. Kill it at range so the death blast and "
      "the pool land away from your feet.";

  MobBestiaryEntry& aegis = bestiary_[kindIndex(MobKind::AegisBreacher)];
  aegis.ability_summary =
      "Advances behind a front ballistic shield that ricochets FMJ, then strobes a "
      "white-blue flash every 6.5 s inside 15 m to blind anyone looking at it.";
  aegis.weakpoint_hint =
      "AEGIS VISOR PLATE - a 0.20 m slit at 1.50 m; the only frontal crit on the shield.";
  aegis.counterplay_hint =
      "Load AP (Y) to punch the shield at 65% damage, thread the visor slit, or flank it: "
      "the shield covers only +-52 degrees of the front arc. Look away from the strobe.";

  MobBestiaryEntry& boss = bestiary_[kindIndex(MobKind::GravBehemoth)];
  boss.ability_summary =
      "Three-phase apex: jumpable seismic shockwaves, a gravity pull vortex below 66% "
      "health, and VoltPack hound summons with enraged shockwaves below 33%.";
  boss.weakpoint_hint =
      "GRAV SINGULARITY CORE - twin shoulder cores at 2.35 m (0.52 m); crits stagger it.";
  boss.counterplay_hint =
      "Jump (Space) as each seismic ring reaches you to take zero damage, keep moving "
      "against the gravity pull, and clear the hounds before burning the last third.";
}

void MobsAndLairsSystem::setSafeZoneGuard(const Vec3& center, double radius_m) noexcept {
  safe_zone_enabled_ = true;
  safe_zone_center_ = center;
  safe_zone_radius_m_ = std::max(1.0, radius_m);
}

bool MobsAndLairsSystem::isInsideSafeZone(const Vec3& p, double margin_m) const noexcept {
  if (!safe_zone_enabled_) {
    return false;
  }
  return horizontalDistance(p, safe_zone_center_) <= safe_zone_radius_m_ + margin_m;
}

// ---------------------------------------------------------------------------
// Arena setup
// ---------------------------------------------------------------------------

void MobsAndLairsSystem::initForArena(const Vec3& spawn_pos,
                                      const std::vector<double>& floor_ys,
                                      bool lair_purge_mode) {
  clear();
  if (!safe_zone_enabled_) {
    setSafeZoneGuard(spawn_pos, 10.5);
  }

  std::vector<double> floors = floor_ys;
  std::sort(floors.begin(), floors.end());
  if (floors.empty()) {
    floors.push_back(spawn_pos.y);
  }
  while (floors.size() < 3u) {
    floors.push_back(floors.back() + 3.2);
  }

  const double ground_y = floors[0];
  const double mid_y = floors[1];
  const double upper_y = floors[2];

  // All three nests sit at least 18 m from the safe-zone spawn, well outside the dome.
  const Vec3 courtyard_lair{spawn_pos.x + 6.0, ground_y, spawn_pos.z - 21.0};
  const Vec3 mid_deck_lair{spawn_pos.x - 19.5, mid_y, spawn_pos.z - 9.0};
  const Vec3 upper_deck_lair{spawn_pos.x + 17.0, upper_y, spawn_pos.z + 14.0};

  const std::uint32_t courtyard_id =
      addLair(courtyard_lair, MobKind::VoltPack, MobKind::Phantom, "COURTYARD ANOMALY NEST");
  const std::uint32_t mid_deck_id =
      addLair(mid_deck_lair, MobKind::AcidHusk, MobKind::AegisBreacher, "MID-DECK ANOMALY NEST");
  const std::uint32_t upper_deck_id =
      addLair(upper_deck_lair, MobKind::PsyWeaver, MobKind::Kinetic, "UPPER-DECK ANOMALY NEST");

  // Initial roaming set so the player meets one of every archetype right away.
  spawnVoltPack(courtyard_lair + Vec3{3.4, 0.0, 1.6}, courtyard_id);
  spawnMob(MobKind::Phantom, courtyard_lair + Vec3{7.5, 0.0, 4.5}, courtyard_id);
  spawnMob(MobKind::AcidHusk, mid_deck_lair + Vec3{3.0, 0.0, 2.0}, mid_deck_id);
  spawnMob(MobKind::AegisBreacher, mid_deck_lair + Vec3{-2.8, 0.0, -3.2}, mid_deck_id);
  spawnMob(MobKind::Kinetic, upper_deck_lair + Vec3{2.2, 0.0, 2.4}, upper_deck_id);
  spawnMob(MobKind::PsyWeaver, upper_deck_lair + Vec3{-3.2, 0.0, 1.2}, upper_deck_id);

  if (lair_purge_mode) {
    spawnMob(MobKind::GravBehemoth, Vec3{spawn_pos.x, ground_y, spawn_pos.z - 27.0}, 0u);
  }
}

std::uint32_t MobsAndLairsSystem::addLair(const Vec3& pos,
                                          MobKind primary_kind,
                                          MobKind secondary_kind,
                                          std::string label) {
  MobLair lair{};
  lair.lair_id = next_lair_id_++;
  lair.position = pos;
  lair.primary_kind = kindValid(primary_kind) ? primary_kind : MobKind::VoltPack;
  lair.secondary_kind = kindValid(secondary_kind) ? secondary_kind : MobKind::Phantom;
  lair.health = 240.0f;
  lair.max_health = 240.0f;
  lair.destroyed = false;
  lair.spawn_timer_s = 8.0;
  lair.spawn_interval_s = 22.0;
  lair.label = std::move(label);
  lairs_.push_back(std::move(lair));
  return lairs_.back().lair_id;
}

std::uint32_t MobsAndLairsSystem::spawnMob(MobKind kind, const Vec3& pos, std::uint32_t lair_id) {
  const MobKindProfile& profile = profileOf(kind);

  MobInstance mob{};
  mob.mob_id = next_mob_id_++;
  mob.kind = kindValid(kind) ? kind : MobKind::Phantom;
  mob.state = MobBehaviorState::Patrol;
  mob.radius_m = profile.radius_m;
  mob.height_m = profile.height_m;
  mob.max_health = profile.max_health;
  mob.health = profile.max_health;
  mob.alive = true;
  mob.anim_phase_rad = pseudoNoise(mob.mob_id, 17u) * kTwoPi;
  mob.cloak_alpha = (mob.kind == MobKind::Phantom) ? kPhantomCloakFarAlpha : 1.0;
  mob.thermal_signature = profile.thermal_signature;
  mob.ability_cooldown_s = profile.initial_cooldown_s;
  mob.ability_charge_s = 0.0;
  mob.ability_duration_s = 0.0;
  mob.stagger_remaining_s = 0.0;
  mob.hit_flash_s = 0.0;
  mob.death_age_s = 0.0;
  mob.boss_phase = 1;
  mob.lair_id = lair_id;
  mob.target_bot_id = kInvalidEntityId;
  mob.targeting_player = false;
  mob.weakpoint_offset = profile.weakpoint_offset;
  mob.weakpoint_radius_m = profile.weakpoint_radius_m;
  mob.has_front_shield = profile.has_front_shield;
  mob.yaw_rad = 0.0;

  Vec3 place = pos;
  if (safe_zone_enabled_) {
    place = clampOutsideZone(place, safe_zone_center_, safe_zone_radius_m_,
                             kSafeZoneMobMarginM + mob.radius_m);
  }
  mob.home_pos = place;
  mob.position = place + Vec3{0.0, profile.hover_m, 0.0};

  mobs_.push_back(mob);
  return mob.mob_id;
}

std::uint32_t MobsAndLairsSystem::spawnRaidBoss(MobKind kind,
                                                const Vec3& pos,
                                                std::uint32_t lair_id,
                                                float hp_multiplier,
                                                double scale_multiplier) {
  const std::uint32_t id = spawnMob(kind, pos, lair_id);
  const float mult = std::clamp(hp_multiplier, 1.0f, 12.0f);
  const double sc = std::clamp(scale_multiplier, 1.0, 1.40);
  for (MobInstance& mob : mobs_) {
    if (mob.mob_id == id) {
      mob.max_health *= mult;
      mob.health = mob.max_health;
      mob.height_m *= sc;
      mob.radius_m *= std::min(sc, 1.25);
      mob.weakpoint_offset = mob.weakpoint_offset * sc;
      mob.weakpoint_radius_m *= std::min(sc, 1.25);
      break;
    }
  }
  return id;
}

bool MobsAndLairsSystem::scaleLairHealth(std::uint32_t lair_id, float hp_multiplier) noexcept {
  const float mult = std::clamp(hp_multiplier, 1.0f, 12.0f);
  for (MobLair& lair : lairs_) {
    if (lair.lair_id == lair_id) {
      lair.max_health *= mult;
      lair.health = lair.max_health;
      return true;
    }
  }
  return false;
}

void MobsAndLairsSystem::spawnVoltPack(const Vec3& center, std::uint32_t lair_id) {
  constexpr double kRingRadiusM = 2.2;
  for (int i = 0; i < 3; ++i) {
    const double angle = static_cast<double>(i) * (kTwoPi / 3.0) + kPi * 0.25;
    const Vec3 offset{std::cos(angle) * kRingRadiusM, 0.0, std::sin(angle) * kRingRadiusM};
    spawnMob(MobKind::VoltPack, center + offset, lair_id);
  }
}

// ---------------------------------------------------------------------------
// Ballistic resolution
// ---------------------------------------------------------------------------

MobShotHitResult MobsAndLairsSystem::applyBulletRay(const Vec3& ray_origin,
                                                    const Vec3& ray_dir,
                                                    double max_t,
                                                    double base_damage,
                                                    AmmoType ammo_type,
                                                    net::AuthoritativeCellWorld* world) {
  MobShotHitResult result{};
  if (!(max_t > 0.0) || !(base_damage > 0.0)) {
    return result;
  }
  const Vec3 dir = normalized(ray_dir);

  enum class CandidateKind : std::uint8_t { None = 0, Debris = 1, Lair = 2, Mob = 3 };
  struct Candidate {
    CandidateKind kind = CandidateKind::None;
    std::size_t index = 0;
    double t = std::numeric_limits<double>::infinity();
    bool weakpoint = false;
  };

  Candidate best{};
  const auto consider = [&best](CandidateKind kind, std::size_t index, double t, bool weakpoint) {
    if (t < 0.0 || t > best.t) {
      return;
    }
    best.kind = kind;
    best.index = index;
    best.t = t;
    best.weakpoint = weakpoint;
  };

  // 1) Hovering kinetic debris can be intercepted mid-air.
  for (std::size_t i = 0; i < kinetic_debris_.size(); ++i) {
    const KineticDebrisProjectile& debris = kinetic_debris_[i];
    if (!debris.active) {
      continue;
    }
    double t = 0.0;
    if (intersectRaySphere(ray_origin, dir, debris.position, kKineticDebrisShotRadiusM, max_t, t)) {
      consider(CandidateKind::Debris, i, t, false);
    }
  }

  // 2) Anomaly lairs.
  for (std::size_t i = 0; i < lairs_.size(); ++i) {
    const MobLair& lair = lairs_[i];
    if (lair.destroyed) {
      continue;
    }
    const Vec3 center = lair.position + Vec3{0.0, kLairHitHeightM, 0.0};
    double t = 0.0;
    if (intersectRaySphere(ray_origin, dir, center, kLairHitRadiusM, max_t, t)) {
      consider(CandidateKind::Lair, i, t, false);
    }
  }

  // 3) Living mobs: body cylinder plus weakpoint sphere.
  for (std::size_t i = 0; i < mobs_.size(); ++i) {
    const MobInstance& mob = mobs_[i];
    if (!mob.alive) {
      continue;
    }
    double t_weak = 0.0;
    const bool weak_hit = intersectRaySphere(ray_origin, dir,
                                             mob.position + mob.weakpoint_offset,
                                             mob.weakpoint_radius_m, max_t, t_weak);
    double t_body = 0.0;
    const bool body_hit = intersectRayVerticalCylinder(ray_origin, dir, mob.position, mob.radius_m,
                                                       mob.height_m, max_t, t_body);
    // The weakpoint proxy lives inside the body silhouette, so a ray that reaches it
    // is always credited as a critical (visor slit, spore sac, shoulder core).
    if (weak_hit) {
      consider(CandidateKind::Mob, i, t_weak, true);
    } else if (body_hit) {
      consider(CandidateKind::Mob, i, t_body, false);
    }
  }

  if (best.kind == CandidateKind::None) {
    return result;
  }

  result.hit = true;
  result.hit_point = ray_origin + dir * best.t;

  if (best.kind == CandidateKind::Debris) {
    const std::size_t debris_index = best.index;
    KineticDebrisProjectile& debris = kinetic_debris_[debris_index];
    debris.hp -= static_cast<float>(base_damage);
    result.hit_kinetic_debris = true;
    result.target_id = debris.proj_id;
    result.damage_applied = base_damage;
    result.feedback_message = "KINETIC DEBRIS INTERCEPTED!";
    if (debris.hp <= 0.0f) {
      debris.hp = 0.0f;
      debris.active = false;
      kinetic_debris_.erase(
          kinetic_debris_.begin() + static_cast<std::ptrdiff_t>(debris_index));
    }
    return result;
  }

  if (best.kind == CandidateKind::Lair) {
    MobLair& lair = lairs_[best.index];
    lair.health -= static_cast<float>(base_damage);
    result.hit_lair = true;
    result.target_id = lair.lair_id;
    result.damage_applied = base_damage;
    if (lair.health <= 0.0f) {
      lair.health = 0.0f;
      lair.destroyed = true;
      const std::size_t primary = kindIndex(lair.primary_kind);
      const std::size_t secondary = kindIndex(lair.secondary_kind);
      trophies_[primary] = static_cast<std::uint16_t>(trophies_[primary] + 1u);
      trophies_[secondary] = static_cast<std::uint16_t>(trophies_[secondary] + 1u);
      result.credits_awarded = kLairDestroyCredits;
      result.xp_awarded = kLairDestroyXp;
      result.feedback_message = "ANOMALY LAIR DESTROYED! +400 CR";
    } else {
      result.feedback_message = "ANOMALY LAIR DAMAGED";
    }
    return result;
  }

  MobInstance& mob = mobs_[best.index];
  result.mob_kind = mob.kind;
  result.target_id = mob.mob_id;
  result.weakpoint_hit = best.weakpoint;

  const Vec3 facing = yawForward(mob.yaw_rad);
  const Vec3 incoming_h = normalizeHorizontal(dir, facing);
  const bool from_front = dot(-incoming_h, facing) > kAegisShieldFrontDot;

  double damage = base_damage;
  if (mob.has_front_shield && from_front && !best.weakpoint) {
    if (ammo_type == AmmoType::AP) {
      damage *= kAegisApPenetrationScale;
      result.feedback_message = "AP ROUND PUNCHED THE SHIELD";
    } else {
      result.shield_ricochet = true;
      result.damage_applied = 0.0;
      result.feedback_message = "SHIELD RICOCHET! Use AP (Y), visor slit, or flank";
      return result;
    }
  }

  if (best.weakpoint) {
    damage *= kWeakpointCritMultiplier;
    if (result.feedback_message.empty()) {
      result.feedback_message = "WEAKPOINT CRIT!";
    }
  }

  mob.health -= static_cast<float>(damage);
  result.damage_applied = damage;

  if (mob.health <= 0.0f) {
    mob.health = 0.0f;
    onMobKilled(mob, &result, world, nullptr);
    result.killed = true;
    return result;
  }

  mob.hit_flash_s = kHitFlashS;

  if (mob.kind == MobKind::PsyWeaver && mob.ability_charge_s > 0.0) {
    mob.ability_charge_s = 0.0;
    mob.stagger_remaining_s = kPsyInterruptStaggerS;
    mob.ability_cooldown_s = kPsyInterruptCooldownS;
    mob.state = MobBehaviorState::Staggered;
    result.feedback_message = "PSY-CAST INTERRUPTED!";
  } else if (mob.kind == MobKind::GravBehemoth && best.weakpoint) {
    mob.stagger_remaining_s = std::max(mob.stagger_remaining_s, kBossStaggerS);
    result.feedback_message = "SHOULDER CORE STRUCK - BEHEMOTH STAGGERED!";
  } else if (mob.kind == MobKind::Phantom) {
    mob.cloak_alpha = 1.0;
    mob.ability_duration_s = kPhantomCloakBreakS;
    if (result.feedback_message.empty()) {
      result.feedback_message = "PHANTOM CLOAK DISRUPTED!";
    }
  } else if (result.feedback_message.empty()) {
    result.feedback_message = "MOB HIT";
  }
  return result;
}

void MobsAndLairsSystem::onMobKilled(MobInstance& mob,
                                     MobShotHitResult* out_hit,
                                     net::AuthoritativeCellWorld* world,
                                     MobSystemTickOutput* out_tick) {
  if (!mob.alive) {
    return;
  }
  mob.alive = false;
  mob.state = MobBehaviorState::Dead;
  mob.death_age_s = 0.0;
  mob.hit_flash_s = 0.0;
  mob.ability_charge_s = 0.0;
  mob.ability_cooldown_s = 0.0;
  mob.ability_duration_s = 0.0;
  mob.stagger_remaining_s = 0.0;

  const std::size_t idx = kindValid(mob.kind) ? kindIndex(mob.kind) : 0u;
  MobBestiaryEntry& entry = bestiary_[idx];
  entry.kills += 1u;
  entry.discovered = true;
  trophies_[idx] = static_cast<std::uint16_t>(trophies_[idx] + 1u);

  const std::uint32_t bounty = kMobTrophyValues[idx] / 2u;
  const std::uint32_t xp = kMobKillXp[idx];
  if (out_hit != nullptr) {
    out_hit->credits_awarded += bounty;
    out_hit->xp_awarded += xp;
    if (out_hit->feedback_message.empty()) {
      out_hit->feedback_message = std::string(mobKindName(mob.kind)) + " DOWN!";
    } else {
      out_hit->feedback_message += std::string(" ") + mobKindName(mob.kind) + " DOWN!";
    }
  }
  if (out_tick != nullptr) {
    out_tick->log_messages.push_back(std::string("[BESTIARY] ") + mobKindName(mob.kind) +
                                     " KILLED +" + std::to_string(bounty) + " CR +" +
                                     std::to_string(xp) + " XP");
  }

  if (mob.kind != MobKind::AcidHusk) {
    return;
  }

  // Volatile Spore Detonation: rupturing the sac floods the deck with acid and shrapnel.
  const Vec3 blast_center = mob.position + Vec3{0.0, 0.9, 0.0};

  AcidPoolZone pool{};
  pool.pool_id = next_proj_id_++;
  pool.center = Vec3{mob.position.x, mob.position.y + 0.02, mob.position.z};
  pool.radius_m = kAcidPoolRadiusM;
  pool.remaining_s = kAcidPoolLifetimeS;
  pool.max_lifetime_s = kAcidPoolLifetimeS;
  acid_pools_.push_back(pool);

  if (out_tick != nullptr) {
    out_tick->spore_explosion_points.push_back(blast_center);
    out_tick->log_messages.push_back("ACID-HUSK SPORE SAC RUPTURED!");
  }

  if (world != nullptr) {
    std::vector<EntityId> caught;
    for (const auto& slot : world->players()) {
      const CharacterProxyState& ch = slot.character;
      if (!ch.alive || ch.team_id == 0) {
        continue;
      }
      const Vec3 target = ch.position + Vec3{0.0, 1.0, 0.0};
      const double dist = distance(blast_center, target);
      if (dist > kAcidSporeRadiusM) {
        continue;
      }
      caught.push_back(ch.entity_id);
    }
    for (const EntityId bot_id : caught) {
      const net::AuthoritativeCellWorld::PlayerSlot* slot = world->findPlayer(bot_id);
      if (slot == nullptr) {
        continue;
      }
      const double dist = distance(blast_center, slot->character.position + Vec3{0.0, 1.0, 0.0});
      const double falloff = std::clamp(1.0 - dist / kAcidSporeRadiusM, 0.0, 1.0);
      if (falloff > 0.0) {
        (void)damageWorldBot(world, bot_id, kAcidSporeDamage * falloff);
      }
    }
  }

  if (g_spore_chain_depth >= kSporeChainDepthLimit) {
    return;
  }
  ++g_spore_chain_depth;
  for (std::size_t i = 0; i < mobs_.size(); ++i) {
    MobInstance& other = mobs_[i];
    if (&other == &mob || !other.alive) {
      continue;
    }
    const double dist = distance(blast_center, mobChest(other));
    if (dist > kAcidSporeRadiusM) {
      continue;
    }
    const double falloff = std::clamp(1.0 - dist / kAcidSporeRadiusM, 0.0, 1.0);
    if (falloff <= 0.0) {
      continue;
    }
    other.health -= static_cast<float>(kAcidSporeDamage * falloff);
    other.hit_flash_s = kHitFlashS;
    if (other.health <= 0.0f) {
      other.health = 0.0f;
      onMobKilled(other, nullptr, world, out_tick);
    }
  }
  --g_spore_chain_depth;
}

std::vector<std::string> MobsAndLairsSystem::applyExplosion(const Vec3& center,
                                                            double radius_m,
                                                            double max_damage,
                                                            net::AuthoritativeCellWorld* world) {
  std::vector<std::string> logs;
  if (!(radius_m > 0.0) || !(max_damage > 0.0)) {
    return logs;
  }

  std::vector<MobInstance*> killed;
  for (MobInstance& mob : mobs_) {
    if (!mob.alive) {
      continue;
    }
    const Vec3 body_center = mob.position + Vec3{0.0, mob.height_m * 0.5, 0.0};
    const double dist = distance(center, body_center);
    if (dist > radius_m) {
      continue;
    }
    const double falloff = std::clamp(1.0 - dist / radius_m, 0.0, 1.0);
    if (falloff <= 0.0) {
      continue;
    }
    // Blast overpressure folds the AegisBreacher front plate aside entirely.
    mob.health -= static_cast<float>(max_damage * std::sqrt(falloff));
    mob.hit_flash_s = kHitFlashS;
    if (mob.health <= 0.0f) {
      mob.health = 0.0f;
      killed.push_back(&mob);
    }
  }
  for (MobInstance* mob : killed) {
    const MobKind kind = mob->kind;
    onMobKilled(*mob, nullptr, world, nullptr);
    logs.push_back(std::string("[MOB] ") + mobKindName(kind) + " FLATTENED BY BLAST");
  }

  for (MobLair& lair : lairs_) {
    if (lair.destroyed) {
      continue;
    }
    const Vec3 target = lair.position + Vec3{0.0, kLairHitHeightM, 0.0};
    const double dist = distance(center, target);
    if (dist > radius_m) {
      continue;
    }
    const double falloff = std::clamp(1.0 - dist / radius_m, 0.0, 1.0);
    lair.health -= static_cast<float>(max_damage * falloff * kLairBlastDamageScale);
    if (lair.health <= 0.0f) {
      lair.health = 0.0f;
      lair.destroyed = true;
      const std::size_t primary = kindIndex(lair.primary_kind);
      const std::size_t secondary = kindIndex(lair.secondary_kind);
      trophies_[primary] = static_cast<std::uint16_t>(trophies_[primary] + 1u);
      trophies_[secondary] = static_cast<std::uint16_t>(trophies_[secondary] + 1u);
      logs.push_back("ANOMALY LAIR DESTROYED! +400 CR");
    } else {
      logs.push_back("ANOMALY LAIR CRACKED BY BLAST");
    }
  }

  return logs;
}

bool MobsAndLairsSystem::scanMobWithOpticalDevice(const Vec3& eye_pos,
                                                  const Vec3& look_dir,
                                                  double max_range_m,
                                                  const spatial::Bvh3D& bvh,
                                                  MobBestiaryEntry* out_scanned) {
  if (!(max_range_m > 0.0)) {
    return false;
  }
  const Vec3 view = normalized(look_dir);
  bool any = false;
  double best_dot = 0.96;
  const MobBestiaryEntry* best_entry = nullptr;

  for (const MobInstance& mob : mobs_) {
    if (!mob.alive) {
      continue;
    }
    const Vec3 target = mob.position + Vec3{0.0, mob.height_m * 0.6, 0.0};
    const Vec3 to_target = target - eye_pos;
    const double dist = length(to_target);
    if (dist <= 1e-4 || dist > max_range_m) {
      continue;
    }
    const double cone_dot = dot(view, to_target * (1.0 / dist));
    if (!(cone_dot > 0.96)) {
      continue;
    }
    if (!hasClearLineOfSight(bvh, eye_pos, target)) {
      continue;
    }
    const std::size_t idx = kindIndex(mob.kind);
    bestiary_[idx].discovered = true;
    bestiary_[idx].scanned = true;
    any = true;
    if (cone_dot > best_dot) {
      best_dot = cone_dot;
      best_entry = &bestiary_[idx];
    }
  }

  if (out_scanned != nullptr && best_entry != nullptr) {
    *out_scanned = *best_entry;
  }
  return any;
}

void MobsAndLairsSystem::activatePsyBlocker(double duration_s) noexcept {
  psy_blocker_s_ = std::max(psy_blocker_s_, std::max(0.0, duration_s));
}

void MobsAndLairsSystem::activateAntiShock(double duration_s) noexcept {
  anti_shock_s_ = std::max(anti_shock_s_, std::max(0.0, duration_s));
}

std::uint32_t MobsAndLairsSystem::sellAllTrophies(std::uint32_t& player_credits) noexcept {
  std::uint32_t total = 0;
  for (std::size_t i = 0; i < kMobKindCount; ++i) {
    const std::uint32_t count = static_cast<std::uint32_t>(trophies_[i]);
    if (count == 0u) {
      continue;
    }
    total += count * kMobTrophyValues[i];
    trophies_[i] = 0;
  }
  player_credits += total;
  return total;
}

std::uint32_t MobsAndLairsSystem::totalTrophyCount() const noexcept {
  std::uint32_t total = 0;
  for (const std::uint16_t count : trophies_) {
    total += static_cast<std::uint32_t>(count);
  }
  return total;
}

std::size_t MobsAndLairsSystem::aliveMobCount() const noexcept {
  std::size_t count = 0;
  for (const MobInstance& mob : mobs_) {
    if (mob.alive) {
      ++count;
    }
  }
  return count;
}

std::size_t MobsAndLairsSystem::activeLairCount() const noexcept {
  std::size_t count = 0;
  for (const MobLair& lair : lairs_) {
    if (!lair.destroyed) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// Simulation tick
// ---------------------------------------------------------------------------

MobSystemTickOutput MobsAndLairsSystem::step(double dt_s,
                                             const Vec3& player_pos,
                                             const Vec3& player_look_dir,
                                             bool player_alive,
                                             bool player_in_safe_zone,
                                             bool player_flashlight_on,
                                             bool player_gas_mask_active,
                                             double surface_wetness,
                                             const spatial::Bvh3D& bvh,
                                             net::AuthoritativeCellWorld* world,
                                             EntityId local_player_id) {
  MobSystemTickOutput out{};
  if (!(dt_s > 0.0)) {
    return out;
  }
  const double dt = std::min(dt_s, kMaxStepDtS);
  elapsed_s_ += dt;

  // --- Countermeasure and debuff ageing ------------------------------------
  psy_blocker_s_ = std::max(0.0, psy_blocker_s_ - dt);
  anti_shock_s_ = std::max(0.0, anti_shock_s_ - dt);
  psy_disorient_s_ = std::max(0.0, psy_disorient_s_ - dt);
  emp_disrupt_s_ = std::max(0.0, emp_disrupt_s_ - dt);
  strobe_flash_s_ = std::max(0.0, strobe_flash_s_ - dt);

  for (MobBeamVfxEvent& beam : active_beams_) {
    beam.remaining_s -= dt;
  }
  active_beams_.erase(
      std::remove_if(active_beams_.begin(), active_beams_.end(),
                     [](const MobBeamVfxEvent& beam) { return beam.remaining_s <= 0.0; }),
      active_beams_.end());

  for (AcidPoolZone& pool : acid_pools_) {
    pool.remaining_s -= dt;
  }
  acid_pools_.erase(
      std::remove_if(acid_pools_.begin(), acid_pools_.end(),
                     [](const AcidPoolZone& pool) { return pool.remaining_s <= 0.0; }),
      acid_pools_.end());

  const bool player_safe = player_in_safe_zone || isInsideSafeZone(player_pos, 0.0);
  const bool can_hit_player = player_alive && !player_safe;
  const Vec3 chest = playerChest(player_pos);
  const Vec3 eye = playerEye(player_pos);
  const Vec3 view_dir = normalized(player_look_dir);

  int warning_priority = 0;
  std::string warning_text;

  // --- Hovering and launched kinetic debris --------------------------------
  for (KineticDebrisProjectile& debris : kinetic_debris_) {
    if (!debris.active) {
      continue;
    }
    debris.age_s += dt;

    if (!debris.launched) {
      debris.charge_progress =
          std::min(1.0, debris.charge_progress + dt / kKineticDebrisChargeS);
      debris.position.y = debris.hover_anchor.y + 0.08 * std::sin(debris.age_s * 6.0);

      const MobInstance* owner = nullptr;
      for (const MobInstance& mob : mobs_) {
        if (mob.mob_id == debris.owner_mob_id && mob.alive) {
          owner = &mob;
          break;
        }
      }
      if (owner != nullptr) {
        MobBeamVfxEvent beam{};
        beam.start = mobEye(*owner);
        beam.end = debris.position;
        beam.color_hex = kBeamKineticColor;
        beam.jitter_m = 0.0;
        beam.remaining_s = 0.16;
        active_beams_.push_back(beam);
      }
      if (warning_priority < 2) {
        warning_priority = 2;
        warning_text = "[! KINETIC DEBRIS ! SHOOT OR DUCK]";
      }
      if (debris.charge_progress >= 1.0) {
        debris.launched = true;
        debris.velocity = normalized(chest - debris.position, {0.0, 0.0, 1.0}) *
                          kKineticDebrisSpeedMps;
      }
      continue;
    }

    const Vec3 segment_start = debris.position;
    const Vec3 delta = debris.velocity * dt;
    const Vec3 segment_end = segment_start + delta;

    if (can_hit_player &&
        distancePointSegmentSq(chest, segment_start, segment_end) <=
            kKineticDebrisPlayerRadiusM * kKineticDebrisPlayerRadiusM) {
      out.player_damage += kKineticDebrisPlayerDamage;
      out.log_messages.push_back("KINETIC DEBRIS IMPACT! -28");
      debris.active = false;
      continue;
    }

    if (!bvh.empty()) {
      const spatial::SphereSweepHit hit =
          bvh.sweepSphere(segment_start, delta, kKineticDebrisBodyRadiusM, kWalkableMask);
      if (hit.hit) {
        debris.active = false;
        out.log_messages.push_back("KINETIC DEBRIS SHATTERED ON COVER");
        continue;
      }
    }

    debris.position = segment_end;
    if (debris.age_s > kKineticDebrisLifetimeS) {
      debris.active = false;
    }
  }
  kinetic_debris_.erase(
      std::remove_if(kinetic_debris_.begin(), kinetic_debris_.end(),
                     [](const KineticDebrisProjectile& debris) { return !debris.active; }),
      kinetic_debris_.end());

  // --- Arcing acid globs ---------------------------------------------------
  for (AcidGlobProjectile& glob : acid_globs_) {
    if (!glob.active) {
      continue;
    }
    glob.age_s += dt;
    const Vec3 delta = glob.velocity * dt;
    glob.velocity.y -= kGravityMps2 * dt;

    bool landed = false;
    Vec3 impact = glob.position + delta;
    if (!bvh.empty()) {
      const spatial::SphereSweepHit hit =
          bvh.sweepSphere(glob.position, delta, kAcidGlobRadiusM, kWalkableMask);
      if (hit.hit) {
        impact = hit.center;
        landed = true;
      }
    }
    if (!landed && (glob.age_s > 4.0 || impact.y < -40.0)) {
      landed = true;
    }

    if (landed) {
      AcidPoolZone pool{};
      pool.pool_id = next_proj_id_++;
      pool.center = Vec3{impact.x, std::max(impact.y - kAcidGlobRadiusM, -1.0), impact.z};
      pool.radius_m = kAcidPoolRadiusM;
      pool.remaining_s = kAcidPoolLifetimeS;
      pool.max_lifetime_s = kAcidPoolLifetimeS;
      acid_pools_.push_back(pool);
      glob.active = false;
      continue;
    }
    glob.position += delta;
  }
  acid_globs_.erase(
      std::remove_if(acid_globs_.begin(), acid_globs_.end(),
                     [](const AcidGlobProjectile& glob) { return !glob.active; }),
      acid_globs_.end());

  // --- Expanding seismic shockwaves (jump to clear) ------------------------
  for (SeismicShockwaveEvent& wave : shockwaves_) {
    if (!wave.active) {
      continue;
    }
    wave.current_radius_m += wave.speed_mps * dt;

    if (!wave.player_already_hit) {
      const double ring_dist = horizontalDistance(player_pos, wave.center);
      if (wave.current_radius_m >= ring_dist) {
        wave.player_already_hit = true;
        const bool grounded = player_pos.y <= wave.center.y + wave.jump_clear_height_m;
        if (!grounded) {
          out.log_messages.push_back("SEISMIC WAVE CLEARED BY JUMP");
        } else if (can_hit_player) {
          out.player_damage += kBossShockwaveDamage;
          out.log_messages.push_back("SEISMIC WAVE CONNECTED! -26");
        } else {
          out.log_messages.push_back("SEISMIC WAVE PASSED THROUGH SAFE ZONE");
        }
      }
    }

    if (wave.current_radius_m >= wave.max_radius_m) {
      wave.active = false;
    }
  }
  shockwaves_.erase(
      std::remove_if(shockwaves_.begin(), shockwaves_.end(),
                     [](const SeismicShockwaveEvent& wave) { return !wave.active; }),
      shockwaves_.end());

  // --- Lair spawn timers ---------------------------------------------------
  struct SpawnRequest {
    MobKind kind = MobKind::VoltPack;
    Vec3 pos{};
    std::uint32_t lair_id = 0;
  };
  std::vector<SpawnRequest> spawn_requests;

  for (MobLair& lair : lairs_) {
    if (lair.destroyed) {
      continue;
    }
    lair.spawn_timer_s -= dt;
    if (lair.spawn_timer_s > 0.0) {
      continue;
    }
    lair.spawn_timer_s = lair.spawn_interval_s;
    if (aliveMobCount() >= max_active_mobs_) {
      continue;
    }
    const std::uint32_t cycle =
        static_cast<std::uint32_t>(elapsed_s_ / std::max(1.0, lair.spawn_interval_s));
    const MobKind kind = (((lair.lair_id + cycle) % 2u) == 0u) ? lair.primary_kind
                                                               : lair.secondary_kind;
    const double angle = pseudoNoise(lair.lair_id, cycle) * kTwoPi;
    const Vec3 offset{std::cos(angle) * 2.6, 0.0, std::sin(angle) * 2.6};
    spawn_requests.push_back(SpawnRequest{kind, lair.position + offset, lair.lair_id});
    out.log_messages.push_back(std::string("[LAIR] ") + mobKindName(kind) + " EMERGED");
  }

  // --- Per-archetype ability state machines --------------------------------
  for (MobInstance& mob : mobs_) {
    if (!mob.alive) {
      continue;
    }

    mob.anim_phase_rad += dt * 2.4;
    if (mob.anim_phase_rad > kTwoPi) {
      mob.anim_phase_rad -= kTwoPi;
    }
    mob.hit_flash_s = std::max(0.0, mob.hit_flash_s - dt);
    mob.stagger_remaining_s = std::max(0.0, mob.stagger_remaining_s - dt);
    mob.ability_cooldown_s = std::max(0.0, mob.ability_cooldown_s - dt);
    if (mob.kind == MobKind::Phantom) {
      mob.ability_duration_s = std::max(0.0, mob.ability_duration_s - dt);
      mob.ability_charge_s = std::max(0.0, mob.ability_charge_s - dt);
    }

    const Vec3 to_player_h = normalizeHorizontal(player_pos - mob.position);
    const double flat_dist = horizontalDistance(mob.position, player_pos);
    const double chest_dist = distance(mobChest(mob), chest);
    const bool los_to_player = hasClearLineOfSight(bvh, mobEye(mob), chest);
    const bool engaged = can_hit_player && los_to_player;
    const double speed = profileOf(mob.kind).speed_mps;
    const bool staggered = mob.stagger_remaining_s > 0.0;
    Vec3 desired_velocity{};

    if (staggered) {
      mob.state = MobBehaviorState::Staggered;
    }

    switch (mob.kind) {
      case MobKind::Phantom: {
        const Vec3 mob_to_player_h = normalizeHorizontal(chest - mobChest(mob));
        // The flashlight cone is cast from the player's eye toward the stalker.
        const bool flashlight_covers =
            player_flashlight_on && chest_dist <= kPhantomFlashlightRangeM &&
            dot(view_dir, -mob_to_player_h) > kPhantomFlashlightDot;

        double target_alpha = 1.0;
        if (mob.hit_flash_s > 0.0 || mob.ability_duration_s > 0.0) {
          target_alpha = 1.0;
        } else if (flashlight_covers) {
          target_alpha = kPhantomRevealAlpha;
        } else if (chest_dist > kPhantomCloakDistanceM) {
          target_alpha = kPhantomCloakFarAlpha;
        }
        mob.cloak_alpha += (target_alpha - mob.cloak_alpha) * std::min(1.0, dt * kCloakBlendPerS);

        // Phantom never channels: its charge slot tracks the post-lunge retreat window.
        const bool retreating = mob.ability_charge_s > 0.0;
        if (staggered) {
          desired_velocity = {};
        } else if (retreating) {
          mob.state = MobBehaviorState::Retreat;
          desired_velocity = to_player_h * -(speed * 0.85);
        } else if (engaged && flat_dist < kPhantomLungeRangeM &&
                   mob.ability_cooldown_s <= 0.0) {
          mob.state = MobBehaviorState::Attack;
          out.player_damage += kPhantomLungeDamage;
          mob.ability_cooldown_s = kPhantomLungeCooldownS;
          mob.ability_charge_s = kPhantomRetreatWindowS;
          out.log_messages.push_back("PHANTOM LUNGE! -24");
          desired_velocity = to_player_h * -(speed * 0.95);
        } else {
          mob.state = MobBehaviorState::Pursue;
          const Vec3 lateral{-to_player_h.z, 0.0, to_player_h.x};
          const double strafe_sign = (mob.mob_id % 2u == 0u) ? 1.0 : -1.0;
          const double strafe_mix = (flat_dist > 6.5) ? 0.25 : 0.80;
          desired_velocity = lateral * (strafe_sign * speed * strafe_mix) +
                             to_player_h * (speed * (1.0 - strafe_mix));
        }
        if (!staggered && flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }
        break;
      }

      case MobKind::Kinetic: {
        // Hovering frame keeps the hull 0.6 m above its home deck at all times.
        mob.position.y = mob.home_pos.y + kKineticHoverM + 0.06 * std::sin(mob.anim_phase_rad);

        if (staggered) {
          desired_velocity = {};
          break;
        }
        if (engaged && mob.ability_cooldown_s <= 0.0 && chest_dist <= kKineticRangeM) {
          KineticDebrisProjectile debris{};
          debris.proj_id = next_proj_id_++;
          debris.owner_mob_id = mob.mob_id;
          debris.hp = static_cast<float>(kKineticDebrisHp);
          debris.launched = false;
          debris.active = true;
          debris.charge_progress = 0.0;
          const Vec3 lateral{-to_player_h.z, 0.0, to_player_h.x};
          const double side = (pseudoNoise(mob.mob_id, 3u) > 0.5) ? 1.0 : -1.0;
          // The slab is torn off the floor ahead of the caster and held in the air
          // between the two of them, so the telegraph sits in the firing lane.
          debris.hover_anchor = mobChest(mob) + to_player_h * kKineticLiftForwardM +
                                lateral * (side * kKineticLiftLateralM) +
                                Vec3{0.0, kKineticLiftRiseM, 0.0};
          debris.position = debris.hover_anchor;
          kinetic_debris_.push_back(debris);
          mob.state = MobBehaviorState::ChannelAbility;
          mob.ability_cooldown_s = kKineticCooldownS;
          out.log_messages.push_back("KINETIC DEBRIS LIFTED");
          desired_velocity = to_player_h * -(speed * 0.4);
        } else {
          mob.state = (flat_dist < kKineticRangeM) ? MobBehaviorState::Pursue
                                                   : MobBehaviorState::Patrol;
          const double standoff_error = flat_dist - kKineticStandoffM;
          if (std::abs(standoff_error) > 1.5) {
            desired_velocity =
                to_player_h * (speed * std::clamp(standoff_error / 6.0, -1.0, 1.0));
          } else {
            const Vec3 lateral{-to_player_h.z, 0.0, to_player_h.x};
            desired_velocity = lateral * (speed * 0.6);
          }
        }
        if (flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }
        break;
      }

      case MobKind::PsyWeaver: {
        // Breaking line of sight instantly drops the psy-lock charge.
        if (!engaged || chest_dist > kPsyLockRangeM || staggered) {
          mob.ability_charge_s = 0.0;
          if (staggered) {
            desired_velocity = {};
          } else {
            mob.state = (flat_dist > kPsyLockRangeM) ? MobBehaviorState::Patrol
                                                     : MobBehaviorState::Pursue;
            const double standoff = flat_dist - 11.0;
            desired_velocity =
                to_player_h * (speed * std::clamp(standoff / 6.0, -1.0, 1.0));
          }
          if (flat_dist > 1e-3) {
            mob.yaw_rad = yawFromDirectionXZ(to_player_h);
          }
          break;
        }

        if (mob.ability_cooldown_s > 0.0) {
          mob.state = MobBehaviorState::Pursue;
          desired_velocity = to_player_h * (speed * 0.35);
          if (flat_dist > 1e-3) {
            mob.yaw_rad = yawFromDirectionXZ(to_player_h);
          }
          break;
        }

        mob.state = MobBehaviorState::ChannelAbility;
        mob.ability_charge_s += dt;
        MobBeamVfxEvent beam{};
        beam.start = mobEye(mob);
        beam.end = chest;
        beam.color_hex = kBeamPsyColor;
        beam.jitter_m = 0.0;
        beam.remaining_s = 0.12;
        active_beams_.push_back(beam);
        if (warning_priority < 3) {
          warning_priority = 3;
          warning_text = "[! PSY-LOCK ! BREAK LOS OR HEADSHOT]";
        }

        if (mob.ability_charge_s >= kPsyLockDurationS) {
          mob.ability_charge_s = 0.0;
          mob.ability_cooldown_s = kPsyCooldownS;
          const bool blocked = psy_blocker_s_ > 0.0;
          out.player_damage +=
              blocked ? (kPsyLockDamage * kPsyBlockerDamageScale) : kPsyLockDamage;
          psy_disorient_s_ =
              std::max(psy_disorient_s_, blocked ? kPsyDisorientBlockedS : kPsyDisorientS);
          out.log_messages.push_back(blocked ? "PSY-LOCK ABSORBED BY BLOCKER"
                                             : "PSY-LOCK COMPLETED! DISORIENTED");
        }
        if (flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }
        break;
      }

      case MobKind::VoltPack: {
        if (staggered) {
          desired_velocity = {};
          break;
        }
        mob.state = (engaged || flat_dist < 14.0) ? MobBehaviorState::Pursue
                                                  : MobBehaviorState::Patrol;
        if (flat_dist > 2.2) {
          desired_velocity = to_player_h * speed;
        }
        if (flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }

        if (engaged && flat_dist <= kVoltZapRangeM && mob.ability_cooldown_s <= 0.0) {
          mob.ability_cooldown_s = kVoltZapCooldownS;
          const bool shielded = anti_shock_s_ > 0.0;
          const double scale = shielded ? kVoltAntiShockScale : 1.0;
          out.player_damage += kVoltZapDamage * scale;
          emp_disrupt_s_ = std::max(emp_disrupt_s_, kVoltEmpS * scale);
          MobBeamVfxEvent arc{};
          arc.start = mobEye(mob);
          arc.end = chest;
          arc.color_hex = kBeamVoltColor;
          arc.jitter_m = 0.24;
          arc.remaining_s = 0.14;
          active_beams_.push_back(arc);
          out.log_messages.push_back(shielded ? "VOLT ZAP GROUNDED BY ANTI-SHOCK"
                                              : "VOLT ZAP! EMP DISCHARGE");
        }
        break;
      }

      case MobKind::AcidHusk: {
        if (staggered) {
          desired_velocity = {};
          break;
        }
        mob.state = engaged ? MobBehaviorState::Pursue : MobBehaviorState::Patrol;
        const double standoff_error = flat_dist - 8.0;
        if (std::abs(standoff_error) > 2.0) {
          desired_velocity =
              to_player_h * (speed * std::clamp(standoff_error / 6.0, -1.0, 1.0));
        }
        if (flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }

        if (engaged && chest_dist <= kAcidRangeM && mob.ability_cooldown_s <= 0.0) {
          mob.ability_cooldown_s = kAcidGlobCooldownS;
          AcidGlobProjectile glob{};
          glob.glob_id = next_proj_id_++;
          glob.position = mobEye(mob);
          const double flight = kAcidGlobFlightS;
          glob.velocity =
              (chest - glob.position) * (1.0 / flight) +
              Vec3{0.0, 0.5 * kGravityMps2 * flight, 0.0};
          glob.active = true;
          glob.age_s = 0.0;
          acid_globs_.push_back(glob);
          out.log_messages.push_back("ACID HUSK LOBS A GLOB");
        }
        break;
      }

      case MobKind::AegisBreacher: {
        if (staggered) {
          desired_velocity = {};
          break;
        }
        mob.state = MobBehaviorState::Pursue;
        if (flat_dist > 2.4) {
          desired_velocity = to_player_h * speed;
        }
        if (flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }

        if (mob.ability_duration_s > 0.0) {
          mob.state = MobBehaviorState::ChannelAbility;
          desired_velocity = to_player_h * -(speed * 0.25);
          mob.ability_duration_s -= dt;
          MobBeamVfxEvent strobe{};
          strobe.start = mobEye(mob);
          strobe.end = mobEye(mob) + yawForward(mob.yaw_rad) * 4.0;
          strobe.color_hex = kBeamStrobeColor;
          strobe.jitter_m = 0.0;
          strobe.remaining_s = 0.12;
          active_beams_.push_back(strobe);

          if (mob.ability_duration_s <= 0.0) {
            mob.ability_duration_s = 0.0;
            mob.ability_cooldown_s = kAegisStrobeCooldownS;
            const Vec3 player_to_mob = normalized(mobEye(mob) - eye);
            if (dot(view_dir, player_to_mob) > kAegisStrobeLookDot) {
              strobe_flash_s_ = std::max(strobe_flash_s_, kAegisStrobeFlashS);
              out.log_messages.push_back("STROBE FLASH! LOOK AWAY");
            } else {
              out.log_messages.push_back("STROBE FLASH EVADED");
            }
          }
          break;
        }

        if (engaged && flat_dist <= kAegisStrobeRangeM && mob.ability_cooldown_s <= 0.0) {
          mob.state = MobBehaviorState::ChannelAbility;
          mob.ability_duration_s = kAegisStrobeWindupS;
          desired_velocity = to_player_h * -(speed * 0.25);
        }
        break;
      }

      case MobKind::GravBehemoth: {
        const float ratio = (mob.max_health > 0.0f)
                                ? std::clamp(mob.health / mob.max_health, 0.0f, 1.0f)
                                : 0.0f;
        const std::uint8_t new_phase = (ratio > 0.66f) ? 1u : ((ratio >= 0.33f) ? 2u : 3u);
        const std::uint8_t previous_phase = mob.boss_phase;
        mob.boss_phase = new_phase;

        if (previous_phase < 3u && new_phase == 3u) {
          const Vec3 lateral{-to_player_h.z, 0.0, to_player_h.x};
          spawn_requests.push_back(SpawnRequest{MobKind::VoltPack, mob.position + lateral * 3.0,
                                                mob.lair_id});
          spawn_requests.push_back(SpawnRequest{MobKind::VoltPack, mob.position - lateral * 3.0,
                                                mob.lair_id});
          out.log_messages.push_back("GRAV-BEHEMOTH SUMMONS VOLT-PACK HOUNDS!");
        }
        if (previous_phase != new_phase) {
          out.log_messages.push_back(std::string("GRAV-BEHEMOTH ENTERS PHASE ") +
                                     std::to_string(static_cast<int>(new_phase)));
        }

        mob.state = staggered ? MobBehaviorState::Staggered : MobBehaviorState::Pursue;
        if (!staggered && flat_dist > 3.2) {
          desired_velocity = to_player_h * speed;
        }
        if (flat_dist > 1e-3) {
          mob.yaw_rad = yawFromDirectionXZ(to_player_h);
        }

        // Phase 1 and beyond: a jumpable seismic shockwave ring.
        if (!staggered && engaged && mob.ability_cooldown_s <= 0.0) {
          mob.ability_cooldown_s = (new_phase >= 3u) ? kBossShockwaveCooldownRageS
                                                     : kBossShockwaveCooldownS;
          SeismicShockwaveEvent wave{};
          wave.wave_id = next_proj_id_++;
          wave.center = mob.position;
          wave.current_radius_m = kBossWaveStartRadiusM;
          wave.max_radius_m = kBossWaveMaxRadiusM;
          wave.speed_mps = (new_phase >= 3u) ? kBossWaveRageSpeedMps : kBossWaveSpeedMps;
          wave.jump_clear_height_m = kBossWaveJumpClearM;
          wave.player_already_hit = false;
          wave.active = true;
          shockwaves_.push_back(wave);
          out.shockwave_spawn_points.push_back(wave.center);
          out.log_messages.push_back("SEISMIC SHOCKWAVE RELEASED");
          if (warning_priority < 4) {
            warning_priority = 4;
            warning_text = "[! SEISMIC WAVE ! JUMP (SPACE)]";
          }
        }

        // Phase 2 and beyond: gravity pull vortex.
        if (!staggered && new_phase >= 2u && engaged && flat_dist <= kBossGravityPullRangeM &&
            flat_dist > 1e-3) {
          out.gravity_pull_accel = to_player_h * -kBossGravityPullAccel;
          MobBeamVfxEvent tether{};
          tether.start = mobChest(mob);
          tether.end = chest;
          tether.color_hex = kBeamKineticColor;
          tether.jitter_m = 0.0;
          tether.remaining_s = 0.12;
          active_beams_.push_back(tether);
        }
        break;
      }
    }

    if (lengthSq(desired_velocity) > 1e-9) {
      mob.velocity = horizontal(desired_velocity);
      moveMobHorizontal(mob, mob.velocity * dt, bvh, safe_zone_center_, safe_zone_radius_m_,
                        safe_zone_enabled_);
    } else {
      mob.velocity = {};
    }
  }

  // --- Deferred spawns (lair nests and boss adds) --------------------------
  for (const SpawnRequest& request : spawn_requests) {
    spawnMob(request.kind, request.pos, request.lair_id);
  }

  // --- Pack chain lightning arcs ------------------------------------------
  const double chain_radius = (surface_wetness > 0.3) ? kVoltChainRadiusWetM : kVoltChainRadiusM;
  for (std::size_t a = 0; a < mobs_.size(); ++a) {
    const MobInstance& left = mobs_[a];
    if (!left.alive || left.kind != MobKind::VoltPack) {
      continue;
    }
    for (std::size_t b = a + 1; b < mobs_.size(); ++b) {
      const MobInstance& right = mobs_[b];
      if (!right.alive || right.kind != MobKind::VoltPack) {
        continue;
      }
      if (distance(mobChest(left), mobChest(right)) > chain_radius) {
        continue;
      }
      MobBeamVfxEvent arc{};
      arc.start = mobChest(left);
      arc.end = mobChest(right);
      arc.color_hex = kBeamVoltColor;
      arc.jitter_m = 0.24;
      arc.remaining_s = 0.14;
      active_beams_.push_back(arc);
    }
  }

  // --- Poisoned deck: acid pool damage ------------------------------------
  double pool_intensity = 0.0;
  if (player_alive && !player_safe) {
    for (const AcidPoolZone& pool : acid_pools_) {
      const double dist = horizontalDistance(player_pos, pool.center);
      if (dist > pool.radius_m) {
        continue;
      }
      const double inside = std::clamp(1.0 - dist / std::max(1e-3, pool.radius_m), 0.0, 1.0);
      pool_intensity = std::max(pool_intensity, std::max(0.25, inside));
      out.player_damage +=
          kAcidPoolDps * (player_gas_mask_active ? kAcidGasMaskScale : 1.0) * dt;
    }
    if (pool_intensity > 0.0 && warning_priority < 1) {
      warning_priority = 1;
      warning_text = player_gas_mask_active ? "[! ACID POOL ! GAS MASK FILTERING (F7)]"
                                            : "[! ACID POOL ! USE GAS MASK (F7)]";
    }
  }

  // --- Faction-vs-Mob A-Life wars ------------------------------------------
  bool war_active = false;
  std::string war_subject;
  if (world != nullptr) {
    for (std::size_t i = 0; i < mobs_.size(); ++i) {
      MobInstance& mob = mobs_[i];
      if (!mob.alive || mob.kind == MobKind::GravBehemoth) {
        continue;  // the apex boss is scripted; the hounds do the brawling
      }

      EntityId best_bot = kInvalidEntityId;
      double best_dist = kAlifeEngageRangeM;
      for (const auto& slot : world->players()) {
        const CharacterProxyState& ch = slot.character;
        if (!isHostileBot(ch, local_player_id)) {
          continue;
        }
        const Vec3 bot_chest = ch.position + Vec3{0.0, kPlayerChestHeightM, 0.0};
        const double dist = distance(mobChest(mob), bot_chest);
        if (dist >= best_dist) {
          continue;
        }
        if (!hasClearLineOfSight(bvh, mobEye(mob), bot_chest)) {
          continue;
        }
        best_dist = dist;
        best_bot = ch.entity_id;
      }
      if (best_bot == kInvalidEntityId) {
        mob.target_bot_id = kInvalidEntityId;
        continue;
      }

      mob.target_bot_id = best_bot;
      if (mob.state != MobBehaviorState::Staggered &&
          mob.state != MobBehaviorState::ChannelAbility) {
        mob.state = MobBehaviorState::Pursue;
      }
      war_active = true;
      if (war_subject.empty()) {
        war_subject = mobKindName(mob.kind);
      }

      // The mob hurls itself at the bot: sustained melee pressure.
      if (best_dist <= kAlifeMobMeleeRangeM) {
        const double dealt = damageWorldBot(world, best_bot, kAlifeMobMeleeDps * dt);
        if (dealt > 0.0) {
          MobBeamVfxEvent strike{};
          strike.start = mobChest(mob);
          strike.end = strike.start + (mobChest(mob) - chest) * 0.25;
          strike.color_hex = kBeamStrobeColor;
          strike.jitter_m = 0.12;
          strike.remaining_s = 0.10;
          active_beams_.push_back(strike);
        }
      }

      // The bot fires back with autonomous cell fire: sustained chip damage.
      if (best_dist <= kAlifeBotFireRangeM) {
        mob.health -= static_cast<float>(kAlifeBotDps * dt);
        mob.hit_flash_s = std::max(mob.hit_flash_s, 0.12);
        if (mob.health <= 0.0f) {
          mob.health = 0.0f;
          onMobKilled(mob, nullptr, world, &out);
          out.log_messages.push_back(std::string("[ZONE WAR] HOSTILE BOTS SILENCED A ") +
                                     mobKindName(mob.kind));
        }
      }
    }

    if (war_active && std::fmod(elapsed_s_, kAlifeLogIntervalS) < dt) {
      out.log_messages.push_back("[ZONE WAR] " + war_subject +
                                 " BRAWLING WITH HOSTILE BOTS NEAR THE NESTS");
    }
  }

  // --- Output aggregates ---------------------------------------------------
  double max_psy_charge = 0.0;
  const MobInstance* boss = nullptr;
  for (const MobInstance& mob : mobs_) {
    if (!mob.alive) {
      continue;
    }
    if (mob.kind == MobKind::PsyWeaver) {
      max_psy_charge = std::max(max_psy_charge, mob.ability_charge_s / kPsyLockDurationS);
    }
    if (mob.kind == MobKind::GravBehemoth && boss == nullptr) {
      boss = &mob;
    }
  }

  out.psy_lock_progress = std::clamp(max_psy_charge, 0.0, 1.0);
  out.psy_disorient_alpha = std::clamp(psy_disorient_s_ / kPsyDisorientS, 0.0, 1.0);
  out.emp_disrupt_alpha = std::clamp(emp_disrupt_s_ / kVoltEmpS, 0.0, 1.0);
  out.strobe_flash_alpha = std::clamp(strobe_flash_s_ / kAegisStrobeFlashS, 0.0, 1.0);
  out.acid_pool_intensity = std::clamp(pool_intensity, 0.0, 1.0);
  out.active_warning_banner = warning_text;

  if (boss != nullptr) {
    out.boss_active = true;
    out.boss_name = mobKindName(boss->kind);
    out.boss_hp_ratio = std::clamp(boss->health / std::max(1.0f, boss->max_health), 0.0f, 1.0f);
    out.boss_phase = boss->boss_phase;
  }

  // --- Fresh volatile spore blooms telegraph exactly once ------------------
  for (const MobInstance& mob : mobs_) {
    if (!mob.alive && mob.kind == MobKind::AcidHusk && mob.death_age_s <= 0.0) {
      out.spore_explosion_points.push_back(mob.position + Vec3{0.0, 0.9, 0.0});
      out.log_messages.push_back("ACID-HUSK SPORE SAC RUPTURED!");
    }
  }
  for (MobInstance& mob : mobs_) {
    if (!mob.alive && mob.death_age_s >= 0.0) {
      mob.death_age_s += dt;
    }
  }

  if (active_beams_.size() > kMaxActiveBeams) {
    const std::size_t excess = active_beams_.size() - kMaxActiveBeams;
    active_beams_.erase(active_beams_.begin(),
                        active_beams_.begin() + static_cast<std::ptrdiff_t>(excess));
  }

  return out;
}

}  // namespace shooter::gameplay
