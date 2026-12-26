// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Step 16: Unique-Ability Mobs, Boss Phases, Dynamic Lairs & Bestiary Codex
// ---------------------------------------------------------------------------

enum class MobKind : std::uint8_t {
  Phantom = 0,        // Optical-cloak stalker visible in Thermal (F9) & flashlight
  Kinetic = 1,        // Hovering telekinetic lifting & hurling 3D debris
  PsyWeaver = 2,      // Psychic suppressor charging LOS-breakable psy-lock
  VoltPack = 3,       // Fast pack electro-hound chaining lightning + EMP
  AcidHusk = 4,       // Volatile spore carrier spitting acid pools & exploding on death
  AegisBreacher = 5,  // Front ballistic shield (deflects FMJ; weak to AP/visor/flank) + strobe
  GravBehemoth = 6,   // 3-phase apex mini-boss (jumpable shockwave, grav pull, hound summons)
};

inline constexpr std::size_t kMobKindCount = 7u;

[[nodiscard]] const char* mobKindName(MobKind kind) noexcept;
[[nodiscard]] const char* mobKindRoleTag(MobKind kind) noexcept;
[[nodiscard]] const char* mobTrophyName(MobKind kind) noexcept;
[[nodiscard]] std::uint32_t mobTrophyValueCredits(MobKind kind) noexcept;

enum class MobBehaviorState : std::uint8_t {
  Patrol = 0,
  Pursue = 1,
  ChannelAbility = 2,
  Attack = 3,
  Retreat = 4,
  Staggered = 5,
  Dead = 6,
};

struct MobInstance {
  std::uint32_t mob_id = 0;
  MobKind kind = MobKind::Phantom;
  MobBehaviorState state = MobBehaviorState::Patrol;
  Vec3 position{};
  Vec3 velocity{};
  Vec3 home_pos{};
  double yaw_rad = 0.0;
  double radius_m = 0.55;
  double height_m = 1.80;
  float health = 140.0f;
  float max_health = 140.0f;
  bool alive = true;
  double anim_phase_rad = 0.0;
  double cloak_alpha = 1.0;          // [0.10..1.0], low for stealthed Phantom
  double thermal_signature = 0.9;    // [0..1], Phantom glows brightly in F9 FLIR
  double ability_cooldown_s = 1.5;
  double ability_charge_s = 0.0;
  double ability_duration_s = 1.5;
  double stagger_remaining_s = 0.0;
  double hit_flash_s = 0.0;
  double death_age_s = 0.0;
  std::uint8_t boss_phase = 1;       // 1..3 for GravBehemoth
  std::uint32_t lair_id = 0;
  EntityId target_bot_id = kInvalidEntityId;  // Faction-vs-Mob A-Life combat
  bool targeting_player = false;
  Vec3 weakpoint_offset{0.0, 1.48, 0.0};
  double weakpoint_radius_m = 0.28;
  bool has_front_shield = false;     // true for AegisBreacher
};

struct KineticDebrisProjectile {
  std::uint32_t proj_id = 0;
  std::uint32_t owner_mob_id = 0;
  Vec3 position{};
  Vec3 velocity{};
  Vec3 hover_anchor{};
  float hp = 25.0f;                  // player can shoot hovering debris out of the air
  double charge_progress = 0.0;      // [0..1] hovering -> launched at 1.0
  bool launched = false;
  bool active = true;
  double age_s = 0.0;
};

struct AcidGlobProjectile {
  std::uint32_t glob_id = 0;
  Vec3 position{};
  Vec3 velocity{};
  bool active = true;
  double age_s = 0.0;
};

struct AcidPoolZone {
  std::uint32_t pool_id = 0;
  Vec3 center{};
  double radius_m = 3.4;
  double remaining_s = 10.0;
  double max_lifetime_s = 10.0;
};

struct SeismicShockwaveEvent {
  std::uint32_t wave_id = 0;
  Vec3 center{};
  double current_radius_m = 0.6;
  double max_radius_m = 15.0;
  double speed_mps = 13.0;
  double jump_clear_height_m = 0.52;
  bool player_already_hit = false;
  bool active = true;
};

struct MobBeamVfxEvent {
  Vec3 start{};
  Vec3 end{};
  std::uint32_t color_hex = 0x60a5fa;
  double jitter_m = 0.22;  // 0 = smooth tether, >0 = chain lightning
  double remaining_s = 0.25;
};

struct MobLair {
  std::uint32_t lair_id = 0;
  Vec3 position{};
  MobKind primary_kind = MobKind::VoltPack;
  MobKind secondary_kind = MobKind::Phantom;
  float health = 240.0f;
  float max_health = 240.0f;
  bool destroyed = false;
  double spawn_timer_s = 8.0;
  double spawn_interval_s = 22.0;
  std::string label = "ANOMALY LAIR";
};

struct MobBestiaryEntry {
  MobKind kind = MobKind::Phantom;
  std::string name;
  std::string ability_summary;
  std::string weakpoint_hint;
  std::string counterplay_hint;
  std::string trophy_name;
  std::uint32_t trophy_credits = 180;
  std::uint32_t kills = 0;
  bool discovered = false;
  bool scanned = false;
};

struct MobShotHitResult {
  bool hit = false;
  bool killed = false;
  bool weakpoint_hit = false;
  bool shield_ricochet = false;
  bool hit_lair = false;
  bool hit_kinetic_debris = false;
  std::uint32_t target_id = 0;
  MobKind mob_kind = MobKind::Phantom;
  Vec3 hit_point{};
  double damage_applied = 0.0;
  std::uint32_t credits_awarded = 0;
  std::uint32_t xp_awarded = 0;
  std::string feedback_message;
};

struct MobSystemTickOutput {
  double player_damage = 0.0;
  double psy_lock_progress = 0.0;    // [0..1] active PsyWeaver telegraph
  double psy_disorient_alpha = 0.0;  // [0..1] active psychic distortion
  double emp_disrupt_alpha = 0.0;    // [0..1] active VoltPack EMP glitch
  double strobe_flash_alpha = 0.0;   // [0..1] active AegisBreacher strobe blind
  double acid_pool_intensity = 0.0;  // [0..1] player standing in acid pool
  Vec3 gravity_pull_accel{};         // GravBehemoth Phase-2 pull vector
  bool boss_active = false;
  std::string boss_name;
  float boss_hp_ratio = 0.0f;
  std::uint8_t boss_phase = 1;
  std::string active_warning_banner; // e.g. "[! PSY-LOCK ! BREAK LOS]"
  std::vector<Vec3> spore_explosion_points;
  std::vector<Vec3> shockwave_spawn_points;
  std::vector<std::string> log_messages;
};

/**
 * Clean-room PvPvE Mob Archetype, Boss-Phase, Dynamic Lair, Trophy & Bestiary
 * controller. Respects Safe Zone boundaries, integrates with Thermal (F9),
 * Gas Mask (F7), AP ammo (Y), Cover LOS (Step 14), and Faction-vs-Mob A-Life wars.
 */
class MobsAndLairsSystem {
 public:
  MobsAndLairsSystem();

  void clear();

  /** Configures permanent Safe Zone exclusion so mobs never enter or strike spawn. */
  void setSafeZoneGuard(const Vec3& center, double radius_m) noexcept;

  /** Populates default arena lairs (3 multi-floor nests) + initial roaming mob pack. */
  void initForArena(const Vec3& spawn_pos,
                    const std::vector<double>& floor_ys,
                    bool lair_purge_mode = false);

  std::uint32_t spawnMob(MobKind kind,
                         const Vec3& pos,
                         std::uint32_t lair_id = 0);

  /** Spawns an endgame raid-scaled boss (boosted HP & slightly larger silhouette). */
  std::uint32_t spawnRaidBoss(MobKind kind,
                              const Vec3& pos,
                              std::uint32_t lair_id = 0,
                              float hp_multiplier = 2.6f,
                              double scale_multiplier = 1.14);

  /** Scales an existing lair's HP for multi-squad endgame Rift Raid encounters. */
  bool scaleLairHealth(std::uint32_t lair_id, float hp_multiplier) noexcept;

  /** Raises or adjusts the active mob cap for large multi-biome world maps. */
  void setMaxActiveMobs(std::size_t limit) noexcept { max_active_mobs_ = limit; }

  /** Spawns a coordinated 3-hound VoltPack near `center`. */
  void spawnVoltPack(const Vec3& center, std::uint32_t lair_id = 0);

  std::uint32_t addLair(const Vec3& pos,
                        MobKind primary_kind,
                        MobKind secondary_kind,
                        std::string label = "ANOMALY LAIR");

  /**
   * Resolves a ballistic ray hit against hovering Kinetic debris, Mob Lairs, and
   * all active Mobs (including weakpoints, AegisBreacher front shield vs AP ammo,
   * PsyWeaver cast interrupt, and AcidHusk volatile death detonation).
   */
  MobShotHitResult applyBulletRay(const Vec3& ray_origin,
                                  const Vec3& ray_dir,
                                  double max_t,
                                  double base_damage,
                                  AmmoType ammo_type,
                                  net::AuthoritativeCellWorld* world = nullptr);

  /** Applies explosive blast damage (grenade / C4 / 40mm HE) to mobs and lairs. */
  std::vector<std::string> applyExplosion(const Vec3& center,
                                          double radius_m,
                                          double max_damage,
                                          net::AuthoritativeCellWorld* world = nullptr);

  /** Marks any mob inside the scanner ray/cone (Binoculars, FPV Drone, Optiwand) as scanned. */
  bool scanMobWithOpticalDevice(const Vec3& eye_pos,
                                const Vec3& look_dir,
                                double max_range_m,
                                const spatial::Bvh3D& bvh,
                                MobBestiaryEntry* out_scanned = nullptr);

  /** Activates crafted combat countermeasures (Psy-Blocker / Anti-Shock). */
  void activatePsyBlocker(double duration_s = 45.0) noexcept;
  void activateAntiShock(double duration_s = 45.0) noexcept;

  /** Sells all collected mob trophies and returns total credits earned. */
  std::uint32_t sellAllTrophies(std::uint32_t& player_credits) noexcept;

  /** Advances all mob AI, abilities, projectiles, shockwaves, lairs, and Faction-vs-Mob wars. */
  MobSystemTickOutput step(double dt_s,
                           const Vec3& player_pos,
                           const Vec3& player_look_dir,
                           bool player_alive,
                           bool player_in_safe_zone,
                           bool player_flashlight_on,
                           bool player_gas_mask_active,
                           double surface_wetness,
                           const spatial::Bvh3D& bvh,
                           net::AuthoritativeCellWorld* world = nullptr,
                           EntityId local_player_id = kInvalidEntityId);

  [[nodiscard]] const std::vector<MobInstance>& mobs() const noexcept { return mobs_; }
  /** Replaces the rendered mob roster directly (used by Step-19/20/21 dungeons to drive Mob3DRenderer). */
  void setVisualMobsForRender(std::vector<MobInstance> mobs) {
    mobs_ = std::move(mobs);
    lairs_.clear();
  }
  [[nodiscard]] const std::vector<MobLair>& lairs() const noexcept { return lairs_; }
  [[nodiscard]] const std::vector<KineticDebrisProjectile>& kineticDebris() const noexcept {
    return kinetic_debris_;
  }
  [[nodiscard]] const std::vector<AcidGlobProjectile>& acidGlobs() const noexcept {
    return acid_globs_;
  }
  [[nodiscard]] const std::vector<AcidPoolZone>& acidPools() const noexcept {
    return acid_pools_;
  }
  [[nodiscard]] const std::vector<SeismicShockwaveEvent>& shockwaves() const noexcept {
    return shockwaves_;
  }
  [[nodiscard]] const std::vector<MobBeamVfxEvent>& activeBeams() const noexcept {
    return active_beams_;
  }
  [[nodiscard]] const std::array<MobBestiaryEntry, kMobKindCount>& bestiary() const noexcept {
    return bestiary_;
  }
  [[nodiscard]] const std::array<std::uint16_t, kMobKindCount>& trophies() const noexcept {
    return trophies_;
  }
  [[nodiscard]] std::uint32_t totalTrophyCount() const noexcept;
  [[nodiscard]] std::size_t aliveMobCount() const noexcept;
  [[nodiscard]] std::size_t activeLairCount() const noexcept;
  [[nodiscard]] double psyBlockerRemainingSec() const noexcept { return psy_blocker_s_; }
  [[nodiscard]] double antiShockRemainingSec() const noexcept { return anti_shock_s_; }

 private:
  std::uint32_t next_mob_id_ = 1;
  std::uint32_t next_lair_id_ = 1;
  std::uint32_t next_proj_id_ = 1;
  bool safe_zone_enabled_ = false;
  Vec3 safe_zone_center_{};
  double safe_zone_radius_m_ = 10.5;
  double psy_disorient_s_ = 0.0;
  double emp_disrupt_s_ = 0.0;
  double strobe_flash_s_ = 0.0;
  double psy_blocker_s_ = 0.0;
  double anti_shock_s_ = 0.0;
  double elapsed_s_ = 0.0;
  std::size_t max_active_mobs_ = 12;

  std::vector<MobInstance> mobs_;
  std::vector<MobLair> lairs_;
  std::vector<KineticDebrisProjectile> kinetic_debris_;
  std::vector<AcidGlobProjectile> acid_globs_;
  std::vector<AcidPoolZone> acid_pools_;
  std::vector<SeismicShockwaveEvent> shockwaves_;
  std::vector<MobBeamVfxEvent> active_beams_;
  std::array<MobBestiaryEntry, kMobKindCount> bestiary_{};
  std::array<std::uint16_t, kMobKindCount> trophies_{};

  void initBestiaryDefaults();
  void onMobKilled(MobInstance& mob,
                   MobShotHitResult* out_hit,
                   net::AuthoritativeCellWorld* world,
                   MobSystemTickOutput* out_tick);
  [[nodiscard]] bool isInsideSafeZone(const Vec3& p, double margin_m = 0.0) const noexcept;
};

}  // namespace shooter::gameplay
