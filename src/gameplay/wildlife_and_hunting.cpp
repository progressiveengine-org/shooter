// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/wildlife_and_hunting.hpp"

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
constexpr double kMaxStepDtS = 0.25;

constexpr double kPlayerChestHeightM = 1.30;
constexpr double kSafeZoneAnimalMarginM = 0.9;
constexpr double kRiftAnimalMarginM = 1.2;
constexpr double kGhillieDetectionScale = 0.55;
constexpr double kCrouchVisualScale = 0.72;
constexpr double kCrouchScentScale = 0.85;
constexpr double kCrouchNoiseScale = 0.65;
constexpr double kWeakpointDamageMultiplier = 2.6;
constexpr double kHitFlashS = 0.55;
constexpr double kBloodLossDps = 3.4;
constexpr double kBleedDurationS = 22.0;
constexpr double kCarcassSpoilS = 600.0;
constexpr double kFieldDressRadiusM = 3.2;

// Acoustic spook radii: 45 m unsuppressed, much tighter when both suppressed
// and subsonic so a stalker can work inside 20 m without flushing the herd.
constexpr double kGunshotSpookRadiusM = 45.0;
constexpr double kSuppressedSpookScale = 0.55;
constexpr double kSubsonicSpookScale = 0.55;

// Bear threat display and de-escalation radii.
constexpr double kBearThreatRadiusM = 15.0;
constexpr double kBearCalmRadiusM = 18.0;
constexpr double kBearProvokedRadiusM = 9.0;

// Boar charge telegraph and overshoot stagger.
constexpr double kBoarWindupS = 0.85;
constexpr double kBoarStaggerS = 1.6;
constexpr double kChargeOvershootLateralM = 1.5;

// Ram territorial charge.
constexpr double kRamChargeRadiusM = 11.0;

// Spider venom ambush.
constexpr double kSpiderAmbushRadiusM = 9.5;
constexpr double kSpiderLeapRadiusM = 1.7;
constexpr double kSpiderVenomGain = 0.85;
constexpr double kVenomDecayPerS = 0.075;
constexpr double kVenomDpsAtFull = 4.2;

// Pack morale.
constexpr double kDogMoraleFleeS = 14.0;
constexpr double kHerdPanicRadiusM = 30.0;

// Bird flight envelope.
constexpr double kBirdFlightSpeedMps = 12.5;
constexpr double kBirdFlightMinAltitudeM = 7.0;
constexpr double kBirdFlightMaxAltitudeM = 11.5;
constexpr double kBirdFlightMinRangeM = 38.0;
constexpr double kBirdFlightMaxRangeM = 65.0;
constexpr double kBirdClimbRateMps = 6.4;
constexpr double kBirdDescendRateMps = 3.6;

// Tracking.
constexpr std::size_t kMaxTrackPoints = 360u;
constexpr double kTrackIntervalWinterS = 0.85;
constexpr double kTrackIntervalSpringS = 1.40;
constexpr double kTrackIntervalSummerS = 1.90;
constexpr double kTrackIntervalAutumnS = 1.15;
constexpr double kTrackIntervalBloodS = 0.50;

constexpr const char* kWildlifeNames[kWildlifeKindCount] = {
    "ROE DEER", "WILD RAM", "CAPERCAILLIE", "FERAL DOG",
    "WOLF", "WILD BOAR", "BROWN BEAR", "FOREST SPIDER",
};

constexpr const char* kWildlifeRoleTags[kWildlifeKindCount] = {
    "PREY", "PREY", "GAME BIRD", "PACK PREDATOR",
    "PACK PREDATOR", "CHARGER", "APEX PREDATOR", "VENOM AMBUSH",
};

constexpr const char* kWildlifeHabitats[kWildlifeKindCount] = {
    "MEADOW AND PINE FOREST EDGE",
    "STONE QUARRY SLOPES AND MOUNTAIN RIDGES",
    "PINE FOREST AND MEADOW CLEARINGS",
    "VILLAGE OUTSKIRTS AND ROADSIDE DUMPS",
    "PINE FOREST AND DEEP TIMBER RAVINES",
    "DEEP WOODS UNDERCROFT AND WETLAND REEDS",
    "DEEP WOODS AND MOUNTAIN SLOPES",
    "WETLANDS, ACID BORDER AND ROCK RAVINES",
};

constexpr const char* kWildlifeTrophies[kWildlifeKindCount] = {
    "ANTLERS", "CURVED HORNS", "TAIL FAN", "CANINE FANGS",
    "WOLF FANGS", "RAZOR TUSKS", "BEAR CLAWS", "VENOM GLAND",
};

constexpr std::uint32_t kWildlifeBaseCredits[kWildlifeKindCount] = {
    150u, 180u, 85u, 120u, 280u, 240u, 760u, 175u,
};

constexpr double kWildlifeCarcassWeightKg[kWildlifeKindCount] = {
    38.0, 52.0, 4.2, 16.0, 34.0, 95.0, 190.0, 6.5,
};

constexpr double kWildlifeTrophyWeightKg[kWildlifeKindCount] = {
    2.4, 3.8, 0.5, 0.35, 0.6, 1.2, 9.5, 0.25,
};

constexpr const char* kWildlifeBehaviorSummaries[kWildlifeKindCount] = {
    "Skittish grazer that keeps its nose in the wind; one spooked deer stamps the whole herd into a sprint.",
    "Quarry slope browser that flees early, yet turns and rams anything that corners it on a ledge.",
    "Heavy ground bird that bursts into a climbing 3D flight the moment it is startled.",
    "Scavenger pack with a leading alpha; losing the alpha breaks the pack morale outright.",
    "Fast timber pack flanker that howls to rally and presses harder once winter thins the cover.",
    "Undergrowth rooter that snorts and paw-scrapes before a locked, high-speed linear charge.",
    "Solitary apex that rears up in a threat display, and mauls anything that shoots or crowds it.",
    "Cold-blooded ambusher that lies flat until prey walks inside its leap and injects venom.",
};

constexpr const char* kWildlifeHuntingHints[kWildlifeKindCount] = {
    "Stalk from downwind, crouch inside 25 m, and take the neck or chest for a pristine pelt.",
    "Approach with high ground at your back; sidestep the charge and harvest the horns clean.",
    "Take it on the ground for a body shot, or lead the wings once it climbs into open air.",
    "Drop the alpha first to break pack morale, then pick the fleeing survivors.",
    "Break the flank by holding cover, and expect the howl right before a rally.",
    "Telegraph is 0.85 s; sidestep, let it overshoot, and shoot the stagger.",
    "Back out past 18 m without firing to de-escalate, otherwise commit hard and fast.",
    "Watch for the low cold silhouette; cure venom with a medkit and dress the gland fast.",
};

struct WildlifeProfile {
  float max_health = 60.0f;
  double radius_m = 0.45;
  double height_m = 1.0;
  double thermal_signature = 0.9;
  double roam_speed_mps = 2.4;
  double sprint_speed_mps = 8.0;
  double vision_range_m = 32.0;
  double hearing_range_m = 34.0;
  double scent_range_m = 24.0;
  Vec3 weakpoint_offset{0.0, 0.85, 0.0};
  double weakpoint_radius_m = 0.20;
  double react_range_m = 24.0;
  double attack_range_m = 1.2;
  double attack_damage = 0.0;
  double attack_cooldown_s = 2.0;
  std::uint32_t meat_units = 2u;
  std::uint32_t hide_units = 1u;
  std::uint32_t venom_glands = 0u;
  std::uint32_t base_xp = 20u;
};

constexpr WildlifeProfile kProfiles[kWildlifeKindCount] = {
    // RoeDeer: poor detail vision but a keen nose and ears.
    {55.0f, 0.42, 1.05, 0.90, 2.2, 10.5, 20.0, 46.0, 30.0,
     {0.0, 0.92, 0.0}, 0.20, 26.0, 0.0, 0.0, 0.0, 4u, 2u, 0u, 22u},
    // WildRam: flees early, but rams when cornered inside 11 m.
    {90.0f, 0.50, 0.95, 0.88, 2.0, 8.2, 38.0, 34.0, 24.0,
     {0.0, 0.66, 0.0}, 0.24, 22.0, 2.1, 18.0, 3.2, 5u, 3u, 0u, 30u},
    // Capercaillie: fragile game bird, flight speed is handled separately.
    {28.0f, 0.28, 0.55, 0.92, 3.4, 3.4, 26.0, 24.0, 12.0,
     {0.0, 0.32, 0.0}, 0.16, 12.0, 0.0, 0.0, 0.0, 2u, 1u, 0u, 18u},
    // FeralDog: pack scavenger, hit-and-run bites.
    {70.0f, 0.35, 0.72, 0.93, 3.0, 7.6, 36.0, 34.0, 30.0,
     {0.0, 0.58, 0.0}, 0.16, 20.0, 1.9, 11.0, 2.2, 1u, 1u, 0u, 26u},
    // Wolf: faster, deadlier flanker.
    {95.0f, 0.40, 0.85, 0.94, 3.4, 8.8, 44.0, 40.0, 36.0,
     {0.0, 0.68, 0.0}, 0.18, 34.0, 2.1, 15.0, 1.8, 2u, 2u, 0u, 42u},
    // WildBoar: heavy charger.
    {150.0f, 0.52, 0.95, 0.90, 2.6, 4.6, 24.0, 30.0, 22.0,
     {0.0, 0.62, 0.0}, 0.22, 16.0, 2.3, 26.0, 3.6, 6u, 3u, 0u, 40u},
    // BrownBear: apex bruiser.
    {420.0f, 0.85, 2.15, 0.95, 2.4, 9.4, 40.0, 36.0, 40.0,
     {0.0, 1.62, 0.0}, 0.30, 15.0, 2.6, 34.0, 2.4, 9u, 5u, 0u, 120u},
    // ForestSpider: cold-blooded ambusher.
    {45.0f, 0.48, 0.48, 0.22, 1.2, 5.8, 12.0, 20.0, 8.0,
     {0.0, 0.30, 0.0}, 0.16, 9.5, 1.7, 8.0, 2.6, 0u, 1u, 1u, 34u},
};

[[nodiscard]] constexpr std::size_t kindIndex(WildlifeKind kind) noexcept {
  return static_cast<std::size_t>(kind);
}

[[nodiscard]] constexpr bool kindValid(WildlifeKind kind) noexcept {
  return kindIndex(kind) < kWildlifeKindCount;
}

[[nodiscard]] const WildlifeProfile& profileOf(WildlifeKind kind) noexcept {
  return kProfiles[kindValid(kind) ? kindIndex(kind) : 0u];
}

[[nodiscard]] constexpr std::size_t qualityIndex(TrophyQuality quality) noexcept {
  return static_cast<std::size_t>(quality);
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

/** Ground contact point including any airborne altitude above the foot origin. */
[[nodiscard]] Vec3 animalBase(const WildlifeInstance& animal) noexcept {
  return animal.position + Vec3{0.0, animal.altitude_m, 0.0};
}

[[nodiscard]] Vec3 animalCenter(const WildlifeInstance& animal) noexcept {
  return animalBase(animal) + Vec3{0.0, animal.height_m * 0.5, 0.0};
}

/** Deterministic hash noise so grazing jitter never depends on wall-clock time. */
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

[[nodiscard]] double distancePointSegmentXZSq(const Vec3& p,
                                              const Vec3& a,
                                              const Vec3& b) noexcept {
  const double abx = b.x - a.x;
  const double abz = b.z - a.z;
  const double ab_len_sq = abx * abx + abz * abz;
  if (ab_len_sq <= 1e-12) {
    return (p.x - a.x) * (p.x - a.x) + (p.z - a.z) * (p.z - a.z);
  }
  const double t = std::clamp(((p.x - a.x) * abx + (p.z - a.z) * abz) / ab_len_sq, 0.0, 1.0);
  const double dx = p.x - (a.x + abx * t);
  const double dz = p.z - (a.z + abz * t);
  return dx * dx + dz * dz;
}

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

/** Wind blows toward `wind_dir`; returns dot(product) with the animal-to-player axis. */
[[nodiscard]] double scentAlignment(const Vec3& player_pos,
                                    const Vec3& animal_pos,
                                    const Vec3& wind_dir) noexcept {
  const Vec3 to_player = horizontal(player_pos - animal_pos);
  if (lengthSq(to_player) < 1e-12) {
    return 0.0;
  }
  return dot(normalized(to_player, {0.0, 0.0, 1.0}), wind_dir);
}

/**
 * Scent detection multiplier seen by the animal: the player's odor streams
 * straight into the animal when the hunter is upwind (factor > 1), and is
 * carried away when the hunter stalks from downwind (factor well below 1).
 */
[[nodiscard]] double scentDetectionScale(double alignment) noexcept {
  if (alignment > 0.15) {
    return 0.35;
  }
  if (alignment < -0.15) {
    return 1.15;
  }
  return 0.70;
}

[[nodiscard]] bool seasonValid(SeasonKind season) noexcept {
  return static_cast<std::size_t>(season) < kSeasonKindCount;
}

[[nodiscard]] double trackIntervalForSeason(SeasonKind season) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return kTrackIntervalSpringS;
    case SeasonKind::Summer:
      return kTrackIntervalSummerS;
    case SeasonKind::Autumn:
      return kTrackIntervalAutumnS;
    case SeasonKind::Winter:
      return kTrackIntervalWinterS;
    default:
      break;
  }
  return kTrackIntervalSpringS;
}

[[nodiscard]] double trackVisibilityForSeason(SeasonKind season) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return 0.62;
    case SeasonKind::Summer:
      return 0.48;
    case SeasonKind::Autumn:
      return 0.76;
    case SeasonKind::Winter:
      return 0.93;
    default:
      break;
  }
  return 0.6;
}

[[nodiscard]] double trackLifetimeForSeason(SeasonKind season) noexcept {
  switch (season) {
    case SeasonKind::Spring:
      return 90.0;
    case SeasonKind::Summer:
      return 55.0;
    case SeasonKind::Autumn:
      return 110.0;
    case SeasonKind::Winter:
      return 165.0;
    default:
      break;
  }
  return 80.0;
}

[[nodiscard]] TrophyQuality gradeCarcass(const WildlifeInstance& animal) noexcept {
  if (animal.killed_by_explosive || animal.hits_taken >= 3u) {
    return TrophyQuality::Damaged;
  }
  if (animal.clean_vital_kill) {
    return TrophyQuality::Pristine;
  }
  return TrophyQuality::Good;
}

[[nodiscard]] double ammoFleshScale(AmmoType ammo_type) noexcept {
  switch (ammo_type) {
    case AmmoType::AP:
      return 0.82;
    case AmmoType::HP:
      return 1.18;
    case AmmoType::Subsonic:
      return 0.88;
    case AmmoType::Tracer:
      return 1.02;
    case AmmoType::FMJ:
      return 1.0;
    default:
      break;
  }
  return 1.0;
}

[[nodiscard]] bool isSocialPackKind(WildlifeKind kind) noexcept {
  return kind == WildlifeKind::FeralDog || kind == WildlifeKind::Wolf;
}

[[nodiscard]] bool isHerdKind(WildlifeKind kind) noexcept {
  return kind == WildlifeKind::RoeDeer || kind == WildlifeKind::Capercaillie;
}

void enterState(WildlifeInstance& animal, WildlifeState state, double timer_s) noexcept {
  animal.state = state;
  animal.state_timer_s = std::max(0.0, timer_s);
  if (state == WildlifeState::Dead) {
    animal.velocity = {};
  }
}

void moveAnimal(WildlifeInstance& animal, const Vec3& dir_xz, double speed_mps, double dt) {
  const Vec3 dir = normalizeHorizontal(dir_xz, yawForward(animal.yaw_rad));
  animal.velocity = dir * speed_mps;
  animal.position += animal.velocity * dt;
  if (speed_mps > 0.2) {
    animal.yaw_rad = yawFromDirectionXZ(dir);
    animal.anim_phase_rad += dt * (2.0 + speed_mps);
  }
}

struct AnimalStepContext {
  Vec3 player_pos{};
  Vec3 player_forward{0.0, 0.0, -1.0};
  Vec3 wind_dir{0.7071, 0.0, 0.7071};
  bool player_available = false;
  bool player_crouched = false;
  double player_noise = 0.0;
  double dt = 0.0;
  double elapsed = 0.0;
  double ghillie_scale = 1.0;
  double biome_visibility_scale = 1.0;
  double bear_aggro_scale = 1.0;
  double bear_speed_scale = 1.0;
  double wolf_aggro_scale = 1.0;
  SeasonKind season = SeasonKind::Spring;
};

struct AnimalStepEffects {
  double player_damage = 0.0;
  Vec3 knockback{};
  double venom_gain = 0.0;
};

struct AnimalDetection {
  bool detected = false;
  double distance_m = 0.0;
  double radius_m = 0.0;
};

/** Visual, scent-cone and acoustic detection folded into one radius. */
[[nodiscard]] AnimalDetection detectHunter(const WildlifeInstance& animal,
                                           const AnimalStepContext& ctx,
                                           const WildlifeProfile& profile) noexcept {
  AnimalDetection info{};
  const Vec3 base = animalBase(animal);
  const Vec3 center = base + Vec3{0.0, animal.height_m * 0.5, 0.0};
  info.distance_m = distance(center, ctx.player_pos + Vec3{0.0, kPlayerChestHeightM, 0.0});

  const double crouch_visual = ctx.player_crouched ? kCrouchVisualScale : 1.0;
  const double crouch_scent = ctx.player_crouched ? kCrouchScentScale : 1.0;
  const double crouch_noise = ctx.player_crouched ? kCrouchNoiseScale : 1.0;
  const double noise_boost = (ctx.player_noise > 0.6) ? 1.15 : 1.0;

  const double visual = profile.vision_range_m * ctx.biome_visibility_scale *
                        ctx.ghillie_scale * crouch_visual * noise_boost;
  const double alignment = scentAlignment(ctx.player_pos, base, ctx.wind_dir);
  const double scent = profile.scent_range_m * scentDetectionScale(alignment) *
                       ctx.ghillie_scale * crouch_scent;
  const double hearing = profile.hearing_range_m * ctx.player_noise * crouch_noise;

  info.radius_m = std::max(visual, std::max(scent, hearing));
  info.detected = info.distance_m <= info.radius_m;
  return info;
}

/** Bird flight is always planned away from the threat, 38..65 m cross-country. */
void planBirdFlight(WildlifeInstance& animal, const Vec3& threat_pos, std::uint32_t salt) {
  const Vec3 dir = normalizeHorizontal(animal.position - threat_pos,
                                       yawForward(animal.yaw_rad));
  const double angle = (pseudoNoise(animal.animal_id, salt + 3u) - 0.5) * 1.4;
  const double cs = std::cos(angle);
  const double sn = std::sin(angle);
  const Vec3 rotated{dir.x * cs - dir.z * sn, 0.0, dir.x * sn + dir.z * cs};
  const double range = kBirdFlightMinRangeM +
                       (kBirdFlightMaxRangeM - kBirdFlightMinRangeM) *
                           pseudoNoise(animal.animal_id, salt + 5u);
  animal.flight_target = animal.position + rotated * range;
}

/** Puts a flushed game bird into a fresh 3D flight plan away from the threat. */
void flushBird(WildlifeInstance& animal,
               const Vec3& threat_pos,
               std::uint32_t salt,
               double flight_timer_s) {
  planBirdFlight(animal, threat_pos, salt + animal.hits_taken * 17u);
  enterState(animal, WildlifeState::Flight, flight_timer_s);
}

[[nodiscard]] double birdCruiseAltitude(const WildlifeInstance& animal) noexcept {
  return kBirdFlightMinAltitudeM +
         (kBirdFlightMaxAltitudeM - kBirdFlightMinAltitudeM) *
             pseudoNoise(animal.animal_id, 29u);
}

/** Moves along `dir_xz` but stops `stop_distance` short of the target. */
void moveToward(WildlifeInstance& animal,
                const Vec3& target,
                double speed_mps,
                double stop_distance,
                double dt) {
  const Vec3 delta = horizontal(target - animalBase(animal));
  const double dist = length(delta);
  if (dist <= std::max(stop_distance, 1e-4) || speed_mps <= 0.0) {
    animal.velocity = {};
    return;
  }
  const Vec3 dir = delta * (1.0 / dist);
  const double travel = std::min(speed_mps * dt, dist - stop_distance);
  if (travel <= 0.0) {
    animal.velocity = {};
    return;
  }
  moveAnimal(animal, dir, travel / std::max(dt, 1e-6), dt);
}

void faceToward(WildlifeInstance& animal, const Vec3& target) noexcept {
  const Vec3 delta = horizontal(target - animalBase(animal));
  if (lengthSq(delta) > 1e-8) {
    animal.yaw_rad = yawFromDirectionXZ(normalized(delta, yawForward(animal.yaw_rad)));
  }
}

/**
 * Species brain. Shared states (graze, flee, flight, flank, charges, threats,
 * ambush, stagger) stay readable while each species keeps its own tuning.
 */
void advanceAnimal(WildlifeInstance& animal,
                   const AnimalStepContext& ctx,
                   WildlifeTickOutput& out,
                   AnimalStepEffects& fx,
                   int& warning_priority) {
  const WildlifeProfile& profile = profileOf(animal.kind);
  const Vec3 base = animalBase(animal);
  const Vec3 chest = ctx.player_pos + Vec3{0.0, kPlayerChestHeightM, 0.0};
  const Vec3 away = normalizeHorizontal(base - ctx.player_pos, {0.0, 0.0, 1.0});
  const Vec3 toward = normalizeHorizontal(ctx.player_pos - base, {0.0, 0.0, -1.0});
  const AnimalDetection det = detectHunter(animal, ctx, profile);
  const bool hunter_here = ctx.player_available;

  double aggro_scale = 1.0;
  if (animal.kind == WildlifeKind::Wolf) {
    aggro_scale = ctx.wolf_aggro_scale;
  } else if (animal.kind == WildlifeKind::BrownBear) {
    aggro_scale = ctx.bear_aggro_scale;
  }
  const double sensed = det.distance_m <= det.radius_m * aggro_scale;
  // Cold-blooded spiders go torpid in winter, so their spring range shrinks.
  const double spider_leap_range =
      (ctx.season == SeasonKind::Winter) ? 7.0 : kSpiderAmbushRadiusM;

  animal.state_timer_s = std::max(0.0, animal.state_timer_s - ctx.dt);
  animal.attack_cooldown_s = std::max(0.0, animal.attack_cooldown_s - ctx.dt);

  const auto banner = [&out, &warning_priority](int priority, const char* text) {
    if (warning_priority < priority) {
      warning_priority = priority;
      out.warning_banner = text;
    }
  };

  switch (animal.state) {
    case WildlifeState::Graze:
    case WildlifeState::Patrol: {
      if (hunter_here && sensed) {
        const double dist = det.distance_m;
        switch (animal.kind) {
          case WildlifeKind::RoeDeer:
            if (dist < profile.react_range_m) {
              enterState(animal, WildlifeState::Flee, 12.0);
              animal.yaw_rad = yawFromDirectionXZ(away);
              out.log_messages.push_back("[DEER] SPOOKED! HERD BOLTING");
            } else {
              enterState(animal, WildlifeState::Alert, 2.5);
            }
            break;
          case WildlifeKind::WildRam:
            if (dist < kRamChargeRadiusM) {
              enterState(animal, WildlifeState::WindupCharge, 0.7);
              banner(2, "[! RAM CHARGE ! SIDESTEP]");
              out.log_messages.push_back("[RAM] CORNERED! HOOVES DIGGING IN");
            } else {
              enterState(animal, WildlifeState::Flee, 11.0);
              animal.yaw_rad = yawFromDirectionXZ(away);
            }
            break;
          case WildlifeKind::Capercaillie:
            flushBird(animal, ctx.player_pos,
                      static_cast<std::uint32_t>(ctx.elapsed * 8.0), 9.0);
            out.log_messages.push_back("[BIRD] FLUSHED! CAPERCAILLIE AIRBORNE");
            break;
          case WildlifeKind::FeralDog:
            // A pack dog flanks with its mates; a lone scavenger quits instead.
            if (animal.pack_id != 0u || dist < 8.0) {
              enterState(animal, WildlifeState::Flank, 5.0);
            } else {
              enterState(animal, WildlifeState::Flee, 10.0);
              animal.yaw_rad = yawFromDirectionXZ(away);
            }
            break;
          case WildlifeKind::Wolf:
            enterState(animal, WildlifeState::Flank, 6.0);
            break;
          case WildlifeKind::WildBoar:
            if (dist < 16.0) {
              // The charge line locks at the end of the windup, not on entry.
              enterState(animal, WildlifeState::WindupCharge, kBoarWindupS);
              banner(2, "[! BOAR CHARGE ! SIDESTEP]");
              out.log_messages.push_back("[BOAR] SNORT AND PAW-SCRAPE: CHARGE INCOMING");
            } else {
              enterState(animal, WildlifeState::Patrol, 6.0);
            }
            break;
          case WildlifeKind::BrownBear:
            if (dist < kBearProvokedRadiusM) {
              enterState(animal, WildlifeState::Charge, 2.6);
              animal.charge_dir = toward;
              banner(3, "[! BEAR MAUL ! BREAK CONTACT]");
              out.log_messages.push_back("[BEAR] TOO CLOSE! BEAR CHARGES");
            } else if (dist < kBearThreatRadiusM * aggro_scale &&
                       animal.calm_cooldown_s <= 0.0) {
              enterState(animal, WildlifeState::ThreatDisplay, 6.0);
              banner(2, "[! BEAR THREAT DISPLAY ! BACK OFF]");
              out.log_messages.push_back("[BEAR] REARS UP: BACK AWAY SLOWLY");
            }
            break;
          case WildlifeKind::ForestSpider:
            if (dist < spider_leap_range) {
              enterState(animal, WildlifeState::Attack, 2.2);
              banner(3, "[! SPIDER AMBUSH ! VENOM]");
              out.log_messages.push_back("[SPIDER] AMBUSH SPRING!");
            }
            break;
          default:
            break;
        }
        break;
      }

      // Calm roaming: leash to the spawn anchor and drift at species speed.
      const Vec3 offset = horizontal(base - animal.home_pos);
      const double drift = length(offset);
      double roam_speed = profile.roam_speed_mps;
      if (animal.kind == WildlifeKind::ForestSpider) {
        enterState(animal, WildlifeState::Ambush, 9999.0);
        break;
      }
      if (animal.kind == WildlifeKind::BrownBear) {
        roam_speed *= ctx.bear_speed_scale;
      }
      if (roam_speed > 0.0) {
        if (animal.state_timer_s <= 0.0) {
          const double turn = (pseudoNoise(animal.animal_id, static_cast<std::uint32_t>(
                                                        ctx.elapsed * 4.0) + 41u) -
                               0.5) * 2.2;
          animal.yaw_rad += turn;
          animal.state_timer_s = 2.0 + 2.0 * pseudoNoise(animal.animal_id,
                                                         static_cast<std::uint32_t>(
                                                             ctx.elapsed * 3.0) + 43u);
        }
        if (drift > 7.0) {
          moveToward(animal, animal.home_pos, roam_speed, 1.0, ctx.dt);
        } else {
          moveAnimal(animal, yawForward(animal.yaw_rad), roam_speed * 0.75, ctx.dt);
        }
      }
      animal.anim_phase_rad += ctx.dt * 0.6;
      break;
    }

    case WildlifeState::Alert: {
      faceToward(animal, chest);
      animal.velocity = {};
      if (animal.state_timer_s <= 0.0) {
        if (hunter_here && sensed && det.distance_m < profile.react_range_m * 0.8) {
          animal.yaw_rad = yawFromDirectionXZ(away);
          if (animal.kind == WildlifeKind::Capercaillie) {
            flushBird(animal, ctx.player_pos, 71u, 9.0);
          } else {
            enterState(animal, WildlifeState::Flee, 12.0);
          }
        } else {
          enterState(animal, WildlifeState::Graze, 4.0);
        }
      }
      break;
    }

    case WildlifeState::Flee: {
      const double speed = profile.sprint_speed_mps *
                           ((animal.kind == WildlifeKind::BrownBear) ? ctx.bear_speed_scale
                                                                     : 1.0);
      animal.yaw_rad = yawFromDirectionXZ(away);
      moveAnimal(animal, away, speed, ctx.dt);
      if (animal.state_timer_s <= 0.0) {
        enterState(animal, WildlifeState::Graze, 4.0);
      }
      break;
    }

    case WildlifeState::Flight: {
      const double cruise = birdCruiseAltitude(animal);
      const Vec3 target_delta = horizontal(animal.flight_target - animal.position);
      const double target_dist = length(target_delta);
      animal.wing_flap_phase_rad += ctx.dt * 9.0;
      animal.anim_phase_rad += ctx.dt * 9.0;

      if (target_dist > 3.0 && animal.altitude_m < cruise) {
        // Climb toward the cruise band while covering the cross-country leg.
        animal.altitude_m = std::min(cruise, animal.altitude_m + kBirdClimbRateMps * ctx.dt);
        moveAnimal(animal, target_delta, kBirdFlightSpeedMps, ctx.dt);
      } else if (target_dist > 3.0) {
        // Level cruise at the band ceiling.
        moveAnimal(animal, target_delta, kBirdFlightSpeedMps, ctx.dt);
      } else {
        animal.velocity = {};
        animal.altitude_m = std::max(0.0, animal.altitude_m - kBirdDescendRateMps * ctx.dt);
        faceToward(animal, animal.flight_target);
        if (animal.altitude_m <= 0.0) {
          animal.position = animal.flight_target;
          animal.altitude_m = 0.0;
          enterState(animal, WildlifeState::Graze, 5.0);
          out.log_messages.push_back("[BIRD] LANDED IN A NEW CLEARING");
        }
      }
      if (animal.state_timer_s <= 0.0 && animal.altitude_m <= 0.0) {
        enterState(animal, WildlifeState::Graze, 5.0);
      }
      break;
    }

    case WildlifeState::Flank: {
      const bool left_side = ((animal.animal_id & 1u) == 0u);
      const Vec3 side = cross({0.0, 1.0, 0.0}, ctx.player_forward);
      const double pincer = (animal.kind == WildlifeKind::Wolf) ? 8.5 : 6.5;
      const Vec3 slot = ctx.player_pos + side * (left_side ? -pincer : pincer) -
                        ctx.player_forward * 3.0;
      const double stand_off = (animal.kind == WildlifeKind::Wolf) ? 7.0 : 5.0;
      moveToward(animal, slot, profile.sprint_speed_mps * 0.85, stand_off * 0.25, ctx.dt);
      faceToward(animal, chest);

      if (hunter_here && det.distance_m <= profile.attack_range_m &&
          animal.attack_cooldown_s <= 0.0) {
        enterState(animal, WildlifeState::Attack, 0.9);
        animal.attack_cooldown_s = profile.attack_cooldown_s;
      }
      if (animal.state_timer_s <= 0.0) {
        animal.state_timer_s = 4.0;
      }
      break;
    }

    case WildlifeState::WindupCharge: {
      animal.velocity = {};
      // The animal paws and faces the hunter, then commits to that line.
      faceToward(animal, chest);
      animal.anim_phase_rad += ctx.dt * 5.0;
      if (animal.state_timer_s <= 0.0) {
        animal.charge_dir = yawForward(animal.yaw_rad);
        enterState(animal, WildlifeState::Charge, 2.6);
        if (animal.kind == WildlifeKind::WildBoar) {
          banner(3, "[! BOAR CHARGE ! SIDESTEP]");
        }
      }
      break;
    }

    case WildlifeState::Charge: {
      const double speed = ((animal.kind == WildlifeKind::WildBoar) ? 11.2
                                                                    : profile.sprint_speed_mps) *
                           ((animal.kind == WildlifeKind::BrownBear) ? ctx.bear_speed_scale
                                                                     : 1.0);
      const Vec3 start = base;
      animal.yaw_rad = yawFromDirectionXZ(animal.charge_dir);
      moveAnimal(animal, animal.charge_dir, speed, ctx.dt);
      const Vec3 end = animalBase(animal);
      animal.anim_phase_rad += ctx.dt * 8.0;

      const double hit_radius = animal.radius_m + 0.55;
      if (hunter_here &&
          distancePointSegmentXZSq(ctx.player_pos, start, end) <= hit_radius * hit_radius) {
        if (animal.attack_cooldown_s <= 0.0) {
          fx.player_damage += profile.attack_damage;
          fx.knockback += animal.charge_dir *
                          ((animal.kind == WildlifeKind::BrownBear) ? 6.2 : 4.4);
          animal.attack_cooldown_s = profile.attack_cooldown_s;
          if (animal.kind == WildlifeKind::BrownBear) {
            banner(3, "[! BEAR MAUL ! BREAK CONTACT]");
          } else if (animal.kind == WildlifeKind::WildBoar) {
            banner(3, "[! BOAR IMPACT ! TUSKS]");
          }
          out.log_messages.push_back(std::string("[CHARGE] ") +
                                     wildlifeKindName(animal.kind) + " IMPACT");
        }
        enterState(animal, WildlifeState::Attack, 1.2);
        break;
      }

      // Overshoot: the locked line carried the animal past a sidestepping player.
      const double along = dot(horizontal(end - ctx.player_pos), animal.charge_dir);
      const double lateral = std::abs(dot(horizontal(end - ctx.player_pos),
                                          cross({0.0, 1.0, 0.0}, animal.charge_dir)));
      if (along > 0.25 && lateral > kChargeOvershootLateralM) {
        enterState(animal, WildlifeState::Staggered, kBoarStaggerS);
        out.log_messages.push_back(std::string("[STAGGER] ") +
                                   wildlifeKindName(animal.kind) + " OVERSHOT");
        break;
      }
      if (animal.state_timer_s <= 0.0) {
        enterState(animal, WildlifeState::Patrol, 3.0);
      }
      break;
    }

    case WildlifeState::ThreatDisplay: {
      animal.velocity = {};
      faceToward(animal, chest);
      animal.rear_up_ratio = std::min(1.0, animal.rear_up_ratio + ctx.dt * 1.8);
      animal.anim_phase_rad += ctx.dt * 1.4;
      if (!hunter_here) {
        enterState(animal, WildlifeState::Patrol, 4.0);
        break;
      }
      if (det.distance_m > kBearCalmRadiusM) {
        enterState(animal, WildlifeState::Patrol, 5.0);
        // A calmed bear will not re-threaten until the hunter has been gone a while.
        animal.calm_cooldown_s = 9.0;
        out.log_messages.push_back("[BEAR] CALMS DOWN AND RESUMES PATROL");
        break;
      }
      if (det.distance_m < kBearProvokedRadiusM) {
        enterState(animal, WildlifeState::Charge, 2.4);
        animal.charge_dir = toward;
        banner(3, "[! BEAR MAUL ! BREAK CONTACT]");
        break;
      }
      if (animal.state_timer_s <= 0.0) {
        enterState(animal, WildlifeState::Charge, 2.4);
        animal.charge_dir = toward;
        banner(3, "[! BEAR MAUL ! BREAK CONTACT]");
      }
      break;
    }

    case WildlifeState::Ambush: {
      animal.velocity = {};
      animal.anim_phase_rad += ctx.dt * 0.5;
      if (hunter_here && det.distance_m < spider_leap_range) {
        enterState(animal, WildlifeState::Attack, 2.2);
        banner(3, "[! SPIDER AMBUSH ! VENOM]");
        out.log_messages.push_back("[SPIDER] AMBUSH SPRING!");
      }
      break;
    }

    case WildlifeState::Attack: {
      if (!hunter_here) {
        enterState(animal, WildlifeState::Patrol, 3.0);
        break;
      }
      faceToward(animal, chest);
      const double stand_off = (animal.kind == WildlifeKind::ForestSpider)
                                   ? kSpiderLeapRadiusM * 0.5
                                   : profile.attack_range_m * 0.5;
      moveToward(animal, ctx.player_pos, profile.sprint_speed_mps, stand_off, ctx.dt);
      const double reach = profile.attack_range_m +
                           ((animal.kind == WildlifeKind::ForestSpider) ? kSpiderLeapRadiusM
                                                                        : 0.35);
      if (det.distance_m <= reach && animal.attack_cooldown_s <= 0.0) {
        animal.attack_cooldown_s = profile.attack_cooldown_s;
        if (animal.kind == WildlifeKind::ForestSpider) {
          fx.venom_gain = kSpiderVenomGain;
          fx.player_damage += 5.0;
        } else if (profile.attack_damage > 0.0) {
          fx.player_damage += profile.attack_damage * 0.6;
          fx.knockback += toward * 1.8;
        }
        out.log_messages.push_back(std::string("[ATTACK] ") +
                                   wildlifeKindName(animal.kind) + " STRIKES");
      }
      if (animal.state_timer_s <= 0.0) {
        if (animal.kind == WildlifeKind::ForestSpider) {
          enterState(animal, WildlifeState::Ambush, 9999.0);
        } else if (animal.kind == WildlifeKind::WildBoar) {
          // A boar backs off and roots before winding up another charge.
          enterState(animal, WildlifeState::Patrol, 3.0);
        } else {
          enterState(animal, WildlifeState::Flank, 4.0);
        }
      }
      break;
    }

    case WildlifeState::Staggered: {
      animal.velocity = {};
      animal.anim_phase_rad += ctx.dt * 3.0;
      if (animal.state_timer_s <= 0.0) {
        enterState(animal, WildlifeState::Patrol, 3.0);
      }
      break;
    }

    case WildlifeState::Dead:
    default:
      animal.velocity = {};
      break;
  }

  if (animal.state != WildlifeState::ThreatDisplay) {
    animal.rear_up_ratio = std::max(0.0, animal.rear_up_ratio - ctx.dt * 1.6);
  }
}
}  // namespace

// ---------------------------------------------------------------------------
// Species metadata
// ---------------------------------------------------------------------------

const char* wildlifeKindName(WildlifeKind kind) noexcept {
  return kWildlifeNames[kindValid(kind) ? kindIndex(kind) : 0u];
}

const char* wildlifeRoleTag(WildlifeKind kind) noexcept {
  return kWildlifeRoleTags[kindValid(kind) ? kindIndex(kind) : 0u];
}

bool wildlifeIsPredator(WildlifeKind kind) noexcept {
  return kind == WildlifeKind::FeralDog || kind == WildlifeKind::Wolf ||
         kind == WildlifeKind::BrownBear || kind == WildlifeKind::ForestSpider;
}

bool wildlifeIsPrey(WildlifeKind kind) noexcept {
  return kind == WildlifeKind::RoeDeer || kind == WildlifeKind::WildRam ||
         kind == WildlifeKind::Capercaillie || kind == WildlifeKind::WildBoar;
}

const char* wildlifeHabitatHint(WildlifeKind kind) noexcept {
  return kWildlifeHabitats[kindValid(kind) ? kindIndex(kind) : 0u];
}

const char* wildlifeTrophyName(WildlifeKind kind) noexcept {
  return kWildlifeTrophies[kindValid(kind) ? kindIndex(kind) : 0u];
}

std::uint32_t wildlifeBaseTrophyCredits(WildlifeKind kind) noexcept {
  return kWildlifeBaseCredits[kindValid(kind) ? kindIndex(kind) : 0u];
}

double wildlifeCarcassWeightKg(WildlifeKind kind) noexcept {
  return kWildlifeCarcassWeightKg[kindValid(kind) ? kindIndex(kind) : 0u];
}

double wildlifeTrophyWeightKg(WildlifeKind kind) noexcept {
  return kWildlifeTrophyWeightKg[kindValid(kind) ? kindIndex(kind) : 0u];
}

const char* trophyQualityName(TrophyQuality quality) noexcept {
  switch (quality) {
    case TrophyQuality::Damaged:
      return "DAMAGED";
    case TrophyQuality::Good:
      return "GOOD";
    case TrophyQuality::Pristine:
      return "PRISTINE";
    default:
      break;
  }
  return "GOOD";
}

double trophyQualityMultiplier(TrophyQuality quality) noexcept {
  switch (quality) {
    case TrophyQuality::Damaged:
      return 0.55;
    case TrophyQuality::Good:
      return 1.0;
    case TrophyQuality::Pristine:
      return 1.5;
    default:
      break;
  }
  return 1.0;
}

double HuntingBag::encumbranceSpeedScale() const noexcept {
  if (total_weight_kg <= 8.0) {
    return 1.0;
  }
  if (total_weight_kg >= 30.0) {
    return 0.80;
  }
  const double t = (total_weight_kg - 8.0) / 22.0;
  return 1.0 - 0.20 * t;
}

// ---------------------------------------------------------------------------
// System lifecycle and configuration
// ---------------------------------------------------------------------------

WildlifeAndHuntingSystem::WildlifeAndHuntingSystem() { initCodexDefaults(); }

void WildlifeAndHuntingSystem::clear() {
  animals_.clear();
  tracks_.clear();
  bag_ = HuntingBag{};
  safe_zone_enabled_ = false;
  safe_zone_center_ = {};
  safe_zone_radius_m_ = 12.0;
  rift_enabled_ = false;
  rift_center_ = {};
  rift_radius_m_ = 24.0;
  rift_min_surface_y_ = -4.0;
  wind_yaw_rad_ = -2.356194490192345;
  wind_speed_mps_ = 3.2;
  ghillie_s_ = 0.0;
  venom_intensity_ = 0.0;
  venom_resistance_s_ = 0.0;
  howl_timer_s_ = 12.0;
  elapsed_s_ = 0.0;
  next_animal_id_ = 1;
  next_pack_id_ = 1;
  next_track_id_ = 1;
  initCodexDefaults();
}

void WildlifeAndHuntingSystem::initCodexDefaults() {
  for (std::size_t i = 0; i < kWildlifeKindCount; ++i) {
    const WildlifeKind kind = static_cast<WildlifeKind>(i);
    WildlifeCodexEntry& entry = codex_[i];
    entry = WildlifeCodexEntry{};
    entry.kind = kind;
    entry.name = wildlifeKindName(kind);
    entry.role_tag = wildlifeRoleTag(kind);
    entry.habitat_hint = wildlifeHabitatHint(kind);
    entry.behavior_summary = kWildlifeBehaviorSummaries[i];
    entry.hunting_hint = kWildlifeHuntingHints[i];
    entry.trophy_name = wildlifeTrophyName(kind);
    entry.base_credits = wildlifeBaseTrophyCredits(kind);
    entry.best_quality = TrophyQuality::Damaged;
  }
}

void WildlifeAndHuntingSystem::setSafeZoneGuard(const Vec3& center, double radius_m) noexcept {
  safe_zone_enabled_ = true;
  safe_zone_center_ = center;
  safe_zone_radius_m_ = std::max(0.0, radius_m);
}

void WildlifeAndHuntingSystem::setRiftExclusion(const Vec3& center,
                                                double radius_m,
                                                double min_surface_y) noexcept {
  rift_enabled_ = true;
  rift_center_ = center;
  rift_radius_m_ = std::max(0.0, radius_m);
  rift_min_surface_y_ = min_surface_y;
}

bool WildlifeAndHuntingSystem::isInsideSafeZone(const Vec3& p, double margin_m) const noexcept {
  if (!safe_zone_enabled_) {
    return false;
  }
  return horizontalDistance(p, safe_zone_center_) <= safe_zone_radius_m_ + margin_m;
}

bool WildlifeAndHuntingSystem::isInsideRift(const Vec3& p) const noexcept {
  if (!rift_enabled_) {
    return false;
  }
  if (p.y <= rift_min_surface_y_) {
    return false;
  }
  return horizontalDistance(p, rift_center_) <= rift_radius_m_;
}

Vec3 WildlifeAndHuntingSystem::clampToZones(const Vec3& p) const noexcept {
  Vec3 out = p;
  if (isInsideRift(out)) {
    out = clampOutsideZone(out, rift_center_, rift_radius_m_, kRiftAnimalMarginM);
  }
  if (safe_zone_enabled_) {
    out = clampOutsideZone(out, safe_zone_center_, safe_zone_radius_m_, kSafeZoneAnimalMarginM);
  }
  if (out.y < 0.0) {
    out.y = 0.0;
  }
  return out;
}

void WildlifeAndHuntingSystem::setWind(double yaw_rad, double speed_mps) noexcept {
  wind_yaw_rad_ = yaw_rad;
  wind_speed_mps_ = std::max(0.0, speed_mps);
}

Vec3 WildlifeAndHuntingSystem::windDirXZ() const noexcept {
  return normalizeHorizontal(yawForward(wind_yaw_rad_), {1.0, 0.0, 0.0});
}

double WildlifeAndHuntingSystem::windSpeedMps() const noexcept { return wind_speed_mps_; }

std::string WildlifeAndHuntingSystem::windCompassLabel() const {
  static constexpr const char* kCompass[8] = {
      "N", "NE", "E", "SE", "S", "SW", "W", "NW",
  };
  const Vec3 dir = windDirXZ();
  double bearing = std::atan2(dir.x, -dir.z);
  if (bearing < 0.0) {
    bearing += 2.0 * kPi;
  }
  const double sector = bearing / (2.0 * kPi) * 8.0;
  const long index = std::lround(sector);
  const long wrapped = ((index % 8) + 8) % 8;
  return std::string(kCompass[wrapped]);
}

bool WildlifeAndHuntingSystem::isPlayerDownwindOf(const Vec3& player_pos,
                                                  const Vec3& animal_pos) const noexcept {
  const double alignment = scentAlignment(player_pos, animal_pos, windDirXZ());
  return alignment > 0.1;
}

// ---------------------------------------------------------------------------
// Spawning and population
// ---------------------------------------------------------------------------

std::uint32_t WildlifeAndHuntingSystem::spawnAnimal(WildlifeKind kind,
                                                    const Vec3& pos,
                                                    std::uint32_t pack_id,
                                                    bool is_alpha) {
  const WildlifeProfile& profile = profileOf(kind);
  WildlifeInstance animal{};
  animal.animal_id = next_animal_id_++;
  animal.kind = kindValid(kind) ? kind : WildlifeKind::RoeDeer;
  animal.pack_id = pack_id;
  animal.is_pack_alpha = is_alpha;
  animal.position = clampToZones(pos);
  animal.home_pos = animal.position;
  animal.radius_m = profile.radius_m;
  animal.height_m = profile.height_m;
  animal.health = profile.max_health;
  animal.max_health = profile.max_health;
  animal.weakpoint_offset = profile.weakpoint_offset;
  animal.weakpoint_radius_m = profile.weakpoint_radius_m;
  animal.thermal_signature = profile.thermal_signature;
  animal.yaw_rad = pseudoNoise(animal.animal_id, 7u) * 2.0 * kPi - kPi;
  animal.anim_phase_rad = pseudoNoise(animal.animal_id, 11u) * 2.0 * kPi;
  animal.wing_flap_phase_rad = pseudoNoise(animal.animal_id, 13u) * 2.0 * kPi;
  animal.track_drop_timer_s = trackIntervalForSeason(SeasonKind::Spring) *
                              (0.4 + 0.6 * pseudoNoise(animal.animal_id, 17u));
  // The first strike is always ready; later ones respect the profile cooldown.
  animal.attack_cooldown_s = 0.0;

  switch (animal.kind) {
    case WildlifeKind::ForestSpider:
      animal.state = WildlifeState::Ambush;
      animal.state_timer_s = 9999.0;
      break;
    case WildlifeKind::FeralDog:
    case WildlifeKind::Wolf:
    case WildlifeKind::BrownBear:
      animal.state = WildlifeState::Patrol;
      animal.state_timer_s = 6.0;
      break;
    case WildlifeKind::RoeDeer:
    case WildlifeKind::WildRam:
    case WildlifeKind::Capercaillie:
    case WildlifeKind::WildBoar:
      animal.state = WildlifeState::Graze;
      animal.state_timer_s = 4.0;
      break;
    default:
      break;
  }

  animals_.push_back(animal);
  return animal.animal_id;
}

std::uint32_t WildlifeAndHuntingSystem::spawnPack(WildlifeKind kind,
                                                  const Vec3& center,
                                                  std::size_t count) {
  const std::uint32_t pack_id = next_pack_id_++;
  const std::size_t total = std::max<std::size_t>(1u, count);
  for (std::size_t i = 0; i < total; ++i) {
    const double angle = (2.0 * kPi * static_cast<double>(i)) /
                             static_cast<double>(total) +
                         0.35;
    const double radius = 1.6 + 0.9 * static_cast<double>(i);
    const Vec3 offset{std::cos(angle) * radius, 0.0, std::sin(angle) * radius};
    const bool alpha = (i == 0u) && (isSocialPackKind(kind) || isHerdKind(kind));
    spawnAnimal(kind, center + offset, pack_id, alpha);
  }
  return pack_id;
}

void WildlifeAndHuntingSystem::initForBiomeWorld(const BiomeWorldSystem& biomes) {
  clear();

  setSafeZoneGuard(biomes.villageSpawnPos(), 24.0);
  setRiftExclusion(Vec3{0.0, biomes.riftFloorCenter().y, 0.0}, 26.0, -4.0);

  // Habitat placement validates every anchor against the Step-17 biome sampler
  // and pushes it clear of the hub dome and the open Rift footprint.
  const auto place = [this, &biomes](WildlifeKind kind,
                                     Vec3 pos,
                                     std::uint32_t pack_id,
                                     bool alpha) -> std::uint32_t {
    for (int attempt = 0; attempt < 6; ++attempt) {
      const BiomeSample sample = biomes.sampleAt(pos);
      if (!sample.in_village_safe_zone && !sample.in_rift_chasm) {
        break;
      }
      pos.z -= 16.0;
    }
    return spawnAnimal(kind, pos, pack_id, alpha);
  };

  // Village outskirts: a 3-dog scavenger pack with an alpha.
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::FeralDog, Vec3{27.0, 0.0, 76.0}, pack, true);
    place(WildlifeKind::FeralDog, Vec3{31.0, 0.0, 72.0}, pack, false);
    place(WildlifeKind::FeralDog, Vec3{24.0, 0.0, 70.0}, pack, false);
  }

  // Sunlit Meadows: a 4-head roe deer herd.
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::RoeDeer, Vec3{4.0, 0.0, 54.0}, pack, true);
    place(WildlifeKind::RoeDeer, Vec3{7.5, 0.0, 49.0}, pack, false);
    place(WildlifeKind::RoeDeer, Vec3{-3.0, 0.0, 47.0}, pack, false);
    place(WildlifeKind::RoeDeer, Vec3{1.5, 0.0, 60.0}, pack, false);
  }

  // West Pine Forest: a 3-bird capercaillie covey.
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::Capercaillie, Vec3{-44.0, 0.0, 60.0}, pack, true);
    place(WildlifeKind::Capercaillie, Vec3{-47.0, 0.0, 55.0}, pack, false);
    place(WildlifeKind::Capercaillie, Vec3{-41.0, 0.0, 52.0}, pack, false);
  }

  // Deep Woods: a 3-wolf timber pack that also patrols the pine edge.
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::Wolf, Vec3{34.0, 0.0, -34.0}, pack, true);
    place(WildlifeKind::Wolf, Vec3{39.0, 0.0, -39.0}, pack, false);
    place(WildlifeKind::Wolf, Vec3{30.0, 0.0, -42.0}, pack, false);
  }

  // Deep Woods undergrowth: a boar pair (sow and boar).
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::WildBoar, Vec3{54.0, 0.0, -50.0}, pack, true);
    place(WildlifeKind::WildBoar, Vec3{59.0, 0.0, -45.0}, pack, false);
  }

  // Deep Woods apex: one solitary brown bear well away from the boar wallow.
  place(WildlifeKind::BrownBear, Vec3{58.0, 0.0, -64.0}, 0u, false);

  // Lowland fen / acid border: a trio of cold-blooded ambush spiders.
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::ForestSpider, Vec3{47.0, 0.0, 66.0}, pack, true);
    place(WildlifeKind::ForestSpider, Vec3{51.0, 0.0, 61.0}, pack, false);
    place(WildlifeKind::ForestSpider, Vec3{44.0, 0.0, 58.0}, pack, false);
  }

  // Basalt Quarry northern mountain slopes: a ram pair.
  {
    const std::uint32_t pack = next_pack_id_++;
    place(WildlifeKind::WildRam, Vec3{-2.0, 0.0, -96.0}, pack, true);
    place(WildlifeKind::WildRam, Vec3{5.0, 0.0, -92.0}, pack, false);
  }
}

void WildlifeAndHuntingSystem::initForCompactArena(const Vec3& spawn_pos) {
  clear();
  setSafeZoneGuard(spawn_pos, 7.0);

  spawnAnimal(WildlifeKind::RoeDeer, spawn_pos + Vec3{11.0, 0.0, -13.0}, 0u, false);
  spawnAnimal(WildlifeKind::Capercaillie, spawn_pos + Vec3{6.0, 0.0, 9.0}, 0u, false);
  spawnPack(WildlifeKind::FeralDog, spawn_pos + Vec3{-10.0, 0.0, -15.0}, 3u);
}

// ---------------------------------------------------------------------------
// Acoustics, ballistics and blasts
// ---------------------------------------------------------------------------

void WildlifeAndHuntingSystem::notifyGunshot(const Vec3& origin, bool suppressed, bool subsonic) {
  double radius = kGunshotSpookRadiusM;
  if (suppressed) {
    radius *= kSuppressedSpookScale;
  }
  if (subsonic) {
    radius *= kSubsonicSpookScale;
  }

  for (WildlifeInstance& animal : animals_) {
    if (!animal.alive || animal.state == WildlifeState::Dead) {
      continue;
    }
    const double dist = horizontalDistance(animal.position, origin);
    if (dist > radius) {
      continue;
    }
    if (animal.state == WildlifeState::Flight || animal.state == WildlifeState::Charge) {
      continue;
    }
    applyWoundReaction(animal, origin);
  }
}

void WildlifeAndHuntingSystem::applyWoundReaction(WildlifeInstance& animal,
                                                  const Vec3& threat_pos) {
  const Vec3 away = normalizeHorizontal(animal.position - threat_pos, {0.0, 0.0, 1.0});
  switch (animal.kind) {
    case WildlifeKind::RoeDeer:
      animal.yaw_rad = yawFromDirectionXZ(away);
      enterState(animal, WildlifeState::Flee, 12.0);
      break;
    case WildlifeKind::Capercaillie:
      animal.yaw_rad = yawFromDirectionXZ(away);
      flushBird(animal, threat_pos, static_cast<std::uint32_t>(elapsed_s_ * 8.0), 9.0);
      break;
    case WildlifeKind::WildRam:
      enterState(animal, WildlifeState::Flee, 10.0);
      break;
    case WildlifeKind::FeralDog:
    case WildlifeKind::Wolf:
      if (animal.state == WildlifeState::Flee) {
        break;
      }
      enterState(animal, WildlifeState::Flank, 4.0);
      break;
    case WildlifeKind::WildBoar:
      if (animal.state != WildlifeState::Charge) {
        enterState(animal, WildlifeState::WindupCharge, kBoarWindupS);
      }
      break;
    case WildlifeKind::BrownBear:
      // Any shot at a bear counts as a provocation: it commits to a maul.
      enterState(animal, WildlifeState::Charge, 2.4);
      animal.charge_dir =
          normalizeHorizontal(threat_pos - animal.position, yawForward(animal.yaw_rad));
      break;
    case WildlifeKind::ForestSpider:
      if (animal.state == WildlifeState::Ambush) {
        enterState(animal, WildlifeState::Attack, 3.0);
      }
      break;
    default:
      break;
  }
}

WildlifeShotResult WildlifeAndHuntingSystem::applyBulletRay(const Vec3& ray_origin,
                                                            const Vec3& ray_dir,
                                                            double max_t,
                                                            double base_damage,
                                                            AmmoType ammo_type) {
  WildlifeShotResult result{};
  if (!(max_t > 0.0) || !(base_damage > 0.0)) {
    return result;
  }
  const Vec3 dir = normalized(ray_dir);

  std::size_t best_index = animals_.size();
  double best_t = max_t + 1.0;
  bool best_vital = false;
  for (std::size_t i = 0; i < animals_.size(); ++i) {
    const WildlifeInstance& animal = animals_[i];
    if (!animal.alive) {
      continue;
    }
    const Vec3 base = animalBase(animal);
    double t_body = 0.0;
    const bool body_hit = intersectRayVerticalCylinder(ray_origin, dir, base, animal.radius_m,
                                                       animal.height_m, max_t, t_body);
    double t_weak = 0.0;
    const bool weak_hit = intersectRaySphere(ray_origin, dir, base + animal.weakpoint_offset,
                                             animal.weakpoint_radius_m, max_t, t_weak);
    if (!body_hit && !weak_hit) {
      continue;
    }
    // A ray that reaches the vital sphere is always credited as a critical hit.
    const double t = weak_hit ? t_weak : t_body;
    if (t < best_t) {
      best_t = t;
      best_index = i;
      best_vital = weak_hit;
    }
  }

  if (best_index >= animals_.size()) {
    return result;
  }

  WildlifeInstance& animal = animals_[best_index];
  const bool vital = best_vital;

  double damage = base_damage * ammoFleshScale(ammo_type);
  if (vital) {
    damage *= kWeakpointDamageMultiplier;
  }

  animal.hits_taken += 1u;
  animal.hit_flash_s = kHitFlashS;
  animal.health -= static_cast<float>(damage);
  if (vital) {
    animal.clean_vital_kill = (animal.hits_taken == 1u);
  }

  result.hit = true;
  result.animal_id = animal.animal_id;
  result.kind = animal.kind;
  result.vital_hit = vital;
  result.hit_point = ray_origin + dir * best_t;
  result.damage_applied = damage;

  const bool midair = (animal.kind == WildlifeKind::Capercaillie) &&
                      (animal.state == WildlifeState::Flight || animal.altitude_m > 0.5);
  result.midair_kill = false;

  if (animal.health <= 0.0f) {
    animal.health = 0.0f;
    result.midair_kill = midair;
    onAnimalKilled(animal, &result, false, vital);
    result.killed = true;
    result.quality_if_killed = gradeCarcass(animal);
    return result;
  }

  // Non-lethal wound: bleed out over time and flush nearby herd mates.
  animal.bleeding_s = std::max(animal.bleeding_s, kBleedDurationS);
  applyWoundReaction(animal, ray_origin);
  result.quality_if_killed = TrophyQuality::Good;
  result.feedback_message = vital ? "VITAL HIT! TRACK THE BLOOD TRAIL"
                                  : std::string(wildlifeKindName(animal.kind)) + " WOUNDED";

  if (isHerdKind(animal.kind)) {
    for (WildlifeInstance& other : animals_) {
      if (!other.alive || other.animal_id == animal.animal_id) {
        continue;
      }
      if (other.kind != animal.kind) {
        continue;
      }
      if (horizontalDistance(other.position, animal.position) <= kHerdPanicRadiusM) {
        applyWoundReaction(other, ray_origin);
      }
    }
  }
  return result;
}

std::uint32_t WildlifeAndHuntingSystem::applyExplosion(const Vec3& center,
                                                       double radius_m,
                                                       double max_damage) {
  if (!(radius_m > 0.0) || !(max_damage > 0.0)) {
    return 0u;
  }
  std::uint32_t kills = 0;
  for (WildlifeInstance& animal : animals_) {
    if (!animal.alive) {
      continue;
    }
    const double dist = distance(animalCenter(animal), center);
    if (dist > radius_m) {
      continue;
    }
    const double falloff = std::clamp(1.0 - dist / radius_m, 0.0, 1.0);
    if (falloff <= 0.0) {
      continue;
    }
    animal.hits_taken += 1u;
    animal.hit_flash_s = kHitFlashS;
    animal.health -= static_cast<float>(max_damage * falloff);
    animal.clean_vital_kill = false;
    if (animal.health <= 0.0f) {
      animal.health = 0.0f;
      onAnimalKilled(animal, nullptr, true, false);
      ++kills;
      continue;
    }
    animal.bleeding_s = std::max(animal.bleeding_s, kBleedDurationS);
    applyWoundReaction(animal, center);
  }
  return kills;
}

void WildlifeAndHuntingSystem::onAnimalKilled(WildlifeInstance& animal,
                                              WildlifeShotResult* out_hit,
                                              bool explosive,
                                              bool vital) {
  if (!animal.alive) {
    return;
  }
  animal.alive = false;
  animal.state = WildlifeState::Dead;
  animal.velocity = {};
  animal.altitude_m = 0.0;
  animal.rear_up_ratio = 0.0;
  animal.wing_flap_phase_rad = 0.0;
  animal.carcass_harvestable = true;
  animal.carcass_age_s = 0.0;
  animal.killed_by_explosive = explosive;
  animal.clean_vital_kill = vital && animal.hits_taken == 1u && !explosive;
  animal.bleeding_s = 0.0;

  const std::size_t idx = kindValid(animal.kind) ? kindIndex(animal.kind) : 0u;
  WildlifeCodexEntry& entry = codex_[idx];
  entry.kills += 1u;
  entry.discovered = true;

  const TrophyQuality quality = gradeCarcass(animal);
  const std::uint32_t xp = static_cast<std::uint32_t>(
      std::max(1.0, static_cast<double>(profileOf(animal.kind).base_xp) *
                        trophyQualityMultiplier(quality)));

  if (out_hit != nullptr) {
    out_hit->quality_if_killed = quality;
    out_hit->xp_awarded += xp;
    std::string msg = std::string(wildlifeKindName(animal.kind)) + " DOWN! " +
                      trophyQualityName(quality);
    if (animal.clean_vital_kill) {
      msg += " (CLEAN VITAL)";
    }
    out_hit->feedback_message = msg;
  }

  // Pack morale break: the alpha dying scatters its surviving pack mates.
  if (animal.kind == WildlifeKind::FeralDog && animal.is_pack_alpha) {
    for (WildlifeInstance& other : animals_) {
      if (!other.alive || other.kind != WildlifeKind::FeralDog ||
          other.pack_id != animal.pack_id) {
        continue;
      }
      enterState(other, WildlifeState::Flee, kDogMoraleFleeS);
      other.aggro_target_animal_id = 0;
    }
  }
  // Herd panic on a death inside the group radius.
  if (isHerdKind(animal.kind) || animal.kind == WildlifeKind::WildRam) {
    for (WildlifeInstance& other : animals_) {
      if (!other.alive || other.animal_id == animal.animal_id) {
        continue;
      }
      if (other.kind != animal.kind) {
        continue;
      }
      if (horizontalDistance(other.position, animal.position) <= kHerdPanicRadiusM) {
        if (animal.kind == WildlifeKind::Capercaillie) {
          enterState(other, WildlifeState::Flight, 6.0);
        } else if (other.state == WildlifeState::Graze ||
                   other.state == WildlifeState::Patrol ||
                   other.state == WildlifeState::Alert) {
          enterState(other, WildlifeState::Flee, 12.0);
        }
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Optics, tracking, harvest and trade
// ---------------------------------------------------------------------------

std::uint32_t WildlifeAndHuntingSystem::spotWildlifeWithOptics(const Vec3& eye_pos,
                                                               const Vec3& look_dir,
                                                               double max_range_m,
                                                               double half_angle_rad,
                                                               std::string* out_label) {
  if (!(max_range_m > 0.0) || !(half_angle_rad > 0.0)) {
    return 0u;
  }
  const Vec3 dir = normalized(look_dir);
  const double cos_limit = std::cos(std::clamp(half_angle_rad, 0.0, kPi));
  std::uint32_t spotted = 0u;
  double nearest = std::numeric_limits<double>::infinity();
  std::string nearest_name;

  for (WildlifeInstance& animal : animals_) {
    const Vec3 center = animalCenter(animal);
    const Vec3 delta = center - eye_pos;
    const double dist = length(delta);
    if (dist > max_range_m || dist < 1e-3) {
      continue;
    }
    const double cos_angle = dot(dir, delta * (1.0 / dist));
    if (cos_angle < cos_limit) {
      continue;
    }
    ++spotted;
    animal.spotted_s = std::max(animal.spotted_s, 20.0);
    const std::size_t idx = kindValid(animal.kind) ? kindIndex(animal.kind) : 0u;
    codex_[idx].spotted = true;
    codex_[idx].discovered = true;
    if (dist < nearest) {
      nearest = dist;
      nearest_name = wildlifeKindName(animal.kind);
    }
  }

  if (out_label != nullptr) {
    if (spotted == 0u) {
      out_label->clear();
    } else {
      *out_label = nearest_name + " TAGGED (" + std::to_string(static_cast<int>(nearest)) +
                   " M) x" + std::to_string(spotted);
    }
  }
  return spotted;
}

WildlifeFieldDressResult WildlifeAndHuntingSystem::fieldDressNearestCarcass(
    const Vec3& player_pos, double interact_radius_m) {
  WildlifeFieldDressResult result{};
  const double radius = (interact_radius_m > 0.0) ? interact_radius_m : kFieldDressRadiusM;

  WildlifeInstance* best = nullptr;
  double best_dist = std::numeric_limits<double>::infinity();
  for (WildlifeInstance& animal : animals_) {
    if (animal.alive || !animal.carcass_harvestable) {
      continue;
    }
    const double dist = horizontalDistance(animal.position, player_pos);
    if (dist > radius || dist >= best_dist) {
      continue;
    }
    best = &animal;
    best_dist = dist;
  }

  if (best == nullptr) {
    result.feedback_message = "NO CARCASS IN REACH";
    return result;
  }

  const WildlifeProfile& profile = profileOf(best->kind);
  const TrophyQuality quality = gradeCarcass(*best);
  const double quality_mult = trophyQualityMultiplier(quality);
  const std::size_t idx = kindValid(best->kind) ? kindIndex(best->kind) : 0u;

  HuntingHarvestItem item{};
  item.kind = best->kind;
  item.quality = quality;
  item.trophy_name = wildlifeTrophyName(best->kind);
  item.meat_units = (profile.meat_units == 0u)
                        ? 0u
                        : static_cast<std::uint32_t>(
                              std::max(1.0, static_cast<double>(profile.meat_units) *
                                                quality_mult));
  item.hide_units = (profile.hide_units == 0u)
                        ? 0u
                        : static_cast<std::uint32_t>(
                              std::max(1.0, static_cast<double>(profile.hide_units) *
                                                quality_mult));
  item.trophy_value_credits = static_cast<std::uint32_t>(
      static_cast<double>(wildlifeBaseTrophyCredits(best->kind)) * quality_mult);
  item.weight_kg = static_cast<double>(item.meat_units) * 1.4 +
                   static_cast<double>(item.hide_units) * 0.8 +
                   wildlifeTrophyWeightKg(best->kind);

  bag_.items.push_back(item);
  bag_.total_meat += item.meat_units;
  bag_.total_hides += item.hide_units;
  bag_.total_venom_glands += profile.venom_glands;
  bag_.total_weight_kg += item.weight_kg;
  bag_.total_value_credits += item.trophy_value_credits +
                              item.meat_units * 8u + item.hide_units * 12u +
                              profile.venom_glands * 45u;

  best->carcass_harvestable = false;

  WildlifeCodexEntry& entry = codex_[idx];
  entry.harvests += 1u;
  entry.discovered = true;
  if (quality == TrophyQuality::Pristine) {
    entry.pristine_harvests += 1u;
  }
  if (qualityIndex(quality) > qualityIndex(entry.best_quality)) {
    entry.best_quality = quality;
  }

  result.success = true;
  result.animal_id = best->animal_id;
  result.kind = best->kind;
  result.quality = quality;
  result.credits_value = item.trophy_value_credits;
  result.weight_kg = item.weight_kg;
  result.meat_gained = item.meat_units;
  result.hide_gained = item.hide_units;
  result.venom_glands_gained = profile.venom_glands;
  result.feedback_message = std::string("FIELD-DRESSED ") + wildlifeKindName(best->kind) +
                            " (" + trophyQualityName(quality) + ") +" +
                            std::to_string(item.meat_units) + " MEAT";
  return result;
}

std::uint32_t WildlifeAndHuntingSystem::sellHuntingHaulAtVillage(std::uint32_t& player_credits,
                                                                 std::uint32_t* out_xp,
                                                                 std::string* out_log) {
  const std::uint32_t credits = bag_.total_value_credits;
  const double weight = bag_.total_weight_kg;
  const std::uint32_t items = static_cast<std::uint32_t>(bag_.items.size());
  const std::uint32_t xp = credits / 5u;

  player_credits += credits;
  if (out_xp != nullptr) {
    *out_xp = xp;
  }
  if (out_log != nullptr) {
    if (credits == 0u) {
      *out_log = "[BUTCHER] EMPTY BAG, NOTHING TO SELL";
    } else {
      *out_log = "[BUTCHER] SOLD " + std::to_string(items) + " CATCHES (" +
                 std::to_string(static_cast<int>(weight)) + " KG) FOR " +
                 std::to_string(credits) + " CR +" + std::to_string(xp) + " XP";
    }
  }

  bag_ = HuntingBag{};
  return credits;
}

void WildlifeAndHuntingSystem::cureVenom(double resistance_s) noexcept {
  venom_intensity_ = 0.0;
  venom_resistance_s_ = std::max(venom_resistance_s_, std::max(0.0, resistance_s));
}

void WildlifeAndHuntingSystem::applyGhillieBuff(double duration_s) noexcept {
  ghillie_s_ = std::max(ghillie_s_, std::max(0.0, duration_s));
}

std::size_t WildlifeAndHuntingSystem::aliveCount() const noexcept {
  std::size_t count = 0;
  for (const WildlifeInstance& animal : animals_) {
    if (animal.alive) {
      ++count;
    }
  }
  return count;
}

std::size_t WildlifeAndHuntingSystem::harvestableCarcassCount() const noexcept {
  std::size_t count = 0;
  for (const WildlifeInstance& animal : animals_) {
    if (!animal.alive && animal.carcass_harvestable) {
      ++count;
    }
  }
  return count;
}

std::uint32_t WildlifeAndHuntingSystem::totalHarvestedCount() const noexcept {
  std::uint32_t total = 0;
  for (const WildlifeCodexEntry& entry : codex_) {
    total += entry.harvests;
  }
  return total;
}

// ---------------------------------------------------------------------------
// Tracking
// ---------------------------------------------------------------------------

void WildlifeAndHuntingSystem::dropTrack(const WildlifeInstance& animal,
                                         bool blood,
                                         SeasonKind season) {
  AnimalTrackPoint point{};
  point.track_id = next_track_id_++;
  point.kind = animal.kind;
  point.position = Vec3{animal.position.x, std::max(0.0, animal.position.y), animal.position.z};
  point.yaw_rad = animal.yaw_rad;
  point.is_blood = blood;
  point.age_s = 0.0;
  point.max_lifetime_s = trackLifetimeForSeason(season);
  point.visibility = trackVisibilityForSeason(season);
  if (blood) {
    point.visibility = std::min(1.0, point.visibility + 0.18);
    point.max_lifetime_s *= 1.7;
  }
  tracks_.push_back(point);

  if (tracks_.size() > kMaxTrackPoints) {
    const std::size_t excess = tracks_.size() - kMaxTrackPoints;
    tracks_.erase(tracks_.begin(), tracks_.begin() + static_cast<std::ptrdiff_t>(excess));
  }
}

// ---------------------------------------------------------------------------
// Simulation step
// ---------------------------------------------------------------------------

WildlifeTickOutput WildlifeAndHuntingSystem::step(double dt_s,
                                                 const Vec3& player_pos,
                                                 const Vec3& player_forward_xz,
                                                 bool player_alive,
                                                 bool player_crouching_or_prone,
                                                 double player_noise_level,
                                                 SeasonKind season,
                                                 const BiomeSample* player_biome) {
  WildlifeTickOutput out{};
  out.wind_dir_xz = windDirXZ();
  out.wind_speed_mps = wind_speed_mps_;
  out.wind_compass_label = windCompassLabel();
  out.encumbrance_speed_scale = bag_.encumbranceSpeedScale();
  if (!(dt_s > 0.0)) {
    return out;
  }

  const double dt = std::min(dt_s, kMaxStepDtS);
  elapsed_s_ += dt;
  ghillie_s_ = std::max(0.0, ghillie_s_ - dt);
  venom_resistance_s_ = std::max(0.0, venom_resistance_s_ - dt);
  howl_timer_s_ -= dt;

  const SeasonKind season_eff = seasonValid(season) ? season : SeasonKind::Spring;
  const bool in_safe_zone = isInsideSafeZone(player_pos, 0.0);
  const bool can_hit_player = player_alive && !in_safe_zone;
  const Vec3 forward = normalizeHorizontal(player_forward_xz, {0.0, 0.0, -1.0});
  const double ghillie_scale = (ghillie_s_ > 0.0) ? kGhillieDetectionScale : 1.0;
  double biome_visibility = 1.0;
  if (player_biome != nullptr) {
    biome_visibility = std::clamp(player_biome->mods.stealth_visibility_scale, 0.5, 2.0);
    if (player_biome->snow_cover > 0.5) {
      biome_visibility = std::max(biome_visibility, 1.10);
    }
  }

  AnimalStepContext ctx{};
  ctx.player_pos = player_pos;
  ctx.player_forward = forward;
  ctx.wind_dir = out.wind_dir_xz;
  ctx.player_available = can_hit_player;
  ctx.player_crouched = player_crouching_or_prone;
  ctx.player_noise = std::clamp(player_noise_level, 0.0, 1.5);
  ctx.dt = dt;
  ctx.elapsed = elapsed_s_;
  ctx.ghillie_scale = ghillie_scale;
  ctx.biome_visibility_scale = biome_visibility;
  ctx.season = season_eff;
  ctx.bear_aggro_scale = (season_eff == SeasonKind::Autumn)
                             ? 1.30
                             : ((season_eff == SeasonKind::Winter) ? 0.70 : 1.0);
  ctx.bear_speed_scale = (season_eff == SeasonKind::Winter) ? 0.65 : 1.0;
  ctx.wolf_aggro_scale = (season_eff == SeasonKind::Winter) ? 1.25 : 1.0;

  int warning_priority = 0;

  // Predator A-Life: wolves and dogs lock onto nearby prey animals.
  for (WildlifeInstance& predator : animals_) {
    if (!predator.alive ||
        (predator.kind != WildlifeKind::Wolf && predator.kind != WildlifeKind::FeralDog)) {
      continue;
    }
    std::uint32_t target_id = 0;
    double best = 30.0;
    for (const WildlifeInstance& prey : animals_) {
      if (!prey.alive || prey.animal_id == predator.animal_id) {
        continue;
      }
      if (!wildlifeIsPrey(prey.kind)) {
        continue;
      }
      const double dist = horizontalDistance(prey.position, predator.position);
      if (dist < best) {
        best = dist;
        target_id = prey.animal_id;
      }
    }
    predator.aggro_target_animal_id = target_id;
  }

  // Venom damage over time; a medkit or antidote (`cureVenom`) zeroes the load.
  if (venom_intensity_ > 0.0) {
    out.venom_damage = kVenomDpsAtFull * venom_intensity_ * dt;
    if (venom_resistance_s_ > 0.0) {
      out.venom_damage = 0.0;
    }
    if (can_hit_player) {
      out.player_damage += out.venom_damage;
    } else {
      out.venom_damage = 0.0;
    }
    venom_intensity_ = std::max(0.0, venom_intensity_ - kVenomDecayPerS * dt);
  }
  out.venom_intensity = venom_intensity_;

  // --- Animal brains ------------------------------------------------------
  for (std::size_t i = 0; i < animals_.size(); ++i) {
    WildlifeInstance& animal = animals_[i];

    animal.hit_flash_s = std::max(0.0, animal.hit_flash_s - dt);
    animal.spotted_s = std::max(0.0, animal.spotted_s - dt);
    animal.calm_cooldown_s = std::max(0.0, animal.calm_cooldown_s - dt);

    if (!animal.alive) {
      animal.carcass_age_s += dt;
      if (animal.carcass_harvestable && animal.carcass_age_s > kCarcassSpoilS) {
        animal.carcass_harvestable = false;
        out.log_messages.push_back(std::string("[HUNT] ") + wildlifeKindName(animal.kind) +
                                   " CARCASS SPOILED");
      }
      continue;
    }

    // Bleeding damage over time can finish an animal that ran off wounded.
    if (animal.bleeding_s > 0.0) {
      animal.bleeding_s = std::max(0.0, animal.bleeding_s - dt);
      animal.health -= static_cast<float>(kBloodLossDps * dt);
      if (animal.health <= 0.0f) {
        animal.health = 0.0f;
        onAnimalKilled(animal, nullptr, false, false);
        out.log_messages.push_back(std::string("[TRACK] BLOOD TRAIL ENDED: ") +
                                   wildlifeKindName(animal.kind) + " FOUND DEAD");
        continue;
      }
    }

    AnimalStepEffects fx{};
    advanceAnimal(animal, ctx, out, fx, warning_priority);
    animal.position = clampToZones(animal.position);

    if (!animal.alive) {
      continue;
    }

    // Ground sign: pad marks while moving fast, blood spoor while wounded.
    animal.track_drop_timer_s -= dt;
    if (animal.track_drop_timer_s <= 0.0) {
      const bool bleeding = animal.bleeding_s > 0.0;
      const bool moving = lengthSq(animal.velocity) > 0.25;
      if (bleeding || moving) {
        dropTrack(animal, bleeding, season_eff);
        animal.track_drop_timer_s = bleeding ? kTrackIntervalBloodS
                                             : trackIntervalForSeason(season_eff);
      } else {
        animal.track_drop_timer_s = trackIntervalForSeason(season_eff);
      }
    }
    if (fx.player_damage > 0.0 && can_hit_player) {
      out.player_damage += fx.player_damage;
      out.knockback_impulse += fx.knockback;
    }
    if (fx.venom_gain > 0.0) {
      venom_intensity_ = std::min(1.0, venom_intensity_ + fx.venom_gain);
      out.venom_applied = true;
      if (warning_priority < 3) {
        warning_priority = 3;
        out.warning_banner = "[! SPIDER VENOM ! USE [H] MEDKIT]";
      }
      out.log_messages.push_back("[VENOM] FOREST SPIDER STRIKE! VENOM " +
                                 std::to_string(static_cast<int>(venom_intensity_ * 100.0)) +
                                 "%");
    }
  }

  // --- Wolf howl rally telegraph -----------------------------------------
  if (howl_timer_s_ <= 0.0) {
    bool wolf_near = false;
    for (const WildlifeInstance& animal : animals_) {
      if (animal.alive && animal.kind == WildlifeKind::Wolf &&
          horizontalDistance(animal.position, player_pos) < 45.0) {
        wolf_near = true;
        break;
      }
    }
    if (wolf_near) {
      howl_timer_s_ = 18.0;
      if (warning_priority < 2) {
        warning_priority = 2;
        out.warning_banner = "[! WOLF PACK HOWL ! RALLY]";
      }
      out.log_messages.push_back("[WOLF] PACK HOWL: FLANKERS RALLY ON YOUR POSITION");
      for (WildlifeInstance& animal : animals_) {
        if (!animal.alive || animal.kind != WildlifeKind::Wolf) {
          continue;
        }
        if (animal.state == WildlifeState::Patrol || animal.state == WildlifeState::Graze) {
          enterState(animal, WildlifeState::Flank, 5.0);
        }
      }
    } else {
      howl_timer_s_ = 6.0;
    }
  }

  // --- Herd panic propagation --------------------------------------------
  for (std::size_t i = 0; i < animals_.size(); ++i) {
    const WildlifeInstance& source = animals_[i];
    if (!source.alive || source.state != WildlifeState::Flee) {
      continue;
    }
    for (std::size_t j = 0; j < animals_.size(); ++j) {
      if (i == j) {
        continue;
      }
      WildlifeInstance& other = animals_[j];
      if (!other.alive || other.kind != source.kind) {
        continue;
      }
      if (other.state != WildlifeState::Graze && other.state != WildlifeState::Patrol &&
          other.state != WildlifeState::Alert) {
        continue;
      }
      if (horizontalDistance(other.position, source.position) > kHerdPanicRadiusM) {
        continue;
      }
      if (other.kind == WildlifeKind::Capercaillie) {
        enterState(other, WildlifeState::Flight, 6.0);
      } else {
        enterState(other, WildlifeState::Flee, 12.0);
      }
    }
  }

  // --- Track ageing -------------------------------------------------------
  for (AnimalTrackPoint& track : tracks_) {
    track.age_s += dt;
  }
  tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                               [](const AnimalTrackPoint& track) {
                                 return track.age_s >= track.max_lifetime_s;
                               }),
                tracks_.end());

  // --- Wind telemetry relative to the nearest live prey -------------------
  double nearest_prey = 65.0;
  Vec3 nearest_prey_pos{};
  bool has_prey = false;
  for (const WildlifeInstance& animal : animals_) {
    if (!animal.alive || !wildlifeIsPrey(animal.kind)) {
      continue;
    }
    const double dist = distance(animal.position, player_pos);
    if (dist < nearest_prey) {
      nearest_prey = dist;
      nearest_prey_pos = animal.position;
      has_prey = true;
    }
  }
  out.wind_favorable_upwind =
      has_prey ? isPlayerDownwindOf(player_pos, nearest_prey_pos) : true;

  // --- Carcass interaction prompt ----------------------------------------
  WildlifeInstance* near_carcass = nullptr;
  double best_carcass_dist = kFieldDressRadiusM;
  for (WildlifeInstance& animal : animals_) {
    if (animal.alive || !animal.carcass_harvestable) {
      continue;
    }
    const double dist = horizontalDistance(animal.position, player_pos);
    if (dist <= best_carcass_dist) {
      best_carcass_dist = dist;
      near_carcass = &animal;
    }
  }
  if (near_carcass != nullptr) {
    out.nearest_carcass_id = near_carcass->animal_id;
    out.field_dress_prompt = std::string("PRESS [F] FIELD-DRESS ") +
                             wildlifeKindName(near_carcass->kind) + " (" +
                             trophyQualityName(gradeCarcass(*near_carcass)) + ")";
  }

  out.venom_intensity = venom_intensity_;
  out.encumbrance_speed_scale = bag_.encumbranceSpeedScale();
  return out;
}

}  // namespace shooter::gameplay
