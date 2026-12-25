// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/economy_and_gunsmith.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Step 18: Natural Forest Wildlife, Wind & Scent Stealth, Tracking, Hunting
// ---------------------------------------------------------------------------

/**
 * Eight natural forest species sharing one lightweight A-Life brain with
 * species-specific states (herd panic, pack flanks, charge telegraphs, bear
 * threat displays, cold-blooded ambush and bird flight bursts).
 */
enum class WildlifeKind : std::uint8_t {
  RoeDeer = 0,       // Skittish meadow/pine grazer, herd panic, vital neck shot
  WildRam = 1,       // Quarry slope browser that flees, or rams when cornered
  Capercaillie = 2,  // Ground game bird that bursts into 3D flight when startled
  FeralDog = 3,      // Village outskirts scavenger pack with alpha morale
  Wolf = 4,          // Timber pack flanker with howl rallies and winter aggro
  WildBoar = 5,      // Undergrowth rooter with a telegraphed linear charge
  BrownBear = 6,     // Solitary apex with a rear-up threat display and maul
  ForestSpider = 7,  // Cold-blooded ambusher with venom damage over time
};

inline constexpr std::size_t kWildlifeKindCount = 8u;

[[nodiscard]] const char* wildlifeKindName(WildlifeKind kind) noexcept;
[[nodiscard]] const char* wildlifeRoleTag(WildlifeKind kind) noexcept;
[[nodiscard]] bool wildlifeIsPredator(WildlifeKind kind) noexcept;
[[nodiscard]] bool wildlifeIsPrey(WildlifeKind kind) noexcept;
[[nodiscard]] const char* wildlifeHabitatHint(WildlifeKind kind) noexcept;
[[nodiscard]] const char* wildlifeTrophyName(WildlifeKind kind) noexcept;
[[nodiscard]] std::uint32_t wildlifeBaseTrophyCredits(WildlifeKind kind) noexcept;
[[nodiscard]] double wildlifeCarcassWeightKg(WildlifeKind kind) noexcept;
/** Weight of the detached trophy part only (e.g. bear claws = 9.5 kg). */
[[nodiscard]] double wildlifeTrophyWeightKg(WildlifeKind kind) noexcept;

enum class WildlifeState : std::uint8_t {
  Graze = 0,
  Patrol = 1,
  Alert = 2,
  Flee = 3,
  Flight = 4,
  Flank = 5,
  WindupCharge = 6,
  Charge = 7,
  ThreatDisplay = 8,
  Ambush = 9,
  Attack = 10,
  Staggered = 11,
  Dead = 12,
};

enum class TrophyQuality : std::uint8_t {
  Damaged = 0,
  Good = 1,
  Pristine = 2,
};

[[nodiscard]] const char* trophyQualityName(TrophyQuality quality) noexcept;
[[nodiscard]] double trophyQualityMultiplier(TrophyQuality quality) noexcept;

struct WildlifeInstance {
  std::uint32_t animal_id = 0;
  WildlifeKind kind = WildlifeKind::RoeDeer;
  WildlifeState state = WildlifeState::Graze;
  std::uint32_t pack_id = 0;
  bool is_pack_alpha = false;
  Vec3 position{};
  Vec3 velocity{};
  Vec3 home_pos{};
  Vec3 flight_target{};
  Vec3 charge_dir{};
  double yaw_rad = 0.0;
  double altitude_m = 0.0;
  double wing_flap_phase_rad = 0.0;
  double anim_phase_rad = 0.0;
  double rear_up_ratio = 0.0;  // [0..1] bear threat-display rear-up blend
  double radius_m = 0.45;
  double height_m = 1.0;
  float health = 60.0f;
  float max_health = 60.0f;
  bool alive = true;
  bool carcass_harvestable = false;
  double carcass_age_s = 0.0;
  std::uint32_t hits_taken = 0;
  bool clean_vital_kill = false;
  bool killed_by_explosive = false;
  double bleeding_s = 0.0;
  double thermal_signature = 0.9;  // [0..1] FLIR contrast, spiders are cold
  double spotted_s = 0.0;          // seconds of Binocular/Drone tag remaining
  double state_timer_s = 0.0;
  double attack_cooldown_s = 0.0;
  double calm_cooldown_s = 0.0;    // bear only re-threatens once this expires
  double hit_flash_s = 0.0;
  double track_drop_timer_s = 0.0;
  Vec3 weakpoint_offset{0.0, 0.85, 0.0};
  double weakpoint_radius_m = 0.22;
  std::uint32_t aggro_target_animal_id = 0;  // Predator-vs-Prey A-Life target
};

struct AnimalTrackPoint {
  std::uint32_t track_id = 0;
  WildlifeKind kind = WildlifeKind::RoeDeer;
  Vec3 position{};
  double yaw_rad = 0.0;
  bool is_blood = false;
  double age_s = 0.0;
  double max_lifetime_s = 60.0;
  double visibility = 0.5;  // [0..1] ground-sign readability
};

struct HuntingHarvestItem {
  WildlifeKind kind = WildlifeKind::RoeDeer;
  TrophyQuality quality = TrophyQuality::Good;
  std::string trophy_name;
  std::uint32_t meat_units = 0;
  std::uint32_t hide_units = 0;
  std::uint32_t trophy_value_credits = 0;
  double weight_kg = 0.0;
};

struct HuntingBag {
  std::vector<HuntingHarvestItem> items;
  std::uint32_t total_meat = 0;
  std::uint32_t total_hides = 0;
  std::uint32_t total_venom_glands = 0;
  double total_weight_kg = 0.0;
  std::uint32_t total_value_credits = 0;

  /** 1.0 up to 8 kg, then linear down to 0.80 at 30+ kg. */
  [[nodiscard]] double encumbranceSpeedScale() const noexcept;
};

struct WildlifeCodexEntry {
  WildlifeKind kind = WildlifeKind::RoeDeer;
  std::string name;
  std::string role_tag;
  std::string habitat_hint;
  std::string behavior_summary;
  std::string hunting_hint;
  std::string trophy_name;
  std::uint32_t base_credits = 0;
  std::uint32_t kills = 0;
  std::uint32_t harvests = 0;
  std::uint32_t pristine_harvests = 0;
  bool discovered = false;
  bool spotted = false;
  TrophyQuality best_quality = TrophyQuality::Damaged;
};

struct WildlifeShotResult {
  bool hit = false;
  bool killed = false;
  bool vital_hit = false;
  bool midair_kill = false;
  std::uint32_t animal_id = 0;
  WildlifeKind kind = WildlifeKind::RoeDeer;
  Vec3 hit_point{};
  double damage_applied = 0.0;
  TrophyQuality quality_if_killed = TrophyQuality::Good;
  std::uint32_t xp_awarded = 0;
  std::string feedback_message;
};

struct WildlifeFieldDressResult {
  bool success = false;
  std::uint32_t animal_id = 0;
  WildlifeKind kind = WildlifeKind::RoeDeer;
  TrophyQuality quality = TrophyQuality::Good;
  std::uint32_t credits_value = 0;
  double weight_kg = 0.0;
  std::uint32_t meat_gained = 0;
  std::uint32_t hide_gained = 0;
  std::uint32_t venom_glands_gained = 0;
  std::string feedback_message;
};

struct WildlifeTickOutput {
  double player_damage = 0.0;
  Vec3 knockback_impulse{};
  double venom_intensity = 0.0;  // [0..1] active venom load
  bool venom_applied = false;
  double venom_damage = 0.0;
  double encumbrance_speed_scale = 1.0;
  Vec3 wind_dir_xz{0.7071, 0.0, 0.7071};
  double wind_speed_mps = 3.2;
  std::string wind_compass_label;
  bool wind_favorable_upwind = true;
  std::uint32_t nearest_carcass_id = 0;
  std::string field_dress_prompt;
  std::string warning_banner;
  std::vector<std::string> log_messages;
};

/**
 * Clean-room wildlife ecology, scent/wind stealth, tracking, harvesting and
 * trophy economy controller. Respects the Village Safe Zone and the Deep Rift
 * exclusion volumes, and integrates with the Step-17 biome/season world.
 */
class WildlifeAndHuntingSystem {
 public:
  WildlifeAndHuntingSystem();

  void clear();

  /** Permanent exclusion so no animal ever wanders into the Village hub. */
  void setSafeZoneGuard(const Vec3& center, double radius_m) noexcept;

  /** Keeps surface wildlife out of the open Deep Rift chasm footprint. */
  void setRiftExclusion(const Vec3& center,
                        double radius_m,
                        double min_surface_y = -4.0) noexcept;

  /** Wind yaw follows the project look convention: 0 blows toward -Z. */
  void setWind(double yaw_rad, double speed_mps) noexcept;
  [[nodiscard]] Vec3 windDirXZ() const noexcept;
  [[nodiscard]] double windSpeedMps() const noexcept;
  [[nodiscard]] std::string windCompassLabel() const;

  /** True when the wind carries `animal_pos` scent toward `player_pos`. */
  [[nodiscard]] bool isPlayerDownwindOf(const Vec3& player_pos,
                                        const Vec3& animal_pos) const noexcept;

  /** Herds and packs placed in their native Step-17 biomes, outside all zones. */
  void initForBiomeWorld(const BiomeWorldSystem& biomes);

  /** Compact subset for the custom arena / parkhaus sandbox or editor marks. */
  void initForCompactArena(const Vec3& spawn_pos);

  std::uint32_t spawnAnimal(WildlifeKind kind,
                            const Vec3& pos,
                            std::uint32_t pack_id = 0,
                            bool is_alpha = false);
  std::uint32_t spawnPack(WildlifeKind kind, const Vec3& center, std::size_t count);

  /** Acoustic spook: suppressed plus subsonic rounds carry far less. */
  void notifyGunshot(const Vec3& origin, bool suppressed, bool subsonic);

  WildlifeShotResult applyBulletRay(const Vec3& ray_origin,
                                    const Vec3& ray_dir,
                                    double max_t,
                                    double base_damage,
                                    AmmoType ammo_type);

  /** Grenade / C4 / 40 mm HE blast. Returns the number of animals killed. */
  std::uint32_t applyExplosion(const Vec3& center, double radius_m, double max_damage);

  /** Tags animals inside the optic cone (Binoculars, FPV drone, Optiwand). */
  std::uint32_t spotWildlifeWithOptics(const Vec3& eye_pos,
                                       const Vec3& look_dir,
                                       double max_range_m,
                                       double half_angle_rad,
                                       std::string* out_label = nullptr);

  WildlifeFieldDressResult fieldDressNearestCarcass(const Vec3& player_pos,
                                                    double interact_radius_m = 3.2);

  /** Trades the whole bag at the Village butcher. Returns credits earned. */
  std::uint32_t sellHuntingHaulAtVillage(std::uint32_t& player_credits,
                                         std::uint32_t* out_xp = nullptr,
                                         std::string* out_log = nullptr);

  /** Medkit `[H]` or a crafted antidote clears venom and grants resistance. */
  void cureVenom(double resistance_s = 12.0) noexcept;

  /** Ghillie suit: cuts visual and scent detection radius by 45 percent. */
  void applyGhillieBuff(double duration_s = 45.0) noexcept;
  [[nodiscard]] double ghillieRemainingS() const noexcept { return ghillie_s_; }
  [[nodiscard]] double venomIntensity() const noexcept { return venom_intensity_; }
  [[nodiscard]] double venomResistanceRemainingS() const noexcept {
    return venom_resistance_s_;
  }

  WildlifeTickOutput step(double dt_s,
                          const Vec3& player_pos,
                          const Vec3& player_forward_xz,
                          bool player_alive,
                          bool player_crouching_or_prone,
                          double player_noise_level,
                          SeasonKind season,
                          const BiomeSample* player_biome = nullptr);

  [[nodiscard]] const std::vector<WildlifeInstance>& animals() const noexcept {
    return animals_;
  }
  [[nodiscard]] const std::vector<AnimalTrackPoint>& tracks() const noexcept {
    return tracks_;
  }
  [[nodiscard]] const HuntingBag& bag() const noexcept { return bag_; }
  [[nodiscard]] const std::array<WildlifeCodexEntry, kWildlifeKindCount>& codex() const
      noexcept {
    return codex_;
  }
  [[nodiscard]] std::size_t aliveCount() const noexcept;
  [[nodiscard]] std::size_t harvestableCarcassCount() const noexcept;
  [[nodiscard]] std::uint32_t totalHarvestedCount() const noexcept;

 private:
  bool safe_zone_enabled_ = false;
  Vec3 safe_zone_center_{};
  double safe_zone_radius_m_ = 12.0;

  bool rift_enabled_ = false;
  Vec3 rift_center_{};
  double rift_radius_m_ = 24.0;
  double rift_min_surface_y_ = -4.0;

  double wind_yaw_rad_ = -2.356194490192345;  // default: blowing toward +X/+Z
  double wind_speed_mps_ = 3.2;

  double ghillie_s_ = 0.0;
  double venom_intensity_ = 0.0;
  double venom_resistance_s_ = 0.0;
  double howl_timer_s_ = 12.0;
  double elapsed_s_ = 0.0;

  std::uint32_t next_animal_id_ = 1;
  std::uint32_t next_pack_id_ = 1;
  std::uint32_t next_track_id_ = 1;

  std::vector<WildlifeInstance> animals_;
  std::vector<AnimalTrackPoint> tracks_;
  HuntingBag bag_;
  std::array<WildlifeCodexEntry, kWildlifeKindCount> codex_{};

  void initCodexDefaults();
  void onAnimalKilled(WildlifeInstance& animal,
                      WildlifeShotResult* out_hit,
                      bool explosive,
                      bool vital);
  void applyWoundReaction(WildlifeInstance& animal, const Vec3& threat_pos);

  [[nodiscard]] bool isInsideSafeZone(const Vec3& p, double margin_m = 0.0) const noexcept;
  [[nodiscard]] bool isInsideRift(const Vec3& p) const noexcept;
  [[nodiscard]] Vec3 clampToZones(const Vec3& p) const noexcept;
  void dropTrack(const WildlifeInstance& animal, bool blood, SeasonKind season);
};

}  // namespace shooter::gameplay
