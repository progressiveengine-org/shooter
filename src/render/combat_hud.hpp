// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "weapons/weapon_core.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/canvas.h"
#include "platform/overlay.h"
#endif

namespace shooter::render {

enum class HitMarkerKind : std::uint8_t {
  None = 0,
  Body = 1,
  Armor = 2,
  Headshot = 3,
  Kill = 4,
};

struct KillFeedEntry {
  std::string text;
  double age_s = 0.0;
  double lifetime_s = 6.0;
  bool is_headshot = false;
};

struct DamageIndicator {
  /** Relative angle in radians around player look forward (0 = front, +pi/2 = right, pi = behind). */
  double relative_angle_rad = 0.0;
  double intensity = 1.0;
  double age_s = 0.0;
  double lifetime_s = 1.1;
};

struct HudZoneBadge {
  std::string label;
  std::int8_t owner_team = -1;  // -1 neutral, 0 blue/friendly, 1 red/hostile
  double progress = 0.0;        // [-1, +1]
  bool contested = false;
};

enum class RadarBlipKind : std::uint8_t {
  Friendly = 0,
  Hostile = 1,
  Objective = 2,
  Extraction = 3,
  Loot = 4,
  Ping = 5,
};

struct HudRadarBlip {
  double rel_right_m = 0.0;    // +right relative to player yaw
  double rel_forward_m = 0.0;  // +forward relative to player yaw
  RadarBlipKind kind = RadarBlipKind::Friendly;
  std::string tag;
};

struct HudSquadMember {
  std::string callsign;
  float health_ratio = 1.0f;
  float armor_ratio = 0.5f;
  double distance_m = 0.0;
  bool alive = true;
  bool is_leader = false;
};

struct HudQuickSlot {
  int slot_number = 1;  // 1..6
  std::string label;
  int count = -1;       // <0 hides badge
  bool active = false;
  double cooldown_ratio = 0.0;  // [0, 1]
};

struct HudInventoryCell {
  std::string label;
  std::uint16_t quantity = 1;
  std::uint32_t value_credits = 0;
  std::uint8_t category = 0;  // 0=ammo, 1=armor, 2=med, 3=att, 4=intel
};

struct CombatHudState {
  float health = 100.0f;
  float max_health = 100.0f;
  float armor = 50.0f;
  float max_armor = 50.0f;
  float stamina = 100.0f;
  float max_stamina = 100.0f;
  std::string weapon_name = "CARBINE 5.56";
  std::string caliber_label = "5.56x45";
  weapons::FireMode fire_mode = weapons::FireMode::Auto;
  weapons::WeaponPhase weapon_phase = weapons::WeaponPhase::Ready;
  std::uint16_t ammo_in_mag = 30;
  bool round_in_chamber = true;
  std::uint16_t reserve_ammo = 120;
  double reload_progress = 0.0;      // [0, 1] when reloading
  double ads_alpha = 0.0;            // [0, 1]
  double effective_spread_rad = 0.015;
  double rtt_ms = 0.0;
  bool is_networked_udp = false;
  std::size_t aoi_entity_count = 0;
  std::size_t alife_online_squads = 0;
  std::size_t alife_offline_squads = 0;

  // Step 5: live mode, loadout, attachments, and inventory telemetry.
  std::string map_label = "RANGE";
  std::string mode_label = "DOMINATION";
  double team0_score = 0.0;
  double team1_score = 0.0;
  std::int8_t winner_team = -1;
  std::vector<HudZoneBadge> zones;
  std::string attachment_summary = "STOCK";
  std::uint8_t armor_plates = 2;
  std::uint8_t medkits = 1;
  double consumable_progress = 0.0;  // [0, 1] when applying plate/medkit
  std::string consumable_label;
  std::uint32_t backpack_credits = 0;
  std::uint32_t extracted_credits = 0;
  double extraction_progress = 0.0;  // [0, 1] when inside extraction zone

  // Step 6: Tactical Survival MMO HUD (compass, radar, squad, quickbar, grid inventory).
  double heading_deg = 0.0;         // [0, 360) 0=N, 90=E, 180=S, 270=W
  double radar_range_m = 60.0;
  std::string cluster_cell_label = "CELL 0";
  std::vector<HudRadarBlip> radar_blips;
  std::vector<HudSquadMember> squad_members;
  std::vector<HudQuickSlot> quick_slots;
  bool inventory_open = false;
  double carry_weight_kg = 8.4;
  double max_carry_weight_kg = 35.0;
  std::vector<HudInventoryCell> backpack_cells;
  double flash_blind_alpha = 0.0;    // [0, 1]
  double suppression_alpha = 0.0;    // [0, 1]

  HitMarkerKind hit_marker = HitMarkerKind::None;
  double hit_marker_timer_s = 0.0;
  std::vector<DamageIndicator> damage_indicators;
  std::vector<KillFeedEntry> kill_feed;

  void triggerHitMarker(HitMarkerKind kind, double duration_s = 0.22);
  void addDamageDirection(double relative_angle_rad, double intensity = 1.0);
  void pushKillFeed(std::string text, bool is_headshot = false);
  void step(double dt_s);
};

/**
 * Vector combat HUD drawn via Progressive Engine's `fs::Canvas` / `fs::Ctx2D`
 * and exposed as an `fs::OverlayImage` compatible with `fs::sdlOverlayHook`.
 */
class CombatHudRenderer {
 public:
  void init(int width, int height);
  void resize(int width, int height);
  void paint(const CombatHudState& state);

  [[nodiscard]] int width() const noexcept { return width_; }
  [[nodiscard]] int height() const noexcept { return height_; }
  [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
  [[nodiscard]] const std::vector<std::uint8_t>& rgbaPixels() const noexcept { return rgba_; }

#if SH_HAS_PROGRESSIVE_ENGINE
  [[nodiscard]] fs::OverlayImage overlayImage() const noexcept;
  void installSdlOverlay();
  void uninstallSdlOverlay();
#endif

 private:
  int width_ = 0;
  int height_ = 0;
  std::uint64_t version_ = 0;
  std::vector<std::uint8_t> rgba_;
#if SH_HAS_PROGRESSIVE_ENGINE
  fs::Canvas canvas_;
#endif
};

}  // namespace shooter::render
