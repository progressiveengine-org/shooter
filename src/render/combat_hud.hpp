// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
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
  // Step 18: natural forest wildlife spotted with binoculars, and harvestable
  // carcasses waiting for a field-dress.
  Wildlife = 6,
  Carcass = 7,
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
  std::string icon_key;  // matches assets/icons/<icon_key>.png
  int count = -1;       // <0 hides badge
  bool active = false;
  double cooldown_ratio = 0.0;  // [0, 1]
};

struct HudInventoryCell {
  std::string label;
  std::string icon_key;  // matches assets/icons/<icon_key>.png
  std::uint16_t quantity = 1;
  std::uint32_t value_credits = 0;
  std::uint8_t category = 0;  // 0=ammo, 1=armor, 2=med, 3=att, 4=intel
  std::uint16_t subtype = 0;  // AttachmentKind or caliber_id
  bool equipped = false;
};

struct HudRect {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;

  [[nodiscard]] bool contains(double px, double py) const noexcept {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
  }
};

struct HudTraderOffer {
  std::uint32_t offer_id = 0;
  std::string label;
  std::string icon_key;
  std::uint32_t price_credits = 100;
  std::string description;
};

struct HudMailParcel {
  std::uint32_t parcel_id = 0;
  std::string sender;
  std::string subject;
  std::uint16_t item_count = 0;
  std::uint32_t attached_credits = 0;
  std::uint32_t cod_credits = 0;
  bool is_insurance = false;
};

struct HudRespawnOption {
  std::uint32_t beacon_id = 0;
  int hotkey = 1;  // 1..9
  std::string label;
  std::uint32_t fee_credits = 0;
  double cooldown_s = 0.0;
  bool ready = true;
};

struct HudQuestEntry {
  std::uint32_t quest_id = 0;
  std::string title;
  std::string description;
  std::string faction_name;
  std::uint32_t current_count = 0;
  std::uint32_t target_count = 1;
  std::uint32_t reward_credits = 200;
  int status = 0;  // 0=Available, 1=Active, 2=Completed, 3=Rewarded
};

struct HudEspMarker {
  double screen_x = 0.0;  // pixel X in viewport
  double screen_y = 0.0;  // pixel Y of head/top
  double box_w = 24.0;
  double box_h = 48.0;
  float health_ratio = 1.0f;
  double distance_m = 0.0;
  std::string label;
  bool occluded = false;
  bool hostile = true;
};

struct HudBallisticDropTick {
  double distance_m = 100.0;
  double drop_mrad = 0.0;
  bool is_zero_mark = false;
};

struct HudScoreboardRow {
  std::string callsign;
  std::uint8_t team_id = 0;
  std::string role_tag;
  std::uint32_t kills = 0;
  std::uint32_t deaths = 0;
  std::uint32_t headshots = 0;
  int ping_ms = 0;
  bool alive = true;
  bool is_local = false;
};

struct HudOptiwandTag {
  double screen_x = 0.0;
  double screen_y = 0.0;
  std::string label;
  double distance_m = 0.0;
  bool is_gadget = false;
};

struct HudRadioPingMarker {
  double screen_x = 0.0;
  double screen_y = 0.0;
  std::string label;
  std::string sender;
  double distance_m = 0.0;
  int kind = 0;  // 0=Enemy, 1=Sniper, 2=Breach, 3=Extract, 4=NeedHelp
};

struct HudBestiaryRow {
  std::string name;
  std::string ability_summary;
  std::string weakpoint_hint;
  std::string counterplay_hint;
  std::string trophy_name;
  std::uint32_t trophy_credits = 180;
  std::uint32_t kills = 0;
  std::uint16_t trophy_count = 0;
  bool discovered = false;
  bool scanned = false;
};

/** Step 17: one biome / hazard footprint painted inside the circular minimap. */
struct HudBiomeZoneMarker {
  double rel_right_m = 0.0;
  double rel_forward_m = 0.0;
  double radius_m = 25.0;
  std::uint32_t color_hex = 0x4ade80u;
  std::string tag;
  bool is_rift_chasm = false;
};

struct LobbyScoreboardLayout {
  HudRect panel{};
  HudRect btn_close{};
  HudRect btn_mode[5]{};
  HudRect btn_ping[5]{};
};

/** Computes exact pixel-aligned hit rects for the Step-15 Lobby & Scoreboard overlay (`F12`). */
[[nodiscard]] LobbyScoreboardLayout computeLobbyScoreboardLayout(int view_w, int view_h) noexcept;

struct DevPanelLayout {
  HudRect panel{};
  HudRect btn_close{};
  HudRect btn_god_mode{};
  HudRect btn_enemy_esp{};
  HudRect btn_third_person{};
  HudRect btn_orbit_cam{};
  HudRect btn_test_pickup{};
  HudRect btn_test_vault{};
  HudRect btn_spawn_weapon{};
  HudRect btn_slow_mo{};
  HudRect btn_mount_back_left{};
  HudRect btn_mount_back_right{};
  HudRect btn_mount_pack_side{};
  HudRect btn_mount_chest{};
  HudRect btn_spawn_mob{};
  HudRect btn_spawn_boss{};
};

/** Computes exact pixel-aligned hit rects for the clickable Developer Sandbox panel (`F1`). */
[[nodiscard]] DevPanelLayout computeDevPanelLayout(int view_w, int view_h) noexcept;

struct GunsmithInspectLayout {
  HudRect panel{};
  HudRect btn_close{};
  HudRect btn_slot_muzzle{};
  HudRect btn_slot_optic{};
  HudRect btn_slot_grip{};
  HudRect btn_slot_mag{};
  HudRect btn_slot_laser{};
  HudRect btn_reset_view{};
};

struct MapEditorLayout {
  HudRect panel{};
  HudRect btn_close{};
  HudRect btn_prev_brush{};
  HudRect btn_next_brush{};
  HudRect btn_place{};
  HudRect btn_undo{};
  HudRect btn_clear{};
  HudRect btn_export_json{};
  HudRect btn_import_json{};
};

[[nodiscard]] GunsmithInspectLayout computeGunsmithInspectLayout(int view_w, int view_h) noexcept;
[[nodiscard]] MapEditorLayout computeMapEditorLayout(int view_w, int view_h) noexcept;

struct InventoryModalLayout {
  HudRect modal{};
  HudRect tab_backpack{};
  HudRect tab_stash{};
  HudRect tab_trader{};
  HudRect tab_mail{};
  HudRect tab_quests{};
  HudRect tab_hideout{};
  HudRect tab_market{};
  HudRect tab_bestiary{};
  HudRect close_button{};
  HudRect btn_clean_weapon{};
  HudRect btn_repair_weapon{};
  HudRect btn_insure_gear{};
  HudRect btn_send_parcel{};
  HudRect btn_sell_trophies{};
  HudRect grid_cells[20]{};  // 5x4 backpack/stash/trader/mail grid
};

/** Computes exact pixel-aligned hit rects for the clickable 5x4 Grid Inventory modal. */
[[nodiscard]] InventoryModalLayout computeInventoryModalLayout(int view_w, int view_h) noexcept;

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

  // Step 7: Safe Zone, weapon condition/jamming, 4x Scope reticle, respawn, clickable tabs.
  bool in_safe_zone = false;
  double weapon_condition = 1.0;     // [0, 1]
  bool weapon_jammed = false;
  bool holding_breath = false;
  bool scope_4x_overlay = false;
  bool player_dead = false;
  double respawn_countdown_s = 0.0;
  std::uint32_t kills = 0;
  std::uint32_t deaths = 0;
  std::uint32_t headshots = 0;
  int inventory_tab = 0;             // 0=BACKPACK, 1=STASH, 2=TRADER, 3=MAIL, 4=QUESTS
  int hovered_grid_slot = -1;        // 0..19 or -1
  std::vector<HudInventoryCell> stash_cells;

  // Step 8: Day/Night, NVG, Flashlight, Zeroing, Ammo Types, Economy & Multi-Beacon Respawn.
  std::string time_of_day_label = "13:30 NOON";
  std::string ammo_type_label = "FMJ";
  double zeroing_m = 100.0;
  bool nvg_enabled = false;
  bool flashlight_on = false;
  bool gear_insured = false;
  double spawn_grace_s = 0.0;
  bool player_downed = false;
  double bleedout_remaining_s = 0.0;
  double revive_progress = 0.0;
  std::string interact_prompt;
  std::uint32_t repair_cost_credits = 0;
  std::uint32_t clean_cost_credits = 40;
  std::uint32_t unread_mail_count = 0;
  std::vector<HudTraderOffer> trader_offers;
  std::vector<HudMailParcel> mail_parcels;
  std::vector<HudRespawnOption> respawn_options;

  // Step 9: Laser sight, Faction Reputation, Quests & Safe-Zone NPCs.
  bool laser_enabled = false;
  std::string faction_summary;
  std::vector<HudQuestEntry> quests;

  // Step 10: Developer Sandbox Mode (God Mode, Enemy ESP, 3P/Orbit, Anim Tester, Holster Mounts).
  bool dev_panel_open = false;
  bool dev_god_mode = false;
  bool dev_enemy_esp = false;
  bool dev_third_person = false;
  bool dev_orbit_cam = false;
  double dev_time_scale = 1.0;
  int dev_mount_slot = 1;  // 1=BackLeft, 2=BackRight, 3=BackpackSide, 4=ChestRig
  std::string active_anim_label;
  std::vector<HudEspMarker> esp_markers;

  // Step 11: Weather, Gas Mask & Hazards, Portal Culling, 3D Gunsmith Inspect, Map Editor & Chat.
  std::string weather_label = "CLEAR";
  bool gas_mask_on = false;
  double gas_mask_filter = 1.0;       // [0..1]
  double hazard_intensity = 0.0;      // [0..1]
  std::string hazard_label;
  std::size_t portal_visible_rooms = 0;
  std::size_t portal_culled_rooms = 0;
  bool gunsmith_inspect_open = false;
  double gs_damage_norm = 0.5;
  double gs_rpm_norm = 0.5;
  double gs_accuracy_norm = 0.5;
  double gs_control_norm = 0.5;
  double gs_stealth_norm = 0.2;
  bool map_editor_open = false;
  std::string map_editor_brush = "EXPLOSIVE BARREL";
  std::size_t map_editor_count = 0;
  std::vector<std::string> chat_lines;

  // Step 12: Tactical Movement, Security/Events, Surface Wetness, Post-FX & Acoustics 2.0.
  double lean_amount = 0.0;          // [-1..+1]
  bool prone_active = false;
  bool slide_active = false;
  bool weapon_mounted = false;
  std::string mag_check_text;
  double mag_check_alpha = 0.0;      // [0..1]
  std::string postfx_label = "CLASSIC";
  std::string acoustic_zone_label = "OPEN ROOFTOP";
  double surface_wetness = 0.0;      // [0..1]
  std::string raid_event_banner;
  std::size_t active_cameras = 0;
  std::size_t active_turrets = 0;
  std::string custom_glb_name;

  // Step 13: Gadgets (Drone, Binos/Thermal, Tripwire, C4), Replay/Killcam, Hideout/Craft/Market, Ally/Contract/Killhouse.
  bool drone_active = false;
  double drone_battery = 1.0;         // [0..1]
  bool binoculars_active = false;
  double binoculars_zoom = 4.0;
  double rangefinder_m = 0.0;
  std::string rangefinder_tag;
  bool thermal_active = false;
  int tripwire_ammo = 2;
  int c4_ammo = 2;
  bool c4_armed = false;
  bool replay_active = false;
  bool replay_playing = false;
  double replay_speed = 1.0;
  double replay_progress = 0.0;       // [0..1]
  std::string replay_time_label;
  std::string replay_cam_label = "FOLLOW";
  std::string replay_marker_label;
  bool commo_rose_open = false;
  std::string squadmate_order_label = "FOLLOW";
  float squadmate_hp_ratio = 1.0f;
  std::string contract_objective;
  double contract_progress = 0.0;     // [0..1]
  bool killhouse_active = false;
  double killhouse_timer_s = 0.0;
  std::size_t killhouse_targets_left = 0;
  std::uint32_t fighter_level = 1;
  double fighter_xp_ratio = 0.0;
  std::string clan_tag = "PE-LAB";
  std::uint32_t scrap_parts = 0;
  std::uint32_t electronics_parts = 0;
  std::size_t lod_loaded_chunks = 0;
  std::size_t lod_visible_chunks = 0;
  std::vector<HudTraderOffer> hideout_offers;
  std::vector<HudTraderOffer> craft_market_offers;

  // Step 14: Tactical Cover, Window Aperture Auto-Peek, Height-over-Bore & Blind-Fire.
  bool cover_active = false;
  bool cover_auto_peeking = false;
  bool cover_braced = false;
  bool blind_fire_active = false;
  std::string cover_badge;
  std::string cover_prompt;
  bool bore_blocked = false;
  double bore_block_screen_x = 0.0;
  double bore_block_screen_y = 0.0;
  double weapon_tuck_alpha = 0.0;

  // Step 15: Optics 2.0 (LPVO 1x-6x, Canted 45 deg, BDC/Mil-Dot, Barrel Heat), Verticality, Optiwand, Squad AI 2.0 & Lobby/Scoreboard.
  double lpvo_zoom = 4.0;
  bool canted_sight_active = false;
  double barrel_heat = 0.0;
  bool subsonic_ammo = false;
  std::vector<HudBallisticDropTick> reticle_drops;
  int vertical_mode = 0;  // 0=None, 1=Ladder, 2=Zipline
  bool one_handed_zipline = false;
  bool optiwand_active = false;
  std::string optiwand_status;
  std::vector<HudOptiwandTag> optiwand_tags;
  std::string ai_radio_callout;
  bool lobby_scoreboard_open = false;
  int selected_online_mode = 1;  // 0=Coop, 1=Extraction, 2=Domination, 3=SniperDuel
  std::string lobby_room_code = "PE-4812";
  std::vector<HudScoreboardRow> scoreboard_rows;
  std::vector<HudRadioPingMarker> radio_ping_markers;

  // Step 16: Unique-Ability Mobs, Boss Health Bar, Telegraph Warnings, Bestiary Codex & Trophies.
  double psy_lock_progress = 0.0;
  double psy_disorient_alpha = 0.0;
  double emp_disrupt_alpha = 0.0;
  double acid_pool_intensity = 0.0;
  bool mob_boss_active = false;
  std::string mob_boss_name;
  float mob_boss_hp_ratio = 0.0f;
  std::uint8_t mob_boss_phase = 1;
  std::string mob_warning_banner;
  std::size_t alive_mob_count = 0;
  std::size_t active_lair_count = 0;
  std::uint32_t total_mob_trophies = 0;
  double psy_blocker_s = 0.0;
  double anti_shock_s = 0.0;
  std::vector<HudBestiaryRow> bestiary_rows;

  // Step 17: Biomes, Seasons, Region labels & the playable Deep Rift Chasm.
  bool biome_hud_active = false;
  std::string biome_name;              // e.g. "Power Grid Arc"
  std::string biome_region_label;      // e.g. "OLD POWER STATION"
  std::string biome_season_name;       // e.g. "AUTUMN"
  std::uint32_t biome_accent_hex = 0x4ade80u;
  std::uint8_t biome_recommended_squad = 1;
  double biome_gravity_scale = 1.0;
  double biome_snow_cover = 0.0;
  bool biome_in_rift_chasm = false;
  int biome_rift_lairs_cleared = 0;
  int biome_rift_lairs_total = 0;
  std::string biome_warning_banner;
  std::vector<HudBiomeZoneMarker> biome_radar_zones;

  // Step 18: Natural Forest Wildlife, Wind/Scent Compass, Hunting Bag, Venom & Wildlife Codex.
  bool wildlife_hud_active = false;
  double wind_relative_angle_rad = 0.0;  // wind blow direction relative to player look forward (0=tail/downwind, pi=head/upwind)
  double wind_speed_mps = 0.0;
  std::string wind_compass_label;        // e.g. "NE 3.6m/s"
  bool wind_favorable_upwind = true;
  std::size_t alive_wildlife_count = 0;
  std::size_t harvestable_carcass_count = 0;
  double hunting_bag_weight_kg = 0.0;
  std::uint32_t hunting_bag_value_credits = 0;
  std::uint32_t hunting_trophies_carried = 0;
  double venom_intensity = 0.0;          // [0..1] green spider-venom edge vignette
  double ghillie_buff_s = 0.0;           // >0 shows green GHILLIE stealth badge
  std::string hunting_prompt;            // e.g. "[E] FIELD DRESS ROE DEER (PRISTINE)" or "[E] SELL HUNTING HAUL"
  std::string wildlife_warning_banner;   // e.g. "[! BEAR THREAT DISPLAY ! BACK OFF]"
  std::vector<HudBestiaryRow> wildlife_codex_rows;

  // Step 19: Multi-Level Subterranean Dungeon & Tactical Building Telemetry.
  bool dungeon_hud_active = false;
  std::string dungeon_title;
  std::string dungeon_floor_label;
  std::string dungeon_difficulty_label;
  double dungeon_temp_c = 12.0;
  double dungeon_core_temp_c = 37.0;
  double dungeon_suit_battery = 1.0;
  double dungeon_cryo_vignette = 0.0;
  double dungeon_radar_signal = 1.0;
  bool dungeon_radar_online = true;
  bool dungeon_warmed_by_stove = false;
  bool dungeon_build_mode = false;
  std::string dungeon_selected_buildable;
  std::string dungeon_build_hint;
  bool dungeon_ghost_valid = false;
  std::string dungeon_ghost_reason;
  std::uint32_t dungeon_scrap_parts = 0;
  std::uint32_t dungeon_electronics_parts = 0;
  std::uint32_t dungeon_built_count = 0;
  double dungeon_run_timer_s = 0.0;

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
 * Vertical space (px) the Step-17 biome pill occupies in the right HUD column
 * directly under the radar footer. It is exactly `0.0` whenever
 * `biome_hud_active` is false, so every pre-Step-17 layout is unaffected.
 */
[[nodiscard]] double biomeHudPillReserve(const CombatHudState& state) noexcept;

/**
 * Vertical space (px) the Step-18 compact wind & hunting strip occupies in the
 * right HUD column, immediately beneath the Step-17 biome pill. It is exactly
 * `0.0` whenever `wildlife_hud_active` is false, so every pre-Step-18 layout is
 * byte-for-byte unaffected and the right-column widgets below never overlap.
 */
[[nodiscard]] double wildlifeHudPillReserve(const CombatHudState& state) noexcept;

/**
 * Vertical space (px) the Step-19 subterranean dungeon status strip occupies in
 * the right HUD column directly beneath the biome/wildlife strips. Always `0.0`
 * when `dungeon_hud_active` is false so non-dungeon layouts stay unchanged.
 */
[[nodiscard]] double dungeonHudPillReserve(const CombatHudState& state) noexcept;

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
  /** Registers a decoded PNG icon image (`assets/icons/<key>.png`) for HUD drawing. */
  void registerIcon(const std::string& icon_key, const fs::Image& img);
  /** Native helper loading all studio PNG icons from `<assets_dir>/icons/`. */
  void loadIconsFromDirectory(const std::string& icons_dir);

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
  std::unordered_map<std::string, fs::Image> icons_;
#endif
};

}  // namespace shooter::render
