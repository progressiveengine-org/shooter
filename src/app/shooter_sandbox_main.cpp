// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>

#include "adapters/ecosystem_bridges.hpp"
#include "ai/tactical_ai_alife.hpp"
#include "audio/acoustics_env.h"
#include "audio/spatial3d.h"
#include "core/replay_timeline.h"
#include "engine/debug_draw.h"
#include "engine/engine.h"
#include "engine/atmosphere.h"
#include "engine/lighting_gi.h"
#include "engine/renderer.h"
#include "engine/surface_fx.h"
#include "engine/weather.h"
#include "gameplay/cover_and_aperture.hpp"
#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/dev_sandbox_and_anim.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "gameplay/gadgets_and_recon.hpp"
#include "gameplay/hideout_craft_market.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/map_editor_and_gunsmith.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "gameplay/mod_pack.hpp"
#include "gameplay/online_raid_ux.hpp"
#include "gameplay/optics_and_ballistics2.hpp"
#include "gameplay/quests_and_factions.hpp"
#include "gameplay/respawn_and_stealth.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "gameplay/squad_ai_and_contracts.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "gameplay/tactical_movement.hpp"
#include "gameplay/vertical_and_breach.hpp"
#include "gameplay/wildlife_and_hunting.hpp"
#include "gameplay/dungeon_system.hpp"
#include "gameplay/cryo_vault_dungeon.hpp"
#include "gameplay/deep_rift_raid.hpp"
#include "render/dungeon_3d_renderer.hpp"
#include "input/actionmap.h"
#include "net/bitstream.hpp"
#include "net/client_interp.hpp"
#include "net/dedicated_server.hpp"
#include "net/match_replay.hpp"
#include "net/sim_loopback.hpp"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/plat.h"
#include "platform/sdl/sdl_host.h"
#include "render/biome_world_builder.hpp"
#include "render/combat_hud.hpp"
#include "render/third_person_rig.hpp"
#include "render/weapon_viewmodel.hpp"
#include "render/wildlife_3d_renderer.hpp"
#include "spatial/parkhaus_glb.hpp"
#include "spatial/portal_culler.h"

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMouseSensitivity = 0.0022;
constexpr const char* kLocalAccountId = "local_operator";

/// Binocular zoom presets cycled with the mouse wheel or PageUp / PageDown.
constexpr std::array<double, 3> kBinocularZoomLevels{2.0, 4.0, 8.0};

/// Radius of the spawn-pad Safe Zone guard that keeps A-Life bots off the operator.
constexpr double kALifeSpawnSafeRadiusM = 10.0;
/// Wide-angle lens used while the FPV recon drone owns the camera.
constexpr double kDroneFlightFovDeg = 88.0;
/// Stick multiplier applied while `Shift` is held during FPV drone flight.
constexpr double kDroneTurboMultiplier = 1.8;

const char* timePresetClockLabel(fs::env::TimePreset preset) noexcept {
  switch (preset) {
    case fs::env::TimePreset::Dawn:
      return "06:10 DAWN";
    case fs::env::TimePreset::Noon:
      return "13:30 NOON";
    case fs::env::TimePreset::Dusk:
      return "19:20 DUSK";
    case fs::env::TimePreset::Night:
      return "23:15 NIGHT";
  }
  return "13:30 NOON";
}

fs::env::TimePreset nextTimePreset(fs::env::TimePreset cur) noexcept {
  switch (cur) {
    case fs::env::TimePreset::Noon:
      return fs::env::TimePreset::Dusk;
    case fs::env::TimePreset::Dusk:
      return fs::env::TimePreset::Night;
    case fs::env::TimePreset::Night:
      return fs::env::TimePreset::Dawn;
    case fs::env::TimePreset::Dawn:
    default:
      return fs::env::TimePreset::Noon;
  }
}

shooter::gameplay::AmmoType nextAmmoType(shooter::gameplay::AmmoType cur) noexcept {
  // Step 15: the full five-ammo carousel - FMJ -> AP -> HP -> TRACER -> SUBSONIC.
  switch (cur) {
    case shooter::gameplay::AmmoType::FMJ:
      return shooter::gameplay::AmmoType::AP;
    case shooter::gameplay::AmmoType::AP:
      return shooter::gameplay::AmmoType::HP;
    case shooter::gameplay::AmmoType::HP:
      return shooter::gameplay::AmmoType::Tracer;
    case shooter::gameplay::AmmoType::Tracer:
      return shooter::gameplay::AmmoType::Subsonic;
    case shooter::gameplay::AmmoType::Subsonic:
    default:
      return shooter::gameplay::AmmoType::FMJ;
  }
}

void setSdlRelativeMouseMode(bool enabled) {
  if (SDL_Window* win = SDL_GetKeyboardFocus()) {
    (void)SDL_SetWindowRelativeMouseMode(win, enabled);
  } else if (!enabled) {
    (void)SDL_SetWindowRelativeMouseMode(nullptr, false);
  }
}

std::string resolveAssetsDir() {
  namespace fs_path = std::filesystem;
  std::error_code ec;
  const fs_path::path rel{"assets/models/bolt_action_rifle_7_62.glb"};
  if (fs_path::exists(rel, ec)) {
    return "assets";
  }
#ifdef SH_SOURCE_DIR
  const fs_path::path src_assets = fs_path::path(SH_SOURCE_DIR) / "assets";
  if (fs_path::exists(src_assets, ec)) {
    return src_assets.string();
  }
#endif
  return "assets";
}

shooter::render::HudInventoryCell inventoryCellFromLoot(
    const shooter::gameplay::LootItem& item) {
  shooter::render::HudInventoryCell cell{};
  cell.label = item.label;
  cell.quantity = item.quantity;
  cell.value_credits = item.value_credits;
  cell.subtype = item.subtype;
  switch (item.kind) {
    case shooter::gameplay::LootItemKind::AmmoBox:
      cell.category = 0;
      if (item.subtype == 99u ||
          item.label.find("Smoke") != std::string::npos ||
          item.label.find("SMOKE") != std::string::npos) {
        cell.icon_key = "smoke_can";
      } else {
        cell.icon_key = "ammo_box";
      }
      break;
    case shooter::gameplay::LootItemKind::ArmorPlate:
      cell.category = 1;
      cell.icon_key = "armor_plate";
      break;
    case shooter::gameplay::LootItemKind::Medkit:
      cell.category = 2;
      cell.icon_key = "medical_box";
      break;
    case shooter::gameplay::LootItemKind::Attachment: {
      cell.category = 3;
      switch (static_cast<shooter::gameplay::AttachmentKind>(item.subtype)) {
        case shooter::gameplay::AttachmentKind::Suppressor:
          cell.icon_key = "suppressor";
          break;
        case shooter::gameplay::AttachmentKind::RedDotOptic:
          cell.icon_key = "red_dot";
          break;
        case shooter::gameplay::AttachmentKind::Scope4x:
          cell.icon_key = "scope_4x";
          break;
        case shooter::gameplay::AttachmentKind::ExtendedMag:
          cell.icon_key = "ext_mag";
          break;
        case shooter::gameplay::AttachmentKind::VerticalGrip:
          cell.icon_key = "vertical_grip";
          break;
        case shooter::gameplay::AttachmentKind::LaserSight:
          cell.icon_key = "red_dot";
          break;
        default:
          cell.icon_key = "suppressor";
          break;
      }
      break;
    }
    case shooter::gameplay::LootItemKind::ValuableIntel:
    default:
      cell.category = 4;
      if (item.label.find("Gas Mask") != std::string::npos ||
          item.label.find("GAS MASK") != std::string::npos) {
        cell.icon_key = "old_gas_mask";
      } else if (item.label.find("Binocular") != std::string::npos ||
                 item.label.find("BINOCULAR") != std::string::npos) {
        cell.icon_key = "binoculars";
      } else if (item.label.find("Knife") != std::string::npos ||
                 item.label.find("KNIFE") != std::string::npos) {
        cell.icon_key = "fish_knife";
      } else if (item.subtype == 1u) {
        cell.icon_key = "binoculars";
      } else if (item.subtype == 2u) {
        cell.icon_key = "fish_knife";
      } else if (item.subtype == 3u) {
        cell.icon_key = "barrel_explosive";
      } else {
        cell.icon_key = "old_gas_mask";
      }
      break;
  }
  return cell;
}

void synthesizeHitmarkerClip(fs::audio::SpatialAudioEngine& engine,
                             const std::string& name,
                             double freq_a_hz,
                             double freq_b_hz,
                             double duration_s,
                             bool metallic_crunch) {
  if (!engine.initialized()) {
    return;
  }
  constexpr int kSampleRate = 44100;
  const int n = std::max(64, static_cast<int>(std::ceil(duration_s * kSampleRate)));
  fs::AudioBuffer buf =
      engine.context().createBuffer(1, n, static_cast<double>(kSampleRate));
  if (!buf) {
    return;
  }
  std::vector<float> samples(static_cast<std::size_t>(n), 0.0f);
  for (int i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
    const double u = t / std::max(1e-4, duration_s);
    const double env = std::exp(-u * 5.2) * (1.0 - u);
    const double ph_a = 2.0 * kPi * freq_a_hz * t;
    const double ph_b = 2.0 * kPi * freq_b_hz * t;
    double s = 0.55 * std::sin(ph_a) + 0.45 * std::sin(ph_b);
    if (metallic_crunch) {
      // Crisp metallic transient + odd harmonic bite for armor/headshot feedback.
      s += 0.25 * std::sin(ph_a * 2.03) + 0.15 * std::sin(ph_b * 1.47);
      const double noise = ((i * 1103515245u + 12345u) & 0xFFFFu) / 32768.0 - 1.0;
      s += noise * 0.14 * std::exp(-u * 14.0);
    }
    samples[static_cast<std::size_t>(i)] =
        static_cast<float>(std::clamp(s * env * 0.62, -0.92, 0.92));
  }
  buf.copyToChannel(samples, 0, 0);
  engine.registerClip(name, buf);
}

struct EntityHealthSnapshot {
  float health = 100.0f;
  float armor = 50.0f;
  bool alive = true;
};

struct AttachmentPresetDef {
  const char* label;
  const char* hud_summary;
  std::vector<shooter::gameplay::AttachmentKind> attachments;
};

/** Step 17: ASCII upper-case fold used for the biome HUD season chip. */
std::string toUpperAscii(std::string s) {
  for (char& c : s) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return s;
}

/** Step 17: maps a `--season` token onto the four-season biome enum. */
bool parseSeasonToken(const std::string& token,
                      shooter::gameplay::SeasonKind* out) noexcept {
  if (out == nullptr) {
    return false;
  }
  std::string lower = token;
  for (char& c : lower) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  if (lower == "spring") {
    *out = shooter::gameplay::SeasonKind::Spring;
    return true;
  }
  if (lower == "summer") {
    *out = shooter::gameplay::SeasonKind::Summer;
    return true;
  }
  if (lower == "autumn" || lower == "fall") {
    *out = shooter::gameplay::SeasonKind::Autumn;
    return true;
  }
  if (lower == "winter") {
    *out = shooter::gameplay::SeasonKind::Winter;
    return true;
  }
  return false;
}

const std::array<AttachmentPresetDef, 4>& attachmentPresets() {
  static const std::array<AttachmentPresetDef, 4> kPresets = {{
      {"STOCK", "[STOCK]", {}},
      {"SUPP", "[SUPP]", {shooter::gameplay::AttachmentKind::Suppressor}},
      {"SUPP + REDDOT + GRIP",
       "[SUPP + REDDOT + GRIP]",
       {shooter::gameplay::AttachmentKind::Suppressor,
        shooter::gameplay::AttachmentKind::RedDotOptic,
        shooter::gameplay::AttachmentKind::VerticalGrip}},
      {"SCOPE4X + EXTMAG + SUPP",
       "[SCOPE4X + EXTMAG + SUPP]",
       {shooter::gameplay::AttachmentKind::Scope4x,
        shooter::gameplay::AttachmentKind::ExtendedMag,
        shooter::gameplay::AttachmentKind::Suppressor}},
  }};
  return kPresets;
}

std::string toDomKeyCode(const std::string& raw_code, const std::string& raw_key) {
  if (!raw_code.empty()) {
    if (raw_code.rfind("Key", 0) == 0 || raw_code.rfind("Digit", 0) == 0 ||
        raw_code == "Space" || raw_code == "ShiftLeft" || raw_code == "ControlLeft" ||
        raw_code == "Escape" || raw_code == "Enter" || raw_code == "Tab" ||
        raw_code.rfind("Arrow", 0) == 0) {
      return raw_code;
    }
    if (raw_code.rfind("SDL_SCANCODE_", 0) == 0) {
      const std::string suffix = raw_code.substr(13);
      if (suffix.size() == 1 && suffix[0] >= 'A' && suffix[0] <= 'Z') {
        return "Key" + suffix;
      }
      if (suffix.size() == 1 && suffix[0] >= '0' && suffix[0] <= '9') {
        return "Digit" + suffix;
      }
      if (suffix == "ESCAPE") return "Escape";
      if (suffix == "SPACE") return "Space";
      if (suffix == "LSHIFT" || suffix == "SHIFT") return "ShiftLeft";
      if (suffix == "LCTRL" || suffix == "CTRL") return "ControlLeft";
      if (suffix == "RETURN") return "Enter";
      if (suffix == "TAB") return "Tab";
      if (suffix == "UP") return "ArrowUp";
      if (suffix == "DOWN") return "ArrowDown";
      if (suffix == "LEFT") return "ArrowLeft";
      if (suffix == "RIGHT") return "ArrowRight";
      return raw_code;
    }
    return raw_code;
  }
  if (raw_key.size() == 1) {
    const char c = raw_key[0];
    if (c >= 'a' && c <= 'z') {
      return std::string("Key") + static_cast<char>(c - 'a' + 'A');
    }
    if (c >= 'A' && c <= 'Z') {
      return std::string("Key") + c;
    }
    if (c >= '0' && c <= '9') {
      return std::string("Digit") + c;
    }
    if (c == ' ') return "Space";
  }
  return raw_code;
}

struct SandboxApp {
  shooter::spatial::Bvh3D bvh;
  shooter::ShooterPeScene pe_scene;
  shooter::adapters::CalibratedBallisticsAdapter ballistics_adapter;
  shooter::adapters::BodySimRigAdapter rig_adapter;
  shooter::net::AuthoritativeCellWorld server;
  shooter::net::PredictedClient client;
  shooter::net::LoopbackNetChannel c2s_channel;
  shooter::net::LoopbackNetChannel s2c_channel;
  std::unique_ptr<shooter::net::UdpShooterClient> udp_client;
  std::vector<shooter::net::ServerCombatEventsPacket> pending_combat_events;
  std::unique_ptr<fs::audio::SpatialAudioEngine> audio;
  fs::Renderer renderer;
  fs::dom::El canvas;

  shooter::render::CombatHudState hud_state;
  shooter::render::CombatHudRenderer hud;
  bool hud_initialized = false;

  std::string assets_dir = "assets";
  shooter::render::WeaponViewmodelRig viewmodel;
  shooter::gameplay::WorldCombatDirector director;
  shooter::gameplay::PlayerMatchStats match_stats{};
  std::vector<shooter::gameplay::BarrelDetonationEvent> pending_barrel_blasts;
  shooter::net::PlayerStashStore stash_store;
  std::unordered_map<shooter::EntityId, shooter::Vec3> registered_director_bots;

  struct BackpackSlot {
    bool occupied = false;
    bool equipped = false;
    shooter::gameplay::LootItem item{};
  };
  std::array<BackpackSlot, 20> backpack_slots{};
  std::vector<int> visible_backpack_slots;
  shooter::Vec3 spawn_safe_pos{};

  // Mouse cursor tracking for clickable 5x4 Grid Inventory & Stash modal.
  double mouse_x = 640.0;
  double mouse_y = 360.0;

  // Camera recoil & explosion shake state.
  double recoil_pitch_rad = 0.0;
  double recoil_yaw_rad = 0.0;
  double shake_trauma = 0.0;
  double shake_clock_s = 0.0;
  bool prev_local_dead = false;
  bool hitmarker_clips_ready = false;

  // Cached secondary weapon states for 3-slot loadout (Bolt / Carbine / Pistol).
  shooter::weapons::WeaponState cached_carbine_weapon{};
  shooter::weapons::WeaponState cached_pistol_weapon{};
  bool cache_initialized = false;

  // Step 9: 6-weapon loadout cache, laser sight, quests, factions, safe-zone NPCs, debug drawer.
  std::uint16_t selected_weapon_id = 4;  // 4=Bolt, 1=Carbine, 2=Pistol, 5=Shotgun, 6=SMG, 7=Launcher
  std::unordered_map<std::uint16_t, shooter::weapons::WeaponState> cached_weapon_states;
  bool laser_enabled = false;
  shooter::gameplay::QuestJournal quest_journal;
  shooter::gameplay::FactionReputationTracker faction_rep;
  shooter::gameplay::SafeZoneNpcRegistry npc_registry;
  std::uint32_t prev_kills_for_quest = 0;
  bool upper_deck_visited = false;
  fs::DebugDrawer debug_drawer;

  // Step 10: Developer Sandbox Mode (F1 panel, God Mode, Enemy ESP, 3P/Orbit camera,
  // floor weapon pickups, vaultable fences, action animation tester, holster mounts).
  shooter::gameplay::DevSandboxState dev_state;
  shooter::gameplay::WeaponMountLoadout mount_loadout;
  shooter::gameplay::GroundWeaponRegistry ground_weapons;
  shooter::gameplay::PlayerActionAnimController action_anim;
  std::vector<shooter::gameplay::VaultableFence> vault_fences;
  shooter::render::ThirdPersonCharacterRig third_person_rig;
  bool third_person_rig_ready = false;
  double dev_orbit_drag_delta = 0.0;
  bool dev_orbit_dragging = false;
  bool dev_orbit_key_left = false;
  bool dev_orbit_key_right = false;
  std::uint32_t dev_drop_counter_ = 0;
  double dev_fp_camera_dip_m = 0.0;
  double dev_fp_camera_roll_rad = 0.0;
  double dev_walk_phase_rad = 0.0;
  bool dev_jump_suppressed = false;
  double dev_last_drag_x = 0.0;
  bool dev_vault_override_active = false;
  shooter::Vec3 dev_vault_override_pos{};

  shooter::ai::ALifeWorldSimulator alife;
  bool alife_initialized = false;
  bool alife_enabled = true;
  std::size_t last_alife_event_count = 0;

  // Step 11: Dynamic weather, interior portal culling, 3D interactive world,
  // wearable gas mask, 3D Gunsmith inspect workbench, and scenario map editor.
  fs::env::DynamicWeather weather;
  fs::env::WeatherAudioEvent weather_audio{};
  fs::spatial::PortalCuller portal_culler;
  shooter::gameplay::InteractiveWorldSystem interactive_world;
  shooter::gameplay::GasMaskState gas_mask;
  shooter::gameplay::GunsmithInspectState gunsmith_inspect;
  shooter::gameplay::ScenarioMapEditor map_editor;
  std::size_t portal_visible_rooms = 0;
  std::size_t portal_culled_rooms = 0;
  bool gunsmith_dragging = false;
  double gunsmith_last_drag_x = 0.0;
  double gunsmith_last_drag_y = 0.0;
  double hazard_geiger_cooldown_s = 0.0;
  std::vector<std::string> chat_log;
  /// One warm ceiling PointLight per floor, dimmed when that floor breaker is OFF.
  std::vector<fs::LightPtr> floor_lights;
  std::vector<double> floor_light_base_intensity;
  double floor_power_timer_s = 0.0;

  // Step 12: tactical movement (lean/prone/slide/mount/mag check), power-linked
  // security cameras + turrets + raid events, post-FX / GI, surface wetness,
  // and Acoustic Environment 2.0 combat audio.
  shooter::gameplay::TacticalMovementController tactical_move;
  shooter::gameplay::SecurityAndEventsSystem security_events;
  fs::env::PostFxController postfx_ctrl;
  fs::LightingGiPipeline gi_pipeline;
  fs::audio::AcousticZoneProfile zone_profile{};
  std::vector<fs::audio::AcousticDoorObstacle> door_obstacles;
  double acoustic_probe_timer_s = 0.0;
  bool has_roof_overhead = false;
  double roof_clearance_m = 0.0;
  int nearby_wall_hits = 0;
  double footstep_distance_accum_m = 0.0;
  double footstep_cooldown_s = 0.0;
  std::string last_exported_scenario_json;
  std::string launched_glb_name;
  int raid_event_step = 0;
  double interact_hold_s = 0.0;
  bool interact_started_near = false;
  bool lean_right_active = false;
  double control_double_tap_s = 0.0;
  /// Predicted character copy stepped by tactical movement in networked UDP mode.
  shooter::CharacterProxyState tactical_proxy{};

  // Step 13: gadgets (FPV drone, binos/thermal, tripwires, remote C4), 3D
  // replay/killcam timeline, hideout/craft/market economy, and the allied AI
  // squadmate with the multi-stage raid contract and killhouse time-trial.
  shooter::gameplay::GadgetsAndReconSystem gadgets;
  shooter::gameplay::HideoutAndEconomySystem hideout_econ;
  shooter::gameplay::SquadAiAndContractsSystem squad_contracts;
  fs::replay::ReplayTimeline replay_timeline{180.0};
  fs::replay::ReplayPlayback replay_playback;
  fs::replay::ReplayCadence replay_cadence;
  /// Binocular zoom presets cycled with the wheel / PageUp / PageDown.
  std::size_t binocular_zoom_index = 1;
  std::size_t replay_kills_seen = 0;
  std::size_t replay_headshots_seen = 0;
  std::uint32_t replay_airdrop_id_seen = 0;
  bool killcam_auto_entered = false;
  /// Tracer tails captured with each live replay keyframe.
  struct ReplayTracerTail {
    shooter::Vec3 start{};
    shooter::Vec3 end{};
    double t = 0.0;
  };
  std::vector<ReplayTracerTail> replay_recent_tracers;

  /// Mouse look accumulated while the FPV drone owns the aim input.
  double drone_look_dyaw = 0.0;
  double drone_look_dpitch = 0.0;

  // Step 14: tactical cover & window aperture combat (context auto-peek,
  // height-over-bore clearance, close-wall weapon tuck, and blind-fire).
  shooter::gameplay::CoverApertureController cover_ctrl;
  /// Eye origin sampled with the last cover/aperture step (debug ray anchor).
  shooter::Vec3 cover_active_eye{};

  // Step 15: Optics 2.0 (LPVO 1x-6x, 45-degree canted backup sight, calibrated
  // Mil-Dot/BDC reticle, barrel thermal heat, 3D scope glints), vertical traversal
  // (ladders / ziplines), Optiwand snake cam, violent door breaching, Squad AI 2.0
  // radio coordination, and the live online raid lobby / scoreboard / radio pings.
  shooter::gameplay::OpticsBallisticsController optics_ctrl;
  shooter::gameplay::VerticalAndBreachController vertical_ctrl;
  shooter::ai::SquadTacticsCoordinator squad_ai2;
  shooter::gameplay::OnlineRaidUxSystem online_ux;
  std::vector<shooter::gameplay::ScopeGlintSource> active_glints;
  /// True while the Optiwand owns the camera, so movement input is frozen.
  bool optiwand_camera_active = false;

  // Step 16: unique-ability mobs, dynamic lairs, boss phases, trophies & bestiary.
  /// Clean-room PvPvE mob archetype / lair / bestiary controller.
  shooter::gameplay::MobsAndLairsSystem mobs_sys;
  // Step 17: open-world biomes, 4 seasons and the playable Deep Rift Chasm.
  /// Blended biome geography, seasonal modifiers, and Rift raid coordinator.
  shooter::gameplay::BiomeWorldSystem biome_world;
  /// Latest biome fixed tick (portal teleport, environment damage, warning banner).
  shooter::gameplay::BiomeTickOutput last_biome_tick{};
  /// True while `--map world` / `--map biomes` owns the running arena.
  bool is_biome_world_map = false;
  /// Step 19: Multi-Level Subterranean Dungeon & Tactical Building controller.
  shooter::gameplay::DungeonSystem dungeon_sys;
  shooter::gameplay::DungeonTickOutput last_dungeon_tick{};
  bool is_dungeon_map = false;
  bool dungeon_interact_latch = false;
  bool dungeon_bvh_dirty = false;
  std::size_t dungeon_last_built_count = 0;
  /// Guards `populateMobsAndHazards` so an arena rebuild never duplicates lairs.
  bool biome_world_populated = false;
  /// Latches an `[E]` interact tap for the next biome fixed tick (portal pads).
  bool biome_interact_latch = false;
  /// Step 17: authored Arcane portal pads plus their per-pad cooldowns.
  std::vector<shooter::Vec3> editor_arcane_portals;
  std::vector<double> editor_arcane_portal_cooldowns;
  /// Which of the 7 mob kinds the `SPAWN MOB PACK` dev button spawns next.
  int dev_mob_cycle_idx = 0;
  /// Mob bounty credits folded into the live backpack tally until extracted.
  std::uint32_t mob_bounty_credits = 0;
  /// Scratch ledger handed to `sellAllTrophies` so a sale never touches live state.
  std::uint32_t mob_sell_ledger = 0;
  /// Latest mob tick (player damage, telegraphs, boss phase, VFX points).
  shooter::gameplay::MobSystemTickOutput mob_tick{};
  /// Optical-device scan cadence so a held optic does not re-scan every frame.
  double mob_scan_cooldown_s = 0.0;
  /// AegisBreacher strobe blind, composed with the tactical flashbang whiteout.
  double mob_strobe_flash_alpha = 0.0;
  /// Gravity-pull acceleration queued by the Behemoth for the next fixed tick.
  shooter::Vec3 mob_gravity_pull{};
  double mob_shockwave_vfx_cooldown_s = 0.0;
  /// Monotonic clock used to derive the mob damage-direction bearing.
  double mob_clock_s = 0.0;

  // Step 18: natural forest wildlife, wind & scent stealth, tracking, hunting bag,
  // venom, ghillie buffs and the wildlife codex.
  /// Clean-room wildlife ecology / scent / tracking / harvest controller.
  shooter::gameplay::WildlifeAndHuntingSystem wildlife_sys;
  /// 3D animal rigs, pug-mark track meshes and carcass harvest rings.
  shooter::render::Wildlife3DRenderer wildlife_renderer;
  /// Latest wildlife fixed tick (damage, venom, wind, prompts, warnings).
  shooter::gameplay::WildlifeTickOutput last_wildlife_tick{};
  /// Optical-device wildlife scan cadence (binos / drone / optiwand).
  double wildlife_scan_cooldown_s = 0.0;
  /// Speed multiplier published by the Step-18 hunting bag, consumed by the input
  /// builder so a heavy haul actually slows the operator down.
  double wildlife_encumbrance_scale = 1.0;

  // Step-4/5 gameplay & ecosystem modules.
  fs::input::ActionMap action_map;
  shooter::gameplay::PlayerInventory inventory;
  shooter::gameplay::WorldLootRegistry loot_registry;
  shooter::gameplay::GameModeController game_modes;
  shooter::gameplay::ModPack active_mod_pack =
      shooter::gameplay::ModPackLoader::makeDefaultPack();
  shooter::net::SnapshotInterpolator interpolator;
  shooter::gameplay::SquadCoordinator squad;
  shooter::gameplay::TacticalUtilitySystem tactical;
  shooter::Vec3 friendly_member_pos{};
  float local_stamina = 100.0f;
  shooter::gameplay::GameModeKind initial_mode = shooter::gameplay::GameModeKind::Domination;
  bool use_parkhaus = false;
  bool use_baunatal = false;
  bool use_custom_glb = false;
  shooter::spatial::ParkhausArenaInfo parkhaus_info;
  std::vector<shooter::Vec3> capture_zone_positions;
  std::vector<shooter::Vec3> loot_drop_positions;
  shooter::Vec3 extraction_zone_position{};

  std::size_t attachment_preset_idx = 0;
  shooter::weapons::WeaponSpec active_primary_spec =
      shooter::weapons::presetBoltRifle762();
  shooter::gameplay::WeaponLoadoutModifiers active_loadout_mods{};

  // Step-8 systems: Day/Night sky dome, weapon flashlight, NVG, ballistics, economy, mail, respawn.
  fs::env::DayNightSky day_night;
  fs::env::BeamSpotlightRig flashlight;
  fs::env::TimePreset current_time_preset = fs::env::TimePreset::Noon;
  bool flashlight_on = false;
  bool nvg_enabled = false;
  shooter::gameplay::AmmoType ammo_type = shooter::gameplay::AmmoType::FMJ;
  int zeroing_index = 1;  // 100 m default
  double zeroing_pitch_offset_rad = 0.0;
  double recent_shot_timer_s = 0.0;
  shooter::gameplay::TraderService trader;
  shooter::gameplay::WarehouseRegistry warehouses;
  shooter::gameplay::WorldCrateRegistry crate_registry;
  shooter::gameplay::ParcelMailBox mail_box;
  shooter::gameplay::GunsmithService gunsmith;
  shooter::gameplay::RespawnSystem respawn;
  std::uint32_t wallet_credits = 500;
  std::uint32_t safe_camp_beacon_id = 0;
  std::uint32_t clinic_beacon_id = 0;
  std::uint32_t rally_beacon_id = 0;
  std::string player_callsign = "OPERATOR";
  std::vector<std::string> pending_key_taps;
  int pending_respawn_slot = 0;
  bool downed_medic_called = false;

  shooter::EntityId local_player_id = shooter::kInvalidEntityId;
  std::uint32_t sim_tick = 1;
  double sim_time_s = 0.0;
  double accum_s = 0.0;
  double last_frame_ms = -1.0;
  double title_timer_s = 0.0;
  double fps_ema = 60.0;

  std::uint16_t emulated_rtt_ms = 0;
  bool show_hitboxes = false;
  bool escape_requested = false;

  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;

  std::size_t total_impacts = 0;
  std::size_t total_character_hits = 0;
  std::size_t total_penetrations = 0;
  std::size_t total_ricochets = 0;
  std::size_t total_detonations = 0;

  std::unordered_map<shooter::EntityId, EntityHealthSnapshot> prev_entity_health;
  float prev_local_health = 100.0f;
  double damage_flash_cooldown_s = 0.0;

  void recomputeZeroingPitch() {
    const std::uint32_t idx = static_cast<std::uint32_t>(
        ((zeroing_index % 4) + 4) % 4);
    const double dist_m = shooter::gameplay::kZeroingDistancesM[idx];
    zeroing_pitch_offset_rad = shooter::gameplay::computeZeroingPitchRad(
        active_primary_spec, ammo_type, dist_m, 9.81);
    hud_state.zeroing_m = dist_m;
  }

  void cycleZeroing(int delta) {
    zeroing_index = (((zeroing_index + delta) % 4) + 4) % 4;
    recomputeZeroingPitch();
    hud_state.pushKillFeed("[ALL] OPTIC ZEROING: " +
                           std::to_string(static_cast<int>(std::lround(hud_state.zeroing_m))) +
                           "M");
    play2dUiChime("hm_body", 0.55);
  }

  void cycleAmmoType() {
    ammo_type = nextAmmoType(ammo_type);
    hud_state.ammo_type_label = shooter::gameplay::ammoTypeLabel(ammo_type);
    rebuildPrimarySpecFromInventory();
    hud_state.pushKillFeed(std::string("[ALL] AMMO TYPE: ") + hud_state.ammo_type_label);
    play2dUiChime("hm_body", 0.55);
  }

  void applyTimePreset(fs::env::TimePreset preset) {
    current_time_preset = preset;
    day_night.setPreset(preset);
    hud_state.time_of_day_label = timePresetClockLabel(preset);
    hud_state.pushKillFeed(std::string("[ALL] TIME OF DAY: ") +
                           timePresetClockLabel(preset));
  }

  void toggleFlashlight() {
    flashlight_on = !flashlight_on;
    flashlight.setEnabled(flashlight_on);
    hud_state.flashlight_on = flashlight_on;
    hud_state.pushKillFeed(flashlight_on ? "[ALL] FLASHLIGHT: ON"
                                         : "[ALL] FLASHLIGHT: OFF");
    play2dUiChime("hm_body", 0.55);
  }

  void toggleNvg() {
    nvg_enabled = !nvg_enabled;
    hud_state.nvg_enabled = nvg_enabled;
    hud_state.pushKillFeed(nvg_enabled ? "[ALL] NVG: ON" : "[ALL] NVG: OFF");
    play2dUiChime("hm_body", 0.55);
  }

  void toggleLaser() {
    laser_enabled = !laser_enabled;
    hud_state.laser_enabled = laser_enabled;
    hud_state.pushKillFeed(laser_enabled ? "[ALL] LASER SIGHT: ON"
                                         : "[ALL] LASER SIGHT: OFF");
    play2dUiChime("hm_body", 0.55);
  }

  void switchToWeapon(std::uint16_t weapon_id) {
    if (weapon_id == selected_weapon_id) {
      return;
    }
    const shooter::weapons::WeaponSpec& spec =
        shooter::weapons::findWeaponPreset(weapon_id);
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id != local_player_id) {
        continue;
      }
      if (slot.is_bot) {
        break;
      }
      if (slot.primary_weapon.weapon_id != 0u) {
        cached_weapon_states[slot.primary_weapon.weapon_id] = slot.primary_weapon;
      }
      auto it = cached_weapon_states.find(weapon_id);
      if (it == cached_weapon_states.end()) {
        std::uint16_t reserve = 120;
        switch (weapon_id) {
          case 4:
            reserve = 40;
            break;
          case 5:
            reserve = 32;
            break;
          case 7:
            reserve = 6;
            break;
          case 2:
            reserve = 60;
            break;
          case 1:
          case 6:
          default:
            reserve = 120;
            break;
        }
        const shooter::weapons::WeaponState fresh =
            shooter::weapons::makeInitialWeaponState(spec, reserve);
        it = cached_weapon_states.emplace(weapon_id, fresh).first;
      }
      slot.primary_weapon = it->second;
      slot.active_slot = 0;
      selected_weapon_id = weapon_id;
      break;
    }
    rebuildPrimarySpecFromInventory();
    hud_state.pushKillFeed("WEAPON: " + std::string(spec.name));
    play2dUiChime("hm_body", 0.55);
  }

  void cycleWeapon(int delta) {
    static constexpr std::uint16_t kOrder[6] = {4, 1, 2, 5, 6, 7};
    int cur_idx = 0;
    for (int i = 0; i < 6; ++i) {
      if (kOrder[i] == selected_weapon_id) {
        cur_idx = i;
        break;
      }
    }
    const int next_idx = ((cur_idx + delta) % 6 + 6) % 6;
    switchToWeapon(kOrder[next_idx]);
  }

  void notifyQuestProgress(shooter::gameplay::QuestObjectiveKind kind,
                           std::uint32_t delta) {
    if (delta == 0u) {
      return;
    }
    const std::size_t completed = quest_journal.recordProgress(kind, delta);
    if (completed > 0u) {
      hud_state.pushKillFeed("[QUEST] CONTRACT COMPLETE - CLAIM IN QUESTS TAB");
      play2dUiChime("hm_kill", 0.85);
    }
  }

  void setupStep9Systems(const shooter::Vec3& spawn_pos) {
    if (pe_scene.scene) {
      debug_drawer.attachToScene(pe_scene.scene);
      debug_drawer.setEnabled(false);
      debug_drawer.beginFrame();
      debug_drawer.flush();
    }
    npc_registry.spawnDefaultCampNpcs(spawn_pos);
    quest_journal.loadDefaultContracts();
    faction_rep.reset();
    laser_enabled = false;
    hud_state.laser_enabled = false;
    prev_kills_for_quest = 0;
    upper_deck_visited = false;
    cached_weapon_states.clear();
    cached_weapon_states[4] =
        shooter::weapons::makeInitialWeaponState(
            shooter::weapons::presetBoltRifle762(), 40);
    cached_weapon_states[1] =
        shooter::weapons::makeInitialWeaponState(
            shooter::weapons::presetCarbine556(), 120);
    cached_weapon_states[2] =
        shooter::weapons::makeInitialWeaponState(
            shooter::weapons::presetPistol9mm(), 60);
    cached_weapon_states[5] =
        shooter::weapons::makeInitialWeaponState(
            shooter::weapons::presetShotgun12g(), 32);
    cached_weapon_states[6] =
        shooter::weapons::makeInitialWeaponState(
            shooter::weapons::presetSmg9mm(), 120);
    cached_weapon_states[7] =
        shooter::weapons::makeInitialWeaponState(
            shooter::weapons::presetGrenadeLauncher40mm(), 6);
    selected_weapon_id = 4;
    syncStep8UiLists();
  }

  /** Maps a holster socket to the Dev Panel button index (1=BackLeft .. 4=ChestRig). */
  static int devMountSlotIndex(shooter::gameplay::WeaponMountSlot slot) noexcept {
    switch (slot) {
      case shooter::gameplay::WeaponMountSlot::BackLeft:
        return 1;
      case shooter::gameplay::WeaponMountSlot::BackRight:
        return 2;
      case shooter::gameplay::WeaponMountSlot::BackpackSide:
        return 3;
      case shooter::gameplay::WeaponMountSlot::ChestRig:
        return 4;
      case shooter::gameplay::WeaponMountSlot::ActiveHands:
      default:
        return 1;
    }
  }

  /**
   * Step 10: instantiates Developer Sandbox state, holster mount loadout, ground
   * weapons, action animation controller, and waist-high vaultable test fences.
   *
   * Runs BEFORE `setupStep8Systems` so the fence collision triangles are already in
   * the world BVH when the tactical NavMesh is generated.
   */
  void setupStep10Systems(const shooter::Vec3& spawn_pos) {
    dev_state = shooter::gameplay::DevSandboxState{};
    mount_loadout.initDefault();
    action_anim.reset();
    dev_state.time_scale = 1.0;
    dev_state.third_person = false;
    dev_state.free_orbit_cam = false;
    dev_fp_camera_dip_m = 0.0;
    dev_fp_camera_roll_rad = 0.0;
    dev_orbit_dragging = false;
    dev_walk_phase_rad = 0.0;
    dev_jump_suppressed = false;
    dev_vault_override_active = false;
    dev_vault_override_pos = shooter::Vec3{};

    // Two waist-high test fences right next to the spawn point.
    vault_fences.clear();
    vault_fences.push_back(shooter::gameplay::VaultableFence{
        1u, spawn_pos + shooter::Vec3{0.0, 0.52, -5.0}, shooter::Vec3{2.2, 0.52, 0.14}});
    vault_fences.push_back(shooter::gameplay::VaultableFence{
        2u, spawn_pos + shooter::Vec3{5.5, 0.52, -3.5}, shooter::Vec3{2.2, 0.52, 0.14}});

    // Append the fence collision triangles into the world BVH and rebuild it.
    std::vector<shooter::spatial::Triangle> tris = bvh.triangles();
    for (const auto& fence : vault_fences) {
      shooter::gameplay::appendVaultableFenceTriangles(
          tris, fence, 9100u + static_cast<shooter::EntityId>(fence.fence_id));
    }
    bvh.build(std::move(tris));

    // Floor weapons for [F] pickup testing.
    ground_weapons.spawnDefaultTestWeapons(spawn_pos);

    // Third-person operator rig with live holster sockets, ground weapons, fences.
    third_person_rig_ready = false;
    if (pe_scene.scene) {
      third_person_rig.init(pe_scene.scene);
      third_person_rig_ready = third_person_rig.isInitialized();
      if (third_person_rig_ready) {
        third_person_rig.syncVaultFences(vault_fences);
        third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
      }
    }
    hud_state.pushKillFeed("[DEV] SANDBOX READY - [F1] PANEL  [F5] 1P/3P");
  }

  /** Creates one warm ceiling PointLight per floor and dims them from breaker state. */
  void setupFloorPowerLights(const shooter::Vec3& spawn_pos) {
    floor_lights.clear();
    floor_light_base_intensity.clear();
    if (!pe_scene.scene) {
      return;
    }
    struct FloorLamp {
      double y_offset_m;
      double base_intensity;
      fs::Color color;
    };
    const std::array<FloorLamp, 2> lamps = {{
        {2.60, 26.0, fs::Color(0xFFE0B4)},
        {5.90, 22.0, fs::Color(0xFFD9A8)},
    }};
    for (const FloorLamp& lamp : lamps) {
      fs::LightPtr light = fs::pointLight(lamp.color, lamp.base_intensity, 26.0, 2.0);
      if (!light) {
        continue;
      }
      light->position.set(spawn_pos.x, spawn_pos.y + lamp.y_offset_m, spawn_pos.z - 6.0);
      light->castShadow = false;
      pe_scene.scene->add(light);
      floor_lights.push_back(light);
      floor_light_base_intensity.push_back(lamp.base_intensity);
    }
  }

  /** Applies floor breaker power state onto the ceiling PointLight intensities. */
  void applyFloorBreakerLighting() {
    const auto& breakers = interactive_world.breakers();
    for (std::size_t i = 0; i < floor_lights.size(); ++i) {
      const fs::LightPtr& light = floor_lights[i];
      if (!light) {
        continue;
      }
      const double base = (i < floor_light_base_intensity.size())
                              ? floor_light_base_intensity[i]
                              : 24.0;
      // Match each lamp to its authored breaker by floor index when available.
      bool powered = true;
      for (const auto& breaker : breakers) {
        if (breaker.floor_index == static_cast<int>(i)) {
          powered = breaker.power_on;
          break;
        }
      }
      light->intensity = powered ? base : base * 0.06;
      light->visible = true;
    }
  }

  /**
   * Step 11: builds dynamic weather, a 3-room multi-floor portal graph linked to
   * the interactive world door portal ids (10/20), respawns the authored props,
   * and resets the gas mask, gunsmith workbench, and scenario editor state.
   */
  void setupStep11Systems(const shooter::Vec3& spawn_pos) {
    // --- Dynamic weather (rain streaks, fog modulation, lightning + thunder). ---
    weather.setPreset(fs::env::WeatherPreset::Clear);
    weather_audio = fs::env::WeatherAudioEvent{};
    if (pe_scene.scene) {
      weather.attachToScene(pe_scene.scene);
    }
    hud_state.weather_label = weather.presetName();

    // --- Portal culler: three linked room cells across two floors. ---
    portal_culler.clear();
    const double bx = spawn_pos.x;
    const double by = spawn_pos.y;
    const double bz = spawn_pos.z;
    portal_culler.addRoom(
        1u,
        fs::Box3(fs::Vector3(bx - 16.0, by - 1.0, bz - 14.0),
                 fs::Vector3(bx + 16.0, by + 3.2, bz + 14.0)),
        "LOBBY");
    portal_culler.addRoom(
        2u,
        fs::Box3(fs::Vector3(bx - 16.0, by - 1.0, bz - 34.0),
                 fs::Vector3(bx + 16.0, by + 3.2, bz - 14.0)),
        "ARMORY");
    portal_culler.addRoom(
        3u,
        fs::Box3(fs::Vector3(bx - 16.0, by + 3.2, bz - 14.0),
                 fs::Vector3(bx + 16.0, by + 7.4, bz + 14.0)),
        "UPPER DECK");

    // Portal 10 = SECURITY DOOR (LOBBY <-> ARMORY), portal 20 = ARMORY DOOR.
    fs::spatial::PortalGate security_gate{};
    security_gate.portal_id = 10;
    security_gate.room_a = 1u;
    security_gate.room_b = 2u;
    security_gate.center = fs::Vector3(bx - 3.8, by + 1.1, bz - 14.0);
    security_gate.right = fs::Vector3(1.0, 0.0, 0.0);
    security_gate.up = fs::Vector3(0.0, 1.0, 0.0);
    security_gate.half_width = 1.1;
    security_gate.half_height = 1.2;
    security_gate.open = true;
    portal_culler.addPortal(security_gate);

    fs::spatial::PortalGate armory_gate{};
    armory_gate.portal_id = 20;
    armory_gate.room_a = 1u;
    armory_gate.room_b = 2u;
    armory_gate.center = fs::Vector3(bx + 3.8, by + 1.1, bz - 14.0);
    armory_gate.right = fs::Vector3(1.0, 0.0, 0.0);
    armory_gate.up = fs::Vector3(0.0, 1.0, 0.0);
    armory_gate.half_width = 1.1;
    armory_gate.half_height = 1.2;
    armory_gate.open = false;
    portal_culler.addPortal(armory_gate);

    // Upper-deck stair gap portal (always open, not door linked).
    fs::spatial::PortalGate stair_gate{};
    stair_gate.portal_id = 30;
    stair_gate.room_a = 1u;
    stair_gate.room_b = 3u;
    stair_gate.center = fs::Vector3(bx, by + 3.2, bz - 4.0);
    stair_gate.right = fs::Vector3(1.0, 0.0, 0.0);
    stair_gate.up = fs::Vector3(0.0, 1.0, 0.0);
    stair_gate.half_width = 2.0;
    stair_gate.half_height = 1.4;
    stair_gate.open = true;
    portal_culler.addPortal(stair_gate);

    portal_visible_rooms = 0;
    portal_culled_rooms = 0;

    // --- 3D doors, floor breakers, and hazard pockets. ---
    interactive_world.clear();
    interactive_world.grantKeycard(101u);
    interactive_world.spawnDefaultProps(spawn_pos);
    pe_scene.syncInteractiveWorld(interactive_world, 0.0);
    setupFloorPowerLights(spawn_pos);
    applyFloorBreakerLighting();

    // --- Wearable respirator, 3D gunsmith workbench, scenario map editor. ---
    gas_mask = shooter::gameplay::GasMaskState{};
    gas_mask.owned = true;
    gas_mask.equipped = false;
    gas_mask.filter_ratio = 1.0;
    hud_state.gas_mask_on = false;
    hud_state.gas_mask_filter = 1.0;
    hud_state.hazard_intensity = 0.0;
    hud_state.hazard_label.clear();

    gunsmith_inspect = shooter::gameplay::GunsmithInspectState{};
    gunsmith_inspect.resetView();
    hud_state.gunsmith_inspect_open = false;
    gunsmith_dragging = false;
    gunsmith_last_drag_x = 0.0;
    gunsmith_last_drag_y = 0.0;

    map_editor.clear();
    map_editor.setEnabled(false);
    map_editor.setBrush(shooter::gameplay::ScenarioPropKind::ExplosiveBarrel);
    hud_state.map_editor_open = false;
    hud_state.map_editor_brush = shooter::gameplay::scenarioPropKindName(
        shooter::gameplay::ScenarioPropKind::ExplosiveBarrel);
    hud_state.map_editor_count = 0;
    hud_state.chat_lines.clear();
    chat_log.clear();
    hazard_geiger_cooldown_s = 0.0;

    hud_state.pushKillFeed("[STEP 11] WEATHER [F6] MASK [F7] GUNSMITH [F2] EDITOR [F3]");
  }

  /**
   * Step 12: wires tactical movement, power-linked security hardware, the rooftop
   * raid event pad, PBR surface wetness on the static world meshes, the post-FX
   * preset controller, and Acoustic Environment 2.0 combat clips.
   *
   * Runs after `setupStep11Systems` so the arena BVH, interactive doors, and
   * weather front are already authored.
   */
  void setupStep12Systems(const shooter::Vec3& spawn_pos) {
    // --- Tactical movement: lean, prone, sprint-slide, bipod mount, mag check. ---
    tactical_move.reset();
    hud_state.lean_amount = 0.0;
    hud_state.prone_active = false;
    hud_state.slide_active = false;
    hud_state.weapon_mounted = false;
    hud_state.mag_check_text.clear();
    hud_state.mag_check_alpha = 0.0;
    lean_right_active = false;
    interact_hold_s = 0.0;

    // --- Security cameras, auto turrets, and the rooftop airdrop pad. ---
    std::vector<double> floor_ys;
    if (use_parkhaus && !parkhaus_info.floor_y_m.empty()) {
      floor_ys = parkhaus_info.floor_y_m;
    } else {
      floor_ys = {spawn_pos.y, spawn_pos.y + 3.85, spawn_pos.y + 6.85};
    }
    const shooter::Vec3 rooftop_pos =
        use_parkhaus ? parkhaus_info.extraction_zone
                     : shooter::Vec3{spawn_pos.x, spawn_pos.y + 6.85,
                                     spawn_pos.z - 18.0};

    // --- Step 14: fortified tactical window frames with sills, jambs, and lintels. ---
    cover_ctrl.reset();
    cover_active_eye =
        shooter::Vec3{spawn_pos.x, spawn_pos.y + 1.62, spawn_pos.z};
    std::vector<shooter::spatial::Triangle> window_tris;
    cover_ctrl.spawnDefaultTacticalWindows(spawn_pos, floor_ys, window_tris,
                                          &director);
    if (!window_tris.empty()) {
      // Rebuild the collision BVH with the window geometry appended so bullets,
      // camera probes, and every cover query see each sill, jamb, and lintel.
      std::vector<shooter::spatial::Triangle> arena_tris = bvh.triangles();
      arena_tris.insert(arena_tris.end(), window_tris.begin(), window_tris.end());
      bvh.build(std::move(arena_tris));
    }
    pe_scene.syncTacticalWindows(cover_ctrl.windows());
    hud_state.cover_active = false;
    hud_state.cover_auto_peeking = false;
    hud_state.cover_braced = false;
    hud_state.blind_fire_active = false;
    hud_state.cover_badge.clear();
    hud_state.cover_prompt.clear();
    hud_state.bore_blocked = false;
    hud_state.bore_block_screen_x = 0.0;
    hud_state.bore_block_screen_y = 0.0;
    hud_state.weapon_tuck_alpha = 0.0;

    char cover_buf[160];
    std::snprintf(cover_buf, sizeof(cover_buf),
                  "[STEP 14] COVER/APERTURE | WINDOW FRAMES %zu | SILL/JAMB TRIS %zu | ALT+LMB BLIND-FIRE",
                  cover_ctrl.windows().size(), window_tris.size());
    hud_state.pushKillFeed(cover_buf);
    std::printf("[sh_sandbox] step14 tactical windows: frames=%zu sill_jamb_tris=%zu bvh_tris=%zu\n",
                cover_ctrl.windows().size(), window_tris.size(),
                bvh.triangles().size());

    security_events.clear();
    security_events.spawnDefaultSecurity(spawn_pos, floor_ys, rooftop_pos);
    pe_scene.syncSecurityAndEvents(security_events, 0.0);
    raid_event_step = 0;
    hud_state.raid_event_banner.clear();
    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();

    // --- PBR surface wetness on every static world surface (micro-relief patch). ---
    const std::size_t wet_surfaces = pe_scene.initWetnessSurfaces(true);
    hud_state.surface_wetness = 0.0;

    // --- Post-FX controller starts in the stock CLASSIC preset. ---
    postfx_ctrl.setPreset(fs::env::PostFxPreset::Classic);
    hud_state.postfx_label = postfx_ctrl.presetName();

    // --- Acoustic Environment 2.0: extended combat clips + rooftop default zone. ---
    door_obstacles.clear();
    acoustic_probe_timer_s = 0.0;
    has_roof_overhead = false;
    roof_clearance_m = 0.0;
    nearby_wall_hits = 0;
    zone_profile =
        fs::audio::classifyAcousticEnvironment(false, 0.0, 0);
    hud_state.acoustic_zone_label = zone_profile.label;
    if (audio && audio->initialized()) {
      fs::audio::registerExtendedCombatClips(*audio);
      fs::audio::applyAcousticZoneToEngine(*audio, zone_profile);
    }
    // Prime the door-blocker list so the very first combat event already honors
    // closed security doors on the occlusion path.
    rebuildDoorObstacles();

    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "[STEP 12] [F4] POST-FX %s | [F8] RAID EVENT | CAM x%zu / TUR x%zu | WET SURFACES %zu",
                  postfx_ctrl.presetName(), hud_state.active_cameras,
                  hud_state.active_turrets, wet_surfaces);
    hud_state.pushKillFeed(buf);
    hud_state.custom_glb_name = launched_glb_name;

    // --- Step 15: Optics 2.0, vertical traversal rig, Squad AI 2.0, online raid UX. ---
    optics_ctrl.reset();
    squad_ai2.clear();
    online_ux.reset(use_baunatal
                        ? std::string("BAUNATAL ZOB")
                        : (use_custom_glb
                               ? std::string("CUSTOM GLB")
                               : (use_parkhaus
                                      ? std::string("PARKHAUS")
                                      : (is_biome_world_map
                                             ? std::string("WORLD BIOMES & RIFT")
                                             : std::string("RANGE")))));
    active_glints.clear();
    optiwand_camera_active = false;
    // Step 17: the biome world ships its own Rift Chasm cliff ladders and abyss
    // ziplines, so the generic range rig must never overwrite them.
    if (!is_biome_world_map) {
      vertical_ctrl.clear();
      vertical_ctrl.spawnDefaultVerticalRig(spawn_pos, floor_ys);
    }
    pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
    hud_state.lpvo_zoom = optics_ctrl.state().current_zoom;
    hud_state.canted_sight_active = false;
    hud_state.barrel_heat = 0.0;
    hud_state.subsonic_ammo = false;
    hud_state.reticle_drops.clear();
    hud_state.vertical_mode = 0;
    hud_state.one_handed_zipline = false;
    hud_state.optiwand_active = false;
    hud_state.optiwand_status.clear();
    hud_state.optiwand_tags.clear();
    hud_state.ai_radio_callout.clear();
    hud_state.lobby_scoreboard_open = false;
    hud_state.selected_online_mode =
        static_cast<int>(online_ux.lobby().selected_mode);
    hud_state.lobby_room_code = online_ux.lobby().room_code;
    hud_state.scoreboard_rows.clear();
    hud_state.radio_ping_markers.clear();

    {
      char s15_buf[208];
      std::snprintf(s15_buf, sizeof(s15_buf),
                    "[STEP 15] LADDER x%zu ZIPLINE x%zu | [WHEEL/PGUP/PGDN] LPVO | "
                    "[T ADS] CANTED | [U] OPTIWAND | [F12] LOBBY",
                    vertical_ctrl.ladders().size(), vertical_ctrl.ziplines().size());
      hud_state.pushKillFeed(s15_buf);
    }
    std::printf("[sh_sandbox] step15 rig: ladders=%zu ziplines=%zu glints=%zu\n",
                vertical_ctrl.ladders().size(), vertical_ctrl.ziplines().size(),
                active_glints.size());

    // --- Step 16: mobs, dynamic lairs, boss phases, trophies & bestiary codex. ---
    setupStep16Mobs(spawn_pos, floor_ys);
    // --- Step 18: natural forest wildlife, wind & scent, tracking, hunting. ---
    setupStep18Wildlife(spawn_pos);
  }

  /**
   * Step 16: seeds the mob controller for the active arena.
   *
   * The permanent Safe Zone guard keeps every rogue mob, debris chunk, and boss
   * shockwave out of the spawn pad, then `initForArena` authors three multi-floor
   * nests plus the initial roaming pack. In `LAIR PURGE` the nests start hot, so
   * the lobby's fifth mode is immediately a lair-clear objective instead of a
   * quiet patrol map.
   */
  void setupStep16Mobs(const shooter::Vec3& spawn_pos,
                       const std::vector<double>& floor_ys) {
    mobs_sys.clear();
    mobs_sys.setSafeZoneGuard(spawn_pos, 10.5);
    if (is_biome_world_map) {
      // Step 17: biome-native lairs, roaming guards, Rift raid bosses and hazards.
      mobs_sys.setSafeZoneGuard(oakridgeVillageCenter(), 24.0);
      populateBiomeWorldMobs();
    } else {
      mobs_sys.initForArena(
          spawn_pos, floor_ys,
          online_ux.lobby().selected_mode == shooter::gameplay::OnlineMatchMode::LairPurge);
    }
    dev_mob_cycle_idx = 0;
    mob_bounty_credits = 0u;
    mob_scan_cooldown_s = 0.0;
    mob_strobe_flash_alpha = 0.0;
    mob_gravity_pull = shooter::Vec3{};
    mob_shockwave_vfx_cooldown_s = 0.0;
    mob_tick = shooter::gameplay::MobSystemTickOutput{};

    // Clear every Step-16 HUD field so stale values never survive an arena swap.
    hud_state.psy_lock_progress = 0.0;
    hud_state.psy_disorient_alpha = 0.0;
    hud_state.emp_disrupt_alpha = 0.0;
    hud_state.acid_pool_intensity = 0.0;
    hud_state.mob_boss_active = false;
    hud_state.mob_boss_name.clear();
    hud_state.mob_boss_hp_ratio = 0.0f;
    hud_state.mob_boss_phase = 1;
    hud_state.mob_warning_banner.clear();
    hud_state.alive_mob_count = mobs_sys.aliveMobCount();
    hud_state.active_lair_count = mobs_sys.activeLairCount();
    hud_state.total_mob_trophies = mobs_sys.totalTrophyCount();
    hud_state.psy_blocker_s = 0.0;
    hud_state.anti_shock_s = 0.0;
    hud_state.bestiary_rows.clear();

    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, 0.016);

    char mob_buf[208];
    std::snprintf(mob_buf, sizeof(mob_buf),
                  "[STEP 16] MOB LAIRS %zu | MOBS %zu | [F1] SPAWN MOB/BOSS | "
                  "[9/0/U] SCAN | TAB 8 BESTIARY",
                  mobs_sys.activeLairCount(), mobs_sys.aliveMobCount());
    hud_state.pushKillFeed(mob_buf);
    if (is_biome_world_map) {
      // Step 17: the open-world biome map advertises its season hotkey and the
      // playable Deep Rift Chasm raid floor on spawn.
      char biome_buf[208];
      std::snprintf(biome_buf, sizeof(biome_buf),
                    "[STEP 17] %s | SEASON %s | [HOME] CYCLE SEASON | RIFT Y=-14m | "
                    "LADDERS %zu ZIPLINES %zu",
                    hud_state.biome_name.empty()
                        ? "WORLD BIOMES"
                        : hud_state.biome_name.c_str(),
                    shooter::gameplay::seasonKindName(biome_world.season()),
                    vertical_ctrl.ladders().size(), vertical_ctrl.ziplines().size());
      hud_state.pushKillFeed(biome_buf);
    }
    std::printf("[sh_sandbox] step16 mobs: lairs=%zu mobs=%zu trophies=%u\n",
                mobs_sys.activeLairCount(), mobs_sys.aliveMobCount(),
                mobs_sys.totalTrophyCount());
  }

  /**
   * Step 18: seeds the natural forest wildlife layer for the active arena.
   *
   * On the open-world biome map the species arrive in their native Step-17
   * biomes through `initForBiomeWorld`, which also installs the permanent Village
   * safe-zone guard and the open Deep Rift exclusion footprint. Every other arena
   * gets the compact three-species subset so a hunt is always reachable, plus the
   * same spawn-pad safe-zone guard the mob layer uses. The 3D rig renderer is
   * attached to the live scene in both cases.
   */
  void setupStep18Wildlife(const shooter::Vec3& spawn_pos) {
    if (pe_scene.scene && !wildlife_renderer.isInitialized()) {
      wildlife_renderer.init(pe_scene.scene);
      wildlife_renderer.loadWildlifeModelsFromDir("assets/models/wildlife");
    }
    if (is_biome_world_map) {
      wildlife_sys.initForBiomeWorld(biome_world);
    } else {
      // Non-open-world arenas start clean and get a compact three-species subset.
      // `clear()` wipes any animal, track and haul left by a previous arena, then the
      // guard keeps the deer off the spawn pad.
      wildlife_sys.clear();
      wildlife_sys.setSafeZoneGuard(spawn_pos, 12.0);
      wildlife_sys.initForCompactArena(spawn_pos);
    }
    // A steady opening breeze: the scent compass is live from the first frame and
    // the species metadata is already populated, so the HUD never flashes empty.
    wildlife_sys.setWind(-2.356194490192345, 3.2);
    wildlife_scan_cooldown_s = 0.0;
    wildlife_encumbrance_scale = 1.0;
    last_wildlife_tick = shooter::gameplay::WildlifeTickOutput{};

    // Clear every Step-18 HUD field so a stale hunt never survives an arena swap.
    // `syncStep18Hud` then refills each one from the freshly seeded layer, and it
    // owns the data-driven `wildlife_hud_active` gate (an empty layer stays off).
    hud_state.wind_relative_angle_rad = 0.0;
    hud_state.wind_speed_mps = 0.0;
    hud_state.wind_compass_label.clear();
    hud_state.wind_favorable_upwind = true;
    hud_state.alive_wildlife_count = 0u;
    hud_state.harvestable_carcass_count = 0u;
    hud_state.hunting_bag_weight_kg = 0.0;
    hud_state.hunting_bag_value_credits = 0u;
    hud_state.hunting_trophies_carried = 0u;
    hud_state.venom_intensity = 0.0;
    hud_state.ghillie_buff_s = 0.0;
    hud_state.hunting_prompt.clear();
    hud_state.wildlife_warning_banner.clear();
    hud_state.wildlife_codex_rows.clear();

    if (wildlife_renderer.isInitialized()) {
      wildlife_renderer.sync(wildlife_sys, hud_state.thermal_active, sim_time_s,
                             0.016);
    }

    // Publish the live counters, wind compass and the eight codex rows up front so
    // the eighth modal tab and the right-column strip are never blank on spawn.
    syncStep18Hud();

    char wildlife_buf[208];
    std::snprintf(wildlife_buf, sizeof(wildlife_buf),
                  "[STEP 18] WILDLIFE %zu | [E] FIELD DRESS / SELL HAUL | "
                  "[9/0] SPOT | [H] CURE VENOM",
                  wildlife_sys.aliveCount());
    hud_state.pushKillFeed(wildlife_buf);
    std::printf(
        "[sh_sandbox] step18 wildlife: animals=%zu carcasses=%zu wind=%s\n",
        wildlife_sys.aliveCount(), wildlife_sys.harvestableCarcassCount(),
        wildlife_sys.windCompassLabel().c_str());
    std::printf(
        "[sh_sandbox] step18 rigs: animal=%zu track=%zu carcass=%zu\n",
        wildlife_renderer.activeAnimalRigCount(),
        wildlife_renderer.activeTrackMeshCount(),
        wildlife_renderer.activeCarcassRingCount());
  }

  /**
   * Step 13: instantiates the tactical gadget kit, the hideout / crafting /
   * Flea Market economy, the allied squadmate with the raid contract and
   * killhouse time-trial, and the 3D replay recorder. Registers destructible
   * ceiling lights, spawns the default hideout modules, primes the HUD offer
   * lists, and starts the LOD chunk streamer for the static arena meshes.
   *
   * Runs last so the arena BVH, floors, interactive doors, and security
   * hardware are already authored when the gadgets and allies arrive.
   */
  void setupStep13Systems(const shooter::Vec3& spawn_pos) {
    // --- FPV drone, binoculars, tripwires, C4, and destructible lights. ---
    gadgets.clear();
    std::vector<double> floor_ys;
    if (use_parkhaus && !parkhaus_info.floor_y_m.empty()) {
      floor_ys = parkhaus_info.floor_y_m;
    } else {
      floor_ys = {spawn_pos.y, spawn_pos.y + 3.85, spawn_pos.y + 6.85};
    }
    gadgets.spawnDefaultLights(spawn_pos, floor_ys);
    binocular_zoom_index = 1;
    pe_scene.syncGadgetsAndLights(gadgets, 0.0, hideDroneMeshNow());

    // --- Allied squadmate ALPHA-2, raid contract, killhouse time-trial. ---
    const shooter::Vec3 mid_floor_pos{spawn_pos.x, spawn_pos.y + 3.85,
                                      spawn_pos.z - 14.0};
    const shooter::Vec3 rooftop_pos =
        use_parkhaus ? parkhaus_info.extraction_zone
                     : shooter::Vec3{spawn_pos.x, spawn_pos.y + 6.85,
                                     spawn_pos.z - 18.0};
    squad_contracts.clear();
    squad_contracts.initForArena(spawn_pos, mid_floor_pos, rooftop_pos);
    pe_scene.syncSquadAndContracts(squad_contracts, 0.0);

    // --- Hideout modules, workbench recipes, and the dynamic market board. ---
    hideout_econ.resetDefaults();
    hideout_econ.stepMarketPrices(0.0);
    syncStep13UiLists();

    // --- Distance-hysteresis LOD streaming for the static arena meshes. ---
    const std::size_t lod_chunks = pe_scene.initLodStreaming();
    const fs::spatial::LodStreamStepResult lod_step =
        pe_scene.updateLodStreaming(spawn_pos, 0.0);
    hud_state.lod_loaded_chunks = lod_step.loaded_count;
    hud_state.lod_visible_chunks =
        lod_step.high_count + lod_step.med_count + lod_step.low_count;

    // --- 3D replay recorder: 10 Hz primary cadence, 3-minute window. ---
    replay_timeline.clear("OPERATOR");
    replay_timeline.setMaxKeepSeconds(180.0);
    replay_cadence.reset();
    replay_cadence.primary_step_s = 0.1;
    replay_cadence.secondary_step_s = 0.2;
    replay_cadence.tertiary_step_s = 0.5;
    replay_playback.unbind();
    replay_kills_seen = 0;
    replay_headshots_seen = 0;
    replay_airdrop_id_seen = 0;
    replay_recent_tracers.clear();
    killcam_auto_entered = false;
    hud_state.replay_active = false;
    hud_state.replay_playing = false;
    hud_state.replay_progress = 0.0;
    hud_state.commo_rose_open = false;

    char buf[192];
    std::snprintf(
        buf, sizeof(buf),
        "[STEP 13] [9] BINOS [0] DRONE [-] TRIPWIRE [=] C4 [F9] THERMAL [F10] REPLAY [F11] CONTRACT | LOD %zu",
        lod_chunks);
    hud_state.pushKillFeed(buf);
  }

  /** Mirrors the hideout modules, recipes, and market listings into the HUD. */
  void syncStep13UiLists() {
    const shooter::gameplay::FighterProfile& prof = hideout_econ.profile();
    hud_state.fighter_level = prof.level;
    hud_state.fighter_xp_ratio = std::clamp(prof.levelProgressRatio(), 0.0, 1.0);
    hud_state.clan_tag = prof.clan_tag;
    hud_state.scrap_parts = prof.scrap_parts;
    hud_state.electronics_parts = prof.electronics_parts;

    // HIDEOUT cards: `offer_id = (module_kind << 8) | current_level`.
    hud_state.hideout_offers.clear();
    const auto& modules = hideout_econ.modules();
    for (std::size_t i = 0; i < modules.size(); ++i) {
      const shooter::gameplay::HideoutModuleState& mod = modules[i];
      shooter::render::HudTraderOffer card{};
      card.offer_id = static_cast<std::uint32_t>(
          (static_cast<std::uint32_t>(mod.kind) << 8) |
          static_cast<std::uint32_t>(mod.level));
      card.label = mod.name;
      card.icon_key = (i % 2u == 0u) ? "armor_plate" : "medical_box";
      card.price_credits = mod.next_credits_cost;
      card.description =
          mod.bonus_summary.empty()
              ? ("NEXT LEVEL " +
                 std::to_string(static_cast<unsigned>(
                     std::min<unsigned>(mod.max_level,
                                        static_cast<unsigned>(mod.level) + 1u))))
              : mod.bonus_summary;
      hud_state.hideout_offers.push_back(std::move(card));
    }

    // CRAFT/MKT cards: recipes use `offer_id = recipe_id`, market listings use
    // `offer_id = 100 + listing_id` so a click routes unambiguously.
    hud_state.craft_market_offers.clear();
    for (const shooter::gameplay::CraftRecipe& recipe : hideout_econ.recipes()) {
      shooter::render::HudTraderOffer card{};
      card.offer_id = recipe.recipe_id;
      card.label = recipe.label;
      card.icon_key = recipe.icon_key;
      card.price_credits = recipe.credits_fee;
      card.description = "SCRAP " + std::to_string(recipe.scrap_cost) +
                         " / ELEC " + std::to_string(recipe.electronics_cost) +
                         " / WB LVL " + std::to_string(recipe.min_workbench_level);
      hud_state.craft_market_offers.push_back(std::move(card));
    }
    for (const shooter::gameplay::MarketListing& listing : hideout_econ.market()) {
      shooter::render::HudTraderOffer card{};
      card.offer_id = 100u + listing.listing_id;
      card.label = "MKT " + listing.item_name;
      card.icon_key = listing.icon_key;
      card.price_credits = listing.current_price;
      const std::string demand = std::to_string(listing.demand_index);
      card.description = listing.seller_clan + " | STOCK " +
                         std::to_string(listing.stock) + " | DEMAND " +
                         demand.substr(0u, std::min<std::size_t>(4u, demand.size())) +
                         "x";
      hud_state.craft_market_offers.push_back(std::move(card));
    }
  }

  /**
   * Step 13: applies an LMB click inside the HIDEOUT or CRAFT/MKT modal tab to
   * the live economy system, then grants the crafted / bought hardware straight
   * into the active loadout (tripwires, C4, medkits, ammo, gas mask filter).
   */
  void applyStep13EconomyClick(int tab, int idx) {
    if (idx < 0) {
      return;
    }
    if (tab == 5) {
      const auto& modules = hideout_econ.modules();
      if (static_cast<std::size_t>(idx) >= modules.size()) {
        return;
      }
      const shooter::gameplay::HideoutModuleKind kind =
          modules[static_cast<std::size_t>(idx)].kind;
      std::string log;
      if (hideout_econ.upgradeModule(kind, wallet_credits, &log)) {
        hud_state.pushKillFeed("[HIDEOUT] " + log);
        play2dUiChime("hm_kill", 0.86);
        const shooter::gameplay::HideoutBonuses bonuses =
            hideout_econ.computeBonuses();
        if (bonuses.extra_stash_slots > 0u) {
          hud_state.pushKillFeed("[HIDEOUT] STASH VAULT +" +
                                 std::to_string(bonuses.extra_stash_slots) +
                                 " SLOTS");
        }
      } else {
        hud_state.pushKillFeed("[HIDEOUT] " +
                               (log.empty() ? std::string("UPGRADE FAILED") : log));
        play2dUiChime("hm_body", 0.45);
      }
      syncStep13UiLists();
      return;
    }
    if (tab != 6) {
      return;
    }

    const auto& offers = hud_state.craft_market_offers;
    if (static_cast<std::size_t>(idx) >= offers.size()) {
      return;
    }
    const std::uint32_t offer_id = offers[static_cast<std::size_t>(idx)].offer_id;
    std::string log;
    shooter::gameplay::CraftOutputKind output =
        shooter::gameplay::CraftOutputKind::AmmoAp;
    std::uint16_t qty = 1u;
    bool ok = false;
    if (offer_id >= 100u) {
      ok = hideout_econ.buyMarketListing(offer_id - 100u, wallet_credits, &output,
                                         &log);
    } else {
      ok = hideout_econ.craftRecipe(offer_id, wallet_credits, &output, &qty, &log);
    }
    if (!ok) {
      hud_state.pushKillFeed(
          "[CRAFT/MKT] " +
          (log.empty() ? std::string("TRANSACTION FAILED") : log));
      play2dUiChime("hm_body", 0.45);
      syncStep13UiLists();
      return;
    }
    grantCraftOutputToLoadout(output, qty);
    hud_state.pushKillFeed((offer_id >= 100u ? "[MARKET] " : "[WORKBENCH] ") + log);
    play2dUiChime("hm_kill", 0.86);
    syncStep13UiLists();
    syncStep8UiLists();
  }

  /** Delivers one crafted / purchased item straight into the active loadout. */
  void grantCraftOutputToLoadout(shooter::gameplay::CraftOutputKind kind,
                                 std::uint16_t qty) {
    const int amount = std::max(1, static_cast<int>(qty));
    switch (kind) {
      case shooter::gameplay::CraftOutputKind::TripwireMine:
        gadgets.addInventoryCharges(amount, 0);
        break;
      case shooter::gameplay::CraftOutputKind::RemoteC4:
        gadgets.addInventoryCharges(0, amount);
        break;
      case shooter::gameplay::CraftOutputKind::Medkit:
        inventory.medkits = static_cast<std::uint8_t>(
            std::min<int>(99, static_cast<int>(inventory.medkits) + amount));
        break;
      case shooter::gameplay::CraftOutputKind::GasMaskFilter:
        gas_mask.owned = true;
        gas_mask.filter_ratio = std::clamp(
            gas_mask.filter_ratio + 0.75 * static_cast<double>(amount), 0.0, 1.0);
        break;
      case shooter::gameplay::CraftOutputKind::PsyBlocker:
        // Step 16: a crafted PSY-BLOCKER injector hard-counters the Psy-Weaver's
        // LOS-lock for 45 s, so the lock never reaches its release threshold.
        mobs_sys.activatePsyBlocker(45.0);
        hud_state.pushKillFeed("[COUNTERMEASURE] PSY-BLOCKER ACTIVE 45s");
        break;
      case shooter::gameplay::CraftOutputKind::AntiShock:
        // Step 16: the grounding patch shunts every VoltPack EMP chain for 45 s.
        mobs_sys.activateAntiShock(45.0);
        hud_state.pushKillFeed("[COUNTERMEASURE] ANTI-SHOCK GROUNDING ACTIVE 45s");
        break;
      case shooter::gameplay::CraftOutputKind::EliteApRounds: {
        // Step 16: elite AP punches straight through an AegisBreacher front shield
        // and the Behemoth armor plate, so the craft also swaps the live ammo type
        // and pushes a magazine-and-a-half of reserve on top of the grant.
        ammo_type = shooter::gameplay::AmmoType::AP;
        hud_state.ammo_type_label = shooter::gameplay::ammoTypeLabel(ammo_type);
        rebuildPrimarySpecFromInventory();
        if (shooter::weapons::WeaponState* wp = activeLocalWeaponStateMut()) {
          wp->reserve_ammo = static_cast<std::uint16_t>(
              std::min<int>(9999, static_cast<int>(wp->reserve_ammo) + amount + 30));
        }
        hud_state.pushKillFeed("[COUNTERMEASURE] ELITE AP ROUNDS LOADED (+30 RESERVE)");
        break;
      }
      case shooter::gameplay::CraftOutputKind::HuntingRation: {
        // Step 18: the venison / boar field ration heals +40 HP and fills the
        // stamina bar outright, so a long stalk never ends on an empty tank.
        if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
          ch->health = static_cast<float>(
              std::min(100.0, static_cast<double>(ch->health) + 40.0 * amount));
          if (ch->health > 0.0f) {
            ch->alive = true;
          }
        }
        local_stamina = 100.0f;
        hud_state.pushKillFeed("[RATION] VENISON FIELD RATION +40 HP / STAMINA FULL");
        play2dUiChime("hm_kill", 0.80);
        break;
      }
      case shooter::gameplay::CraftOutputKind::GhillieWrap:
        // Step 18: the pelt-and-silk ghillie wrap cuts visual and scent detection
        // by 45 percent for 45 s, which is exactly one full stalk window.
        wildlife_sys.applyGhillieBuff(45.0);
        hud_state.ghillie_buff_s = wildlife_sys.ghillieRemainingS();
        hud_state.pushKillFeed("[GHILLIE] PELT WRAP ON - DETECTION -45% FOR 45s");
        play2dUiChime("hm_body", 0.72);
        break;
      case shooter::gameplay::CraftOutputKind::VenomAntidote:
        // Step 18: the spider-gland antidote clears the venom load and holds a
        // 20 s resistance window so a second ambush cannot stack straight back.
        wildlife_sys.cureVenom(20.0);
        hud_state.venom_intensity = wildlife_sys.venomIntensity();
        hud_state.pushKillFeed("[ANTIDOTE] VENOM CLEARED - RESISTANCE 20s");
        play2dUiChime("hm_kill", 0.82);
        break;
      case shooter::gameplay::CraftOutputKind::AmmoAp:
      case shooter::gameplay::CraftOutputKind::AmmoTracer:
      default: {
        if (shooter::weapons::WeaponState* wp = activeLocalWeaponStateMut()) {
          wp->reserve_ammo = static_cast<std::uint16_t>(
              std::min<int>(9999, static_cast<int>(wp->reserve_ammo) + amount));
        }
        break;
      }
    }
    // Keep the HUD counters honest immediately after the grant.
    hud_state.tripwire_ammo = gadgets.tripwireAmmo();
    hud_state.c4_ammo = gadgets.c4Ammo();
    hud_state.c4_armed = gadgets.hasArmedC4();
    hud_state.gas_mask_filter = std::clamp(gas_mask.filter_ratio, 0.0, 1.0);
  }

  /** `F4`: cycles `CLASSIC -> GI+BLOOM -> ULTRA+FXAA` and logs the new preset. */
  /**
   * `[9]`: toggles the laser rangefinder binoculars. While they are raised the
   * look direction drives a live BVH laser measurement and the mouse wheel or
   * `PageUp` / `PageDown` cycles the 2x / 4x / 8x zoom.
   */
  void toggleBinocularsAction() {
    gadgets.toggleBinoculars();
    const shooter::gameplay::BinocularsState& binos = gadgets.binoculars();
    hud_state.binoculars_active = binos.active;
    if (binos.active) {
      // Re-sync the zoom preset index with whatever the system reports.
      for (std::size_t i = 0; i < kBinocularZoomLevels.size(); ++i) {
        if (std::abs(kBinocularZoomLevels[i] - binos.zoom_level) < 0.01) {
          binocular_zoom_index = i;
          break;
        }
      }
      hud_state.pushKillFeed("[RECON] BINOCULARS UP - WHEEL / PGUP / PGDN FOR ZOOM");
      play2dUiChime("radio_ptt_open", 0.42);
    } else {
      hud_state.rangefinder_m = 0.0;
      hud_state.rangefinder_tag.clear();
      hud_state.pushKillFeed("[RECON] BINOCULARS LOWERED");
      play2dUiChime("radio_ptt_close", 0.40);
    }
    hud_state.binoculars_zoom = binos.zoom_level;
  }

  /** `PageUp` / wheel while the binos are up: steps the 2x / 4x / 8x zoom. */
  void cycleBinocularZoom(int delta) {
    if (!hud_state.binoculars_active) {
      return;
    }
    // The recon system owns the authoritative zoom ladder; the local index only
    // mirrors it so the HUD can report the same preset the optics are using.
    const int steps = ((delta % static_cast<int>(kBinocularZoomLevels.size())) +
                       static_cast<int>(kBinocularZoomLevels.size())) %
                      static_cast<int>(kBinocularZoomLevels.size());
    for (int i = 0; i < std::max(1, steps); ++i) {
      gadgets.cycleBinocularsZoom();
    }
    const double zoom = gadgets.binoculars().zoom_level;
    for (std::size_t i = 0; i < kBinocularZoomLevels.size(); ++i) {
      if (std::abs(kBinocularZoomLevels[i] - zoom) < 0.01) {
        binocular_zoom_index = i;
        break;
      }
    }
    hud_state.binoculars_zoom = zoom;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "[RECON] ZOOM %.0fx", zoom);
    hud_state.pushKillFeed(buf);
    play2dUiChime("radio_ptt_open", 0.34);
  }

  /**
   * `[0]`: launches or recalls the FPV recon drone. While it flies, `WASD`,
   * `Space` / `Ctrl`, and the mouse drive it through the arena BVH with full
   * sphere collision, spotting every hostile it passes.
   */
  void toggleDroneAction() {
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    if (gadgets.drone().active) {
      gadgets.recallDrone();
      hud_state.drone_active = false;
      hud_state.pushKillFeed("[RECON] DRONE RECALLED - OPERATOR LENS RESTORED");
      play2dUiChime("radio_ptt_close", 0.42);
    } else if (gadgets.toggleDrone(player_pos, static_cast<double>(yaw_rad))) {
      hud_state.pushKillFeed(
          "[RECON] FPV DRONE LAUNCHED - WASD/MOUSE FLY | SHIFT TURBO | LMB PING");
      play2dUiChime("radio_ptt_open", 0.48);
    } else {
      hud_state.pushKillFeed("[RECON] DRONE UNAVAILABLE");
      play2dUiChime("hm_body", 0.42);
    }
    hud_state.drone_active = gadgets.drone().active;
    hud_state.drone_battery = gadgets.drone().battery_ratio;
    // The pilot sits inside the drone camera, so the quadcopter mesh must be
    // hidden the instant the feed goes live and restored the instant it does not.
    pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, hideDroneMeshNow());
  }

  /**
   * True while the live camera belongs to the airborne FPV drone, i.e. the pilot
   * is looking through the drone lens rather than through the operator's eyes.
   */
  [[nodiscard]] bool flyingDroneCamera() const noexcept {
    return gadgets.drone().active && !replay_playback.active();
  }

  /**
   * True when the drone quadcopter mesh would sit between the pilot and the world
   * (the FPV feed must stay completely unobstructed).
   */
  [[nodiscard]] bool hideDroneMeshNow() const noexcept {
    return flyingDroneCamera();
  }

  /**
   * `LMB` while flying: casts the drone's own boresight through the arena BVH and
   * drops a 3D squad ping exactly on the first solid surface it reaches.
   */
  void dropDroneSquadPing() {
    const shooter::gameplay::FpvReconDrone& drone = gadgets.drone();
    if (!drone.active) {
      return;
    }
    const shooter::Vec3 eye{drone.position.x, drone.position.y, drone.position.z};
    const shooter::Vec3 boresight = shooter::lookDirection(
        static_cast<double>(drone.yaw_rad),
        std::clamp(static_cast<double>(drone.pitch_rad), -1.45, 1.45));

    // BVH crosshair hit point first, so the ping lands on real geometry rather
    // than on thin air when the drone stares at the horizon.
    shooter::RayQuery query{};
    query.origin = eye;
    query.dir = boresight;
    query.t_min = 0.0;
    query.t_max = 180.0;
    query.layer_mask = shooter::CollisionLayer::kWorldStatic |
                       shooter::CollisionLayer::kPenetrableCover |
                       shooter::CollisionLayer::kDrivable;
    const shooter::RayHit hit = bvh.raycast(query);
    const shooter::Vec3 ping_pos = hit.hit ? hit.point : (eye + boresight * 180.0);

    (void)squad.placePingRaycast(local_player_id, 0,
                                 shooter::gameplay::PingKind::Enemy, eye,
                                 boresight, bvh, 180.0);

    char buf[128];
    std::snprintf(buf, sizeof(buf),
                  "[SQUAD] DRONE PING MARKED %.0fM AT (%.1f, %.1f)",
                  shooter::distance(eye, ping_pos), ping_pos.x, ping_pos.z);
    hud_state.pushKillFeed(buf);
    playRadioPtt(false);
    playRadioPtt(true);
  }

  /** `[-]`: places a laser tripwire mine on the surface ahead of the player. */
  void placeTripwireAction() {
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    std::string log;
    const std::uint32_t mine_id = gadgets.placeTripwireMine(
        player_pos, static_cast<double>(yaw_rad), bvh, 0, &log);
    hud_state.tripwire_ammo = gadgets.tripwireAmmo();
    if (mine_id != 0u) {
      hud_state.pushKillFeed(log.empty() ? "[GADGET] TRIPWIRE MINE ARMED" : log);
      pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, hideDroneMeshNow());
      play2dUiChime("hm_body", 0.62);
    } else {
      hud_state.pushKillFeed(log.empty() ? "[GADGET] NO TRIPWIRE CHARGE" : log);
      play2dUiChime("hm_body", 0.40);
    }
  }

  /**
   * `[=]`: plants a remote C4 charge on the surface in front of the player, or
   * detonates every armed charge when one is already planted (breaching even
   * keycard-locked doors and turrets).
   */
  void plantOrDetonateC4Action() {
    if (gadgets.hasArmedC4()) {
      const shooter::gameplay::GadgetTickOutput out =
          gadgets.detonateArmedC4(bvh, &interactive_world, &security_events, &server);
      hud_state.c4_armed = false;
      hud_state.c4_ammo = gadgets.c4Ammo();
      for (const shooter::gameplay::GadgetDetonationEvent& det : out.detonations) {
        pe_scene.vfx.spawnExplosion(det.position, det.radius_m);
        addCameraShake(0.72);
        // Step 16: the same charge also cooks every mob and mob lair in the blast.
        applyExplosionToMobs(det.position, det.radius_m, 120.0);
        // Step 18: the blast harvest takes the wildlife in the same footprint.
        applyExplosionToWildlife(det.position, det.radius_m, 120.0);
        std::string line = det.summary;
        if (!line.empty()) {
          hud_state.pushKillFeed(line);
        }
        addReplayMarker("c4", det.summary.empty() ? "REMOTE C4 DETONATION" : det.summary,
                       3);
      }
      for (const std::string& msg : out.log_messages) {
        hud_state.pushKillFeed(msg);
      }
      pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, hideDroneMeshNow());
      play2dUiChime("hm_barrel", 0.95);
      return;
    }

    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 eye_pos{player_pos.x, player_pos.y + 1.62, player_pos.z};
    const shooter::Vec3 look_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
    std::string log;
    const std::uint32_t charge_id = gadgets.plantC4Charge(
        eye_pos, look_dir, bvh, &interactive_world, 0, &log);
    hud_state.c4_ammo = gadgets.c4Ammo();
    hud_state.c4_armed = gadgets.hasArmedC4();
    if (charge_id != 0u) {
      hud_state.pushKillFeed(log.empty() ? "[GADGET] REMOTE C4 PLANTED - [=] TO DETONATE"
                                         : log);
      pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, hideDroneMeshNow());
      play2dUiChime("hm_body", 0.66);
    } else {
      hud_state.pushKillFeed(log.empty() ? "[GADGET] NO C4 CHARGE" : log);
      play2dUiChime("hm_body", 0.40);
    }
  }

  /** `F9`: toggles the thermal vision tint over the optics and the HUD. */
  void toggleThermalAction() {
    gadgets.toggleThermal();
    hud_state.thermal_active = gadgets.binoculars().thermal_active;
    hud_state.pushKillFeed(hud_state.thermal_active ? "[RECON] THERMAL IMAGING ON"
                                                    : "[RECON] THERMAL IMAGING OFF");
    play2dUiChime("hm_body", 0.58);
  }

  /** Appends a replay marker at the live recording head. */
  void addReplayMarker(const std::string& category,
                       const std::string& label,
                       int severity) {
    fs::replay::ReplayMarker marker{};
    marker.t = replay_timeline.empty() ? 0.0 : replay_timeline.end();
    marker.category = category;
    marker.label = label;
    marker.severity = severity;
    replay_timeline.addMarker(std::move(marker));
  }

  /** `F10`: enters or leaves the 3D replay / killcam viewer. */
  void toggleReplayAction() {
    if (hud_state.replay_active) {
      replay_playback.unbind();
      hud_state.replay_active = false;
      hud_state.replay_playing = false;
      hud_state.replay_progress = 0.0;
      hud_state.replay_marker_label.clear();
      hud_state.replay_time_label.clear();
      hud_state.pushKillFeed("[REPLAY] LIVE COMBAT RESUMED");
      play2dUiChime("radio_ptt_close", 0.42);
      return;
    }
    if (replay_timeline.empty()) {
      hud_state.pushKillFeed("[REPLAY] NO RECORDED FOOTAGE YET");
      play2dUiChime("hm_body", 0.42);
      return;
    }
    replay_playback.bind(&replay_timeline);
    replay_playback.setSpeed(1.0);
    replay_playback.setPlaying(true);
    replay_playback.seek(replay_timeline.start());
    hud_state.replay_active = true;
    hud_state.replay_playing = true;
    hud_state.replay_speed = replay_playback.speed();
    hud_state.replay_progress = replay_playback.normalizedProgress();
    hud_state.replay_cam_label = "FOLLOW";
    hud_state.pushKillFeed("[REPLAY] 3D VIEWER OPEN - [SPACE] [ / ] [V] [B] [F10]");
    play2dUiChime("radio_ptt_open", 0.46);
  }

  /** Starts the Killcam tail window (`8 s` at `0.5x`) the moment the player is KIA. */
  void enterKillcamTail() {
    if (replay_timeline.empty()) {
      return;
    }
    replay_playback.bind(&replay_timeline);
    replay_playback.startKillcamTail(8.0, 0.5);
    hud_state.replay_active = true;
    hud_state.replay_playing = replay_playback.playing();
    hud_state.replay_speed = replay_playback.speed();
    hud_state.replay_cam_label =
        fs::replay::replayCameraModeName(replay_playback.cameraMode());
    hud_state.pushKillFeed("[KILLCAM] PLAYING LAST 8s AT 0.5x - [F10] EXIT");
    play2dUiChime("hm_kill", 0.88);
  }

  /** `[ / ]` / arrows inside the replay viewer: scrubs the playback clock. */
  void scrubReplay(double delta_s) {
    if (!hud_state.replay_active) {
      return;
    }
    replay_playback.seek(replay_playback.currentTime() + delta_s);
    hud_state.replay_playing = replay_playback.playing();
    play2dUiChime("radio_ptt_open", 0.30);
  }

  /** `[V]` inside the replay viewer: FOLLOW -> 1P -> FREE CAM. */
  void cycleReplayCamera() {
    if (!hud_state.replay_active) {
      return;
    }
    replay_playback.cycleCameraMode();
    hud_state.replay_cam_label =
        fs::replay::replayCameraModeName(replay_playback.cameraMode());
    if (replay_playback.cameraMode() == fs::replay::ReplayCameraMode::FreeCam) {
      replay_playback.snapFreeCamToSubject(6.0, 2.6);
    }
    hud_state.pushKillFeed("[REPLAY] CAMERA " + hud_state.replay_cam_label);
    play2dUiChime("radio_ptt_open", 0.34);
  }

  /** `[B]` inside the replay viewer: cycles 0.25x .. 4x playback speed. */
  void cycleReplaySpeed() {
    if (!hud_state.replay_active) {
      return;
    }
    replay_playback.cycleSpeed();
    hud_state.replay_speed = replay_playback.speed();
    char buf[48];
    std::snprintf(buf, sizeof(buf), "[REPLAY] SPEED %.2fx", hud_state.replay_speed);
    hud_state.pushKillFeed(buf);
    play2dUiChime("radio_ptt_open", 0.34);
  }

  /** `Shift+F11`: starts the Killhouse time-trial shooting course. */
  void startKillhouseTrialAction() {
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const std::string log =
        squad_contracts.startKillhouseTrial(player_pos, static_cast<double>(yaw_rad));
    if (!log.empty()) {
      hud_state.pushKillFeed("[KILLHOUSE] " + log);
    }
    hud_state.killhouse_active = squad_contracts.killhouse().active;
    hud_state.killhouse_timer_s = squad_contracts.killhouse().elapsed_s;
    hud_state.killhouse_targets_left = squad_contracts.remainingKillhouseHostiles();
    pe_scene.syncSquadAndContracts(squad_contracts, sim_time_s);
    play2dUiChime("hm_kill", 0.90);
  }

  /** `F11`: starts the multi-stage raid contract. */
  void startRaidContractAction() {
    const std::string log = squad_contracts.startRaidContract();
    if (!log.empty()) {
      hud_state.pushKillFeed("[CONTRACT] " + log);
    }
    hud_state.contract_objective = squad_contracts.contractObjectiveLabel();
    hud_state.contract_progress = squad_contracts.contractProgressRatio();
    pe_scene.syncSquadAndContracts(squad_contracts, sim_time_s);
    play2dUiChime("hm_kill", 0.88);
  }

  /** `\` / `/`: opens or closes the commo-rose radial order wheel. */
  void toggleCommoRoseAction() {
    hud_state.commo_rose_open = !hud_state.commo_rose_open;
    if (hud_state.commo_rose_open) {
      playRadioPtt(false);
      hud_state.pushKillFeed("[SQUAD] COMMO-ROSE OPEN - [1-6] ISSUE ORDER");
    } else {
      playRadioPtt(true);
    }
  }

  // ---------------------------------------------------------------------------
  // Step 15: optics / verticality / breach / online UX actions.
  // ---------------------------------------------------------------------------

  /** Nearest closed interactive door within reach, or nullptr. */
  [[nodiscard]] const shooter::gameplay::InteractiveDoor* nearestClosedDoor(
      const shooter::Vec3& pos, double max_dist_m) const {
    const shooter::gameplay::InteractiveDoor* best = nullptr;
    double best_d = max_dist_m;
    for (const auto& door : interactive_world.doors()) {
      if (door.is_open) {
        continue;
      }
      const double d = shooter::distance(pos, door.hinge_pos);
      if (d <= best_d) {
        best_d = d;
        best = &door;
      }
    }
    return best;
  }

  /** True when the operator is facing a closed door within kicking reach. */
  [[nodiscard]] bool facingClosedDoor(const shooter::Vec3& pos) const {
    const shooter::gameplay::InteractiveDoor* door = nearestClosedDoor(pos, 2.6);
    if (door == nullptr) {
      return false;
    }
    const shooter::Vec3 to_door = door->hinge_pos - pos;
    const double len = std::sqrt(to_door.x * to_door.x + to_door.z * to_door.z);
    if (len < 1e-4 || len > 2.8) {
      return true;
    }
    const shooter::Vec3 fwd = shooter::lookDirection(
        static_cast<double>(yaw_rad), 0.0);
    const double dot = (to_door.x * fwd.x + to_door.z * fwd.z) / len;
    return dot >= 0.30;
  }

  /**
   * `Shift + E`: executes a violent door kick breach on the door directly ahead,
   * staggers every hostile bot caught behind the threshold, and pushes a
   * `DoorBreach` sensory stimulus into the hostile Squad AI 2.0 blackboard.
   */
  bool tryDoorBreachAction() {
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    if (!facingClosedDoor(player_pos)) {
      return false;
    }
    const shooter::gameplay::DoorBreachOutcome outcome =
        vertical_ctrl.executeDoorBreach(
            player_pos, static_cast<double>(yaw_rad), interactive_world,
            (udp_client && udp_client->isSocketOpen()) ? nullptr : &server,
            local_player_id);
    if (!outcome.breached) {
      return false;
    }

    // Stagger every hostile caught in the blast radius of the kicked door.
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id == local_player_id ||
          slot.character.team_id == 0u || !slot.character.alive) {
        continue;
      }
      if (shooter::distance(slot.character.position, outcome.door_pos) <= 3.4) {
        squad_ai2.staggerEntity(slot.character.entity_id, 1.9);
      }
    }
    squad_ai2.pushStimulus(shooter::ai::AiSensoryStimulusKind::DoorBreach,
                           outcome.door_pos, 26.0);

    // Kick feedback: loud breach boom, camera jolt, and the HUD log line.
    if (audio && audio->initialized()) {
      fs::audio::SpatialSourceParams kick{};
      kick.position = fs::Vector3(static_cast<float>(outcome.door_pos.x),
                                  static_cast<float>(outcome.door_pos.y),
                                  static_cast<float>(outcome.door_pos.z));
      kick.gain = 0.94;
      kick.refDistance = 3.0;
      kick.maxDistance = 70.0;
      kick.indoorFactor = zone_profile.indoor_factor;
      kick.enableDoppler = false;
      (void)audio->playClip3D("explosion", kick);
    }
    addCameraShake(0.34);
    if (!outcome.log_message.empty()) {
      hud_state.pushKillFeed("[BREACH] " + outcome.log_message);
    }
    pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);
    play2dUiChime("hm_barrel", 0.82);
    return true;
  }

  /** `[U]`: toggles the Optiwand / snake-cam fiber probe. */
  void toggleOptiwandAction() {
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 eye_pos{player_pos.x, player_pos.y + 1.62, player_pos.z};
    if (vertical_ctrl.state().optiwand.mode != shooter::gameplay::OptiwandMode::Inactive) {
      vertical_ctrl.closeOptiwand();
      optiwand_camera_active = false;
      hud_state.optiwand_active = false;
      hud_state.optiwand_status.clear();
      hud_state.pushKillFeed("[OPTICS] OPTIWAND RETRACTED - TAGS LINGER");
      play2dUiChime("radio_ptt_close", 0.40);
      return;
    }
    std::string log;
    const bool opened = vertical_ctrl.toggleOptiwand(
        player_pos, eye_pos, static_cast<double>(yaw_rad), cover_ctrl.state(),
        &interactive_world, bvh, &log);
    hud_state.optiwand_active = opened;
    optiwand_camera_active = opened;
    if (opened) {
      hud_state.optiwand_status = vertical_ctrl.state().optiwand.status_label;
      if (!log.empty()) {
        hud_state.pushKillFeed("[OPTICS] " + log);
      }
      play2dUiChime("radio_ptt_open", 0.44);
    } else {
      hud_state.optiwand_status.clear();
      hud_state.pushKillFeed(log.empty() ? "[OPTICS] NO DOOR OR CORNER FOR THE WAND"
                                        : ("[OPTICS] " + log));
      play2dUiChime("hm_armor", 0.32);
    }
  }

  /** `[E]` near a ladder / zipline: attaches to or dismounts from the rig. */
  bool tryVerticalTraversalAction() {
    std::string log;
    const bool moved = vertical_ctrl.tryAttachOrDismount(
        getLocalPlayerPos(), coverWeaponId(), &log);
    if (!log.empty()) {
      hud_state.pushKillFeed(log);
    }
    if (moved) {
      play2dUiChime("hm_body", 0.60);
    }
    return moved;
  }

  bool handleLobbyScoreboardMouseClick(int button, double cx, double cy) {
    if (!hud_state.lobby_scoreboard_open) {
      return false;
    }
    const shooter::render::LobbyScoreboardLayout layout =
        shooter::render::computeLobbyScoreboardLayout(hud.width(), hud.height());

    if (layout.btn_close.contains(cx, cy)) {
      online_ux.setOverlayOpen(false);
      hud_state.lobby_scoreboard_open = false;
      hud_state.pushKillFeed("[ONLINE] SQUAD LOBBY CLOSED");
      play2dUiChime("radio_ptt_close", 0.42);
      return true;
    }

    // Five mode buttons: CO-OP RAID / PvPvE EXTRACTION / 4v4 DOMINATION /
    // SNIPER DUEL / LAIR PURGE. The fifth mode re-authors the full mob nest set
    // hot, so the lair-clear objective is live the instant the lobby closes.
    for (int i = 0; i < 5; ++i) {
      if (!layout.btn_mode[i].contains(cx, cy)) {
        continue;
      }
      const auto mode = static_cast<shooter::gameplay::OnlineMatchMode>(i);
      const std::string log = online_ux.selectMatchMode(mode);
      hud_state.selected_online_mode = i;
      if (!log.empty()) {
        hud_state.pushKillFeed(log);
      }
      if (mode == shooter::gameplay::OnlineMatchMode::LairPurge) {
        std::vector<double> lair_floor_ys{spawn_safe_pos.y,
                                          spawn_safe_pos.y + 3.85,
                                          spawn_safe_pos.y + 6.85};
        if (use_parkhaus && !parkhaus_info.floor_y_m.empty()) {
          lair_floor_ys = parkhaus_info.floor_y_m;
        }
        mobs_sys.initForArena(spawn_safe_pos, lair_floor_ys,
                              /*lair_purge_mode=*/true);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, 0.016);
        syncStep16Hud();
        hud_state.pushKillFeed("[ONLINE] LAIR PURGE LIVE - PURGE " +
                               std::to_string(mobs_sys.activeLairCount()) +
                               " MOB NESTS");
        play2dUiChime("hm_kill", 0.86);
        return true;
      }
      play2dUiChime("hm_body", 0.60);
      return true;
    }

    // Five quick-ping buttons: ENEMY / SNIPER / BREACH / EXTRACT / NEED HELP.
    for (int i = 0; i < 5; ++i) {
      if (!layout.btn_ping[i].contains(cx, cy)) {
        continue;
      }
      if (button == 0) {
        fireQuickRadioPing(i);
      }
      return true;
    }

    // Clicks anywhere inside the panel are swallowed so the camera never fires.
    return layout.panel.contains(cx, cy);
  }

  /** `[1-5]` on the lobby scoreboard: fires that quick radio ping into the world. */
  void fireQuickRadioPing(int slot) {
    if (slot < 0 || slot > 4) {
      return;
    }
    const shooter::gameplay::TacticalRadioPingKind kind =
        static_cast<shooter::gameplay::TacticalRadioPingKind>(slot);
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 aim_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
    shooter::Vec3 ping_pos = player_pos + aim_dir * 18.0;
    shooter::RayQuery query{};
    query.origin = shooter::Vec3{player_pos.x, player_pos.y + 1.62, player_pos.z};
    query.dir = aim_dir;
    query.t_min = 0.0;
    query.t_max = 90.0;
    query.layer_mask = shooter::CollisionLayer::kAll;
    const shooter::RayHit hit = bvh.raycast(query);
    if (hit.hit && hit.t > 1.0) {
      ping_pos = hit.point;
    }
    (void)online_ux.addRadioPing(kind, local_player_id, player_callsign, ping_pos);
    pe_scene.syncOptiwandAndRadioPings(vertical_ctrl.state().optiwand.marked_targets,
                                       online_ux.radioPings(), sim_time_s);
    playRadioPtt(false);
    playRadioPtt(true);
    hud_state.pushKillFeed(std::string("[RADIO] PING: ") +
                           shooter::gameplay::tacticalRadioPingLabel(kind));
  }

  /** `[1-5]` inside the commo-rose: issues that squad order to ALPHA-2. */
  void issueSquadOrderAction(int slot) {
    if (!hud_state.commo_rose_open || slot < 1 || slot > 6) {
      return;
    }
    const shooter::gameplay::SquadOrderKind order =
        static_cast<shooter::gameplay::SquadOrderKind>(slot - 1);
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 aim_point =
        player_pos + shooter::lookDirection(static_cast<double>(yaw_rad),
                                            static_cast<double>(pitch_rad)) * 12.0;
    playRadioPtt(false);
    const std::string reply =
        squad_contracts.issueSquadOrder(order, player_pos, aim_point);
    playRadioPtt(true);
    hud_state.squadmate_order_label = shooter::gameplay::squadOrderName(order);
    hud_state.commo_rose_open = false;
    if (!reply.empty()) {
      hud_state.pushKillFeed("[SQUAD] " + reply);
    }
    // Step 15: `[6] BREACH & FLASH` also briefs the hostile Squad AI 2.0 layer so
    // its members react to the incoming flash and re-post around the threshold.
    if (order == shooter::gameplay::SquadOrderKind::BreachAndFlash) {
      squad_ai2.pushStimulus(shooter::ai::AiSensoryStimulusKind::DoorBreach,
                             aim_point, 22.0);
      hud_state.pushKillFeed("[SQUAD] ALPHA-2: STACKING - FLASH OUT ON BREACH");
    }
    pe_scene.syncSquadAndContracts(squad_contracts, sim_time_s);
  }

  // --------------------------------------------------------------------------
  // Step 16: live mob combat glue (bullet rays, explosions, optical scanning,
  // per-frame tick, HUD mirror).
  // --------------------------------------------------------------------------

  /**
   * Step 16: sweeps one local round through every live mob, hovering Kinetic
   * debris, an AegisBreacher front shield, and the pulsing mob lairs.
   *
   * Hit feedback follows the counter the shot actually needs: a weakpoint strike
   * raises the `Headshot` marker, a front-shield ricochet raises `Armor` (and
   * tells the player to swap to AP), and a kill raises `Kill`. Credits and XP
   * flow into the live backpack tally and the persistent fighter profile.
   */
  void applyLocalShotToMobs(const shooter::Vec3& muzzle, const shooter::Vec3& dir) {
    const double shot_damage =
        std::max(8.0, active_primary_spec.base_damage * (ammo_type ==
        shooter::gameplay::AmmoType::AP
                                                            ? 1.15
                                                            : 1.0));
    const shooter::gameplay::MobShotHitResult hit = mobs_sys.applyBulletRay(
        muzzle, dir, 140.0, shot_damage, ammo_type,
        (udp_client && udp_client->isSocketOpen()) ? nullptr : &server);
    if (!hit.hit) {
      return;
    }

    if (hit.killed) {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Kill, 0.34);
      play2dUiChime("hm_kill", 0.92);
      addCameraShake(0.14);
    } else if (hit.weakpoint_hit) {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Headshot, 0.24);
      play2dUiChime("hm_headshot", 0.88);
    } else if (hit.shield_ricochet) {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Armor, 0.24);
      play2dUiChime("hm_armor", 0.84);
    } else {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Body, 0.20);
      play2dUiChime("hm_body", 0.74);
    }

    // Credits + fighter XP land on the kill, plus a trophy into the bestiary rack.
    if (hit.credits_awarded > 0u) {
      mob_bounty_credits += hit.credits_awarded;
      hud_state.backpack_credits += hit.credits_awarded;
      hideout_econ.profileMut().addXp(hit.xp_awarded > 0u ? hit.xp_awarded : 25u);
      syncStep13UiLists();
    }

    if (!hit.feedback_message.empty()) {
      hud_state.pushKillFeed(hit.feedback_message, hit.killed && hit.weakpoint_hit);
    }

    // Kinetic debris shot out of the air pops a visible shard burst on the spot.
    // The system already emits the KINETIC DEBRIS INTERCEPTED feedback line.
    if (hit.hit_kinetic_debris) {
      pe_scene.vfx.spawnExplosion(hit.hit_point, 1.6);
    }
    if (hit.hit_lair) {
      pe_scene.vfx.spawnExplosion(hit.hit_point, 2.2);
    }

    // When a shield ricochet happened on plain FMJ/HP, spell out the counter.
    if (hit.shield_ricochet && ammo_type != shooter::gameplay::AmmoType::AP) {
      hud_state.pushKillFeed("SHIELD RICOCHET! Use AP (Y)");
    }

    syncStep16Hud();
  }

  /**
   * Step 16: applies one explosive blast to every mob and mob lair. Wired into the
   * frag grenade / remote C4 / 40 mm HE detonation paths so demolition actually
   * clears nests instead of only scorching the floor.
   */
  void applyExplosionToMobs(const shooter::Vec3& center,
                            double radius_m,
                            double max_damage) {
    const std::vector<std::string> log = mobs_sys.applyExplosion(
        center, radius_m, max_damage,
        (udp_client && udp_client->isSocketOpen()) ? nullptr : &server);
    if (log.empty()) {
      return;
    }
    for (const std::string& line : log) {
      hud_state.pushKillFeed(line);
    }
    play2dUiChime("hm_kill", 0.88);
    syncStep16Hud();
  }

  /**
   * Step 16: periodic optical scan through the Binoculars (9), the FPV drone (0),
   * or the Optiwand (U). Every newly scanned archetype pushes a `[CODEX]` line so
   * the player never has to open the modal to learn a weakpoint.
   */
  void stepMobOpticalScan(double dt_s) {
    mob_scan_cooldown_s = std::max(0.0, mob_scan_cooldown_s - std::max(0.0, dt_s));
    const bool scanning = hud_state.binoculars_active || gadgets.drone().active ||
                          hud_state.optiwand_active;
    if (!scanning || mob_scan_cooldown_s > 0.0) {
      return;
    }
    // Two scans per second per device is plenty: the scanner is cone-based, so a
    // held optic sweeps the roster instead of hammering the same target.
    mob_scan_cooldown_s = 0.5;

    const shooter::Vec3 player = getLocalPlayerPos();
    shooter::Vec3 eye{player.x, player.y + 1.62, player.z};
    if (gadgets.drone().active) {
      const shooter::gameplay::FpvReconDrone& drone = gadgets.drone();
      eye = shooter::Vec3{drone.position.x, drone.position.y, drone.position.z};
    }
    const shooter::Vec3 look = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));

    shooter::gameplay::MobBestiaryEntry scanned{};
    if (!mobs_sys.scanMobWithOpticalDevice(eye, look, 90.0, bvh, &scanned)) {
      return;
    }
    hud_state.pushKillFeed("[CODEX] Scanned " + scanned.name +
                           " - Weakpoint: " + scanned.weakpoint_hint);
    hud_state.pushKillFeed("[CODEX] Counterplay: " + scanned.counterplay_hint);
    play2dUiChime("hm_body", 0.70);
    syncStep16Hud();
  }

  /**
   * Step 16 per-frame driver: advances all mob AI, abilities, boss phases and
   * lairs, applies the incoming damage / knockback, spawns the 3D shockwave VFX,
   * re-syncs the mob renderer, and mirrors every `CombatHudState` field.
   */
  void stepStep16Mobs(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);
    if (!(scaled_dt > 0.0)) {
      return;
    }
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 look = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;
    shooter::net::AuthoritativeCellWorld* mob_world_ptr =
        (udp_client && udp_client->isSocketOpen()) ? nullptr : &server;

    // Gravity pull queued by last tick's Behemoth phase rides in as acceleration.
    if (shooter::length(mob_gravity_pull) > 1e-4) {
      if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
        ch->velocity.x += mob_gravity_pull.x * scaled_dt;
        ch->velocity.y += mob_gravity_pull.y * scaled_dt;
        ch->velocity.z += mob_gravity_pull.z * scaled_dt;
      }
      mob_gravity_pull = shooter::Vec3{};
    }

    mob_tick = mobs_sys.step(
        scaled_dt, player_pos, look, player_alive, hud_state.in_safe_zone,
        hud_state.flashlight_on, hud_state.gas_mask_on, hud_state.surface_wetness,
        bvh, mob_world_ptr, local_player_id);

    // --- Incoming mob damage: Safe Zone + God Mode both short-circuit it. ---
    if (mob_tick.player_damage > 0.0 && player_alive && !dev_state.god_mode &&
        !hud_state.in_safe_zone) {
      if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
        // Gas mask halves the toxic acid damage, mirroring the hazard rules.
        double dmg = mob_tick.player_damage;
        if (hud_state.gas_mask_on) {
          dmg *= 0.5;
        }
        const double armor_absorb = std::min<double>(ch->armor, dmg * 0.55);
        ch->armor = static_cast<float>(std::max(0.0, ch->armor - armor_absorb));
        const double hp_dmg = dmg - armor_absorb;
        const double new_health =
            std::max(0.0, static_cast<double>(ch->health) - hp_dmg);
        ch->health = static_cast<float>(new_health);
        if (!(new_health > 0.0)) {
          ch->alive = false;
        }
        hud_state.addDamageDirection(static_cast<double>(std::sin(mob_clock_s)),
                                     std::clamp(dmg / 45.0, 0.30, 1.0));
      }
      addCameraShake(std::clamp(mob_tick.player_damage / 80.0, 0.10, 0.55));
    }

    // --- Queued movement / countermeasure state for the next tick. ---
    mob_gravity_pull = mob_tick.gravity_pull_accel;
    mob_strobe_flash_alpha = std::clamp(mob_tick.strobe_flash_alpha, 0.0, 1.0);

    // --- 3D VFX: one shockwave ring per spawned wave, plus spore bursts. ---
    mob_shockwave_vfx_cooldown_s =
        std::max(0.0, mob_shockwave_vfx_cooldown_s - scaled_dt);
    if (!mob_tick.shockwave_spawn_points.empty() &&
        mob_shockwave_vfx_cooldown_s <= 0.0) {
      mob_shockwave_vfx_cooldown_s = 0.15;
      for (const shooter::Vec3& p : mob_tick.shockwave_spawn_points) {
        pe_scene.mob_renderer.spawnShockwaveRing(p, 15.0, 0xf0a03cu, 1.1);
      }
    }
    for (const shooter::Vec3& p : mob_tick.spore_explosion_points) {
      pe_scene.vfx.spawnExplosion(p, 3.2);
      addCameraShake(0.10);
    }

    // Subtle psychic camera wobble scaled by the live disorientation field, so the
    // Psy-Weaver reads as an unstable view instead of a flat colour wash.
    const double mob_disorient = std::clamp(mob_tick.psy_disorient_alpha, 0.0, 1.0);
    if (mob_disorient > 0.05 && mobs_sys.psyBlockerRemainingSec() <= 0.0) {
      addCameraShake(0.06 * mob_disorient);
    }

    for (const std::string& line : mob_tick.log_messages) {
      hud_state.pushKillFeed(line);
    }

    // --- Optical scan cadence (binos / drone / optiwand). ---
    stepMobOpticalScan(scaled_dt);

    // --- Mirror the whole mob layer into the 3D renderer. ---
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s,
                              scaled_dt);

    // Phase 2: Sync sculpted Union Mech, FPV Fiber Drone & Expedition Hero showcase.
    if (pe_scene.hero_renderer.loadedHeroGlbCount() > 0u) {
      std::vector<shooter::render::HeroEntityVisualState> hero_preview;
      hero_preview.reserve(7u);
      const auto add_hero = [&](std::uint32_t id,
                                shooter::render::HeroEntityKind kind,
                                const shooter::Vec3& pos,
                                double yaw,
                                double scale,
                                double telegraph,
                                std::uint8_t boss_phase) {
        shooter::render::HeroEntityVisualState h{};
        h.entity_id = id;
        h.kind = kind;
        h.position = pos;
        h.yaw_rad = yaw;
        h.scale = scale;
        h.anim_phase_rad = sim_time_s * 1.8 + static_cast<double>(id) * 0.7;
        h.attack_telegraph = telegraph;
        h.boss_phase = boss_phase;
        h.alive = true;
        hero_preview.push_back(h);
      };
      add_hero(9001u, shooter::render::HeroEntityKind::UnionMech,
               {spawn_safe_pos.x + 6.5, spawn_safe_pos.y, spawn_safe_pos.z - 8.5},
               -0.55, 1.0, 0.12, 1u);
      add_hero(9002u, shooter::render::HeroEntityKind::FpvFiberDrone,
               {spawn_safe_pos.x + 3.2 + std::cos(sim_time_s * 0.9) * 1.4,
                spawn_safe_pos.y + 2.55,
                spawn_safe_pos.z - 6.8 + std::sin(sim_time_s * 0.9) * 1.1},
               sim_time_s * 0.7, 1.25, 0.0, 1u);
      add_hero(9003u, shooter::render::HeroEntityKind::CorruptedFactoryBot,
               {spawn_safe_pos.x - 14.0, spawn_safe_pos.y, spawn_safe_pos.z - 22.0},
               0.42, 1.0, 0.25, 1u);
      add_hero(9004u, shooter::render::HeroEntityKind::SlagGolem,
               {spawn_safe_pos.x + 18.0, spawn_safe_pos.y, spawn_safe_pos.z - 34.0},
               -0.35, 1.0, 0.30, 1u);
      add_hero(9005u, shooter::render::HeroEntityKind::PolarBear,
               {spawn_safe_pos.x - 24.0, spawn_safe_pos.y, spawn_safe_pos.z - 28.0},
               0.85, 1.0, 0.10, 1u);
      add_hero(9006u, shooter::render::HeroEntityKind::Yeti,
               {spawn_safe_pos.x - 29.0, spawn_safe_pos.y, spawn_safe_pos.z - 34.0},
               0.50, 1.0, 0.20, 1u);
      add_hero(9007u, shooter::render::HeroEntityKind::RiftLeviathan,
               {spawn_safe_pos.x + 2.0, spawn_safe_pos.y, spawn_safe_pos.z - 52.0},
               0.0, 1.0, 0.35 + 0.25 * std::sin(sim_time_s * 1.2), 2u);
      pe_scene.syncHeroEntities(hero_preview, hud_state.thermal_active, sim_time_s, scaled_dt);
    }
    pe_scene.syncExpeditionStagingProps(spawn_safe_pos);

    syncStep16Hud();
  }

  /** Mirrors every Step-16 `CombatHudState` field from the live mob controller. */
  // -----------------------------------------------------------------
  // Step 17: open-world biomes, 4 seasons and the playable Deep Rift Chasm.
  // -----------------------------------------------------------------

  /** Village Hub centre registered as the permanent Oakridge safe zone. */
  static shooter::Vec3 oakridgeVillageCenter() noexcept {
    return shooter::Vec3{0.0, 0.0, 88.0};
  }

  /** Cycles the four seasons and reports the switch in the kill feed. */
  void cycleBiomeSeason() {
    biome_world.cycleSeason();
    last_biome_tick = shooter::gameplay::BiomeTickOutput{};
    const std::string msg = std::string("[SEASON] Switched to ") +
                            shooter::gameplay::seasonKindName(biome_world.season());
    hud_state.pushKillFeed(msg);
    std::printf("[sh_sandbox] %s\n", msg.c_str());
    play2dUiChime("hm_body", 0.62);
  }

  /** Applies a `--season` token (or the default Spring) to the biome world. */
  void applyInitialBiomeSeason(const std::string& season_param) {
    shooter::gameplay::SeasonKind season = shooter::gameplay::SeasonKind::Spring;
    if (!parseSeasonToken(season_param, &season)) {
      return;
    }
    biome_world.setSeason(season);
    std::printf("[sh_sandbox] [SEASON] Started in %s\n",
                shooter::gameplay::seasonKindName(season));
  }

  /**
   * Step 17: builds the 240x240 m biome world and syncs the Deep Rift Chasm cliff
   * ladders / abyss ziplines onto the scene. The biome atmosphere is attached
   * later, once the SDL renderer is live.
   */
  void setupDungeonMap(std::uint32_t start_floor = 1u,
                       const std::string& dungeon_key = "deep_rift",
                       shooter::gameplay::DungeonDifficultyTier tier =
                           shooter::gameplay::DungeonDifficultyTier::Normal) {
    shooter::gameplay::DungeonDefinition def =
        (dungeon_key == "proving" || dungeon_key == "step19")
            ? shooter::gameplay::makeStep19ProvingDungeon()
            : ((dungeon_key == "cryo_vault" || dungeon_key == "cryo" ||
                dungeon_key == "step21" || dungeon_key == "underground_cryo_vault")
                   ? shooter::gameplay::makeCryoVaultDungeon()
                   : shooter::gameplay::makeWaldauDeepRiftRaidDungeon());
    dungeon_sys.loadDungeon(std::move(def), tier, start_floor);
    dungeon_sys.setResources(28u, 14u);
    (void)shooter::render::buildDungeonFloorArena(dungeon_sys, bvh, &pe_scene);
    if (const auto* fl = dungeon_sys.currentFloor()) {
      server.setGravityScale(fl->gravity_scale);
      client.setGravityScale(fl->gravity_scale);
    }
    is_dungeon_map = true;
    is_biome_world_map = false;
    dungeon_bvh_dirty = false;
    dungeon_last_built_count = dungeon_sys.builtStructures().size();
  }

  void stepStep19Dungeon(double dt_s) {
    if (!is_dungeon_map || !dungeon_sys.isActive()) {
      hud_state.dungeon_hud_active = false;
      hud_state.dungeon_build_mode = false;
      return;
    }
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    if (dungeon_sys.buildModeActive()) {
      (void)dungeon_sys.updateGhostPreview(player_pos, static_cast<double>(yaw_rad), 4.4);
    }
    shooter::gameplay::DungeonTickInput in{};
    in.player_pos = player_pos;
    in.player_yaw_rad = static_cast<double>(yaw_rad);
    in.gas_mask_equipped = gas_mask.equipped;
    in.gas_mask_filter_ratio = gas_mask.filter_ratio;
    in.interact_pressed = dungeon_interact_latch;
    in.dt_s = dt_s;
    dungeon_interact_latch = false;
    last_dungeon_tick = dungeon_sys.step(in);

    if (last_dungeon_tick.floor_changed) {
      const shooter::ArenaGeometrySpec sp =
          shooter::render::buildDungeonFloorArena(dungeon_sys, bvh, &pe_scene);
      if (const auto* fl = dungeon_sys.currentFloor()) {
        server.setGravityScale(fl->gravity_scale);
        client.setGravityScale(fl->gravity_scale);
      }
      server.setWorldBvh(&bvh);
      spawn_safe_pos = sp.player_spawn_pos;
      if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
        ch->position = sp.player_spawn_pos;
        ch->velocity = {};
      }
    } else if (dungeon_bvh_dirty ||
               dungeon_sys.builtStructures().size() != dungeon_last_built_count) {
      (void)shooter::render::rebuildDungeonCollisionBvh(dungeon_sys, bvh);
      server.setWorldBvh(&bvh);
      dungeon_last_built_count = dungeon_sys.builtStructures().size();
      dungeon_bvh_dirty = false;
    }

    pe_scene.syncDungeon(dungeon_sys, sim_time_s);
    // Sync hero enemies, raid bosses, allied Union Mechs, and non-hero Step-16 sculpted mobs.
    std::vector<shooter::render::HeroEntityVisualState> d_heroes;
    for (const auto& en : dungeon_sys.activeEnemies()) {
      if (!en.alive || !en.is_hero_entity) {
        continue;
      }
      shooter::render::HeroEntityVisualState hv{};
      hv.entity_id = 20000u + en.enemy_id;
      hv.kind = en.hero_kind;
      hv.position = en.position;
      hv.yaw_rad = en.yaw_rad;
      hv.scale = (en.hero_kind == shooter::render::HeroEntityKind::RiftLeviathan)
                     ? 1.22
                     : (en.is_boss ? 1.15 : 0.96);
      hv.anim_phase_rad = en.anim_phase_rad;
      hv.attack_telegraph = en.attack_telegraph;
      hv.boss_phase = en.boss_phase;
      hv.alive = en.alive;
      hv.hit_flash = (en.hit_flash_s > 0.01);
      d_heroes.push_back(hv);
    }
    if (const auto* fl = dungeon_sys.currentFloor()) {
      for (std::size_t ai = 0; ai < fl->allies.size(); ++ai) {
        const auto& ally = fl->allies[ai];
        shooter::render::HeroEntityVisualState hv{};
        hv.entity_id = 25000u + static_cast<std::uint32_t>(ai);
        hv.kind = ally.kind;
        hv.position = ally.position;
        hv.yaw_rad = ally.yaw_rad;
        hv.scale = ally.scale;
        hv.anim_phase_rad = sim_time_s * 1.4 + static_cast<double>(ai) * 1.2;
        hv.attack_telegraph = 0.12;
        hv.boss_phase = 1u;
        hv.alive = true;
        d_heroes.push_back(hv);
      }
    }
    pe_scene.syncHeroEntities(d_heroes, hud_state.thermal_active, sim_time_s, dt_s);
    std::vector<shooter::gameplay::MobInstance> d_mobs;
    for (const auto& en : dungeon_sys.activeEnemies()) {
      if (!en.alive || en.is_hero_entity) {
        continue;
      }
      shooter::gameplay::MobInstance m{};
      m.mob_id = 30000u + en.enemy_id;
      m.kind = en.mob_kind;
      m.position = en.position;
      m.home_pos = en.home_pos;
      m.yaw_rad = en.yaw_rad;
      m.height_m = (en.mob_kind == shooter::gameplay::MobKind::GravBehemoth)
                       ? 2.85
                       : ((en.mob_kind == shooter::gameplay::MobKind::VoltPack) ? 1.10 : 1.85);
      m.health = en.hp;
      m.max_health = en.max_hp;
      m.alive = en.alive;
      m.anim_phase_rad = en.anim_phase_rad;
      m.hit_flash_s = en.hit_flash_s;
      m.cloak_alpha = (en.mob_kind == shooter::gameplay::MobKind::Phantom) ? 0.42 : 1.0;
      m.boss_phase = en.boss_phase;
      d_mobs.push_back(m);
    }
    mobs_sys.setVisualMobsForRender(std::move(d_mobs));
    for (const auto& sw_orig : last_dungeon_tick.seismic_wave_origins) {
      pe_scene.mob_renderer.spawnShockwaveRing(sw_orig, 14.0, 0xe879f9u, 1.25);
    }
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, dt_s);
    if (last_dungeon_tick.boss_active) {
      hud_state.mob_boss_active = true;
      hud_state.mob_boss_name = last_dungeon_tick.boss_name;
      hud_state.mob_boss_hp_ratio = last_dungeon_tick.boss_hp_ratio;
      hud_state.mob_boss_phase = last_dungeon_tick.boss_phase;
    } else {
      hud_state.mob_boss_active = false;
    }
    hud_state.dungeon_hud_active = true;
    hud_state.dungeon_title = dungeon_sys.definition().title;
    if (const auto* fl = dungeon_sys.currentFloor()) {
      hud_state.dungeon_floor_label = "F" + std::to_string(fl->floor_number) + " " + fl->name;
    }
    hud_state.dungeon_temp_c = last_dungeon_tick.local_temp_c;
    hud_state.dungeon_core_temp_c = last_dungeon_tick.core_body_temp_c;
    hud_state.dungeon_suit_battery = last_dungeon_tick.suit_battery_ratio;
    hud_state.dungeon_cryo_vignette = last_dungeon_tick.cryo_vignette_alpha;
    hud_state.dungeon_radar_signal = last_dungeon_tick.radar_signal_strength;
    hud_state.dungeon_radar_online = last_dungeon_tick.radar_online;
    hud_state.dungeon_warmed_by_stove = last_dungeon_tick.warmed_by_stove;
    hud_state.dungeon_build_mode = dungeon_sys.buildModeActive();
    const auto& sp = shooter::gameplay::buildableSpec(dungeon_sys.selectedBuildable());
    hud_state.dungeon_selected_buildable = sp.display_name;
    hud_state.dungeon_build_hint = sp.counter_hint;
    hud_state.dungeon_ghost_valid = dungeon_sys.ghostPreview().valid;
    hud_state.dungeon_ghost_reason = dungeon_sys.ghostPreview().reason;
    hud_state.dungeon_scrap_parts = dungeon_sys.scrapParts();
    hud_state.dungeon_electronics_parts = dungeon_sys.electronicsParts();
    hud_state.dungeon_built_count = dungeon_sys.structuresBuiltCount();
  }

  void setupBiomeWorldMap() {
    const shooter::ArenaGeometrySpec spec =
        shooter::buildBiomeWorldArena(bvh, &pe_scene, &biome_world, &vertical_ctrl);
    biome_world_populated = false;
    is_biome_world_map = true;
    use_parkhaus = false;
    use_baunatal = false;
    pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
    std::printf("[sh_sandbox] biome world ready: bvh_tris=%zu regions=%zu ladders=%zu ziplines=%zu\n",
                spec.bvh_triangle_count, biome_world.regions().size(),
                vertical_ctrl.ladders().size(), vertical_ctrl.ziplines().size());
  }

  /**
   * Step 17: authors the biome mob field exactly once per built world so a
   * repeated setup pass never duplicates lairs or hazard pockets.
   */
  void populateBiomeWorldMobs() {
    if (biome_world_populated) {
      return;
    }
    biome_world.populateMobsAndHazards(mobs_sys, interactive_world);
    biome_world_populated = true;
    std::printf("[sh_sandbox] biome mobs=%zu lairs=%zu rift_lairs=%zu\n",
                mobs_sys.aliveMobCount(), mobs_sys.activeLairCount(),
                biome_world.riftBossLairs().size());
  }

  /** Step 17: teleports the local operator cleanly, zeroing velocity everywhere. */
  void teleportLocalPlayer(const shooter::Vec3& dest) {
    if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
      ch->position = dest;
      ch->velocity = shooter::Vec3{};
      ch->grounded = false;
    }
    if (dev_vault_override_active) {
      dev_vault_override_active = false;
      dev_vault_override_pos = dest;
    }
    action_anim.reset();
    vertical_ctrl.forceDismount();
    hud_state.pushKillFeed("[ALL] ARCANE PORTAL TRANSFER COMPLETE");
  }

  /**
   * Step 17: one fixed-tick biome update - portal teleports, Rift radiation /
   * spore exposure, the reduced-gravity assist and the live biome sample.
   */
  void stepStep17Biomes(double dt_s) {
    if (!is_biome_world_map) {
      return;
    }
    const double step_dt = std::max(0.0, dt_s);
    if (!(step_dt > 0.0)) {
      return;
    }
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;
    shooter::CharacterProxyState* ch = findLocalCharacterMut();
    const bool interact_pressed = biome_interact_latch;
    biome_interact_latch = false;

    last_biome_tick = biome_world.step(
        step_dt, player_pos, player_alive, interact_pressed, &mobs_sys);

    if (last_biome_tick.teleported_player) {
      teleportLocalPlayer(last_biome_tick.teleport_destination);
    }

    if (last_biome_tick.environmental_damage > 0.0 && player_alive &&
        !dev_state.god_mode && !hud_state.in_safe_zone && ch != nullptr) {
      // Gas mask halves Rift radiation and spore-cloud exposure, matching the
      // Step-11 hazard rules.
      double dmg = last_biome_tick.environmental_damage;
      if (hud_state.gas_mask_on) {
        dmg *= 0.5;
      }
      const double armor_absorb = std::min<double>(ch->armor, dmg * 0.55);
      ch->armor = static_cast<float>(std::max(0.0, ch->armor - armor_absorb));
      ch->health = static_cast<float>(std::max(0.0, ch->health - (dmg - armor_absorb)));
      if (ch->health <= 0.0f) {
        ch->alive = false;
      }
    }

    // Character gravity is a fixed core constant, so a reduced-gravity biome
    // (Arcane Campus 0.62, Rift Chasm 0.78) is expressed as a clean upward
    // velocity assist while airborne instead of rewriting the shared solver.
    const double gravity_scale = std::clamp(
        last_biome_tick.player_sample.mods.gravity_scale, 0.40, 1.40);
    if (gravity_scale < 0.97 && player_alive && !dev_state.god_mode &&
        ch != nullptr && !ch->grounded) {
      ch->velocity.y += (1.0 - gravity_scale) * shooter::kGravityMps2 * step_dt;
    }

    for (const auto& msg : last_biome_tick.log_messages) {
      hud_state.pushKillFeed(msg);
    }
  }

  /**
   * Step 17: advances every authored Arcane portal pad and transfers the operator
   * back to Oakridge Village when they step onto one.
   */
  void stepEditorArcanePortals(double dt_s) {
    const std::size_t count = std::min(editor_arcane_portals.size(),
                                       editor_arcane_portal_cooldowns.size());
    if (count == 0u) {
      return;
    }
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;
    for (std::size_t i = 0; i < count; ++i) {
      double& cooldown = editor_arcane_portal_cooldowns[i];
      cooldown = std::max(0.0, cooldown - dt_s);
      if (!player_alive || cooldown > 1e-6) {
        continue;
      }
      if (shooter::distance(player_pos, editor_arcane_portals[i]) > 2.4) {
        continue;
      }
      cooldown = 3.0;
      teleportLocalPlayer(oakridgeVillageCenter());
      hud_state.pushKillFeed("[PORTAL] ARCANE PORTAL PAD ACTIVATED - OAKRIDGE VILLAGE");
    }
  }

  /** Step 17: applies one local round to EMP transformers and SporePods. */
  void applyBiomeBulletDamage(const shooter::Vec3& muzzle, const shooter::Vec3& dir) {
    if (!is_biome_world_map || shooter::lengthSq(dir) <= 1e-12) {
      return;
    }
    const double base_damage = std::max(8.0, static_cast<double>(active_primary_spec.base_damage));
    const shooter::gameplay::BiomeShotResult res = biome_world.applyBulletRay(
        muzzle, dir, 220.0, base_damage, &mobs_sys,
        (udp_client && udp_client->isSocketOpen()) ? nullptr : &server);
    if (!res.hit) {
      return;
    }
    pe_scene.vfx.spawnImpact(res.impact_pos,
                             shooter::Vec3{-dir.x, -dir.y, -dir.z},
                             shooter::MaterialSurfaceId::SteelRha);
    if (res.emp_triggered) {
      pe_scene.mob_renderer.spawnShockwaveRing(res.impact_pos, 15.0, 0x38bdf8u, 0.9);
      addCameraShake(0.20);
      play2dUiChime("hm_barrel", 0.92);
    } else if (res.spore_burst) {
      pe_scene.vfx.spawnExplosion(res.impact_pos, 3.1);
      play2dUiChime("hm_barrel", 0.60);
    }
    if (!res.log_message.empty()) {
      hud_state.pushKillFeed(res.log_message);
    }
  }

  /**
   * Step 17: publishes the biome pill, season chip, snow/low-G readouts, Rift raid
   * counter and the player-relative biome footprints on the circular minimap.
   */
  void syncBiomeHudState(const shooter::Vec3& local_pos,
                         double forward_x,
                         double forward_z,
                         double right_x,
                         double right_z) {
    hud_state.biome_radar_zones.clear();
    hud_state.biome_hud_active = is_biome_world_map;
    if (!is_biome_world_map) {
      hud_state.biome_name.clear();
      hud_state.biome_region_label.clear();
      hud_state.biome_season_name.clear();
      hud_state.biome_warning_banner.clear();
      hud_state.biome_accent_hex = 0x4ade80u;
      hud_state.biome_recommended_squad = 1u;
      hud_state.biome_gravity_scale = 1.0;
      hud_state.biome_snow_cover = 0.0;
      hud_state.biome_in_rift_chasm = false;
      hud_state.biome_rift_lairs_cleared = 0;
      hud_state.biome_rift_lairs_total = 0;
      return;
    }

    const shooter::gameplay::BiomeSample sample = biome_world.sampleAt(local_pos);
    hud_state.biome_name = shooter::gameplay::biomeKindName(sample.dominant);
    hud_state.biome_region_label = sample.region_label;
    hud_state.biome_season_name =
        toUpperAscii(shooter::gameplay::seasonKindName(biome_world.season()));
    hud_state.biome_accent_hex =
        shooter::gameplay::biomeAccentHex(sample.dominant);
    hud_state.biome_recommended_squad = sample.recommended_squad;
    hud_state.biome_gravity_scale = sample.mods.gravity_scale;
    hud_state.biome_snow_cover = sample.snow_cover;
    hud_state.biome_in_rift_chasm = sample.in_rift_chasm;
    hud_state.biome_warning_banner = last_biome_tick.banner_warning;

    int cleared = 0;
    const auto& rift_lairs = biome_world.riftBossLairs();
    for (const auto& lair : rift_lairs) {
      if (lair.cleared) {
        ++cleared;
      }
    }
    hud_state.biome_rift_lairs_cleared = cleared;
    hud_state.biome_rift_lairs_total = static_cast<int>(rift_lairs.size());

    for (const auto& region : biome_world.regions()) {
      const shooter::Vec3 delta = region.center - local_pos;
      shooter::render::HudBiomeZoneMarker zone{};
      zone.rel_forward_m = delta.x * forward_x + delta.z * forward_z;
      zone.rel_right_m = delta.x * right_x + delta.z * right_z;
      zone.radius_m = region.radius_m;
      zone.color_hex = shooter::gameplay::biomeAccentHex(region.kind);
      zone.tag = shooter::gameplay::biomeShortTag(region.kind);
      zone.is_rift_chasm = (region.kind == shooter::gameplay::BiomeKind::RiftChasm);
      hud_state.biome_radar_zones.push_back(std::move(zone));
    }
  }

  void syncStep16Hud() {
    const shooter::gameplay::MobSystemTickOutput& tick = mob_tick;

    hud_state.psy_lock_progress =
        std::clamp(tick.psy_lock_progress, 0.0, 1.0) * hs_psy_blocker_scale();
    hud_state.psy_disorient_alpha =
        std::clamp(tick.psy_disorient_alpha, 0.0, 1.0) * hs_psy_blocker_scale();
    hud_state.emp_disrupt_alpha =
        std::clamp(tick.emp_disrupt_alpha, 0.0, 1.0) * hs_anti_shock_scale();
    hud_state.acid_pool_intensity = std::clamp(tick.acid_pool_intensity, 0.0, 1.0);

    // The AegisBreacher strobe is folded into `flash_blind_alpha` by
    // `updateHudState`, which takes the heavier of the strobe and the Step-12
    // tactical flashbang so neither channel ever cancels the other.

    hud_state.mob_boss_active = tick.boss_active;
    hud_state.mob_boss_name = tick.boss_active
                                  ? (tick.boss_name.empty()
                                         ? std::string("GRAV-BEHEMOTH")
                                         : tick.boss_name)
                                  : std::string();
    hud_state.mob_boss_hp_ratio =
        tick.boss_active ? std::clamp(tick.boss_hp_ratio, 0.0f, 1.0f) : 0.0f;
    hud_state.mob_boss_phase = static_cast<std::uint8_t>(
        std::clamp<int>(static_cast<int>(tick.boss_phase), 1, 3));
    hud_state.mob_warning_banner = tick.active_warning_banner;

    hud_state.alive_mob_count = mobs_sys.aliveMobCount();
    hud_state.active_lair_count = mobs_sys.activeLairCount();
    hud_state.total_mob_trophies = mobs_sys.totalTrophyCount();
    hud_state.psy_blocker_s = mobs_sys.psyBlockerRemainingSec();
    hud_state.anti_shock_s = mobs_sys.antiShockRemainingSec();

    // Bestiary codex rows: one per archetype, ready for the eighth modal tab.
    const auto& entries = mobs_sys.bestiary();
    const auto& trophies = mobs_sys.trophies();
    hud_state.bestiary_rows.clear();
    hud_state.bestiary_rows.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
      const shooter::gameplay::MobBestiaryEntry& src = entries[i];
      shooter::render::HudBestiaryRow row{};
      row.name = src.name.empty() ? std::string(shooter::gameplay::mobKindName(src.kind))
                                  : src.name;
      row.ability_summary = src.ability_summary;
      row.weakpoint_hint = src.weakpoint_hint;
      row.counterplay_hint = src.counterplay_hint;
      row.trophy_name = src.trophy_name.empty()
                            ? std::string(shooter::gameplay::mobTrophyName(src.kind))
                            : src.trophy_name;
      row.trophy_credits = src.trophy_credits > 0u
                               ? src.trophy_credits
                               : shooter::gameplay::mobTrophyValueCredits(src.kind);
      row.kills = src.kills;
      row.trophy_count = trophies[i];
      row.discovered = src.discovered;
      row.scanned = src.scanned;
      hud_state.bestiary_rows.push_back(std::move(row));
    }
  }

  /** `1.0` while no PSY-BLOCKER is up, `0.15` while the injector is active. */
  [[nodiscard]] double hs_psy_blocker_scale() const noexcept {
    return mobs_sys.psyBlockerRemainingSec() > 0.0 ? 0.15 : 1.0;
  }

  /** `1.0` while no ANTI-SHOCK patch is up, `0.15` while it is active. */
  [[nodiscard]] double hs_anti_shock_scale() const noexcept {
    return mobs_sys.antiShockRemainingSec() > 0.0 ? 0.15 : 1.0;
  }

  // --------------------------------------------------------------------------
  // Step 18: natural forest wildlife, wind & scent stealth, tracking, hunting.
  // --------------------------------------------------------------------------

  /** True on the Village hub dome, where the butcher counter trades the haul. */
  [[nodiscard]] bool insideVillageSafeZone(const shooter::Vec3& pos) const noexcept {
    const shooter::Vec3 centre = oakridgeVillageCenter();
    const double dx = pos.x - centre.x;
    const double dz = pos.z - centre.z;
    return (dx * dx + dz * dz) <= (24.0 * 24.0);
  }

  /**
   * Step 18: sweeps one operator round through the live wildlife layer.
   *
   * The wildlife solver owns its own animal volumes, so this runs beside the
   * Step-16 mob sweep. Vital neck / chest strikes raise the `Headshot` marker, a
   * clean kill raises `Kill` with a brightly coloured kill-feed row, and a plain
   * body hit raises `Body`. Fighter XP lands on the kill, and a suppressed or
   * subsonic load also spooks far fewer animals than a full-power crack.
   */
  void applyLocalShotToWildlife(const shooter::Vec3& muzzle, const shooter::Vec3& dir) {
    const double base_damage =
        std::max(8.0, static_cast<double>(active_primary_spec.base_damage));
    const bool subsonic = (ammo_type == shooter::gameplay::AmmoType::Subsonic);
    // Every round is an acoustic event: a suppressed subsonic load spooks at well
    // under half the radius of a full-power match round.
    wildlife_sys.notifyGunshot(muzzle, active_loadout_mods.suppressed, subsonic);

    const shooter::gameplay::WildlifeShotResult hit = wildlife_sys.applyBulletRay(
        muzzle, dir, 220.0, base_damage, ammo_type);
    if (!hit.hit) {
      return;
    }

    if (hit.killed) {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Kill, 0.34);
      play2dUiChime("hm_kill", 0.92);
      if (hit.vital_hit || hit.midair_kill) {
        addCameraShake(0.10);
      }
    } else if (hit.vital_hit) {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Headshot, 0.24);
      play2dUiChime("hm_headshot", 0.86);
    } else {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Body, 0.20);
      play2dUiChime("hm_body", 0.72);
    }

    // Visible meat spray right where the round landed, so a gut shot reads.
    pe_scene.vfx.spawnImpact(hit.hit_point,
                             shooter::Vec3{-dir.x, -dir.y, -dir.z},
                             shooter::MaterialSurfaceId::SoftTissue);

    if (hit.xp_awarded > 0u) {
      (void)hideout_econ.profileMut().addXp(hit.xp_awarded);
      syncStep13UiLists();
    }

    if (!hit.feedback_message.empty()) {
      hud_state.pushKillFeed((hit.midair_kill ? "[HUNT] AIRBORNE " : "[HUNT] ") +
                                 hit.feedback_message,
                             hit.killed && hit.vital_hit);
    }
    if (hit.killed) {
      addReplayMarker("hunt",
                      std::string("HARVEST ") +
                          shooter::gameplay::wildlifeKindName(hit.kind),
                      2);
    }
    syncStep18Hud();
  }

  /**
   * Step 18: applies one blast to the wildlife layer. Grenades, 40 mm HE, remote
   * C4 and barrel chains all route through here so a demolition hunt scores the
   * same kills the bullet path does, just with a `DAMAGED` pelt grade.
   */
  void applyExplosionToWildlife(const shooter::Vec3& center,
                                double radius_m,
                                double max_damage) {
    const std::uint32_t kills =
        wildlife_sys.applyExplosion(center, radius_m, max_damage);
    if (kills == 0u) {
      return;
    }
    hud_state.pushKillFeed("[HUNT] BLAST HARVEST x" + std::to_string(kills) +
                           " - PELTS DAMAGED");
    play2dUiChime("hm_kill", 0.84);
    syncStep18Hud();
  }

  /**
   * Step 18: periodic optic sweep through the binocular / thermal lens (9), the FPV
   * drone (0) or the Optiwand (U). Every species inside the cone is tagged for
   * 20 s so the radar paints it and the codex flips to `SCANNED`.
   */
  void stepWildlifeOpticalScan(double dt_s) {
    wildlife_scan_cooldown_s =
        std::max(0.0, wildlife_scan_cooldown_s - std::max(0.0, dt_s));
    const bool scanning = hud_state.binoculars_active || gadgets.drone().active ||
                          hud_state.optiwand_active;
    if (!scanning || wildlife_scan_cooldown_s > 0.0) {
      return;
    }
    // Two sweeps per second is plenty: the tag lasts 20 s and the cone is wide.
    wildlife_scan_cooldown_s = 0.5;

    const shooter::Vec3 player = getLocalPlayerPos();
    shooter::Vec3 eye{player.x, player.y + 1.62, player.z};
    if (gadgets.drone().active) {
      const shooter::gameplay::FpvReconDrone& drone = gadgets.drone();
      eye = shooter::Vec3{drone.position.x, drone.position.y, drone.position.z};
    }
    const shooter::Vec3 look = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));

    std::string label;
    const std::uint32_t spotted =
        wildlife_sys.spotWildlifeWithOptics(eye, look, 120.0, 0.55, &label);
    if (spotted == 0u) {
      return;
    }
    hud_state.pushKillFeed("[HUNT] SPOTTED " + label);
    play2dUiChime("hm_body", 0.66);
    syncStep18Hud();
  }

  /**
   * Step 18 per-frame driver: advances every animal brain (herd panic, pack
   * flanks, charge telegraphs, bear rear-up, bird flight, spider ambush), applies
   * the venom damage over time and the knockback impulse, keeps the wind aligned
   * with the Step-17 seasons, re-syncs the animal rigs / track meshes / carcass
   * rings, and mirrors the whole hunting layer onto the HUD.
   */
  void stepStep18Wildlife(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);
    if (!(scaled_dt > 0.0)) {
      return;
    }
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 look = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;
    const shooter::CharacterProxyState* ch = findLocalCharacterMut();
    const bool crouched =
        ch != nullptr && (ch->stance == shooter::Stance::Crouching ||
                          ch->stance == shooter::Stance::Prone ||
                          hud_state.prone_active);
    // Noise: a sprinting operator is loud enough to carry 40 m across the meadow,
    // while a motionless hunter barely registers against the ambient wind.
    double noise = 0.35;
    if (ch != nullptr) {
      const double horiz_speed = std::hypot(ch->velocity.x, ch->velocity.z);
      noise = std::clamp(horiz_speed / 7.0, 0.0, 1.0) * 0.85 + 0.15;
      if (recent_shot_timer_s > 0.0) {
        noise = std::min(1.5, noise + 0.25);
      }
    }
    if (crouched) {
      noise *= 0.65;
    }

    // The wind swings with the season so the scent compass is a live instrument
    // and never a frozen constant: winter blows colder and harder out of the north.
    const shooter::gameplay::SeasonKind season = biome_world.season();
    double wind_yaw = -2.356194490192345;
    double wind_speed = 3.2;
    switch (season) {
      case shooter::gameplay::SeasonKind::Summer:
        wind_yaw = -0.7853981633974483;
        wind_speed = 2.6;
        break;
      case shooter::gameplay::SeasonKind::Autumn:
        wind_yaw = 2.356194490192345;
        wind_speed = 4.4;
        break;
      case shooter::gameplay::SeasonKind::Winter:
        wind_yaw = 3.14159265358979323846;
        wind_speed = 5.6;
        break;
      case shooter::gameplay::SeasonKind::Spring:
      default:
        break;
    }
    wildlife_sys.setWind(wind_yaw, wind_speed);

    const shooter::gameplay::BiomeSample* biome_sample = nullptr;
    shooter::gameplay::BiomeSample sample{};
    if (is_biome_world_map) {
      sample = biome_world.sampleAt(player_pos);
      biome_sample = &sample;
    }

    last_wildlife_tick = wildlife_sys.step(scaled_dt, player_pos, look, player_alive,
                                           crouched, noise, season, biome_sample);
    const bool immune = dev_state.god_mode || hud_state.in_safe_zone ||
                        insideVillageSafeZone(player_pos);

    // --- Incoming animal damage: charges, mauls, bites and venom over time. ---
    // `player_damage` is the authoritative total and already folds in the venom
    // damage-over-time channel; `venom_damage` is read separately so the toxin
    // bypasses the plate carrier while a boar tusk or bear paw does not.
    if (last_wildlife_tick.player_damage > 0.0 && player_alive && !immune) {
      if (shooter::CharacterProxyState* local = findLocalCharacterMut()) {
        const double venom_dot =
            std::clamp(last_wildlife_tick.venom_damage, 0.0,
                       last_wildlife_tick.player_damage);
        const double physical =
            std::max(0.0, last_wildlife_tick.player_damage - venom_dot);
        // Soft tissue hits are absorbed by the plate carrier first, exactly like
        // every other physical damage channel on the local operator.
        const double armor_absorb = std::min<double>(local->armor, physical * 0.55);
        local->armor = static_cast<float>(std::max(0.0, local->armor - armor_absorb));
        const double hp_dmg = physical - armor_absorb + venom_dot;
        const double new_health =
            std::max(0.0, static_cast<double>(local->health) - hp_dmg);
        local->health = static_cast<float>(new_health);
        if (!(new_health > 0.0)) {
          local->alive = false;
        }
        // Damage direction: the nearest live aggressor gives the bearing.
        const double sy = std::sin(static_cast<double>(yaw_rad));
        const double cy = std::cos(static_cast<double>(yaw_rad));
        double bearing = 0.0;
        double nearest = 1.0e9;
        for (const shooter::gameplay::WildlifeInstance& animal :
             wildlife_sys.animals()) {
          if (!animal.alive) {
            continue;
          }
          const shooter::Vec3 delta = animal.position - player_pos;
          const double dist = std::hypot(delta.x, delta.z);
          if (dist < nearest && dist > 1.0e-4) {
            nearest = dist;
            bearing = std::atan2(delta.x * cy + delta.z * -sy,
                                 delta.x * -sy + delta.z * -cy);
          }
        }
        hud_state.addDamageDirection(bearing,
                                     std::clamp(hp_dmg / 45.0, 0.30, 1.0));
      }
      addCameraShake(std::clamp(last_wildlife_tick.player_damage / 60.0, 0.10, 0.55));
    }
    if (last_wildlife_tick.venom_applied) {
      play2dUiChime("hm_armor", 0.66);
    }

    // --- Charge / maul knockback rides in as an instant velocity impulse. ---
    if (shooter::lengthSq(last_wildlife_tick.knockback_impulse) > 1.0e-4) {
      if (shooter::CharacterProxyState* local = findLocalCharacterMut()) {
        local->velocity.x += last_wildlife_tick.knockback_impulse.x;
        local->velocity.z += last_wildlife_tick.knockback_impulse.z;
        if (last_wildlife_tick.knockback_impulse.y > 0.0) {
          local->velocity.y += last_wildlife_tick.knockback_impulse.y;
          local->grounded = false;
        }
      }
    }

    // --- Hunting bag encumbrance throttles the live movement wish vector. ---
    // `buildInputCommand` multiplies both sticks by this scale, so a 30 kg haul
    // really does walk the operator down to 80 percent of the base speed.
    wildlife_encumbrance_scale =
        std::clamp(last_wildlife_tick.encumbrance_speed_scale, 0.5, 1.0);

    for (const std::string& line : last_wildlife_tick.log_messages) {
      hud_state.pushKillFeed(line);
    }

    stepWildlifeOpticalScan(scaled_dt);

    // --- Mirror the whole wildlife layer into the 3D renderer. ---
    if (wildlife_renderer.isInitialized()) {
      wildlife_renderer.sync(wildlife_sys, hud_state.thermal_active, sim_time_s,
                             scaled_dt);
    }

    syncStep18Hud();
  }

  /**
   * Step 18 `[E]` routing: the Village butcher buys the whole haul when the
   * operator stands inside the hub dome, otherwise the nearest carcass is field
   * dressed. Returns true when the hunting layer consumed the interaction.
   */
  bool tryWildlifeInteractAction(const shooter::Vec3& player_pos) {
    // Village first: the butcher counter always outranks a carcass underfoot, but
    // only takes the `[E]` tap while there is actually a haul to trade, so the
    // hub NPCs underneath stay reachable.
    const shooter::gameplay::HuntingBag& bag = wildlife_sys.bag();
    if (is_biome_world_map && insideVillageSafeZone(player_pos) &&
        !bag.items.empty()) {
      std::uint32_t xp = 0u;
      std::string log;
      const std::uint32_t earned =
          wildlife_sys.sellHuntingHaulAtVillage(wallet_credits, &xp, &log);
      if (earned > 0u) {
        (void)hideout_econ.profileMut().addXp(xp);
        syncStep13UiLists();
        hud_state.pushKillFeed(log);
        play2dUiChime("hm_kill", 0.94);
        addReplayMarker("hunt", "HUNTING HAUL SOLD", 2);
      } else {
        hud_state.pushKillFeed(log.empty() ? "[BUTCHER] EMPTY BAG" : log);
        play2dUiChime("hm_body", 0.42);
      }
      syncStep18Hud();
      return true;
    }

    if (last_wildlife_tick.nearest_carcass_id == 0u) {
      return false;
    }
    const shooter::gameplay::WildlifeFieldDressResult dressed =
        wildlife_sys.fieldDressNearestCarcass(player_pos);
    if (!dressed.success) {
      return false;
    }
    hud_state.pushKillFeed("[HUNT] " + dressed.feedback_message);
    if (dressed.venom_glands_gained > 0u) {
      hud_state.pushKillFeed("[HUNT] VENOM GLANDS +" +
                             std::to_string(dressed.venom_glands_gained) +
                             " - CRAFT AN ANTIDOTE");
    }
    (void)hideout_econ.profileMut().addXp(15u);
    syncStep13UiLists();
    play2dUiChime("hm_body", 0.82);
    syncStep18Hud();
    return true;
  }

  /** `[H]`: clears the spider venom load when the operator is actually poisoned. */
  bool cureWildlifeVenomAction() {
    if (wildlife_sys.venomIntensity() <= 0.01) {
      return false;
    }
    wildlife_sys.cureVenom(12.0);
    hud_state.venom_intensity = wildlife_sys.venomIntensity();
    hud_state.pushKillFeed("[MEDKIT] VENOM CLEARED - RESISTANCE 12s");
    play2dUiChime("hm_kill", 0.80);
    syncStep18Hud();
    return true;
  }

  /** Mirrors every Step-18 `CombatHudState` field from the live wildlife layer. */
  void syncStep18Hud() {
    const auto& tick = last_wildlife_tick;
    const auto& bag = wildlife_sys.bag();

    // The strip is data-driven: it only claims HUD band width while the layer
    // actually holds an animal, so an empty arena keeps every pre-Step-18 layout.
    hud_state.wildlife_hud_active = !wildlife_sys.animals().empty();
    hud_state.alive_wildlife_count = wildlife_sys.aliveCount();
    hud_state.harvestable_carcass_count = wildlife_sys.harvestableCarcassCount();

    // Wind telemetry: the arrow is the wind blow direction inside the player's
    // own yaw frame, so 0 rad reads as a tailwind and pi as a headwind.
    const shooter::Vec3 wind = shooter::normalized(tick.wind_dir_xz, {1.0, 0.0, 0.0});
    const double sy = std::sin(static_cast<double>(yaw_rad));
    const double cy = std::cos(static_cast<double>(yaw_rad));
    const double right_c = wind.x * cy + wind.z * -sy;
    const double fwd_c = wind.x * -sy + wind.z * -cy;
    hud_state.wind_relative_angle_rad = std::atan2(right_c, fwd_c);
    hud_state.wind_speed_mps = std::max(0.0, tick.wind_speed_mps);
    char wind_buf[48];
    const std::string compass = tick.wind_compass_label.empty()
                                    ? wildlife_sys.windCompassLabel()
                                    : tick.wind_compass_label;
    std::snprintf(wind_buf, sizeof(wind_buf), "%s %.1fm/s", compass.c_str(),
                  hud_state.wind_speed_mps);
    hud_state.wind_compass_label = wind_buf;
    hud_state.wind_favorable_upwind = tick.wind_favorable_upwind;

    hud_state.hunting_bag_weight_kg = std::max(0.0, bag.total_weight_kg);
    hud_state.hunting_bag_value_credits = bag.total_value_credits;
    hud_state.hunting_trophies_carried = static_cast<std::uint32_t>(bag.items.size());
    hud_state.venom_intensity = std::clamp(wildlife_sys.venomIntensity(), 0.0, 1.0);
    hud_state.ghillie_buff_s = std::max(0.0, wildlife_sys.ghillieRemainingS());
    hud_state.wildlife_warning_banner = tick.warning_banner;

    // Prompt: the butcher counter wins inside the hub dome, otherwise the field
    // dress chip mirrors the solver's own carcass read-out.
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    if (is_biome_world_map && insideVillageSafeZone(player_pos) &&
        !bag.items.empty()) {
      hud_state.hunting_prompt =
          "[E] SELL HUNTING HAUL (" +
          std::to_string(static_cast<unsigned>(bag.items.size())) + " / " +
          std::to_string(static_cast<unsigned>(bag.total_value_credits)) + "cr)";
    } else if (hud_state.harvestable_carcass_count > 0u &&
               tick.nearest_carcass_id != 0u) {
      // The solver emits `PRESS [F] FIELD-DRESS ...`; the game binds `[E]`, so the
      // prefix is rewritten rather than duplicated.
      std::string prompt = tick.field_dress_prompt;
      const std::string from = "PRESS [F]";
      const std::string to = "[E]";
      const std::size_t at = prompt.find(from);
      if (at != std::string::npos) {
        prompt.replace(at, from.size(), to);
      }
      hud_state.hunting_prompt = prompt;
    } else {
      hud_state.hunting_prompt.clear();
    }

    // Wildlife codex rows: one per species, ready for the eighth modal tab.
    const auto& entries = wildlife_sys.codex();
    hud_state.wildlife_codex_rows.clear();
    hud_state.wildlife_codex_rows.reserve(entries.size());
    for (const shooter::gameplay::WildlifeCodexEntry& src : entries) {
      shooter::render::HudBestiaryRow row{};
      row.name = src.name.empty()
                     ? std::string(shooter::gameplay::wildlifeKindName(src.kind))
                     : src.name;
      row.ability_summary =
          src.behavior_summary.empty()
              ? std::string(shooter::gameplay::wildlifeRoleTag(src.kind))
              : src.behavior_summary;
      row.weakpoint_hint = src.hunting_hint;
      row.counterplay_hint =
          std::string(shooter::gameplay::wildlifeHabitatHint(src.kind));
      row.trophy_name =
          src.trophy_name.empty()
              ? std::string(shooter::gameplay::wildlifeTrophyName(src.kind))
              : src.trophy_name;
      row.trophy_credits =
          src.base_credits > 0u
              ? src.base_credits
              : shooter::gameplay::wildlifeBaseTrophyCredits(src.kind);
      row.kills = src.kills;
      row.trophy_count = static_cast<std::uint16_t>(
          std::min<std::uint32_t>(src.harvests, 0xFFFFu));
      row.discovered = src.discovered;
      row.scanned = src.spotted;
      hud_state.wildlife_codex_rows.push_back(std::move(row));
    }
  }

  /**
   * Step 18: pushes every animal the optic tagged (or any predator actively
   * charging) onto the circular radar with a player-yaw relative offset. The
   * `forward_x` / `right_x` pair comes from the caller's already-built frame so
   * the wildlife blips share the exact axes of every other blip.
   */
  void pushWildlifeRadarBlips(const shooter::Vec3& local_pos,
                              double forward_x,
                              double forward_z,
                              double right_x,
                              double right_z) {
    auto pushBlip = [&](const shooter::Vec3& world_pos,
                        shooter::render::RadarBlipKind kind,
                        std::string tag) {
      const shooter::Vec3 delta = world_pos - local_pos;
      shooter::render::HudRadarBlip blip{};
      blip.rel_forward_m = delta.x * forward_x + delta.z * forward_z;
      blip.rel_right_m = delta.x * right_x + delta.z * right_z;
      blip.kind = kind;
      blip.tag = std::move(tag);
      hud_state.radar_blips.push_back(std::move(blip));
    };
    for (const shooter::gameplay::WildlifeInstance& animal : wildlife_sys.animals()) {
      if (!animal.alive) {
        // Harvestable carcasses are the whole point of the hunting loop, so they
        // always paint once they are within radar range.
        if (animal.carcass_harvestable &&
            shooter::distance(animal.position, local_pos) <= hud_state.radar_range_m) {
          pushBlip(animal.position, shooter::render::RadarBlipKind::Carcass,
                   std::string(shooter::gameplay::wildlifeKindName(animal.kind)) +
                       " CARCASS");
        }
        continue;
      }
      const bool tagged = animal.spotted_s > 0.0;
      const bool charging =
          animal.state == shooter::gameplay::WildlifeState::Charge ||
          animal.state == shooter::gameplay::WildlifeState::WindupCharge ||
          animal.state == shooter::gameplay::WildlifeState::ThreatDisplay;
      if (!tagged && !charging) {
        continue;
      }
      if (shooter::distance(animal.position, local_pos) > hud_state.radar_range_m) {
        continue;
      }
      pushBlip(animal.position, shooter::render::RadarBlipKind::Wildlife,
               std::string(shooter::gameplay::wildlifeKindName(animal.kind)));
    }
  }

  /**
   * Step 13 per-frame driver: steps the gadgets (tripwire triggers, drone
   * battery), the allied squadmate (order follow / revive), the market price
   * drift, the LOD streamer, and mirrors the 3D hardware.
   */
  void stepStep13Systems(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;

    // --- FPV drone flight: WASD + Space/Ctrl translation, mouse yaw / pitch. ---
    if (gadgets.drone().active) {
      // Turbo: holding `Shift` multiplies both translation sticks by 1.8.
      const double turbo =
          action_map.isDown("sprint") ? kDroneTurboMultiplier : 1.0;
      gadgets.stepDrone(scaled_dt, player_pos,
                        static_cast<double>(action_map.axis("move_y")) * turbo,
                        static_cast<double>(action_map.axis("move_x")) * turbo,
                        action_map.isDown("jump")
                            ? 1.0
                            : (action_map.isDown("crouch") ? -1.0 : 0.0),
                        drone_look_dyaw, drone_look_dpitch, bvh, &server, nullptr);
      drone_look_dyaw = 0.0;
      drone_look_dpitch = 0.0;
      if (!gadgets.drone().active) {
        hud_state.pushKillFeed("[RECON] DRONE BATTERY DEPLETED - AUTO RECALLED");
        play2dUiChime("radio_ptt_close", 0.48);
      }
    }
    drone_look_dyaw = 0.0;
    drone_look_dpitch = 0.0;

    // --- Gadgets: tripwire triggers, drone battery recharge on recall. ---
    const shooter::gameplay::GadgetTickOutput gadget_out =
        gadgets.stepWorld(scaled_dt, bvh, &server);
    for (const shooter::gameplay::GadgetDetonationEvent& det :
         gadget_out.detonations) {
      pe_scene.vfx.spawnExplosion(det.position, det.radius_m);
      applyExplosionToMobs(det.position, det.radius_m, 120.0);
      applyExplosionToWildlife(det.position, det.radius_m, 120.0);
      if (!det.summary.empty()) {
        hud_state.pushKillFeed(det.summary);
      }
      addReplayMarker(det.is_c4 ? "c4" : "tripwire",
                      det.summary.empty() ? std::string("GADGET DETONATION")
                                          : det.summary,
                      2);
    }
    for (const std::string& msg : gadget_out.log_messages) {
      hud_state.pushKillFeed(msg);
    }
    if (gadget_out.light_shattered) {
      applyFloorBreakerLighting();
    }

    // --- Allied squadmate, contract stages, and killhouse timer. ---
    const shooter::gameplay::SquadContractTickOutput squad_out =
        squad_contracts.step(scaled_dt, player_pos, player_alive,
                             hud_state.player_downed, bvh, &interactive_world,
                             (udp_client && udp_client->isSocketOpen()) ? nullptr
                                                                       : &server);
    if (squad_out.squadmate_fired) {
      pe_scene.vfx.addTracer(squad_out.squadmate_muzzle, squad_out.squadmate_target,
                             0x7fe0a0u);
    }
    if (squad_out.player_revived_by_ally) {
      hud_state.player_downed = false;
      hud_state.bleedout_remaining_s = 0.0;
      hud_state.pushKillFeed("[SQUAD] ALPHA-2 REVIVED YOU - GET BACK IN THE FIGHT");
      play2dUiChime("hm_kill", 0.94);
    }
    // Step 15: ALPHA-2's `BREACH & FLASH` order actually detonates a flashbang, so
    // every hostile bot caught in the burst is stunned and the hostile Squad AI 2.0
    // layer is briefed on the breach through a shared sensory stimulus.
    if (squad_out.squadmate_threw_flash) {
      const shooter::Vec3 flash_pos = squad_out.flash_target_pos;
      for (auto& slot : server.playersMut()) {
        if (slot.character.entity_id == local_player_id ||
            slot.character.team_id == 0u || !slot.character.alive) {
          continue;
        }
        if (shooter::distance(slot.character.position, flash_pos) <= 9.0) {
          squad_ai2.staggerEntity(slot.character.entity_id, 2.6);
        }
      }
      squad_ai2.pushStimulus(shooter::ai::AiSensoryStimulusKind::DoorBreach,
                             flash_pos, 24.0);
      squad_ai2.pushStimulus(shooter::ai::AiSensoryStimulusKind::LightBeam,
                             flash_pos, 20.0);
      pe_scene.vfx.spawnExplosion(flash_pos, 3.2);
      if (audio && audio->initialized()) {
        fs::audio::SpatialSourceParams bang{};
        bang.position = fs::Vector3(static_cast<float>(flash_pos.x),
                                    static_cast<float>(flash_pos.y + 1.2),
                                    static_cast<float>(flash_pos.z));
        bang.gain = 0.92;
        bang.refDistance = 4.0;
        bang.maxDistance = 80.0;
        bang.indoorFactor = zone_profile.indoor_factor;
        bang.enableDoppler = false;
        (void)audio->playClip3D("explosion", bang);
      }
      hud_state.pushKillFeed("[SQUAD] ALPHA-2 FLASH OUT - HOSTILES STUNNED");
      addCameraShake(0.16);
      play2dUiChime("hm_headshot", 0.78);
    }
    for (const std::string& msg : squad_out.log_messages) {
      hud_state.pushKillFeed(msg);
    }
    if (squad_out.contract_completed_now) {
      const shooter::gameplay::RaidContractState& contract =
          squad_contracts.contract();
      wallet_credits += contract.reward_credits;
      hideout_econ.profileMut().addXp(contract.reward_xp);
      hideout_econ.profileMut().raids_extracted += 1u;
      syncStep13UiLists();
      addReplayMarker("contract", "RAID CONTRACT COMPLETE", 3);
      play2dUiChime("hm_kill", 0.96);
    }
    if (squad_out.killhouse_finished_now) {
      hideout_econ.profileMut().best_killhouse_s =
          (hideout_econ.profile().best_killhouse_s <= 0.0)
              ? squad_out.killhouse_final_time_s
              : std::min(hideout_econ.profile().best_killhouse_s,
                         squad_out.killhouse_final_time_s);
      hideout_econ.profileMut().best_moa = squad_out.killhouse_final_moa;
      hideout_econ.profileMut().addXp(120u);
      syncStep13UiLists();
      addReplayMarker("killhouse", "KILLHOUSE COURSE CLEARED", 3);
      play2dUiChime("hm_kill", 0.96);
    }
    hud_state.killhouse_active = squad_contracts.killhouse().active;
    hud_state.killhouse_timer_s = squad_contracts.killhouse().elapsed_s +
                                  squad_contracts.killhouse().penalty_s;
    hud_state.killhouse_targets_left = squad_contracts.remainingKillhouseHostiles();
    if (squad_contracts.contract().stage !=
        shooter::gameplay::RaidContractStage::Inactive) {
      hud_state.contract_objective = squad_contracts.contractObjectiveLabel();
      hud_state.contract_progress = squad_contracts.contractProgressRatio();
    } else if (hud_state.killhouse_active) {
      hud_state.contract_objective.clear();
      hud_state.contract_progress = 0.0;
    }
    hud_state.squadmate_hp_ratio =
        squad_contracts.squadmate().max_health > 0.0f
            ? std::clamp(squad_contracts.squadmate().health /
                             squad_contracts.squadmate().max_health,
                         0.0f, 1.0f)
            : 0.0f;
    hud_state.squadmate_order_label =
        shooter::gameplay::squadOrderName(squad_contracts.squadmate().order);

    // --- Dynamic Flea Market demand / price drift. ---
    hideout_econ.stepMarketPrices(sim_time_s);
    syncStep13UiLists();

    // --- Binocular rangefinder sample along the live aim ray. ---
    if (hud_state.binoculars_active) {
      const shooter::Vec3 eye_pos{player_pos.x, player_pos.y + 1.62, player_pos.z};
      const shooter::Vec3 look_dir = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      gadgets.updateBinocularsRangefinder(eye_pos, look_dir, bvh, &server);
      const shooter::gameplay::BinocularsState& binos = gadgets.binoculars();
      hud_state.rangefinder_m = binos.measured_distance_m;
      hud_state.rangefinder_tag =
          binos.target_label.empty() ? std::string("TARGET: NONE") : binos.target_label;
      hud_state.binoculars_zoom = binos.zoom_level;
    }

    // --- Gadget + squad HUD mirrors from the authoritative systems. ---
    hud_state.drone_active = gadgets.drone().active;
    hud_state.drone_battery = std::clamp(gadgets.drone().battery_ratio, 0.0, 1.0);
    hud_state.binoculars_active = gadgets.binoculars().active;
    hud_state.thermal_active = gadgets.binoculars().thermal_active;
    hud_state.tripwire_ammo = gadgets.tripwireAmmo();
    hud_state.c4_ammo = gadgets.c4Ammo();
    hud_state.c4_armed = gadgets.hasArmedC4();
    hud_state.gas_mask_on = gas_mask.equipped;
    hud_state.gas_mask_filter = std::clamp(gas_mask.filter_ratio, 0.0, 1.0);

    // --- Distance-hysteresis LOD streaming around the live camera. ---
    const shooter::Vec3 lod_viewer =
        pe_scene.camera
            ? shooter::Vec3{pe_scene.camera->position.x, pe_scene.camera->position.y,
                            pe_scene.camera->position.z}
            : player_pos;
    const fs::spatial::LodStreamStepResult lod =
        pe_scene.updateLodStreaming(lod_viewer, sim_time_s);
    hud_state.lod_loaded_chunks = lod.loaded_count;
    hud_state.lod_visible_chunks =
        lod.high_count + lod.med_count + lod.low_count;

    // --- 3D hardware mirrors. ---
    pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, hideDroneMeshNow());
    pe_scene.syncSquadAndContracts(squad_contracts, sim_time_s, scaled_dt);
  }

  /**
   * Records one live combat keyframe into the 10 Hz replay timeline with the
   * subject pose, every live character, and the recent tracer tails.
   */
  void recordReplayFrame() {
    fs::replay::ReplayKeyFrame frame{};
    frame.t = sim_time_s;

    const shooter::CharacterProxyState local = localProxySnapshot();
    const double half_yaw = static_cast<double>(yaw_rad) * 0.5;
    const double half_pitch = static_cast<double>(pitch_rad) * 0.5;
    // Yaw-then-pitch quaternion for the subject orientation.
    const double cy = std::cos(half_yaw);
    const double sy = std::sin(half_yaw);
    const double cp = std::cos(half_pitch);
    const double sp = std::sin(half_pitch);
    frame.subject_pose = fs::replay::Pose7{
        static_cast<float>(local.position.x), static_cast<float>(local.position.y),
        static_cast<float>(local.position.z), static_cast<float>(-sy * sp),
        static_cast<float>(cy * sp), static_cast<float>(sy * cp),
        static_cast<float>(cy * cp)};

    auto pushEntity = [&frame](const auto& ch) {
      fs::replay::ReplayEntitySample sample{};
      sample.entity_id = static_cast<std::uint64_t>(ch.entity_id);
      sample.team_id = ch.team_id;
      sample.pose = fs::replay::Pose7{
          static_cast<float>(ch.position.x), static_cast<float>(ch.position.y),
          static_cast<float>(ch.position.z), 0.0f, 0.0f, 0.0f, 1.0f};
      sample.yaw_rad = ch.yaw_rad;
      sample.pitch_rad = ch.pitch_rad;
      sample.health = ch.health;
      sample.armor = ch.armor;
      sample.stance = static_cast<std::uint8_t>(ch.stance);
      sample.alive = ch.alive;
      frame.entities.push_back(sample);
    };

    if (udp_client && udp_client->isSocketOpen()) {
      pushEntity(udp_client->predicted().localPredictedState());
      for (const auto& rem : udp_client->predicted().remoteEntities()) {
        pushEntity(rem);
      }
    } else {
      for (const auto& slot : server.players()) {
        pushEntity(slot.character);
      }
    }
    // Record every tracer the world fired recently so a killcam replay draws the
    // exact shot lines that killed the player.
    std::vector<ReplayTracerTail> live_tails;
    if (udp_client && udp_client->isSocketOpen()) {
      for (const auto& ev : pending_combat_events) {
        for (const auto& tracer : ev.tracers) {
          live_tails.push_back(ReplayTracerTail{tracer.start, tracer.end, sim_time_s});
        }
      }
    } else {
      for (const auto& tracer : server.lastTickTracers()) {
        live_tails.push_back(ReplayTracerTail{tracer.start, tracer.end, sim_time_s});
      }
    }
    for (const ReplayTracerTail& tail : live_tails) {
      replay_recent_tracers.push_back(tail);
    }
    // Keep only a 0.35 s tail so each keyframe stays compact.
    std::erase_if(replay_recent_tracers, [this](const ReplayTracerTail& tail) {
      return tail.t < sim_time_s - 0.35;
    });
    for (const ReplayTracerTail& rec : replay_recent_tracers) {
      fs::replay::ReplayTracerSample tracer{};
      tracer.x0 = static_cast<float>(rec.start.x);
      tracer.y0 = static_cast<float>(rec.start.y);
      tracer.z0 = static_cast<float>(rec.start.z);
      tracer.x1 = static_cast<float>(rec.end.x);
      tracer.y1 = static_cast<float>(rec.end.y);
      tracer.z1 = static_cast<float>(rec.end.z);
      tracer.color_hex = 0xffdd66u;
      frame.tracers.push_back(tracer);
    }
    replay_timeline.pushFrame(std::move(frame));
  }

  /**
   * Advances the replay recorder on the 10 Hz cadence and appends kill /
   * headshot / death / airdrop markers the moment they happen. When a playback
   * viewer owns the camera the simulate clock is skipped and the 3D scene is
   * driven straight from `ReplayPlayback`.
   */
  void stepReplaySystem(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);

    // --- Marker capture: kills, headshots, deaths, C4, and airdrops. ---
    // Kills and headshots are tracked separately so the scrubber marks a
    // headshot kill with its own crimson severity-3 notch instead of collapsing
    // both counters into one generic "elimination" tick.
    if (match_stats.kills > replay_kills_seen) {
      for (std::size_t i = match_stats.kills - replay_kills_seen; i > 0u; --i) {
        addReplayMarker("kill", "ELIMINATION", 3);
      }
      replay_kills_seen = match_stats.kills;
    }
    if (match_stats.headshots > replay_headshots_seen) {
      for (std::size_t i = match_stats.headshots - replay_headshots_seen; i > 0u;
           --i) {
        addReplayMarker("headshot", "HEADSHOT", 3);
      }
      replay_headshots_seen = match_stats.headshots;
    }
    // One marker per newly triggered airdrop descent (drop ids only grow).
    const shooter::gameplay::AirdropSupplyEvent& airdrop =
        security_events.airdrop();
    if (airdrop.active && airdrop.drop_id != replay_airdrop_id_seen) {
      replay_airdrop_id_seen = airdrop.drop_id;
      addReplayMarker("airdrop", "AIRDROP INBOUND", 2);
    }

    // --- Live recording at the primary 10 Hz cadence. ---
    if (!hud_state.replay_active) {
      if (replay_cadence.due(sim_time_s).has_value()) {
        recordReplayFrame();
      }
      // Keep the transport readout meaningful while the viewer is closed.
      if (hud_state.replay_time_label.empty()) {
        hud_state.replay_time_label = "00.0s / 00.0s";
      }
      return;
    }

    // --- Replay playback owns the clock and the camera. ---
    replay_playback.advance(scaled_dt);
    hud_state.replay_playing = replay_playback.playing();
    hud_state.replay_speed = replay_playback.speed();
    hud_state.replay_progress = replay_playback.normalizedProgress();
    hud_state.replay_cam_label =
        fs::replay::replayCameraModeName(replay_playback.cameraMode());

    const double now_t = replay_playback.currentTime();
    const double head_t = replay_timeline.end();
    char time_buf[48];
    std::snprintf(time_buf, sizeof(time_buf), "%05.1fs / %05.1fs", now_t, head_t);
    hud_state.replay_time_label = time_buf;
    if (const fs::replay::ReplayMarker* marker =
            replay_timeline.recentMarkerAt(now_t, 3.0)) {
      hud_state.replay_marker_label = "[" + marker->category + "] " + marker->label;
    } else {
      hud_state.replay_marker_label.clear();
    }

    // Free-cam flight from the same WASD axis input the player already holds.
    if (replay_playback.cameraMode() == fs::replay::ReplayCameraMode::FreeCam) {
      replay_playback.moveFreeCam(static_cast<double>(action_map.axis("move_y")),
                                  static_cast<double>(action_map.axis("move_x")),
                                  action_map.isDown("jump") ? 1.0 : 0.0, scaled_dt,
                                  14.0);
    }
    if (replay_playback.active()) {
      pe_scene.syncFromReplayPlayback(replay_playback, scaled_dt);
    }
  }

  /** `F4`: cycles `CLASSIC -> GI+BLOOM -> ULTRA+FXAA` and logs the new preset. */
  void cyclePostFxPreset() {
    postfx_ctrl.cyclePreset();
    hud_state.postfx_label = postfx_ctrl.presetName();
    std::string msg = std::string("[POST-FX] PRESET: ") + postfx_ctrl.presetName();
    if (!postfx_ctrl.giPipelineEnabled()) {
      msg += " (DIRECT RENDER)";
    }
    hud_state.pushKillFeed(msg);
    play2dUiChime("hm_body", 0.62);
  }

  /**
   * F8: triggers the next Dynamic Raid Event. The first press calls in a rooftop
   * airdrop supply crate, the second launches the WARDEN HEAVY-01 boss patrol,
   * and further presses alternate the two live events.
   */
  void triggerNextRaidEvent() {
    const shooter::Vec3 ppos = getLocalPlayerPos();
    if (raid_event_step % 2 == 0) {
      const shooter::Vec3 pad = security_events.defaultAirdropPad();
      (void)ppos;
      security_events.triggerAirdrop(pad, 26.0);
      hud_state.raid_event_banner = "AIRDROP INCOMING - ROOFTOP";
      hud_state.pushKillFeed("[RAID EVENT] AIRDROP SUPPLY CRATE INBOUND - ROOFTOP PAD");
    } else {
      const shooter::Vec3 anchor{ppos.x + 6.0, ppos.y, ppos.z - 9.0};
      security_events.triggerBossPatrol(
          anchor,
          (udp_client && udp_client->isSocketOpen()) ? nullptr : &server);
      const std::string callsign = security_events.bossEvent().boss_callsign;
      hud_state.raid_event_banner = "BOSS SQUAD: " + callsign;
      hud_state.pushKillFeed("[RAID EVENT] ELITE PATROL DEPLOYED - " + callsign);
    }
    ++raid_event_step;
    play2dUiChime("hm_kill", 0.80);
  }

  /** `[.]` / double-tap Ctrl: toggles prone with BVH headroom verification. */
  void toggleProneStance() {
    shooter::CharacterProxyState* ch = findLocalCharacterMut();
    if (ch == nullptr || !ch->alive) {
      return;
    }
    if (action_anim.state().isActive()) {
      return;
    }
    if (tactical_move.toggleProne(*ch, bvh)) {
      hud_state.prone_active = (ch->stance == shooter::Stance::Prone);
      hud_state.pushKillFeed(hud_state.prone_active ? "[MOVE] GOING PRONE"
                                                    : "[MOVE] STANDING UP");
    } else {
      hud_state.pushKillFeed("[MOVE] NOT ENOUGH HEADROOM TO RISE");
    }
    play2dUiChime("hm_body", 0.55);
  }

  /** `[Alt]` / `[;]`: toggles the weapon bipod / parapet brace (~65% less recoil). */
  void toggleWeaponMountAction() {
    const shooter::CharacterProxyState* ch = findLocalCharacterMut();
    if (ch == nullptr) {
      return;
    }
    const bool was_mounted = tactical_move.state().weapon_mounted;
    if (!tactical_move.toggleWeaponMount(*ch, bvh) && !was_mounted) {
      hud_state.pushKillFeed("[MOUNT] NO PARAPET OR BIPOD SURFACE AHEAD");
      hud_state.weapon_mounted = false;
      play2dUiChime("hm_body", 0.45);
      return;
    }
    hud_state.weapon_mounted = tactical_move.state().weapon_mounted;
    hud_state.pushKillFeed(hud_state.weapon_mounted
                               ? "[MOUNT] WEAPON BRACED - 65% RECOIL & SWAY CUT"
                               : "[MOUNT] WEAPON FREE");
    play2dUiChime("hm_body", 0.62);
  }

  /** `[,]`: tactile qualitative magazine inspection (no numeric ammo counter). */
  void checkMagAction() {
    std::uint16_t ammo = hud_state.ammo_in_mag;
    std::uint16_t capacity = active_primary_spec.mag_capacity;
    bool chamber = hud_state.round_in_chamber;
    if (const auto* slot = server.findPlayer(local_player_id)) {
      const auto& ws = (slot->active_slot == 0u) ? slot->primary_weapon
                                                : slot->secondary_weapon;
      ammo = ws.ammo_in_mag;
      chamber = ws.round_in_chamber;
      capacity = shooter::weapons::findWeaponPreset(ws.weapon_id).mag_capacity;
    }
    tactical_move.startCheckMag(ammo, capacity, chamber);
    hud_state.mag_check_text = tactical_move.state().last_mag_label;
    hud_state.mag_check_alpha = 1.0;
    hud_state.pushKillFeed("[MAG CHECK] " + hud_state.mag_check_text);
    play2dUiChime("hm_body", 0.50);
  }

  /** `[Ctrl]` + `[Shift]` forward: momentum-driven tactical sprint-slide. */
  void tryTacticalSprintSlide() {
    shooter::CharacterProxyState* ch = findLocalCharacterMut();
    if (ch == nullptr || !ch->alive) {
      return;
    }
    const double forward = action_map.axis("move_y");
    if (tactical_move.tryStartSprintSlide(*ch, static_cast<double>(yaw_rad),
                                          forward, true)) {
      hud_state.slide_active = true;
      hud_state.weapon_mounted = false;
      hud_state.pushKillFeed("[MOVE] TACTICAL SPRINT-SLIDE");
      play2dUiChime("hm_body", 0.68);
    }
  }

  /** Rough proximity test used to decide whether `[E]` is a tap or a lean hold. */
  [[nodiscard]] bool isNearInteractable() const {
    return !hud_state.interact_prompt.empty();
  }

  /**
   * Periodically classifies the listener's acoustic environment by probing the
   * BVH for an overhead ceiling plus four lateral walls, then retunes the reverb
   * bus and publishes the `CONCRETE GARAGE` / `OPEN ROOFTOP` HUD badge.
   */
  void updateAcousticZone(double dt_s) {
    acoustic_probe_timer_s += dt_s;
    if (acoustic_probe_timer_s < 0.25) {
      return;
    }
    acoustic_probe_timer_s = 0.0;

    const shooter::Vec3 ppos = getLocalPlayerPos();
    const shooter::Vec3 eye{ppos.x, ppos.y + 1.62, ppos.z};

    // Overhead ceiling probe: a solid hit within 14 m means the listener is indoors.
    shooter::RayQuery up{};
    up.origin = eye;
    up.dir = shooter::Vec3{0.0, 1.0, 0.0};
    up.t_min = 0.0;
    up.t_max = 14.0;
    up.layer_mask = shooter::CollisionLayer::kAll;
    const shooter::RayHit roof_hit = bvh.raycast(up);
    has_roof_overhead = roof_hit.hit && roof_hit.t > 0.25;
    roof_clearance_m = has_roof_overhead ? roof_hit.t : 0.0;

    // Four lateral wall probes at chest height classify corridor tightness.
    static constexpr double kProbeReachM = 3.2;
    const shooter::Vec3 dirs[4] = {{1.0, 0.0, 0.0},
                                   {-1.0, 0.0, 0.0},
                                   {0.0, 0.0, 1.0},
                                   {0.0, 0.0, -1.0}};
    nearby_wall_hits = 0;
    for (const shooter::Vec3& dir : dirs) {
      shooter::RayQuery lateral{};
      lateral.origin = ppos + shooter::Vec3{0.0, 1.10, 0.0};
      lateral.dir = dir;
      lateral.t_min = 0.0;
      lateral.t_max = kProbeReachM;
      lateral.layer_mask = shooter::CollisionLayer::kAll;
      if (bvh.raycast(lateral).hit) {
        ++nearby_wall_hits;
      }
    }

    zone_profile = fs::audio::classifyAcousticEnvironment(
        has_roof_overhead, roof_clearance_m, nearby_wall_hits);
    hud_state.acoustic_zone_label = zone_profile.label;
    if (audio && audio->initialized()) {
      fs::audio::applyAcousticZoneToEngine(*audio, zone_profile);
    }
    rebuildDoorObstacles();
  }

  /** Collects closed/partially closed interactive doors as acoustic blockers. */
  void rebuildDoorObstacles() {
    door_obstacles.clear();
    for (const auto& door : interactive_world.doors()) {
      fs::audio::AcousticDoorObstacle obstacle{};
      obstacle.hinge_pos = fs::Vector3(static_cast<float>(door.hinge_pos.x),
                                       static_cast<float>(door.hinge_pos.y),
                                       static_cast<float>(door.hinge_pos.z));
      obstacle.half_extents =
          fs::Vector3(static_cast<float>(door.half_extents.x),
                      static_cast<float>(door.half_extents.y),
                      static_cast<float>(door.half_extents.z));
      obstacle.yaw_rad = door.base_yaw_rad;
      obstacle.open_ratio = std::clamp(door.open_angle_rad / 1.62, 0.0, 1.0);
      door_obstacles.push_back(obstacle);
    }
  }

  /**
   * Surface-aware procedural footsteps driven by travelled distance: `WetPuddle`
   * in open-air rain, `Metal` on steel, `Glass` on glass stairwell partitions,
   * and `Concrete` everywhere else.
   */
  void emitSurfaceFootsteps(double dt_s) {
    if (!audio || !audio->initialized()) {
      return;
    }
    footstep_cooldown_s = std::max(0.0, footstep_cooldown_s - dt_s);
    const shooter::CharacterProxyState ch = localProxySnapshot();
    if (!ch.alive || !ch.grounded || hud_state.inventory_open) {
      return;
    }
    const double horiz_speed = std::hypot(ch.velocity.x, ch.velocity.z);
    if (horiz_speed < 0.6) {
      footstep_distance_accum_m = 0.0;
      return;
    }
    footstep_distance_accum_m += horiz_speed * dt_s;
    const bool sprinting = action_map.isDown("sprint");
    const double stride_m = sprinting ? 1.55 : (tactical_move.state().prone_active ? 1.9 : 1.15);
    if (footstep_distance_accum_m < stride_m || footstep_cooldown_s > 0.0) {
      return;
    }
    footstep_distance_accum_m = 0.0;
    footstep_cooldown_s = sprinting ? 0.16 : 0.22;

    // Probe straight down for the walked surface material.
    shooter::RayQuery down{};
    down.origin = ch.position + shooter::Vec3{0.0, 0.25, 0.0};
    down.dir = shooter::Vec3{0.0, -1.0, 0.0};
    down.t_min = 0.0;
    down.t_max = 2.2;
    down.layer_mask = shooter::CollisionLayer::kAll;
    const shooter::RayHit ground = bvh.raycast(down);

    fs::audio::FootstepSurface surface = fs::audio::FootstepSurface::Concrete;
    if (ground.hit) {
      switch (ground.material) {
        case shooter::MaterialSurfaceId::SteelRha:
          surface = fs::audio::FootstepSurface::Metal;
          break;
        case shooter::MaterialSurfaceId::GlassSodaLime:
          surface = fs::audio::FootstepSurface::Glass;
          break;
        case shooter::MaterialSurfaceId::WoodTimber:
          surface = fs::audio::FootstepSurface::Wood;
          break;
        default:
          surface = fs::audio::FootstepSurface::Concrete;
          break;
      }
    }
    if (weather.rainIntensity() > 0.2 && !has_roof_overhead) {
      surface = fs::audio::FootstepSurface::WetPuddle;
    }

    fs::audio::SpatialSourceParams params{};
    params.position = fs::Vector3(static_cast<float>(ch.position.x),
                                  static_cast<float>(ch.position.y + 0.05),
                                  static_cast<float>(ch.position.z));
    params.gain = sprinting ? 0.46 : 0.34;
    params.refDistance = 2.2;
    params.maxDistance = 42.0;
    params.rolloff = 1.0;
    params.indoorFactor = zone_profile.indoor_factor;
    params.enableDoppler = false;
    (void)audio->playClip3D(fs::audio::footstepClipName(surface), params);
  }

  /** Squad radio push-to-talk key click around `[Z]` pings and squad chat. */
  void playRadioPtt(bool closing) {
    if (!audio || !audio->initialized()) {
      return;
    }
    play2dUiChime(closing ? "radio_ptt_close" : "radio_ptt_open", 0.42);
  }

  /** `[Shift] + [Z]`: transmits a squad radio message with PTT open/close clicks. */
  void sendSquadRadioMessage() {
    const std::string tag = squadStatusTag();
    char buf[96];
    std::snprintf(buf, sizeof(buf), "[SQUAD RADIO] %s: HOLDING %s",
                  player_callsign.c_str(),
                  tag.empty() ? "POSITION" : tag.c_str());
    playRadioPtt(false);
    pushChatLine(buf);
    hud_state.pushKillFeed(buf);
    playRadioPtt(true);
  }

  /** Short flavour tag describing what the squad should hold right now. */
  [[nodiscard]] std::string squadStatusTag() const {
    if (hud_state.in_safe_zone) {
      return "SAFE ZONE";
    }
    if (security_events.bossEvent().active && !security_events.bossEvent().defeated) {
      return "BOSS CONTACT";
    }
    if (security_events.airdrop().active && security_events.airdrop().landed &&
        !security_events.airdrop().looted) {
      return "AIRDROP";
    }
    return std::string();
  }

  /** Appends one live chat line to the HUD log, keeping the newest 6. */
  void pushChatLine(std::string line) {
    if (line.empty()) {
      return;
    }
    chat_log.push_back(line);
    while (chat_log.size() > 6u) {
      chat_log.erase(chat_log.begin());
    }
    hud_state.chat_lines = chat_log;
  }

  /** Cycles the dynamic weather preset and logs the new front moving in. */
  void cycleWeatherPreset() {
    weather.cyclePreset();
    hud_state.weather_label = weather.presetName();
    hud_state.pushKillFeed(std::string("[WEATHER] ") + weather.presetName());
    play2dUiChime("hm_body", 0.55);
  }

  /** F7: toggles the wearable respirator and its dual-lens HUD overlay. */
  void toggleGasMask() {
    if (!gas_mask.owned) {
      hud_state.pushKillFeed("[MASK] NO GAS MASK IN INVENTORY");
      return;
    }
    gas_mask.equipped = !gas_mask.equipped;
    hud_state.gas_mask_on = gas_mask.equipped;
    hud_state.gas_mask_filter = gas_mask.filter_ratio;
    hud_state.pushKillFeed(gas_mask.equipped
                               ? "[MASK] RESPIRATOR ON - FILTER SEALED"
                               : "[MASK] RESPIRATOR OFF");
    play2dUiChime("hm_body", 0.60);
  }

  /** F2: toggles the 3D Gunsmith workbench and its 360-degree drag inspection. */
  void toggleGunsmithInspect() {
    gunsmith_inspect.active = !gunsmith_inspect.active;
    hud_state.gunsmith_inspect_open = gunsmith_inspect.active;
    if (gunsmith_inspect.active) {
      // The workbench takes over the pointer so hardpoint buttons stay clickable.
      setSdlRelativeMouseMode(false);
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      map_editor.setEnabled(false);
      hud_state.map_editor_open = false;
      hud_state.pushKillFeed("[GUNSMITH] 3D WORKBENCH OPEN - DRAG TO ROTATE 360");
    } else {
      gunsmith_dragging = false;
      hud_state.pushKillFeed("[GUNSMITH] 3D WORKBENCH CLOSED");
    }
    play2dUiChime("hm_body", 0.62);
  }

  /** F3: toggles the in-game scenario map editor bar. */
  void toggleMapEditor() {
    const bool next_enabled = !map_editor.isEnabled();
    map_editor.setEnabled(next_enabled);
    hud_state.map_editor_open = next_enabled;
    if (next_enabled) {
      setSdlRelativeMouseMode(false);
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      gunsmith_inspect.active = false;
      hud_state.gunsmith_inspect_open = false;
      hud_state.pushKillFeed("[EDITOR] SCENARIO MAP EDITOR OPEN");
    } else {
      hud_state.pushKillFeed("[EDITOR] SCENARIO MAP EDITOR CLOSED");
    }
    hud_state.map_editor_brush =
        shooter::gameplay::scenarioPropKindName(map_editor.activeBrush());
    hud_state.map_editor_count = map_editor.objectCount();
    play2dUiChime("hm_body", 0.62);
  }

  /** Crosshair BVH hit point (or a point 6 m down the aim ray when nothing is hit). */
  shooter::Vec3 crosshairPlacementPoint() const {
    shooter::Vec3 eye_pos = getLocalPlayerPos();
    eye_pos.y += 1.62;
    shooter::RayQuery rq{};
    rq.origin = eye_pos;
    rq.dir = shooter::lookDirection(static_cast<double>(yaw_rad),
                                    static_cast<double>(pitch_rad));
    rq.t_min = 0.0;
    rq.t_max = 90.0;
    rq.layer_mask = shooter::CollisionLayer::kAll;
    const shooter::RayHit hit = bvh.raycast(rq);
    const double dist = (hit.hit && hit.t > 0.25) ? std::clamp(hit.t, 0.25, 90.0)
                                                  : 6.0;
    return shooter::Vec3{eye_pos.x + rq.dir.x * dist,
                         eye_pos.y + rq.dir.y * dist,
                         eye_pos.z + rq.dir.z * dist};
  }

  /** Exports the authored scenario to clean JSON and logs the object count. */
  void exportScenarioJson() {
    last_exported_scenario_json = map_editor.toJson("custom_scenario");
    const std::string& json = last_exported_scenario_json;
    std::printf("[sh_sandbox] scenario JSON (%zu objects):\n%s",
                map_editor.objectCount(), json.c_str());
    char buf[96];
    std::snprintf(buf, sizeof(buf), "[EDITOR] EXPORTED JSON (%zu OBJECTS)",
                  map_editor.objectCount());
    hud_state.pushKillFeed(buf);
    play2dUiChime("hm_body", 0.70);
  }

  /**
   * Materializes the live gameplay entity matching one authored scenario prop, so
   * both freshly placed brushes and imported JSON rows become immediately playable.
   */
  void materializeScenarioProp(const shooter::gameplay::PlacedScenarioObject& obj) {
    const shooter::Vec3& pos = obj.position;
    switch (obj.kind) {
      case shooter::gameplay::ScenarioPropKind::ExplosiveBarrel:
        (void)director.addExplosiveBarrel(pos, 35.0f);
        break;
      case shooter::gameplay::ScenarioPropKind::VaultFence: {
        shooter::gameplay::VaultableFence fence{};
        fence.fence_id = static_cast<std::uint32_t>(vault_fences.size()) + 1u;
        fence.center = shooter::Vec3{pos.x, pos.y + 0.52, pos.z};
        fence.half_extents = shooter::Vec3{2.2, 0.52, 0.14};
        vault_fences.push_back(fence);
        std::vector<shooter::spatial::Triangle> tris = bvh.triangles();
        shooter::gameplay::appendVaultableFenceTriangles(
            tris, fence, 9200u + static_cast<shooter::EntityId>(fence.fence_id));
        bvh.build(std::move(tris));
        if (third_person_rig_ready) {
          third_person_rig.syncVaultFences(vault_fences);
        }
        break;
      }
      case shooter::gameplay::ScenarioPropKind::SupplyCrate: {
        std::vector<shooter::gameplay::LootItem> contents;
        shooter::gameplay::LootItem ammo{};
        ammo.item_id = 1u;
        ammo.kind = shooter::gameplay::LootItemKind::AmmoBox;
        ammo.quantity = 2u;
        ammo.value_credits = 40u;
        ammo.label = "Scenario Ammo Box";
        contents.push_back(ammo);
        (void)crate_registry.addCrate("SCENARIO SUPPLY CRATE", pos, contents, 2.6);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::GroundWeapon:
        (void)ground_weapons.spawnGroundWeapon(4u, pos, obj.yaw_rad);
        if (third_person_rig_ready) {
          third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
        }
        break;
      case shooter::gameplay::ScenarioPropKind::HazardPocket: {
        shooter::gameplay::HazardZone zone{};
        zone.kind = shooter::gameplay::HazardKind::ToxicGas;
        zone.label = "SCENARIO TOXIC POCKET";
        zone.center = pos;
        zone.radius_m = 4.0;
        zone.dps = 10.0;
        (void)interactive_world.addHazard(zone);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::InteractiveDoor: {
        shooter::gameplay::InteractiveDoor door{};
        door.label = "SCENARIO SECURITY DOOR";
        door.hinge_pos = pos;
        door.base_yaw_rad = obj.yaw_rad;
        (void)interactive_world.addDoor(door);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::SecurityCamera: {
        shooter::gameplay::SecurityCamera cam{};
        cam.label = "SCENARIO CCTV CAM";
        cam.mount_pos = shooter::Vec3{pos.x, pos.y + 2.85, pos.z};
        cam.base_yaw_rad = obj.yaw_rad;
        cam.current_yaw_rad = cam.base_yaw_rad;
        cam.floor_index = 0;
        (void)security_events.addCamera(cam);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::AutoTurret: {
        shooter::gameplay::AutoTurret turret{};
        turret.label = "SCENARIO AUTO TURRET";
        turret.base_pos = pos;
        turret.yaw_rad = obj.yaw_rad;
        turret.team_id = 1;
        (void)security_events.addTurret(turret);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::AirdropPad:
        security_events.triggerAirdrop(pos, 18.0);
        hud_state.raid_event_banner = "AIRDROP INCOMING - AUTHORED PAD";
        break;
      case shooter::gameplay::ScenarioPropKind::TacticalWindow: {
        // Step 14: an authored `TacticalWindow` brush materializes a real solid
        // frame (sill, jambs, lintel, optional glass) and joins the collision BVH.
        shooter::gameplay::TacticalWindowProp win{};
        win.center = pos;
        win.yaw_rad = obj.yaw_rad;
        win.has_glass = true;
        win.glass_broken = false;
        std::vector<shooter::spatial::Triangle> window_tris;
        (void)cover_ctrl.addTacticalWindow(win, &window_tris, &director);
        if (!window_tris.empty()) {
          std::vector<shooter::spatial::Triangle> arena_tris = bvh.triangles();
          arena_tris.insert(arena_tris.end(), window_tris.begin(),
                            window_tris.end());
          bvh.build(std::move(arena_tris));
        }
        pe_scene.syncTacticalWindows(cover_ctrl.windows());
        break;
      }
      case shooter::gameplay::ScenarioPropKind::Ladder: {
        // Step 15: an authored `Ladder` brush spawns a real steel ladder the
        // operator can climb with `[E]` and re-syncs the 3D vertical rig.
        const std::uint32_t ladder_id =
            vertical_ctrl.addLadder(pos, 4.5, obj.yaw_rad, "SCENARIO LADDER");
        pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
        char ladder_buf[128];
        std::snprintf(ladder_buf, sizeof(ladder_buf),
                      "[EDITOR] LADDER #%u AT (%.1f, %.1f, %.1f) - [E] CLIMB",
                      static_cast<unsigned>(ladder_id), pos.x, pos.y, pos.z);
        hud_state.pushKillFeed(ladder_buf);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::Zipline: {
        // Step 15: an authored `Zipline` brush anchors a catenary descent 14 m
        // ahead along the placement yaw, and re-syncs the 3D vertical rig.
        const double zl_sin = std::sin(obj.yaw_rad);
        const double zl_cos = std::cos(obj.yaw_rad);
        const shooter::Vec3 zl_end{pos.x - zl_sin * 14.0, std::max(0.4, pos.y - 4.2),
                                   pos.z - zl_cos * 14.0};
        const std::uint32_t zipline_id =
            vertical_ctrl.addZipline(pos, zl_end, 12.5, 0.55, "SCENARIO ZIPLINE");
        pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
        char zipline_buf[160];
        std::snprintf(zipline_buf, sizeof(zipline_buf),
                      "[EDITOR] ZIPLINE #%u (%.1f, %.1f, %.1f) -> (%.1f, %.1f, %.1f)",
                      static_cast<unsigned>(zipline_id), pos.x, pos.y, pos.z,
                      zl_end.x, zl_end.y, zl_end.z);
        hud_state.pushKillFeed(zipline_buf);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::MobLair: {
        // Step 16: an authored `MobLair` brush spawns a real pulsing nest that
        // keeps respawning its primary/secondary archetypes until it is destroyed.
        const shooter::gameplay::MobKind primary =
            static_cast<shooter::gameplay::MobKind>(obj.subtype % 7u);
        const shooter::gameplay::MobKind secondary =
            static_cast<shooter::gameplay::MobKind>((obj.subtype + 3u) % 7u);
        const std::uint32_t lair_id = mobs_sys.addLair(
            pos, primary, secondary,
            obj.label.empty() ? std::string("AUTHORED MOB LAIR") : obj.label);
        char lair_buf[160];
        std::snprintf(lair_buf, sizeof(lair_buf),
                      "[EDITOR] MOB LAIR #%u (%s / %s) - PURGE IT",
                      static_cast<unsigned>(lair_id),
                      shooter::gameplay::mobKindName(primary),
                      shooter::gameplay::mobKindName(secondary));
        hud_state.pushKillFeed(lair_buf);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::MobPhantom: {
        const std::uint32_t mob_id =
            mobs_sys.spawnMob(shooter::gameplay::MobKind::Phantom, pos);
        hud_state.pushKillFeed(std::string("[EDITOR] PHANTOM #") +
                               std::to_string(mob_id) + " - F9 THERMAL TO SEE IT");
        break;
      }
      case shooter::gameplay::ScenarioPropKind::MobKineticPsy: {
        // Step 16: the shared Kinetic/Psy brush spawns a telekinetic hurler, and
        // every other placement spawns the psychic suppressor so both archetypes
        // are reachable from a single authored brush.
        const shooter::gameplay::MobKind kind =
            (obj.object_id % 2u == 0u) ? shooter::gameplay::MobKind::PsyWeaver
                                       : shooter::gameplay::MobKind::Kinetic;
        const std::uint32_t mob_id = mobs_sys.spawnMob(kind, pos);
        hud_state.pushKillFeed(std::string("[EDITOR] ") +
                               shooter::gameplay::mobKindName(kind) + " #" +
                               std::to_string(mob_id) + " - " +
                               shooter::gameplay::mobKindRoleTag(kind));
        break;
      }
      case shooter::gameplay::ScenarioPropKind::MobHeavyBoss: {
        const std::uint32_t mob_id =
            mobs_sys.spawnMob(shooter::gameplay::MobKind::GravBehemoth, pos);
        hud_state.mob_warning_banner = "[! GRAV-BEHEMOTH ! JUMP THE WAVES]";
        hud_state.pushKillFeed(std::string("[EDITOR] GRAV-BEHEMOTH #") +
                               std::to_string(mob_id) +
                               " DEPLOYED - 3 PHASE APEX FIGHT");
        break;
      }
      // Step 17: four biome & Deep Rift Chasm authoring brushes.
      case shooter::gameplay::ScenarioPropKind::BiomeAnchor: {
        const shooter::gameplay::BiomeSample sample = biome_world.sampleAt(pos);
        char biome_buf[192];
        std::snprintf(biome_buf, sizeof(biome_buf),
                      "[EDITOR] BIOME ANCHOR: %s - %s (SNOW %.2f)",
                      shooter::gameplay::biomeKindName(sample.dominant),
                      sample.region_label.c_str(),
                      sample.snow_cover);
        hud_state.pushKillFeed(biome_buf);
        pe_scene.mob_renderer.spawnShockwaveRing(
            pos, 8.0, shooter::gameplay::biomeAccentHex(sample.dominant), 0.9);
        break;
      }
      case shooter::gameplay::ScenarioPropKind::EmpTransformer: {
        // `BiomeWorldSystem` owns its three Power Station transformers privately, so
        // an authored pad becomes a live Electric Anomaly hazard (same EMP field,
        // gas-mask and hazard-HUD pipeline) plus a blue shockwave marker.
        shooter::gameplay::HazardZone hz{};
        hz.kind = shooter::gameplay::HazardKind::ElectricAnomaly;
        hz.label = "EDITOR EMP TRANSFORMER";
        hz.center = pos;
        hz.radius_m = 4.5;
        hz.dps = 10.0;
        (void)interactive_world.addHazard(hz);
        pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);
        pe_scene.mob_renderer.spawnShockwaveRing(pos, 15.0, 0x38bdf8u, 0.9);
        hud_state.pushKillFeed("[EDITOR] EMP TRANSFORMER - LIVE 4.5m EMP FIELD");
        break;
      }
      case shooter::gameplay::ScenarioPropKind::ArcanePortal: {
        editor_arcane_portals.push_back(pos);
        editor_arcane_portal_cooldowns.push_back(0.0);
        pe_scene.mob_renderer.spawnShockwaveRing(pos, 3.2, 0xc084fcu, 0.8);
        hud_state.pushKillFeed(
            "[EDITOR] ARCANE PORTAL - STEP ON IT TO RETURN TO OAKRIDGE VILLAGE");
        break;
      }
      case shooter::gameplay::ScenarioPropKind::RiftBossLair: {
        const std::uint32_t lair_id = mobs_sys.addLair(
            pos,
            shooter::gameplay::MobKind::GravBehemoth,
            shooter::gameplay::MobKind::Kinetic,
            obj.label.empty() ? std::string("EDITOR RIFT BOSS LAIR") : obj.label);
        (void)mobs_sys.scaleLairHealth(lair_id, 2.5f);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, 0.016);
        hud_state.mob_warning_banner = "[! RIFT BOSS LAIR ! 2.5x HP]";
        hud_state.pushKillFeed(std::string("[EDITOR] RIFT BOSS LAIR #") +
                               std::to_string(lair_id) +
                               " - 2.5x HP GRAV-BEHEMOTH RAID NEST");
        break;
      }
      // Step 18: two wildlife authoring brushes. A prey zone seeds a grazer pair plus
      // a ground bird so a hunt starts immediately; a predator den seeds a flanking
      // wolf pair plus a boar that roots the undergrowth around the den.
      case shooter::gameplay::ScenarioPropKind::WildlifePreyZone: {
        const std::uint32_t deer_id =
            wildlife_sys.spawnAnimal(shooter::gameplay::WildlifeKind::RoeDeer,
                                     pos + shooter::Vec3{1.6, 0.0, -1.2});
        const std::uint32_t bird_id =
            wildlife_sys.spawnAnimal(shooter::gameplay::WildlifeKind::Capercaillie,
                                     pos + shooter::Vec3{-1.8, 0.0, 1.4});
        pe_scene.mob_renderer.spawnShockwaveRing(pos, 6.0, 0x86efacu, 0.9);
        char prey_buf[176];
        std::snprintf(prey_buf, sizeof(prey_buf),
                      "[EDITOR] PREY ZONE - ROE DEER #%u + CAPERCAILLIE #%u",
                      static_cast<unsigned>(deer_id),
                      static_cast<unsigned>(bird_id));
        hud_state.pushKillFeed(prey_buf);
        if (wildlife_renderer.isInitialized()) {
          wildlife_renderer.sync(wildlife_sys, hud_state.thermal_active, sim_time_s,
                                 0.016);
        }
        syncStep18Hud();
        break;
      }
      case shooter::gameplay::ScenarioPropKind::WildlifePredatorDen: {
        const std::uint32_t pack_id =
            wildlife_sys.spawnPack(shooter::gameplay::WildlifeKind::Wolf, pos, 2u);
        const std::uint32_t boar_id =
            wildlife_sys.spawnAnimal(shooter::gameplay::WildlifeKind::WildBoar,
                                     pos + shooter::Vec3{4.2, 0.0, -3.6});
        pe_scene.mob_renderer.spawnShockwaveRing(pos, 9.0, 0xf59e0bu, 0.9);
        char den_buf[176];
        std::snprintf(den_buf, sizeof(den_buf),
                      "[EDITOR] PREDATOR DEN - WOLVES #%u + BOAR #%u",
                      static_cast<unsigned>(pack_id),
                      static_cast<unsigned>(boar_id));
        hud_state.pushKillFeed(den_buf);
        if (wildlife_renderer.isInitialized()) {
          wildlife_renderer.sync(wildlife_sys, hud_state.thermal_active, sim_time_s,
                                 0.016);
        }
        syncStep18Hud();
        // The den banner is published AFTER the HUD mirror so the live tick's own
        // warning field cannot blank it on the very same frame.
        hud_state.wildlife_warning_banner = "[! PREDATOR DEN ! WOLF PACK FLANKS]";
        break;
      }
      case shooter::gameplay::ScenarioPropKind::BotSpawn:
      case shooter::gameplay::ScenarioPropKind::SafeZoneAnchor:
      default:
        break;
    }
  }
  /** Places a live scenario object at the crosshair hit point and syncs 3D props. */
  void placeScenarioObjectAtAim() {
    const shooter::Vec3 pos = crosshairPlacementPoint();
    const shooter::gameplay::ScenarioPropKind kind = map_editor.activeBrush();
    const double place_yaw = static_cast<double>(yaw_rad);

    const shooter::gameplay::PlacedScenarioObject placed =
        map_editor.placeAt(kind, pos, place_yaw, 0u);
    // Spawn the matching live gameplay entity so the brush is immediately playable.
    materializeScenarioProp(placed);
    hud_state.map_editor_count = map_editor.objectCount();
    hud_state.map_editor_brush = shooter::gameplay::scenarioPropKindName(kind);
    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();

    char buf[128];
    std::snprintf(buf, sizeof(buf), "[EDITOR] PLACED #%u %s AT (%.1f, %.1f, %.1f)",
                  static_cast<unsigned>(placed.object_id),
                  shooter::gameplay::scenarioPropKindName(kind),
                  placed.position.x,
                  placed.position.y,
                  placed.position.z);
    hud_state.pushKillFeed(buf);
    pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);
    pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
    play2dUiChime("hm_body", 0.62);
  }

  /**
   * Imports the last exported scenario JSON (or the saved `custom_scenario.json`
   * on disk) and materializes every authored prop, including security cameras,
   * auto turrets, and airdrop pads.
   */
  void importScenarioJson() {
    std::string json = last_exported_scenario_json;
    std::string source = "IN-MEMORY EXPORT";
    if (json.empty()) {
      namespace fs_path = std::filesystem;
      std::error_code ec;
      const fs_path::path path{"custom_scenario.json"};
      if (fs_path::exists(path, ec)) {
        std::ifstream in(path, std::ios::binary);
        if (in) {
          std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
          if (!text.empty()) {
            json = std::move(text);
            source = "custom_scenario.json";
          }
        }
      }
    }
    if (json.empty()) {
      hud_state.pushKillFeed("[EDITOR] NO SCENARIO JSON TO IMPORT - EXPORT FIRST");
      play2dUiChime("hm_body", 0.45);
      return;
    }

    std::size_t loaded = 0u;
    std::string why;
    if (!map_editor.importScenarioJson(json, &loaded, &why)) {
      hud_state.pushKillFeed("[EDITOR] IMPORT FAILED: " + why);
      play2dUiChime("hm_body", 0.40);
      return;
    }

    // Materialize each imported row into the live world.
    std::size_t cameras = 0u;
    std::size_t turrets = 0u;
    for (const auto& obj : map_editor.objects()) {
      materializeScenarioProp(obj);
      if (obj.kind == shooter::gameplay::ScenarioPropKind::SecurityCamera) {
        ++cameras;
      } else if (obj.kind == shooter::gameplay::ScenarioPropKind::AutoTurret) {
        ++turrets;
      }
    }

    hud_state.map_editor_count = map_editor.objectCount();
    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();
    pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);
    pe_scene.syncSecurityAndEvents(security_events, sim_time_s);

    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "[EDITOR] IMPORTED %zu OBJECTS FROM %s (CAM x%zu / TUR x%zu)",
                  loaded, source.c_str(), cameras, turrets);
    hud_state.pushKillFeed(buf);
    play2dUiChime("hm_body", 0.72);
  }

  /** Hit-tests every clickable 3D Gunsmith workbench control at cursor `(cx, cy)`. */
  bool handleGunsmithMouseClick(int button, double cx, double cy) {
    if (!gunsmith_inspect.active) {
      return false;
    }
    const shooter::render::GunsmithInspectLayout layout =
        shooter::render::computeGunsmithInspectLayout(hud.width(), hud.height());
    if (!layout.panel.contains(cx, cy)) {
      return false;
    }
    (void)button;

    if (layout.btn_close.contains(cx, cy)) {
      toggleGunsmithInspect();
      return true;
    }
    if (layout.btn_reset_view.contains(cx, cy)) {
      gunsmith_inspect.resetView();
      hud_state.pushKillFeed("[GUNSMITH] VIEW RESET");
      play2dUiChime("hm_body", 0.55);
      return true;
    }

    const shooter::render::HudRect* const slot_rects[5] = {
        &layout.btn_slot_muzzle,
        &layout.btn_slot_optic,
        &layout.btn_slot_grip,
        &layout.btn_slot_mag,
        &layout.btn_slot_laser};
    for (int slot = 0; slot < 5; ++slot) {
      if (!slot_rects[slot]->contains(cx, cy)) {
        continue;
      }
      gunsmith_inspect.selected_slot = slot;
      const std::string msg = shooter::gameplay::cycleGunsmithHardpoint(
          slot, inventory.primary_attachments);
      rebuildPrimarySpecFromInventory();
      hud_state.pushKillFeed("[GUNSMITH] " + msg);
      play2dUiChime("hm_body", 0.62);
      return true;
    }
    return true;
  }

  /** Hit-tests every clickable scenario Map Editor control at cursor `(cx, cy)`. */
  bool handleMapEditorMouseClick(int button, double cx, double cy) {
    if (!map_editor.isEnabled()) {
      return false;
    }
    const shooter::render::MapEditorLayout layout =
        shooter::render::computeMapEditorLayout(hud.width(), hud.height());
    if (!layout.panel.contains(cx, cy)) {
      return false;
    }
    (void)button;

    if (layout.btn_close.contains(cx, cy)) {
      toggleMapEditor();
      return true;
    }
    if (layout.btn_prev_brush.contains(cx, cy) ||
        layout.btn_next_brush.contains(cx, cy)) {
      map_editor.cycleBrush();
      hud_state.map_editor_brush =
          shooter::gameplay::scenarioPropKindName(map_editor.activeBrush());
      hud_state.pushKillFeed(std::string("[EDITOR] BRUSH: ") +
                             hud_state.map_editor_brush);
      play2dUiChime("hm_body", 0.50);
      return true;
    }
    if (layout.btn_place.contains(cx, cy)) {
      placeScenarioObjectAtAim();
      return true;
    }
    if (layout.btn_undo.contains(cx, cy)) {
      shooter::gameplay::PlacedScenarioObject removed{};
      if (map_editor.undoLast(&removed)) {
        hud_state.pushKillFeed(std::string("[EDITOR] UNDO ") +
                               shooter::gameplay::scenarioPropKindName(removed.kind));
      } else {
        hud_state.pushKillFeed("[EDITOR] NOTHING TO UNDO");
      }
      hud_state.map_editor_count = map_editor.objectCount();
      play2dUiChime("hm_body", 0.55);
      return true;
    }
    if (layout.btn_clear.contains(cx, cy)) {
      map_editor.clear();
      hud_state.map_editor_count = 0u;
      hud_state.pushKillFeed("[EDITOR] SCENARIO CLEARED");
      play2dUiChime("hm_body", 0.55);
      return true;
    }
    if (layout.btn_export_json.contains(cx, cy)) {
      exportScenarioJson();
      return true;
    }
    if (layout.btn_import_json.contains(cx, cy)) {
      importScenarioJson();
      return true;
    }
    return true;
  }

  void setDevPanelOpen(bool open) {
    if (dev_state.panel_open == open) {
      return;
    }
    dev_state.panel_open = open;
    if (open) {
      // Unlock the pointer so the Dev Sandbox toggle buttons are immediately clickable.
      setSdlRelativeMouseMode(false);
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      hud_state.pushKillFeed("[DEV] SANDBOX PANEL OPEN");
    } else {
      // Re-lock the pointer so mouse-look resumes right where the player left it.
      setSdlRelativeMouseMode(true);
      if (canvas) {
        canvas.requestPointerLock();
      }
      hud_state.pushKillFeed("[DEV] SANDBOX PANEL CLOSED");
    }
  }

  void toggleDevPanel() { setDevPanelOpen(!dev_state.panel_open); }

  void toggleDevGodMode() {
    dev_state.god_mode = !dev_state.god_mode;
    hud_state.pushKillFeed(dev_state.god_mode ? "[DEV] GOD MODE: ON"
                                              : "[DEV] GOD MODE: OFF");
    play2dUiChime("hm_body", 0.62);
  }

  void toggleDevEnemyEsp() {
    dev_state.enemy_esp = !dev_state.enemy_esp;
    if (!dev_state.enemy_esp) {
      hud_state.esp_markers.clear();
    }
    hud_state.pushKillFeed(dev_state.enemy_esp ? "[DEV] ENEMY ESP: ON"
                                              : "[DEV] ENEMY ESP: OFF");
    play2dUiChime("hm_body", 0.62);
  }

  void toggleDevThirdPerson() {
    dev_state.third_person = !dev_state.third_person;
    if (!dev_state.third_person) {
      dev_state.free_orbit_cam = false;
    } else {
      dev_state.orbit_yaw_offset_rad = 0.0;
    }
    hud_state.pushKillFeed(dev_state.third_person
                               ? "[DEV] CAMERA: THIRD PERSON [F5]"
                               : "[DEV] CAMERA: FIRST PERSON [F5]");
    play2dUiChime("hm_body", 0.62);
  }

  void toggleDevOrbitCam() {
    if (!dev_state.third_person) {
      toggleDevThirdPerson();
    }
    dev_state.free_orbit_cam = !dev_state.free_orbit_cam;
    hud_state.pushKillFeed(dev_state.free_orbit_cam
                               ? "[DEV] FREE ORBIT 360: ON [Q/E OR RMB DRAG]"
                               : "[DEV] FREE ORBIT 360: OFF");
    play2dUiChime("hm_body", 0.62);
  }

  void cycleDevSlowMo() {
    if (dev_state.time_scale > 0.75) {
      dev_state.time_scale = 0.5;
    } else if (dev_state.time_scale > 0.35) {
      dev_state.time_scale = 0.25;
    } else {
      dev_state.time_scale = 1.0;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "[DEV] ANIM SPEED: %.2fx",
                  dev_state.time_scale);
    hud_state.pushKillFeed(buf);
    play2dUiChime("hm_body", 0.62);
  }

  void applyDevMountSlot(shooter::gameplay::WeaponMountSlot slot) {
    mount_loadout.setPrimaryHolsterSlot(slot);
    hud_state.pushKillFeed(std::string("[DEV] HOLSTER MOUNT: ") +
                           shooter::gameplay::weaponMountSlotName(slot));
    play2dUiChime("hm_body", 0.62);
  }

  /** Starts the floor-weapon pickup action on the nearest ground weapon, if any. */
  bool tryStartDevPickup() {
    if (action_anim.state().isActive()) {
      return false;
    }
    const shooter::Vec3 pos = getLocalPlayerPos();
    if (const shooter::gameplay::GroundWeaponItem* gw =
            ground_weapons.findNearest(pos, 2.6)) {
      if (action_anim.startPickupFloorWeapon(*gw)) {
        hud_state.pushKillFeed("[DEV] PICKING UP " + gw->label);
        return true;
      }
      return false;
    }
    return false;
  }

  /** Starts a vault action on the obstacle straight ahead (synthetic fallback for the panel). */
  bool tryStartDevVault() {
    if (action_anim.state().isActive()) {
      return false;
    }
    const shooter::Vec3 pos = getLocalPlayerPos();
    const shooter::gameplay::VaultProbeResult probe =
        shooter::gameplay::probeVaultAhead(pos, static_cast<double>(yaw_rad), bvh);
    if (probe.can_vault) {
      if (action_anim.startVault(probe)) {
        hud_state.pushKillFeed("[DEV] VAULT FENCE");
        return true;
      }
      return false;
    }
    if (action_anim.startSyntheticVaultPreview(pos, static_cast<double>(yaw_rad))) {
      hud_state.pushKillFeed("[DEV] VAULT PREVIEW (NO FENCE IN FRONT)");
      return true;
    }
    return false;
  }

  /** Drops an extra test weapon on the floor right in front of the operator. */
  void spawnDevFloorWeapon() {
    static constexpr std::uint16_t kDevDropOrder[4] = {5, 1, 6, 7};
    const std::size_t idx = dev_drop_counter_ % 4u;
    ++dev_drop_counter_;
    const double sy = std::sin(static_cast<double>(yaw_rad));
    const double cy = std::cos(static_cast<double>(yaw_rad));
    const shooter::Vec3 pos = getLocalPlayerPos();
    const shooter::Vec3 drop_pos{pos.x - sy * 1.35, pos.y + 0.02, pos.z - cy * 1.35};
    const std::uint32_t gid =
        ground_weapons.spawnGroundWeapon(kDevDropOrder[idx], drop_pos, 0.45);
    hud_state.pushKillFeed("[DEV] DROPPED TEST WEAPON #" + std::to_string(gid));
    play2dUiChime("hm_body", 0.62);
  }

  /**
   * Step 16: `SPAWN MOB PACK` cycles through all seven archetypes and drops one
   * live specimen 16 m ahead along the aim yaw. The spawn point is pushed outside
   * the Safe Zone guard so the dev panel can never smuggle a mob onto the pad.
   */
  void spawnDevMobAhead() {
    static constexpr shooter::gameplay::MobKind kCycle[7] = {
        shooter::gameplay::MobKind::Phantom,
        shooter::gameplay::MobKind::Kinetic,
        shooter::gameplay::MobKind::PsyWeaver,
        shooter::gameplay::MobKind::VoltPack,
        shooter::gameplay::MobKind::AcidHusk,
        shooter::gameplay::MobKind::AegisBreacher,
        shooter::gameplay::MobKind::GravBehemoth,
    };
    const shooter::gameplay::MobKind kind =
        kCycle[static_cast<std::size_t>(std::clamp(dev_mob_cycle_idx, 0, 6)) % 7u];
    dev_mob_cycle_idx = (dev_mob_cycle_idx + 1) % 7;

    const shooter::Vec3 spawn = mobSpawnPointAhead(16.0);
    const std::uint32_t mob_id = mobs_sys.spawnMob(kind, spawn);
    if (kind == shooter::gameplay::MobKind::VoltPack) {
      mobs_sys.spawnVoltPack(spawn);
    }

    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "[DEV] SPAWNED %s #%u @16m - %s",
                  shooter::gameplay::mobKindName(kind),
                  static_cast<unsigned>(mob_id),
                  shooter::gameplay::mobKindRoleTag(kind));
    hud_state.pushKillFeed(buf);
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, 0.016);
    play2dUiChime("hm_body", 0.66);
  }

  /** Step 16: `SPAWN BEHEMOTH` drops the 3-phase apex boss 22 m ahead. */
  void spawnDevBehemoth() {
    const shooter::Vec3 spawn = mobSpawnPointAhead(22.0);
    const std::uint32_t mob_id =
        mobs_sys.spawnMob(shooter::gameplay::MobKind::GravBehemoth, spawn);
    hud_state.mob_warning_banner = "[! SEISMIC WAVE ! JUMP (SPACE)]";
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "[DEV] GRAV-BEHEMOTH #%u DEPLOYED @22m - 3 PHASE APEX",
                  static_cast<unsigned>(mob_id));
    hud_state.pushKillFeed(buf);
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, 0.016);
    play2dUiChime("hm_barrel", 0.95);
  }

  /**
   * Step 16: resolves a spawn point `dist_m` ahead of the operator on the same
   * floor, then slides it outward until it clears the 10.5 m Safe Zone guard so a
   * debug spawn can never ambush the player inside the protected pad.
   */
  shooter::Vec3 mobSpawnPointAhead(double dist_m) const {
    const shooter::Vec3 player = getLocalPlayerPos();
    const double ax = std::sin(static_cast<double>(yaw_rad));
    const double az = std::cos(static_cast<double>(yaw_rad));
    shooter::Vec3 p{player.x - ax * dist_m, player.y, player.z - az * dist_m};

    // Safe Zone guard (10.5 m) plus a 1.5 m margin, measured on the XZ plane.
    const double guard = 12.0;
    for (int i = 0; i < 6; ++i) {
      const double dx = p.x - spawn_safe_pos.x;
      const double dz = p.z - spawn_safe_pos.z;
      const double d = std::hypot(dx, dz);
      if (d >= guard) {
        break;
      }
      const double push = guard + 0.5 - d;
      const double nx = d > 1e-4 ? dx / d : -ax;
      const double nz = d > 1e-4 ? dz / d : -az;
      p.x += nx * push;
      p.z += nz * push;
    }
    return p;
  }

  /** Hit-tests every clickable Dev Sandbox panel button at cursor `(cx, cy)`. */
  bool handleDevPanelMouseClick(int button, double cx, double cy) {
    if (!dev_state.panel_open) {
      return false;
    }
    const shooter::render::DevPanelLayout layout =
        shooter::render::computeDevPanelLayout(hud.width(), hud.height());
    if (!layout.panel.contains(cx, cy)) {
      return false;
    }
    (void)button;

    if (layout.btn_close.contains(cx, cy)) {
      setDevPanelOpen(false);
      return true;
    }
    if (layout.btn_god_mode.contains(cx, cy)) {
      toggleDevGodMode();
      return true;
    }
    if (layout.btn_enemy_esp.contains(cx, cy)) {
      toggleDevEnemyEsp();
      return true;
    }
    if (layout.btn_third_person.contains(cx, cy)) {
      toggleDevThirdPerson();
      return true;
    }
    if (layout.btn_orbit_cam.contains(cx, cy)) {
      toggleDevOrbitCam();
      return true;
    }
    if (layout.btn_test_pickup.contains(cx, cy)) {
      if (!tryStartDevPickup()) {
        if (action_anim.state().isActive()) {
          hud_state.pushKillFeed("[DEV] ACTION ANIMATION BUSY");
        } else {
          hud_state.pushKillFeed("[DEV] NO GROUND WEAPON WITHIN 2.6M");
        }
      }
      return true;
    }
    if (layout.btn_test_vault.contains(cx, cy)) {
      if (!tryStartDevVault() && action_anim.state().isActive()) {
        hud_state.pushKillFeed("[DEV] ACTION ANIMATION BUSY");
      }
      return true;
    }
    if (layout.btn_spawn_weapon.contains(cx, cy)) {
      spawnDevFloorWeapon();
      return true;
    }
    if (layout.btn_slow_mo.contains(cx, cy)) {
      cycleDevSlowMo();
      return true;
    }
    if (layout.btn_mount_back_left.contains(cx, cy)) {
      applyDevMountSlot(shooter::gameplay::WeaponMountSlot::BackLeft);
      return true;
    }
    if (layout.btn_mount_back_right.contains(cx, cy)) {
      applyDevMountSlot(shooter::gameplay::WeaponMountSlot::BackRight);
      return true;
    }
    if (layout.btn_mount_pack_side.contains(cx, cy)) {
      applyDevMountSlot(shooter::gameplay::WeaponMountSlot::BackpackSide);
      return true;
    }
    if (layout.btn_mount_chest.contains(cx, cy)) {
      applyDevMountSlot(shooter::gameplay::WeaponMountSlot::ChestRig);
      return true;
    }
    if (layout.btn_spawn_mob.contains(cx, cy)) {
      spawnDevMobAhead();
      return true;
    }
    if (layout.btn_spawn_boss.contains(cx, cy)) {
      spawnDevBehemoth();
      return true;
    }
    return true;
  }

  /** God Mode: keeps the local operator permanently at full vitals. */
  void applyDevGodMode() {
    if (!dev_state.god_mode) {
      return;
    }
    // Immune to all bot shots, explosions, and fall damage on the authoritative slot.
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id != local_player_id) {
        continue;
      }
      slot.character.alive = true;
      slot.character.health = 100.0f;
      slot.character.armor = 50.0f;
      break;
    }
    local_stamina = 100.0f;
    hud_state.player_dead = false;
    hud_state.player_downed = false;
    hud_state.health = 100.0f;
    hud_state.armor = 50.0f;
    hud_state.stamina = 100.0f;
    prev_local_dead = false;
  }

  /**
   * Steps the inspected character action animation and applies its outputs
   * (vault position override, floor pickup grab, 1P camera dip/roll).
   *
   * Called once per fixed 60 Hz simulation step, so scaling the `accum_s` feed by
   * `dev_state.time_scale` yields genuine 0.5x / 0.25x slow-motion inspection.
   */
  void stepDevActionAnimation(double scaled_dt) {
    if (!action_anim.state().isActive()) {
      dev_fp_camera_dip_m = 0.0;
      dev_fp_camera_roll_rad = 0.0;
      dev_vault_override_active = false;
      if (scaled_dt <= 0.0) {
        return;
      }
    }
    const shooter::gameplay::ActionAnimStepOutput out = action_anim.step(scaled_dt);
    dev_fp_camera_dip_m = out.fp_camera_dip_m;
    dev_fp_camera_roll_rad = out.fp_camera_roll_rad;

    // Vault arc: override the authoritative slot AND the local render position so the
    // first-person camera and the third-person rig follow the exact same trajectory.
    dev_vault_override_active = out.position_override;
    if (out.position_override) {
      dev_vault_override_pos = out.new_pos;
      if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
        ch->position = out.new_pos;
        ch->velocity = shooter::Vec3{};
      }
    }

    if (out.pickup_grab_now) {
      if (out.grabbed_ground_id != 0u) {
        (void)ground_weapons.markPickedUp(out.grabbed_ground_id);
      }
      if (out.grabbed_weapon_id != 0u) {
        mount_loadout.equipPickedUpWeapon(out.grabbed_weapon_id);
        switchToWeapon(out.grabbed_weapon_id);
        hud_state.pushKillFeed("[DEV] EQUIPPED FLOOR WEAPON (MOUNT: " +
                               std::string(shooter::gameplay::weaponMountSlotName(
                                   mount_loadout.preferredHolsterSlot())) +
                               ")");
      }
    }
  }

  /** Projects every alive enemy head/feet into HUD ESP markers and queues X-ray capsules. */
  void syncEnemyEsp() {
    hud_state.esp_markers.clear();
    if (!dev_state.enemy_esp || !pe_scene.camera) {
      return;
    }
    const int vw = hud.width();
    const int vh = hud.height();
    if (vw <= 0 || vh <= 0) {
      return;
    }
    const shooter::Vec3 eye = getLocalPlayerPos() + shooter::Vec3{0.0, 1.62, 0.0};

    auto projectPoint = [&](const shooter::Vec3& world, double& sx, double& sy) {
      const fs::Matrix4& view = pe_scene.camera->matrixWorldInverse;
      fs::Vector3 cam(world.x, world.y, world.z);
      cam.applyMatrix4(view);
      if (cam.z > -pe_scene.camera->near) {
        return false;
      }
      fs::Vector3 ndc(world.x, world.y, world.z);
      fs::project(ndc, *pe_scene.camera);
      if (!(ndc.z >= -1.0 && ndc.z <= 1.0)) {
        return false;
      }
      sx = (ndc.x * 0.5 + 0.5) * static_cast<double>(vw);
      sy = (-ndc.y * 0.5 + 0.5) * static_cast<double>(vh);
      return true;
    };

    auto addMarker = [&](const shooter::Vec3& pos,
                         float health,
                         float armor,
                         bool alive,
                         std::uint8_t team_id) {
      (void)armor;
      if (!alive) {
        return;
      }
      const shooter::Vec3 head = pos + shooter::Vec3{0.0, 1.72, 0.0};
      const shooter::Vec3 feet = pos + shooter::Vec3{0.0, 0.04, 0.0};
      double head_x = 0.0;
      double head_y = 0.0;
      double feet_x = 0.0;
      double feet_y = 0.0;
      if (!projectPoint(head, head_x, head_y) || !projectPoint(feet, feet_x, feet_y)) {
        return;
      }
      const double dist_m = shooter::distance(eye, head);
      const double box_h = std::clamp(feet_y - head_y, 18.0, 640.0);
      const double box_w = std::clamp(box_h * 0.42, 9.0, 260.0);

      // Wall occlusion test from the player's eye to the target torso.
      bool occluded = false;
      {
        const shooter::Vec3 aim = (pos + shooter::Vec3{0.0, 1.15, 0.0}) - eye;
        const double len = shooter::length(aim);
        if (len > 0.05 && !bvh.empty()) {
          shooter::RayQuery rq{};
          rq.origin = eye;
          rq.dir = aim * (1.0 / len);
          rq.t_min = 0.0;
          rq.t_max = std::max(0.0, len - 0.35);
          rq.layer_mask = shooter::CollisionLayer::kWorldStatic |
                          shooter::CollisionLayer::kDrivable;
          occluded = bvh.raycast(rq).hit;
        }
      }

      shooter::render::HudEspMarker marker{};
      marker.screen_x = head_x;
      marker.screen_y = head_y;
      marker.box_w = box_w;
      marker.box_h = box_h;
      marker.health_ratio = std::clamp(health / 100.0f, 0.0f, 1.0f);
      marker.distance_m = dist_m;
      marker.label = (team_id == 0u) ? "ALLY" : "BOT";
      marker.occluded = occluded;
      marker.hostile = (team_id != 0u);
      hud_state.esp_markers.push_back(std::move(marker));
    };

    if (udp_client && udp_client->isSocketOpen()) {
      for (const auto& rem : udp_client->predicted().remoteEntities()) {
        addMarker(rem.position, rem.health, rem.armor, rem.alive, rem.team_id);
      }
      return;
    }
    for (const auto& slot : server.players()) {
      if (slot.character.entity_id == local_player_id) {
        continue;
      }
      addMarker(slot.character.position,
                slot.character.health,
                slot.character.armor,
                slot.character.alive,
                slot.character.team_id);
    }
  }

  /** Queues X-ray crimson 3D capsules through walls for every alive enemy bot. */
  void queueEnemyEspCapsules() {
    if (!dev_state.enemy_esp) {
      return;
    }
    const fs::Color body_col(0.97, 0.24, 0.18);
    const fs::Color head_col(1.0, 0.72, 0.24);
    auto queueBot = [&](const shooter::Vec3& pos, std::uint8_t team_id, bool alive) {
      if (!alive || team_id == 0u) {
        return;
      }
      const fs::Vector3 feet(pos.x, pos.y + 0.30, pos.z);
      const fs::Vector3 chest(pos.x, pos.y + 1.42, pos.z);
      const fs::Vector3 head(pos.x, pos.y + 1.80, pos.z);
      debug_drawer.addCapsule(feet, chest, 0.34, body_col, 12, true);
      debug_drawer.addCapsule(chest, head, 0.17, head_col, 10, true);
      debug_drawer.addBox(fs::Vector3(pos.x - 0.34, pos.y, pos.z - 0.34),
                          fs::Vector3(pos.x + 0.34, pos.y + 0.06, pos.z + 0.34),
                          body_col, true);
    };
    if (udp_client && udp_client->isSocketOpen()) {
      for (const auto& rem : udp_client->predicted().remoteEntities()) {
        queueBot(rem.position, rem.team_id, rem.alive);
      }
      return;
    }
    for (const auto& slot : server.players()) {
      if (slot.character.entity_id == local_player_id) {
        continue;
      }
      queueBot(slot.character.position, slot.character.team_id, slot.character.alive);
    }
  }

  /** Free-orbit 3P camera yaw from Q/E, arrow keys, or right-mouse drag. */
  void stepDevOrbitCamera(double dt_s) {
    if (!dev_state.third_person || !dev_state.free_orbit_cam) {
      dev_orbit_drag_delta = 0.0;
      return;
    }
    dev_state.orbit_yaw_offset_rad += dev_orbit_drag_delta;
    dev_orbit_drag_delta = 0.0;
    double key_dir = 0.0;
    if (dev_orbit_key_left) {
      key_dir += 1.0;
    }
    if (dev_orbit_key_right) {
      key_dir -= 1.0;
    }
    dev_state.orbit_yaw_offset_rad += key_dir * 1.85 * dt_s;
    dev_state.orbit_yaw_offset_rad =
        std::remainder(dev_state.orbit_yaw_offset_rad, 2.0 * kPi);
  }

  /** Pushes the live Developer Sandbox flags into the HUD state. */
  void syncDevHudState() {
    hud_state.dev_panel_open = dev_state.panel_open;
    hud_state.dev_god_mode = dev_state.god_mode;
    hud_state.dev_enemy_esp = dev_state.enemy_esp;
    hud_state.dev_third_person = dev_state.third_person;
    hud_state.dev_orbit_cam = dev_state.free_orbit_cam;
    hud_state.dev_time_scale = dev_state.time_scale;
    hud_state.dev_mount_slot = devMountSlotIndex(mount_loadout.preferredHolsterSlot());
    const char* anim_lbl = action_anim.activeActionLabel();
    hud_state.active_anim_label =
        (anim_lbl != nullptr && anim_lbl[0] != '\0') ? std::string(anim_lbl)
                                                    : std::string();
  }

  shooter::weapons::WeaponState* activeLocalWeaponStateMut() {
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id == local_player_id) {
        return (slot.active_slot == 0u) ? &slot.primary_weapon : &slot.secondary_weapon;
      }
    }
    return nullptr;
  }

  void syncBackpackSlotsFromInventory() {
    for (const auto& item : inventory.backpack) {
      bool found = false;
      for (const auto& bs : backpack_slots) {
        if (bs.occupied && bs.item.label == item.label) {
          found = true;
          break;
        }
      }
      if (found) {
        continue;
      }
      for (auto& bs : backpack_slots) {
        if (!bs.occupied) {
          bs.occupied = true;
          bs.item = item;
          break;
        }
      }
    }
  }

  void syncStep8UiLists() {
    hud_state.time_of_day_label = timePresetClockLabel(current_time_preset);
    hud_state.ammo_type_label = shooter::gameplay::ammoTypeLabel(ammo_type);
    hud_state.zeroing_m = shooter::gameplay::kZeroingDistancesM[
        static_cast<std::size_t>(((zeroing_index % 4) + 4) % 4)];
    hud_state.nvg_enabled = nvg_enabled;
    hud_state.flashlight_on = flashlight_on;
    hud_state.clean_cost_credits = gunsmith.fieldCleanCost();
    const shooter::weapons::WeaponState* active_wp = nullptr;
    if (const auto* slot = server.findPlayer(local_player_id)) {
      active_wp = (slot->active_slot == 0u) ? &slot->primary_weapon
                                            : &slot->secondary_weapon;
    }
    const double cur_cond = std::clamp(active_wp ? active_wp->condition : 1.0, 0.0, 1.0);
    hud_state.repair_cost_credits = gunsmith.estimateFullRepairCost(cur_cond);
    hud_state.unread_mail_count =
        static_cast<std::uint32_t>(mail_box.unclaimedCountFor(player_callsign));
    if (const auto* pstate = respawn.findPlayerState(local_player_id)) {
      hud_state.gear_insured = pstate->gear_insured;
      hud_state.spawn_grace_s = pstate->spawn_grace_remaining_s;
      hud_state.player_downed =
          (pstate->phase == shooter::gameplay::PlayerLifePhase::Downed);
      hud_state.bleedout_remaining_s = pstate->bleedout_remaining_s;
      hud_state.revive_progress = pstate->revive_progress;
    }

    hud_state.trader_offers.clear();
    const auto& offers = trader.catalog();
    const double trader_price_scale =
        faction_rep.traderPriceScale(shooter::gameplay::TradeFaction::FreeTraders);
    for (std::size_t i = 0; i < offers.size() && i < 20u; ++i) {
      const long long scaled =
          static_cast<long long>(std::lround(
              static_cast<double>(offers[i].buy_price_credits) * trader_price_scale));
      const std::uint32_t adjusted_price =
          static_cast<std::uint32_t>(std::max<long long>(1LL, scaled));
      hud_state.trader_offers.push_back(shooter::render::HudTraderOffer{
          offers[i].offer_id,
          offers[i].item.label,
          offers[i].icon_key.empty()
              ? std::string("ammo_box")
              : offers[i].icon_key,
          adjusted_price,
          offers[i].description});
    }

    hud_state.mail_parcels.clear();
    const auto inbox = mail_box.inboxFor(player_callsign);
    for (std::size_t i = 0; i < inbox.size() && i < 20u; ++i) {
      hud_state.mail_parcels.push_back(shooter::render::HudMailParcel{
          inbox[i].parcel_id,
          inbox[i].sender,
          inbox[i].subject,
          static_cast<std::uint16_t>(
              std::min<std::size_t>(inbox[i].items.size(), 65535u)),
          inbox[i].attached_credits,
          inbox[i].cod_price_credits,
          inbox[i].kind == shooter::gameplay::ParcelKind::InsuranceReturn});
    }

    hud_state.respawn_options.clear();
    const auto beacons = respawn.availableBeaconsForTeam(0);
    int hotkey = 1;
    for (const auto& b : beacons) {
      if (hotkey > 4) {
        break;
      }
      hud_state.respawn_options.push_back(shooter::render::HudRespawnOption{
          b.beacon_id,
          hotkey++,
          b.label,
          b.fee_credits,
          b.remaining_cooldown_s,
          b.active && b.remaining_cooldown_s <= 1e-4});
    }

    // Step 9: Laser, faction summary, and quest contracts UI sync.
    hud_state.laser_enabled = laser_enabled;
    hud_state.faction_summary = faction_rep.formatSummary();
    hud_state.quests.clear();
    for (const auto& c : quest_journal.contracts()) {
      shooter::render::HudQuestEntry q{};
      q.quest_id = c.quest_id;
      q.title = c.title;
      q.description = c.description;
      q.faction_name =
          shooter::gameplay::FactionReputationTracker::factionName(c.issuer);
      q.current_count = c.current_count;
      q.target_count = c.target_count;
      q.reward_credits = c.reward_credits;
      q.status = static_cast<int>(c.status);
      hud_state.quests.push_back(std::move(q));
    }
  }

  void setupStep8Systems(const shooter::Vec3& spawn_pos,
                         const std::vector<shooter::Vec3>& extra_crates) {
    if (pe_scene.scene) {
      for (const auto& child : pe_scene.scene->children) {
        if (!child || child->type != fs::ObjectType::Light) {
          continue;
        }
        auto* light = dynamic_cast<fs::Light*>(child.get());
        if (!light) {
          continue;
        }
        if (light->lightType == fs::LightType::Directional ||
            light->lightType == fs::LightType::Hemisphere ||
            light->lightType == fs::LightType::Ambient) {
          light->intensity = 0.0;
          light->visible = false;
        }
      }
      day_night.attachToScene(pe_scene.scene, 32.0, 160.0);
      flashlight.attachToScene(pe_scene.scene);
      flashlight.setEnabled(false);
    }

    trader.loadDefaultCatalog();
    warehouses.clear();
    warehouses.getOrCreate("safe_camp", "SAFE CAMP WAREHOUSE", 40);

    crate_registry.clear();
    {
      shooter::gameplay::LootItem a{};
      a.item_id = 1;
      a.kind = shooter::gameplay::LootItemKind::AmmoBox;
      a.subtype = 1;
      a.quantity = 60;
      a.value_credits = 60;
      a.label = "5.56 AMMO BOX";
      shooter::gameplay::LootItem b{};
      b.item_id = 2;
      b.kind = shooter::gameplay::LootItemKind::Medkit;
      b.subtype = 0;
      b.quantity = 1;
      b.value_credits = 200;
      b.label = "FIELD MEDKIT";
      (void)crate_registry.addCrate("SAFE CAMP CRATE",
                                    spawn_pos + shooter::Vec3{3.2, 0.0, 2.4},
                                    {a, b}, 2.8);
    }
    {
      shooter::gameplay::LootItem a{};
      a.item_id = 3;
      a.kind = shooter::gameplay::LootItemKind::ArmorPlate;
      a.subtype = 0;
      a.quantity = 1;
      a.value_credits = 150;
      a.label = "ARMOR PLATE";
      shooter::gameplay::LootItem b{};
      b.item_id = 4;
      b.kind = shooter::gameplay::LootItemKind::Attachment;
      b.subtype = static_cast<std::uint16_t>(
          shooter::gameplay::AttachmentKind::Suppressor);
      b.quantity = 1;
      b.value_credits = 500;
      b.label = "SUPPRESSOR";
      (void)crate_registry.addCrate("MILITARY CRATE",
                                    spawn_pos + shooter::Vec3{-6.5, 0.0, -12.0},
                                    {a, b}, 2.8);
    }
    if (!extra_crates.empty()) {
      for (std::size_t i = 0; i < extra_crates.size() && i < 2u; ++i) {
        shooter::gameplay::LootItem a{};
        a.item_id = static_cast<std::uint32_t>(10u + i);
        a.kind = (i == 0) ? shooter::gameplay::LootItemKind::AmmoBox
                          : shooter::gameplay::LootItemKind::ValuableIntel;
        a.subtype = 1;
        a.quantity = (i == 0) ? 45 : 1;
        a.value_credits = (i == 0) ? 55 : 750;
        a.label = (i == 0) ? "7.62 AMMO BOX" : "ENCRYPTED CACHE";
        (void)crate_registry.addCrate(
            (i == 0) ? "PARKHAUS DECK CRATE" : "PARKHAUS ROOF CRATE",
            extra_crates[i], {a}, 2.8);
      }
    } else {
      shooter::gameplay::LootItem a{};
      a.item_id = 12;
      a.kind = shooter::gameplay::LootItemKind::ValuableIntel;
      a.subtype = 0;
      a.quantity = 1;
      a.value_credits = 800;
      a.label = "INTEL CACHE";
      (void)crate_registry.addCrate("UPPER DECK CRATE", {0.0, 4.0, -16.0},
                                    {a}, 2.8);
    }

    mail_box.clear();
    {
      shooter::gameplay::LootItem welcome_med{};
      welcome_med.item_id = 101;
      welcome_med.kind = shooter::gameplay::LootItemKind::Medkit;
      welcome_med.quantity = 1;
      welcome_med.value_credits = 200;
      welcome_med.label = "WELCOME MEDKIT";
      shooter::gameplay::LootItem welcome_ammo{};
      welcome_ammo.item_id = 102;
      welcome_ammo.kind = shooter::gameplay::LootItemKind::AmmoBox;
      welcome_ammo.subtype = 1;
      welcome_ammo.quantity = 60;
      welcome_ammo.value_credits = 60;
      welcome_ammo.label = "WELCOME 5.56 AMMO";
      (void)mail_box.enqueueSystemParcel(
          shooter::gameplay::ParcelKind::TraderDelivery,
          "QUARTERMASTER",
          player_callsign,
          "WELCOME SUPPLY DROP",
          {welcome_med, welcome_ammo},
          100u,
          sim_time_s,
          7200.0);
    }

    respawn.clear();
    respawn.registerPlayer(local_player_id, player_callsign);
    safe_camp_beacon_id = respawn.registerBeacon(
        shooter::gameplay::RespawnBeaconKind::SafeCamp,
        "SAFE CAMP",
        spawn_pos,
        0,
        local_player_id,
        0.0,
        0u);
    clinic_beacon_id = respawn.registerBeacon(
        shooter::gameplay::RespawnBeaconKind::Clinic,
        "FIELD CLINIC",
        spawn_pos + shooter::Vec3{0.0, 0.0, -18.0},
        0,
        local_player_id,
        0.0,
        75u);
    rally_beacon_id = respawn.registerBeacon(
        shooter::gameplay::RespawnBeaconKind::SquadRally,
        "SQUAD RALLY",
        spawn_pos + shooter::Vec3{3.6, 0.0, -3.0},
        0,
        local_player_id,
        0.0,
        0u);

    const shooter::Aabb3 bounds = bvh.worldBounds();
    if (bounds.min.x < bounds.max.x) {
      const shooter::Vec3 nav_min{bounds.min.x - 2.0, bounds.min.y - 1.0,
                                  bounds.min.z - 2.0};
      const shooter::Vec3 nav_max{bounds.max.x + 2.0, bounds.max.y + 2.0,
                                  bounds.max.z + 2.0};
      director.buildNavMeshFromBvh(bvh, nav_min, nav_max, 1.8);
    }

    applyTimePreset(current_time_preset);
    syncStep8UiLists();
  }

  void configureNetworkLatency(std::uint16_t rtt_ms) {
    emulated_rtt_ms = rtt_ms;
    shooter::net::NetEmulationConfig cfg{};
    cfg.one_way_latency_ms = 0.5 * static_cast<double>(rtt_ms);
    c2s_channel.configure(cfg);
    s2c_channel.configure(cfg);
  }

  void setupInputActionMap() {
    action_map.loadDefaultShooterProfile();
    action_map.bindKey("on_foot", "interact", "KeyE");
    action_map.bindKey("on_foot", "cycle_attachment", "KeyF");
    action_map.bindKey("on_foot", "use_plate", "Digit4");
    action_map.bindKey("on_foot", "use_medkit", "Digit5");
    action_map.bindKey("on_foot", "toggle_mode", "KeyM");
    action_map.bindKey("on_foot", "ping", "KeyZ");
    action_map.bindKey("on_foot", "smoke", "KeyX");
    action_map.bindKey("on_foot", "flashbang", "KeyC");
    action_map.bindKey("on_foot", "inventory", "Tab");
    action_map.bindKey("on_foot", "inventory", "KeyI");
    // Step 12: tactical movement. `[E]` stays bound to `interact` and doubles as the
    // held Lean Right key (tap < 0.20 s still interacts cleanly). `[Ctrl]` is
    // disambiguated in the raw key handler: double-tap drops prone, Shift + forward
    // triggers the sprint-slide.
    action_map.bindKey("on_foot", "lean_left", "KeyQ");
    action_map.bindKey("on_foot", "stance_toggle", "Period");
    action_map.bindKey("on_foot", "mount_weapon", "AltLeft");
    action_map.bindKey("on_foot", "mount_weapon", "Semicolon");
    action_map.bindKey("on_foot", "check_mag", "Comma");
    fs::input::LookSettings look{};
    look.sensitivity = kMouseSensitivity;
    look.adsSensitivityScale = 0.55;
    look.invertY = false;
    action_map.setLookSettings(look);
  }

  void setupSquadRoster(const shooter::Vec3& spawn_pos) {
    squad.clear();
    friendly_member_pos = spawn_pos + shooter::Vec3{2.4, 0.0, -1.5};

    shooter::gameplay::SquadMemberStatus local_member{};
    local_member.entity_id = local_player_id;
    local_member.callsign = "OPERATOR";
    local_member.health = 100.0f;
    local_member.max_health = 100.0f;
    local_member.armor = 50.0f;
    local_member.max_armor = 50.0f;
    local_member.position = spawn_pos;
    local_member.alive = true;
    local_member.is_leader = true;
    local_member.distance_m = 0.0;
    squad.setMember(local_member);

    shooter::gameplay::SquadMemberStatus friendly{};
    friendly.entity_id = 9001u;
    friendly.callsign = "VANGUARD";
    friendly.health = 92.0f;
    friendly.max_health = 100.0f;
    friendly.armor = 38.0f;
    friendly.max_armor = 50.0f;
    friendly.position = friendly_member_pos;
    friendly.alive = true;
    friendly.is_leader = false;
    friendly.distance_m = shooter::distance(friendly_member_pos, spawn_pos);
    squad.setMember(friendly);
  }

  std::string formatAttachmentSummary(
      const std::vector<shooter::gameplay::AttachmentKind>& atts) const {
    if (atts.empty()) {
      return "[STOCK]";
    }
    std::string out = "[";
    for (std::size_t i = 0; i < atts.size(); ++i) {
      if (i > 0u) {
        out += " + ";
      }
      switch (atts[i]) {
        case shooter::gameplay::AttachmentKind::Suppressor:
          out += "SUPP";
          break;
        case shooter::gameplay::AttachmentKind::RedDotOptic:
          out += "REDDOT";
          break;
        case shooter::gameplay::AttachmentKind::Scope4x:
          out += "SCOPE4X";
          break;
        case shooter::gameplay::AttachmentKind::ExtendedMag:
          out += "EXTMAG";
          break;
        case shooter::gameplay::AttachmentKind::VerticalGrip:
          out += "GRIP";
          break;
        case shooter::gameplay::AttachmentKind::None:
        default:
          break;
      }
    }
    out += "]";
    return out;
  }

  void applyAttachmentPreset(std::size_t idx) {
    const auto& presets = attachmentPresets();
    attachment_preset_idx = idx % presets.size();
    inventory.primary_attachments = presets[attachment_preset_idx].attachments;
    const shooter::weapons::WeaponSpec with_att =
        shooter::gameplay::applyAttachments(shooter::weapons::presetBoltRifle762(),
                                            inventory.primary_attachments,
                                            &active_loadout_mods);
    active_primary_spec = shooter::gameplay::applyAmmoModifiers(with_att, ammo_type);
    recomputeZeroingPitch();
    hud_state.attachment_summary = formatAttachmentSummary(inventory.primary_attachments);
    if (audio && audio->initialized()) {
      audio->setMasterGain(active_loadout_mods.suppressed
                               ? std::max(0.25, active_loadout_mods.sound_range_scale)
                               : 1.0);
    }
  }

  void rebuildPrimarySpecFromInventory() {
    const shooter::weapons::WeaponSpec base_spec =
        shooter::weapons::findWeaponPreset(selected_weapon_id);
    const shooter::weapons::WeaponSpec with_att =
        shooter::gameplay::applyAttachments(base_spec,
                                            inventory.primary_attachments,
                                            &active_loadout_mods);
    active_primary_spec = shooter::gameplay::applyAmmoModifiers(with_att, ammo_type);
    recomputeZeroingPitch();
    hud_state.attachment_summary = formatAttachmentSummary(inventory.primary_attachments);
    if (audio && audio->initialized()) {
      audio->setMasterGain(active_loadout_mods.suppressed
                               ? std::max(0.25, active_loadout_mods.sound_range_scale)
                               : 1.0);
    }
  }

  void cycleAttachmentPreset() {
    const auto& presets = attachmentPresets();
    const std::size_t prev_mag = static_cast<std::size_t>(active_primary_spec.mag_capacity);
    applyAttachmentPreset((attachment_preset_idx + 1u) % presets.size());
    const std::size_t next_mag = static_cast<std::size_t>(active_primary_spec.mag_capacity);

    // Reflect new magazine capacity on the local primary weapon when increased.
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id == local_player_id) {
        if (next_mag > prev_mag && slot.primary_weapon.ammo_in_mag == prev_mag) {
          slot.primary_weapon.ammo_in_mag =
              static_cast<std::uint16_t>(next_mag);
        }
        // Refresh attachments on secondary weapon attachments list as well if needed.
        break;
      }
    }
    hud_state.pushKillFeed(std::string("LOADOUT: ") +
                           formatAttachmentSummary(inventory.primary_attachments));
  }

  void initHitmarkerAudioClips() {
    if (hitmarker_clips_ready || !audio || !audio->initialized()) {
      return;
    }
    // Distinct synthesized timbres: body thud-chime, armor metallic clink,
    // headshot crunch, kill confirm double ping, barrel explosion sub-boom.
    synthesizeHitmarkerClip(*audio, "hm_body", 520.0, 780.0, 0.085, false);
    synthesizeHitmarkerClip(*audio, "hm_armor", 1480.0, 2240.0, 0.095, true);
    synthesizeHitmarkerClip(*audio, "hm_headshot", 1960.0, 2940.0, 0.115, true);
    synthesizeHitmarkerClip(*audio, "hm_kill", 920.0, 1380.0, 0.180, false);
    synthesizeHitmarkerClip(*audio, "hm_barrel", 88.0, 132.0, 0.280, true);
    hitmarker_clips_ready = true;
  }

  void play2dUiChime(const char* clip_name, double gain = 0.85) {
    if (!audio || !audio->initialized()) {
      return;
    }
    fs::audio::SpatialSourceParams params{};
    params.position = audio->listener().position;
    params.gain = gain;
    params.refDistance = 4.0;
    params.maxDistance = 200.0;
    params.rolloff = 0.0;
    params.enableDoppler = false;
    (void)audio->playClip3D(clip_name, params);
  }

  void addCameraShake(double trauma) {
    shake_trauma = std::clamp(shake_trauma + trauma, 0.0, 1.0);
  }

  void initLoadAssets() {
    assets_dir = resolveAssetsDir();
    namespace fs_path = std::filesystem;
    std::error_code ec;

    if (pe_scene.scene) {
      viewmodel.init(pe_scene.scene);
      const fs_path::path bolt_path =
          fs_path::path(assets_dir) / "models" / "bolt_action_rifle_7_62.glb";
      std::string why;
      if (fs_path::exists(bolt_path, ec) &&
          viewmodel.loadBoltRifleGlbFile(bolt_path.string(), &why)) {
        std::printf("[sh_sandbox] loaded viewmodel GLB: %s (articulated_bolt=%d scope=%d)\n",
                    bolt_path.string().c_str(),
                    viewmodel.hasArticulatedBoltNodes() ? 1 : 0,
                    viewmodel.hasScopeNode() ? 1 : 0);
      }
    }

    const fs_path::path tex_dir = fs_path::path(assets_dir) / "textures";
    if (fs_path::exists(tex_dir, ec)) {
      pe_scene.loadPolyHavenTexturesFromDir(tex_dir.string());
    }
    const fs_path::path mod_dir = fs_path::path(assets_dir) / "models";
    if (fs_path::exists(mod_dir, ec)) {
      pe_scene.loadPolyHavenPropsFromDir(mod_dir.string());
      const fs_path::path mobs_dir = mod_dir / "mobs";
      if (fs_path::exists(mobs_dir, ec)) {
        const std::size_t mob_glbs = pe_scene.loadMobModelsFromDir(mobs_dir.string());
        if (mob_glbs > 0u) {
          std::printf("[sh_sandbox] loaded %zu sculpted mob GLB model(s) from %s\n",
                      mob_glbs, mobs_dir.string().c_str());
        }
      }
      const std::size_t hero_glbs = pe_scene.loadHeroModelsFromModelsDir(mod_dir.string());
      if (hero_glbs > 0u) {
        std::printf("[sh_sandbox] loaded %zu sculpted hero/robot GLB model(s) from %s\n",
                    hero_glbs, mod_dir.string().c_str());
      }
      const std::size_t dprop_glbs = pe_scene.loadDungeonPropsFromModelsDir(mod_dir.string());
      if (dprop_glbs > 0u) {
        std::printf("[sh_sandbox] loaded %zu Poly Haven CC0 dungeon prop GLB(s) from %s/dungeon_props\n",
                    dprop_glbs, mod_dir.string().c_str());
      }
    }
    const fs_path::path icon_dir = fs_path::path(assets_dir) / "icons";
    if (fs_path::exists(icon_dir, ec)) {
      hud.loadIconsFromDirectory(icon_dir.string());
    }
  }

  void setupWorldCombatDirector(const shooter::Vec3& spawn_pos,
                                const shooter::ArenaGeometrySpec& spec) {
    spawn_safe_pos = spawn_pos;
    director.clear();
    pending_barrel_blasts.clear();
    match_stats = shooter::gameplay::PlayerMatchStats{};
    registered_director_bots.clear();

    shooter::gameplay::SafeZoneVolume safe_zone{};
    safe_zone.id = 1;
    safe_zone.center = spawn_pos;
    safe_zone.radius_m = 6.5;
    safe_zone.min_y = -2.0;
    safe_zone.max_y = 6.0;
    safe_zone.stash_access = true;
    director.addSafeZone(safe_zone);

    // Step 17: the open-world biome map also protects the whole Oakridge Village
    // hub, so no biome mob or hazard can ever strike the operator at spawn.
    if (is_biome_world_map) {
      shooter::gameplay::SafeZoneVolume village{};
      village.id = 2;
      village.center = oakridgeVillageCenter();
      village.radius_m = 24.0;
      village.min_y = -4.0;
      village.max_y = 24.0;
      village.stash_access = true;
      director.addSafeZone(village);
    }

    // Explosive red barrels across the arena / Parkhaus.
    if (use_parkhaus) {
      static const shooter::Vec3 kBarrelOffsets[6] = {
          {-3.2, 0.0, -5.5},
          {3.4, 0.0, -7.2},
          {-2.0, 3.2, -8.0},
          {2.5, 3.2, -10.5},
          {-1.8, 6.4, -11.0},
          {2.2, 6.4, -14.0},
      };
      for (const auto& off : kBarrelOffsets) {
        (void)director.addExplosiveBarrel(spawn_pos + off, 35.0f);
      }
      // Breakable glass panels on Parkhaus balconies.
      (void)director.addBreakableGlass(spawn_pos + shooter::Vec3{-5.5, 1.5, -8.0},
                                       {0.08, 1.4, 2.2});
      (void)director.addBreakableGlass(spawn_pos + shooter::Vec3{5.5, 4.7, -11.0},
                                       {0.08, 1.4, 2.2});
      (void)director.addBreakableGlass(spawn_pos + shooter::Vec3{0.0, 7.9, -14.0},
                                       {2.2, 1.4, 0.08});
    } else {
      static const shooter::Vec3 kRangeBarrels[6] = {
          {-3.4, 0.0, -10.0},
          {3.6, 0.0, -12.0},
          {-8.0, 0.0, -16.0},
          {8.5, 0.0, -18.0},
          {0.0, 0.0, -24.0},
          {14.5, 4.0, -14.5},
      };
      for (const auto& pos : kRangeBarrels) {
        (void)director.addExplosiveBarrel(pos, 35.0f);
      }
      // Breakable glass panels in the range cover lanes.
      (void)director.addBreakableGlass({-4.5, 1.3, -15.0}, {0.08, 1.2, 2.0});
      (void)director.addBreakableGlass({4.5, 1.3, -22.0}, {0.08, 1.2, 2.0});
      (void)director.addBreakableGlass({0.0, 5.3, -18.0}, {2.0, 1.2, 0.08});
    }

    // Cover points for TacticalCombatBrain selection.
    std::vector<shooter::Vec3> cover_pts = {
        {-6.0, 0.0, 6.0},
        {6.0, 0.0, 6.0},
        {-8.0, 0.0, -4.0},
        {8.0, 0.0, -6.0},
        {-4.0, 0.0, -12.0},
        {4.5, 0.0, -14.0},
        {0.0, 0.0, -20.0},
    };
    if (use_parkhaus) {
      cover_pts.push_back(spawn_pos + shooter::Vec3{-4.0, 0.0, -8.0});
      cover_pts.push_back(spawn_pos + shooter::Vec3{4.0, 3.2, -10.0});
      cover_pts.push_back(spawn_pos + shooter::Vec3{-2.0, 6.4, -12.0});
    }
    director.setCoverPoints(std::move(cover_pts));

    // Register all enemy patrol bots as live TacticalCombatBrain bots.
    for (const auto& slot : server.players()) {
      if (slot.character.entity_id == local_player_id || slot.character.entity_id == 0u) {
        continue;
      }
      if (slot.character.team_id == 0u) {
        continue;
      }
      const shooter::EntityId bot_id = slot.character.entity_id;
      const shooter::Vec3 home = slot.character.position;
      director.registerTacticalBot(bot_id, home);
      registered_director_bots[bot_id] = home;
    }
    (void)spec;
  }

  void initBackpackSlots() {
    for (auto& s : backpack_slots) {
      s = BackpackSlot{};
    }
    inventory = shooter::gameplay::PlayerInventory{};
    inventory.grantDefaultKit();
    inventory.primary_attachments = {
        shooter::gameplay::AttachmentKind::Suppressor,
        shooter::gameplay::AttachmentKind::Scope4x,
        shooter::gameplay::AttachmentKind::LaserSight,
    };

    static const std::vector<shooter::gameplay::LootItem> kStarterItems = {
        {.item_id = 101,
         .kind = shooter::gameplay::LootItemKind::ArmorPlate,
         .subtype = 0,
         .quantity = 2,
         .value_credits = 150,
         .label = "Armor Plate"},
        {.item_id = 102,
         .kind = shooter::gameplay::LootItemKind::Medkit,
         .subtype = 0,
         .quantity = 1,
         .value_credits = 200,
         .label = "Field Medkit"},
        {.item_id = 103,
         .kind = shooter::gameplay::LootItemKind::Attachment,
         .subtype = static_cast<std::uint16_t>(
             shooter::gameplay::AttachmentKind::Suppressor),
         .quantity = 1,
         .value_credits = 350,
         .label = "Suppressor"},
        {.item_id = 104,
         .kind = shooter::gameplay::LootItemKind::Attachment,
         .subtype = static_cast<std::uint16_t>(
             shooter::gameplay::AttachmentKind::Scope4x),
         .quantity = 1,
         .value_credits = 450,
         .label = "Scope 4x"},
        {.item_id = 105,
         .kind = shooter::gameplay::LootItemKind::Attachment,
         .subtype = static_cast<std::uint16_t>(
             shooter::gameplay::AttachmentKind::VerticalGrip),
         .quantity = 1,
         .value_credits = 280,
         .label = "Vertical Grip"},
        {.item_id = 106,
         .kind = shooter::gameplay::LootItemKind::Attachment,
         .subtype = static_cast<std::uint16_t>(
             shooter::gameplay::AttachmentKind::ExtendedMag),
         .quantity = 1,
         .value_credits = 320,
         .label = "Extended Mag"},
        {.item_id = 107,
         .kind = shooter::gameplay::LootItemKind::ValuableIntel,
         .subtype = 0,
         .quantity = 1,
         .value_credits = 750,
         .label = "Gas Mask Intel"},
        {.item_id = 108,
         .kind = shooter::gameplay::LootItemKind::ValuableIntel,
         .subtype = 1,
         .quantity = 1,
         .value_credits = 620,
         .label = "Binoculars Intel"},
        {.item_id = 109,
         .kind = shooter::gameplay::LootItemKind::ValuableIntel,
         .subtype = 2,
         .quantity = 1,
         .value_credits = 540,
         .label = "Field Knife Intel"},
        {.item_id = 110,
         .kind = shooter::gameplay::LootItemKind::AmmoBox,
         .subtype = 4,
         .quantity = 30,
         .value_credits = 120,
         .label = "7.62x54R Ammo"},
        {.item_id = 112,
         .kind = shooter::gameplay::LootItemKind::Attachment,
         .subtype = static_cast<std::uint16_t>(
             shooter::gameplay::AttachmentKind::LaserSight),
         .quantity = 1,
         .value_credits = 280,
         .label = "Tactical Laser Sight"},
    };

    std::size_t idx = 0;
    for (const auto& item : kStarterItems) {
      if (idx >= backpack_slots.size()) {
        break;
      }
      BackpackSlot& bs = backpack_slots[idx];
      bs.occupied = true;
      bs.item = item;
      if (item.kind == shooter::gameplay::LootItemKind::Attachment) {
        const auto ak = static_cast<shooter::gameplay::AttachmentKind>(item.subtype);
        bs.equipped =
            std::find(inventory.primary_attachments.begin(),
                      inventory.primary_attachments.end(),
                      ak) != inventory.primary_attachments.end();
      }
      ++idx;
    }
    // Add an extra utility slot for quickbar slot 6 (Smoke).
    if (idx < backpack_slots.size()) {
      backpack_slots[idx].occupied = true;
      backpack_slots[idx].item = shooter::gameplay::LootItem{
          .item_id = 111,
          .kind = shooter::gameplay::LootItemKind::AmmoBox,
          .subtype = 99,
          .quantity = 2,
          .value_credits = 100,
          .label = "Smoke Can",
      };
    }
  }

  void setupGameMode(shooter::gameplay::GameModeKind kind) {
    if (kind == shooter::gameplay::GameModeKind::Domination) {
      game_modes.initDomination(100.0);
      static const char* const kLabels[3] = {"A", "B", "C"};
      for (std::size_t i = 0; i < capture_zone_positions.size() && i < 3u; ++i) {
        game_modes.addCaptureZone(
            kLabels[i], capture_zone_positions[i], 5.5);
      }
    } else {
      game_modes.initExtraction();
      game_modes.addExtractionZone(
          use_parkhaus ? "ROOF_LZ" : "RANGE_LZ",
          extraction_zone_position,
          4.5,
          5.0);
    }
  }

  void populateArenaGameplayData() {
    if (is_biome_world_map) {
      // Step 17: three tech-hub uplinks plus the Oakridge Village extraction LZ.
      capture_zone_positions = {
          {-68.0, 0.0, -52.0},
          {74.0, 0.0, 6.0},
          {0.0, 0.0, -82.0},
      };
      extraction_zone_position = shooter::Vec3{0.0, 0.0, 88.0};
      loot_drop_positions = {
          {4.0, 0.0, 84.0},
          {-32.0, 0.0, 58.0},
          {36.0, 0.0, 64.0},
          {-62.0, 0.0, -50.0},
          {70.0, 0.0, 8.0},
          {8.0, -14.0, 12.0},
      };
    } else if (use_parkhaus) {
      capture_zone_positions.clear();
      for (const auto& p : parkhaus_info.domination_zones) {
        capture_zone_positions.push_back(p);
      }
      while (capture_zone_positions.size() < 3u) {
        const double y = static_cast<double>(capture_zone_positions.size()) * 3.2;
        capture_zone_positions.push_back(parkhaus_info.player_spawn +
                                         shooter::Vec3{0.0, y, -6.0});
      }
      extraction_zone_position = parkhaus_info.extraction_zone;

      loot_drop_positions.clear();
      for (const auto& p : parkhaus_info.loot_spawns) {
        loot_drop_positions.push_back(p);
      }
      const shooter::Vec3 base = parkhaus_info.player_spawn;
      static const shooter::Vec3 kFallbackOffsets[6] = {
          {1.8, 0.0, -2.5},
          {-2.2, 0.0, -3.5},
          {3.0, 0.0, -6.0},
          {-3.5, 0.0, -8.0},
          {0.8, 3.2, -6.0},
          {-1.5, 6.4, -6.0},
      };
      while (loot_drop_positions.size() < 6u) {
        const std::size_t k = loot_drop_positions.size();
        loot_drop_positions.push_back(base + kFallbackOffsets[k]);
      }
    } else {
      capture_zone_positions = {
          {-10.0, 0.0, 6.0},
          {0.0, 0.0, -8.0},
          {10.0, 0.0, -16.0},
      };
      extraction_zone_position = {0.0, 0.0, 16.0};
      loot_drop_positions = {
          {1.5, 0.0, 16.0},
          {-2.0, 0.0, 13.0},
          {3.0, 0.0, 8.0},
          {-4.5, 0.0, 2.0},
          {0.0, 0.0, -4.0},
          {8.0, 0.0, -10.0},
      };
    }

    loot_registry = shooter::gameplay::WorldLootRegistry{};
    const std::array<shooter::gameplay::LootItem, 6> items = {{
        {.item_id = 1,
         .kind = shooter::gameplay::LootItemKind::ArmorPlate,
         .subtype = 0,
         .quantity = 1,
         .value_credits = 150,
         .label = "ArmorPlate"},
        {.item_id = 2,
         .kind = shooter::gameplay::LootItemKind::Medkit,
         .subtype = 0,
         .quantity = 1,
         .value_credits = 200,
         .label = "Medkit"},
        {.item_id = 3,
         .kind = shooter::gameplay::LootItemKind::Attachment,
         .subtype = static_cast<std::uint16_t>(
             shooter::gameplay::AttachmentKind::VerticalGrip),
         .quantity = 1,
         .value_credits = 300,
         .label = "VerticalGrip"},
        {.item_id = 4,
         .kind = shooter::gameplay::LootItemKind::AmmoBox,
         .subtype = 1,
         .quantity = 60,
         .value_credits = 100,
         .label = "5.56 Ammo"},
        {.item_id = 5,
         .kind = shooter::gameplay::LootItemKind::ValuableIntel,
         .subtype = 0,
         .quantity = 1,
         .value_credits = 750,
         .label = "Intel Case A"},
        {.item_id = 6,
         .kind = shooter::gameplay::LootItemKind::ValuableIntel,
         .subtype = 0,
         .quantity = 1,
         .value_credits = 500,
         .label = "Intel Case B"},
    }};
    for (std::size_t i = 0;
         i < loot_drop_positions.size() && i < items.size();
         ++i) {
      loot_registry.spawnDrop(loot_drop_positions[i], items[i]);
    }

    inventory = shooter::gameplay::PlayerInventory{};
    inventory.grantDefaultKit();
    setupGameMode(initial_mode);
  }

  void resizeRenderer() {
    const double cw = canvas ? canvas.clientWidth() : 0.0;
    const double ch = canvas ? canvas.clientHeight() : 0.0;
    const int w = static_cast<int>(cw > 0.0 ? cw : fs::plat::innerWidth());
    const int h = static_cast<int>(ch > 0.0 ? ch : fs::plat::innerHeight());
    if (w > 0 && h > 0) {
      renderer.setSize(w, h);
      if (pe_scene.camera) {
        pe_scene.camera->aspect =
            static_cast<double>(w) / static_cast<double>(h);
        pe_scene.camera->updateProjectionMatrix();
      }
      if (hud_initialized) {
        hud.resize(w, h);
      } else {
        hud.init(w, h);
        hud_initialized = true;
      }
    }
  }

  void syncCursorFromEvent(const fs::dom::Event& ev, bool force) {
    if (force || ev.clientX != 0.0 || ev.clientY != 0.0) {
      mouse_x = ev.clientX;
      mouse_y = ev.clientY;
    } else if (ev.offsetX != 0.0 || ev.offsetY != 0.0) {
      mouse_x = ev.offsetX;
      mouse_y = ev.offsetY;
    }
  }

  void closeInventoryModal(bool relock_mouse) {
    if (!hud_state.inventory_open) {
      return;
    }
    hud_state.inventory_open = false;
    hud_state.hovered_grid_slot = -1;
    setSdlRelativeMouseMode(false);
    if (relock_mouse && canvas) {
      canvas.requestPointerLock();
    }
  }

  void openInventoryModal() {
    if (hud_state.inventory_open) {
      return;
    }
    hud_state.inventory_open = true;
    setSdlRelativeMouseMode(false);
    if (fs::dom::pointerLockElement() == canvas) {
      fs::dom::exitPointerLock();
    }
  }

  void handleInventoryMouseClick(int button, double cx, double cy) {
    if (!hud_state.inventory_open) {
      return;
    }
    const auto layout = shooter::render::computeInventoryModalLayout(hud.width(), hud.height());
    if (layout.tab_backpack.contains(cx, cy)) {
      hud_state.inventory_tab = 0;
      return;
    }
    if (layout.tab_stash.contains(cx, cy)) {
      hud_state.inventory_tab = 1;
      return;
    }
    if (layout.tab_trader.contains(cx, cy)) {
      hud_state.inventory_tab = 2;
      return;
    }
    if (layout.tab_mail.contains(cx, cy)) {
      hud_state.inventory_tab = 3;
      return;
    }
    if (layout.tab_quests.contains(cx, cy)) {
      hud_state.inventory_tab = 4;
      return;
    }
    if (layout.tab_hideout.contains(cx, cy)) {
      hud_state.inventory_tab = 5;
      return;
    }
    if (layout.tab_market.contains(cx, cy)) {
      hud_state.inventory_tab = 6;
      return;
    }
    if (layout.tab_bestiary.contains(cx, cy)) {
      hud_state.inventory_tab = 7;
      return;
    }
    if (layout.close_button.contains(cx, cy)) {
      closeInventoryModal(true);
      return;
    }

    // Bottom utility action bar: SELL TROPHIES / CLEAN / REPAIR / INSURE / SEND MAIL.
    if (layout.btn_sell_trophies.contains(cx, cy)) {
      // Step 16: the bestiary footer liquidates every mob trophy into credits.
      // `sellAllTrophies` credits the supplied ledger and returns the total CR
      // earned, so it is called exactly once and the ledger is banked afterwards.
      mob_sell_ledger = 0u;
      const std::uint32_t earned = mobs_sys.sellAllTrophies(mob_sell_ledger);
      wallet_credits += mob_sell_ledger;
      if (earned > 0u) {
        mob_bounty_credits += earned;
        hud_state.backpack_credits += earned;
        syncStep16Hud();
        hud_state.pushKillFeed("[BESTIARY] SOLD TROPHIES FOR " +
                               std::to_string(earned) + " CR");
        play2dUiChime("hm_kill", 0.90);
      } else {
        hud_state.pushKillFeed("[BESTIARY] NO TROPHIES TO SELL - HUNT A MOB");
        play2dUiChime("hm_body", 0.42);
      }
      mob_sell_ledger = 0u;
      return;
    }
    if (layout.btn_clean_weapon.contains(cx, cy)) {
      if (shooter::weapons::WeaponState* wp = activeLocalWeaponStateMut()) {
        const auto res = gunsmith.fieldCleanWeapon(*wp, wallet_credits);
        syncStep8UiLists();
        hud_state.pushKillFeed(res.ok ? ("[GUNSMITH] " + res.message)
                                      : "[GUNSMITH] FIELD CLEAN FAILED");
        play2dUiChime("hm_body", 0.70);
      }
      return;
    }
    if (layout.btn_repair_weapon.contains(cx, cy)) {
      if (shooter::weapons::WeaponState* wp = activeLocalWeaponStateMut()) {
        const auto res = gunsmith.fullRepairAtBench(
            *wp, hud_state.in_safe_zone, wallet_credits);
        syncStep8UiLists();
        hud_state.pushKillFeed(res.ok ? ("[GUNSMITH] " + res.message)
                                      : "[GUNSMITH] REPAIR REQUIRES SAFE ZONE & CREDITS");
        play2dUiChime("hm_body", 0.70);
      }
      return;
    }
    if (layout.btn_insure_gear.contains(cx, cy)) {
      std::uint32_t cost = 0u;
      const std::uint32_t val = std::max<std::uint32_t>(100u, inventory.backpackValue());
      if (respawn.purchaseGearInsurance(local_player_id, val, wallet_credits, &cost)) {
        syncStep8UiLists();
        hud_state.pushKillFeed("[MAIL] GEAR INSURED (" + std::to_string(cost) + " CR)");
        play2dUiChime("hm_body", 0.75);
      } else {
        hud_state.pushKillFeed("[MAIL] INSURANCE FAILED (NEED CREDITS)");
      }
      return;
    }
    if (layout.btn_send_parcel.contains(cx, cy)) {
      std::vector<shooter::gameplay::LootItem> parcel_items;
      bool took_item = false;
      for (auto& bs : backpack_slots) {
        if (bs.occupied) {
          parcel_items.push_back(bs.item);
          bs = BackpackSlot{};
          took_item = true;
          break;
        }
      }
      if (!took_item && !inventory.backpack.empty()) {
        parcel_items.push_back(inventory.backpack.back());
        inventory.backpack.pop_back();
      }
      if (parcel_items.empty()) {
        shooter::gameplay::LootItem ration{};
        ration.item_id = 900;
        ration.kind = shooter::gameplay::LootItemKind::Medkit;
        ration.quantity = 1;
        ration.value_credits = 50;
        ration.label = "FIELD RATION";
        parcel_items.push_back(ration);
      }
      std::string err;
      const std::uint32_t pid = mail_box.sendParcel(
          player_callsign, player_callsign, "FIELD PARCEL",
          std::move(parcel_items), 0u, 0u, wallet_credits, sim_time_s, 3600.0,
          &err);
      syncStep8UiLists();
      if (pid != 0u) {
        hud_state.pushKillFeed("[MAIL] SENT PARCEL #" + std::to_string(pid));
        play2dUiChime("hm_body", 0.70);
      } else {
        hud_state.pushKillFeed(err.empty() ? "[MAIL] SEND FAILED" : ("[MAIL] " + err));
      }
      return;
    }

    for (int idx = 0; idx < 20; ++idx) {
      if (!layout.grid_cells[idx].contains(cx, cy)) {
        continue;
      }
      // Step 13: HIDEOUT module upgrades and CRAFT/MKT recipes + market buys.
      if ((hud_state.inventory_tab == 5 || hud_state.inventory_tab == 6) &&
          button == 0) {
        applyStep13EconomyClick(hud_state.inventory_tab, idx);
        return;
      }
      if (hud_state.inventory_tab == 2) {
        if (button == 0) {
          const auto& offers = trader.catalog();
          if (static_cast<std::size_t>(idx) < offers.size()) {
            const auto& offer = offers[static_cast<std::size_t>(idx)];
            const double price_scale = faction_rep.traderPriceScale(
                shooter::gameplay::TradeFaction::FreeTraders);
            const std::uint32_t discounted_price = static_cast<std::uint32_t>(
                std::max<long long>(
                    1LL,
                    static_cast<long long>(std::lround(
                        static_cast<double>(offer.buy_price_credits) * price_scale))));
            const std::uint32_t discount_subsidy =
                offer.buy_price_credits > discounted_price
                    ? (offer.buy_price_credits - discounted_price)
                    : 0u;
            const std::uint32_t wallet_before = wallet_credits;
            wallet_credits += discount_subsidy;
            std::string msg;
            if (trader.buyOffer(offer.offer_id, inventory, wallet_credits, &msg)) {
              syncBackpackSlotsFromInventory();
              hud_state.pushKillFeed(
                  "[TRADER] BOUGHT " + offer.item.label + " (-" +
                  std::to_string(wallet_before - wallet_credits) + " CR)");
              play2dUiChime("hm_body", 0.70);
            } else {
              wallet_credits = wallet_before;
              hud_state.pushKillFeed(msg.empty() ? "[TRADER] NEED MORE CREDITS"
                                                 : ("[TRADER] " + msg));
            }
          }
        }
        return;
      }
      if (hud_state.inventory_tab == 3) {
        if (button == 0) {
          const auto inbox = mail_box.inboxFor(player_callsign);
          if (static_cast<std::size_t>(idx) < inbox.size()) {
            std::string err;
            const auto parcel = inbox[static_cast<std::size_t>(idx)];
            if (mail_box.claimParcel(parcel.parcel_id, player_callsign, inventory,
                                     wallet_credits, &err)) {
              syncBackpackSlotsFromInventory();
              syncStep8UiLists();
              hud_state.pushKillFeed("[MAIL] CLAIMED " + parcel.subject);
              play2dUiChime("hm_body", 0.70);
            } else {
              hud_state.pushKillFeed(err.empty() ? "[MAIL] CANNOT CLAIM PARCEL"
                                                 : ("[MAIL] " + err));
            }
          }
        }
        return;
      }
      if (hud_state.inventory_tab == 4) {
        if (button == 0) {
          const auto& contracts = quest_journal.contracts();
          if (static_cast<std::size_t>(idx) < contracts.size()) {
            const shooter::gameplay::QuestContract& contract =
                contracts[static_cast<std::size_t>(idx)];
            if (contract.status == shooter::gameplay::QuestStatus::Available ||
                contract.status == shooter::gameplay::QuestStatus::Rewarded) {
              if (quest_journal.acceptQuest(contract.quest_id)) {
                hud_state.pushKillFeed("[QUEST] ACCEPTED: " + contract.title);
                play2dUiChime("hm_body", 0.75);
              }
            } else if (contract.status ==
                       shooter::gameplay::QuestStatus::Completed) {
              std::string msg;
              if (quest_journal.claimCompletedReward(
                      contract.quest_id, player_callsign, mail_box, faction_rep,
                      sim_time_s, &msg)) {
                hud_state.pushKillFeed(
                    msg.empty() ? ("[QUEST] REWARD CLAIMED: " + contract.title)
                                : ("[QUEST] " + msg));
                play2dUiChime("hm_kill", 0.85);
              }
            } else {
              hud_state.pushKillFeed("[QUEST] CONTRACT IN PROGRESS");
            }
            syncStep8UiLists();
          }
        }
        return;
      }
      const bool on_backpack_tab = (hud_state.inventory_tab == 0);
      if (button == 0 && on_backpack_tab) {
        // Resolve which backing backpack slot corresponds to visible index `idx`.
        if (static_cast<std::size_t>(idx) >= visible_backpack_slots.size()) {
          return;
        }
        const int slot_idx = visible_backpack_slots[static_cast<std::size_t>(idx)];
        if (slot_idx < 0 || slot_idx >= static_cast<int>(backpack_slots.size())) {
          return;
        }
        BackpackSlot& bs = backpack_slots[static_cast<std::size_t>(slot_idx)];
        if (!bs.occupied) {
          return;
        }
        switch (bs.item.kind) {
          case shooter::gameplay::LootItemKind::Medkit: {
            if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
              if (inventory.startUseMedkit(*ch)) {
                hud_state.pushKillFeed("MEDKIT: APPLYING");
              } else {
                hud_state.pushKillFeed("MEDKIT: HEALTH ALREADY FULL");
              }
            }
            break;
          }
          case shooter::gameplay::LootItemKind::ArmorPlate: {
            if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
              if (inventory.startInsertArmorPlate(*ch)) {
                hud_state.pushKillFeed("PLATE: INSERTING");
              } else {
                hud_state.pushKillFeed("PLATE: ARMOR ALREADY FULL");
              }
            }
            break;
          }
          case shooter::gameplay::LootItemKind::Attachment: {
            const auto ak =
                static_cast<shooter::gameplay::AttachmentKind>(bs.item.subtype);
            if (ak != shooter::gameplay::AttachmentKind::None) {
              auto& atts = inventory.primary_attachments;
              const auto it = std::find(atts.begin(), atts.end(), ak);
              if (it != atts.end()) {
                atts.erase(it);
                bs.equipped = false;
              } else {
                atts.push_back(ak);
                bs.equipped = true;
              }
              rebuildPrimarySpecFromInventory();
              for (auto& slot_entry : backpack_slots) {
                if (slot_entry.occupied &&
                    slot_entry.item.kind == shooter::gameplay::LootItemKind::Attachment) {
                  const auto src_ak = static_cast<shooter::gameplay::AttachmentKind>(
                      slot_entry.item.subtype);
                  slot_entry.equipped =
                      std::find(atts.begin(), atts.end(), src_ak) != atts.end();
                }
              }
              hud_state.pushKillFeed("ATT: " +
                                     formatAttachmentSummary(inventory.primary_attachments));
            }
            break;
          }
          case shooter::gameplay::LootItemKind::ValuableIntel: {
            if (hud_state.in_safe_zone) {
              shooter::gameplay::LootItem banked = bs.item;
              const std::uint32_t credits =
                  banked.value_credits * std::max<std::uint32_t>(1u, banked.quantity);
              if (auto* locker = warehouses.findMut("safe_camp")) {
                if (locker->items.size() < locker->capacity_slots) {
                  locker->items.push_back(banked);
                }
              }
              shooter::gameplay::PlayerInventory temp_inv{};
              temp_inv.backpack.push_back(banked);
              stash_store.commitExtraction(kLocalAccountId, temp_inv);
              inventory.extracted_credits += credits;
              bs = BackpackSlot{};
              hud_state.pushKillFeed("STASH: BANKED " + banked.label + " (+" +
                                     std::to_string(credits) + " CR)");
            } else {
              hud_state.pushKillFeed("STASH: ENTER SAFE ZONE TO BANK ITEMS");
            }
            break;
          }
          case shooter::gameplay::LootItemKind::AmmoBox:
          default: {
            if (hud_state.in_safe_zone) {
              const std::uint32_t credits =
                  bs.item.value_credits * std::max<std::uint32_t>(1u, bs.item.quantity);
              if (auto* locker = warehouses.findMut("safe_camp")) {
                if (locker->items.size() < locker->capacity_slots) {
                  locker->items.push_back(bs.item);
                }
              }
              shooter::gameplay::PlayerInventory temp_inv{};
              temp_inv.backpack.push_back(bs.item);
              stash_store.commitExtraction(kLocalAccountId, temp_inv);
              inventory.extracted_credits += credits;
              const std::string banked_label = bs.item.label;
              bs = BackpackSlot{};
              hud_state.pushKillFeed("STASH: BANKED " + banked_label + " (+" +
                                     std::to_string(credits) + " CR)");
            } else {
              hud_state.pushKillFeed("STASH: ENTER SAFE ZONE TO BANK ITEMS");
            }
            break;
          }
        }
      } else if (button == 0 && hud_state.inventory_tab == 1) {
        // STASH tab: LMB withdraws item from persistent stash into extra backpack slot.
        auto* prof = stash_store.getOrCreate(kLocalAccountId).stash_items.empty()
                         ? nullptr
                         : &stash_store.getOrCreate(kLocalAccountId);
        const auto* prof_const = stash_store.find(kLocalAccountId);
        if (prof_const != nullptr &&
            static_cast<std::size_t>(idx) < prof_const->stash_items.size()) {
          const shooter::gameplay::LootItem item =
              prof_const->stash_items[static_cast<std::size_t>(idx)];
          bool placed = false;
          for (auto& bs : backpack_slots) {
            if (!bs.occupied) {
              bs.occupied = true;
              bs.item = item;
              placed = true;
              break;
            }
          }
          if (placed && prof != nullptr) {
            prof->stash_items.erase(prof->stash_items.begin() + idx);
            (void)inventory.pickupItem(item);
            hud_state.pushKillFeed("[STASH] WITHDREW " + item.label);
          } else {
            hud_state.pushKillFeed("[STASH] BACKPACK FULL");
          }
        }
      } else if (button == 2 && on_backpack_tab) {
        // Right-click backpack cell: drop item back into the 3D world.
        if (static_cast<std::size_t>(idx) >= visible_backpack_slots.size()) {
          return;
        }
        const int slot_idx = visible_backpack_slots[static_cast<std::size_t>(idx)];
        if (slot_idx < 0 || slot_idx >= static_cast<int>(backpack_slots.size())) {
          return;
        }
        BackpackSlot& bs = backpack_slots[static_cast<std::size_t>(slot_idx)];
        if (!bs.occupied) {
          return;
        }
        const shooter::Vec3 drop_pos =
            getLocalPlayerPos() + shooter::Vec3{1.0, 0.05, -1.3};
        const std::string dropped_label = bs.item.label;
        if (bs.equipped &&
            bs.item.kind == shooter::gameplay::LootItemKind::Attachment) {
          const auto ak =
              static_cast<shooter::gameplay::AttachmentKind>(bs.item.subtype);
          auto& atts = inventory.primary_attachments;
          atts.erase(std::remove(atts.begin(), atts.end(), ak), atts.end());
          rebuildPrimarySpecFromInventory();
        }
        (void)loot_registry.spawnDrop(drop_pos, bs.item);
        bs = BackpackSlot{};
        hud_state.pushKillFeed("DROPPED TO WORLD: " + dropped_label +
                               " (PRESS [E] TO PICK UP)");
      }
      return;
    }
  }

  void attachInputHandlers() {
    auto on_keydown = [this](fs::dom::Event& ev) {
      const std::string code = toDomKeyCode(ev.code, ev.key);
      if (hud_state.inventory_open) {
        if (code == "Escape") {
          closeInventoryModal(false);
          ev.preventDefault();
          return;
        }
        if (code == "Tab" || code == "KeyI") {
          action_map.feedKey(code, true);
          ev.preventDefault();
          return;
        }
        if (code == "Space") {
          ev.preventDefault();
        }
        return;
      }
      action_map.feedKey(code, true);
      if (code == "KeyQ" || code == "ArrowLeft") {
        dev_orbit_key_left = true;
      } else if (code == "KeyE" || code == "ArrowRight") {
        dev_orbit_key_right = true;
      }
      if (!ev.repeat) {
        // Step 13: the 3D replay viewer owns every transport key while open, so
        // it takes keyboard priority before any gameplay or dev hotkey.
        if (hud_state.replay_active) {
          if (code == "F10" || code == "Escape") {
            toggleReplayAction();
            ev.preventDefault();
            return;
          }
          if (code == "Space") {
            replay_playback.togglePlaying();
            hud_state.replay_playing = replay_playback.playing();
            play2dUiChime("radio_ptt_open", 0.32);
            ev.preventDefault();
            return;
          }
          if (code == "BracketLeft" || code == "ArrowLeft") {
            scrubReplay(-3.0);
            ev.preventDefault();
            return;
          }
          if (code == "BracketRight" || code == "ArrowRight") {
            scrubReplay(3.0);
            ev.preventDefault();
            return;
          }
          if (code == "KeyV") {
            cycleReplayCamera();
            ev.preventDefault();
            return;
          }
          if (code == "KeyB") {
            cycleReplaySpeed();
            ev.preventDefault();
            return;
          }
        }
        // Step 13/15: the commo-rose wheel captures 1-6 as squad orders, with the
        // sixth wedge being `BREACH & FLASH`.
        if (hud_state.commo_rose_open &&
            code.size() == 6 && code.rfind("Digit", 0) == 0) {
          const int slot = code[5] - '0';
          if (slot >= 1 && slot <= 6) {
            issueSquadOrderAction(slot);
            ev.preventDefault();
            return;
          }
        }
        // Step 15: while the lobby / scoreboard overlay owns the pointer, `F12`
        // and `Escape` both close it and every gameplay hotkey stays suspended.
        if (hud_state.lobby_scoreboard_open) {
          if (code == "F12" || code == "Escape") {
            online_ux.toggleOverlay();
            hud_state.lobby_scoreboard_open = online_ux.lobby().overlay_open;
            play2dUiChime("radio_ptt_close", 0.42);
            ev.preventDefault();
            return;
          }
          // `[1-5]` on the lobby strip fires the matching quick radio ping.
          if (code.size() == 6 && code.rfind("Digit", 0) == 0) {
            const int slot = code[5] - '0';
            if (slot >= 1 && slot <= 5) {
              fireQuickRadioPing(slot - 1);
              ev.preventDefault();
              return;
            }
          }
        }
        // Step 15: `T` while ADS rolls out the 45-degree canted backup red-dot;
        // a plain `T` outside ADS keeps its original A-Life behaviour below.
        if (code == "KeyT" && action_map.isDown("ads") && !flyingDroneCamera()) {
          const bool canted = optics_ctrl.toggleCantedSight();
          hud_state.canted_sight_active = canted;
          hud_state.pushKillFeed(canted ? "[OPTICS] 45 DEG CANTED RDS: OUT"
                                        : "[OPTICS] 45 DEG CANTED RDS: STOWED");
          play2dUiChime("hm_body", 0.62);
          ev.preventDefault();
          return;
        }
        // Step 15: `U` toggles the Optiwand / snake cam probe.
        if (code == "KeyU") {
          toggleOptiwandAction();
          ev.preventDefault();
          return;
        }
        // Step 15: `F12` opens / closes the squad lobby and live scoreboard.
        if (code == "F12") {
          online_ux.toggleOverlay();
          hud_state.lobby_scoreboard_open = online_ux.lobby().overlay_open;
          hud_state.selected_online_mode =
              static_cast<int>(online_ux.lobby().selected_mode);
          hud_state.lobby_room_code = online_ux.lobby().room_code;
          hud_state.pushKillFeed(hud_state.lobby_scoreboard_open
                                     ? "[ONLINE] SQUAD LOBBY OPEN - SELECT MODE"
                                     : "[ONLINE] SQUAD LOBBY CLOSED");
          play2dUiChime("radio_ptt_open", 0.46);
          ev.preventDefault();
          return;
        }
        // Step 15: `Shift + E` kicks a closed door off its hinges and staggers the
        // bots behind it, while a plain `[E]` still interacts / climbs normally.
        if (code == "KeyE" && ev.shiftKey) {
          if (tryDoorBreachAction()) {
            ev.preventDefault();
            return;
          }
        }
        // Step 10 Developer Mode hotkeys (work even while eliminated or downed).
        if (code == "F1" || code == "Backquote") {
          toggleDevPanel();
          ev.preventDefault();
          return;
        }
        if (code == "F5") {
          toggleDevThirdPerson();
          ev.preventDefault();
          return;
        }
        // Step 11 hotkeys: weather, gas mask, 3D gunsmith workbench, map editor.
        if (code == "F6") {
          cycleWeatherPreset();
          ev.preventDefault();
          return;
        }
        if (code == "F7") {
          toggleGasMask();
          ev.preventDefault();
          return;
        }
        if (code == "F2") {
          toggleGunsmithInspect();
          ev.preventDefault();
          return;
        }
        if (code == "F3") {
          toggleMapEditor();
          ev.preventDefault();
          return;
        }
        // Step 12 hotkeys: post-FX preset cycle and dynamic raid events.
        if (code == "F4") {
          cyclePostFxPreset();
          ev.preventDefault();
          return;
        }
        if (code == "F8") {
          triggerNextRaidEvent();
          ev.preventDefault();
          return;
        }
        // Step 13 hotkeys: replay viewer, thermal, raid contract / killhouse.
        if (code == "F10") {
          toggleReplayAction();
          ev.preventDefault();
          return;
        }
        if (code == "F9") {
          toggleThermalAction();
          ev.preventDefault();
          return;
        }
        if (code == "F11") {
          if (ev.shiftKey) {
            startKillhouseTrialAction();
          } else {
            startRaidContractAction();
          }
          ev.preventDefault();
          return;
        }
        // Step 17: F1..F12 are all taken, so `Home` cycles the four seasons on the
        // open-world biome map (spring -> summer -> autumn -> winter -> spring).
        if (code == "Home") {
          if (is_biome_world_map) {
            cycleBiomeSeason();
          } else {
            hud_state.pushKillFeed("[SEASON] LAUNCH --map world TO CYCLE SEASONS");
          }
          ev.preventDefault();
          return;
        }
        // Step 19: End enters/descends Dungeon, Insert toggles Tactical Build Mode.
        if (code == "End") {
          if (!is_dungeon_map) {
            setupDungeonMap(1u);
            server.setWorldBvh(&bvh);
            if (const auto* fl = dungeon_sys.currentFloor()) {
              spawn_safe_pos = fl->spawn_pos;
              if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
                ch->position = fl->spawn_pos;
                ch->velocity = {};
              }
            }
          } else {
            const std::uint32_t next_f =
                (dungeon_sys.currentFloorNumber() %
                 static_cast<std::uint32_t>(std::max<std::size_t>(
                     1u, dungeon_sys.definition().floors.size()))) + 1u;
            (void)dungeon_sys.transitionToFloor(next_f);
            (void)shooter::render::buildDungeonFloorArena(dungeon_sys, bvh, &pe_scene);
            server.setWorldBvh(&bvh);
          }
          ev.preventDefault();
          return;
        }
        if (code == "Insert" && is_dungeon_map) {
          dungeon_sys.setBuildMode(!dungeon_sys.buildModeActive());
          ev.preventDefault();
          return;
        }
        if (is_dungeon_map && dungeon_sys.buildModeActive()) {
          if (code == "PageUp") {
            dungeon_sys.cycleBuildable(1);
            ev.preventDefault();
            return;
          }
          if (code == "PageDown") {
            dungeon_sys.cycleBuildable(-1);
            ev.preventDefault();
            return;
          }
          if (code == "Enter" || code == "NumpadEnter") {
            (void)dungeon_sys.updateGhostPreview(
                getLocalPlayerPos(), static_cast<double>(yaw_rad), 4.4);
            if (dungeon_sys.tryPlaceSelected() != 0u) {
              dungeon_bvh_dirty = true;
            }
            ev.preventDefault();
            return;
          }
        }
        // Step 12: `[Ctrl]` + `[Shift]` while moving forward triggers the
        // tactical sprint-slide; a plain `[Ctrl]` double-tap toggles prone.
        if (code == "ControlLeft") {
          const bool forward_held = action_map.axis("move_y") > 0.5;
          if (action_map.isDown("sprint") && forward_held) {
            tryTacticalSprintSlide();
            ev.preventDefault();
            return;
          }
          if (control_double_tap_s > 0.0 && control_double_tap_s < 0.34) {
            control_double_tap_s = 0.0;
            toggleProneStance();
            ev.preventDefault();
            return;
          }
          control_double_tap_s = 0.34;
        }
        if (code == "Escape" && hud_state.commo_rose_open) {
          // Step 13: Escape backs out of the commo-rose without issuing an order.
          toggleCommoRoseAction();
          ev.preventDefault();
          return;
        }
        if (code == "Escape" && dev_state.panel_open) {
          setDevPanelOpen(false);
          ev.preventDefault();
          return;
        }
        if (hud_state.player_dead) {
          if (code == "Space" || code == "KeyR") {
            triggerPlayerRespawn(safe_camp_beacon_id);
            ev.preventDefault();
            return;
          }
          if (code == "Digit1") {
            pending_respawn_slot = 1;
            triggerPlayerRespawn(safe_camp_beacon_id);
            ev.preventDefault();
            return;
          }
          if (code == "Digit2") {
            pending_respawn_slot = 2;
            triggerPlayerRespawn(clinic_beacon_id);
            ev.preventDefault();
            return;
          }
          if (code == "Digit3") {
            pending_respawn_slot = 3;
            triggerPlayerRespawn(rally_beacon_id);
            ev.preventDefault();
            return;
          }
        } else if (hud_state.player_downed) {
          if (code == "Backspace") {
            if (hud_state.player_downed) {
              (void)respawn.findPlayerState(local_player_id);
              if (auto* ch = findLocalCharacterMut()) {
                ch->alive = false;
                ch->health = 0.0f;
              }
              respawn.confirmDeath(local_player_id, &inventory, &mail_box,
                                   sim_time_s, 1.0);
              syncStep8UiLists();
              hud_state.player_downed = false;
              hud_state.player_dead = true;
            }
          } else if (code == "KeyH") {
            downed_medic_called = true;
            hud_state.pushKillFeed("[MEDIC] CALLING MEDIC...");
          }
          ev.preventDefault();
          return;
        }
        if (code == "KeyP") {
          const std::uint16_t next_rtt =
              (emulated_rtt_ms == 0) ? 50 : (emulated_rtt_ms == 50 ? 150 : 0);
          configureNetworkLatency(next_rtt);
        } else if (code == "KeyH") {
          // Step 18: while spider venom is live, `[H]` spends the medkit on the
          // antidote shot and clears the venom load (12 s resistance). Otherwise it
          // keeps its original navmesh / hitbox debug toggle.
          if (!cureWildlifeVenomAction()) {
            show_hitboxes = !show_hitboxes;
            hud_state.pushKillFeed(show_hitboxes ? "[DEBUG] NAVMESH & HITBOXES: ON"
                                                 : "[DEBUG] NAVMESH & HITBOXES: OFF");
          }
        } else if (code == "KeyJ") {
          toggleLaser();
        } else if (code == "KeyT") {
          // Step 15: `T` outside ADS keeps the original A-Life squad trigger; the
          // ADS canted-sight gesture was already handled above.
          if (alife_initialized) {
            alife_enabled = true;
            const std::uint32_t target_node =
                alife.nodes().empty() ? 1u : alife.nodes()[0].id;
            alife.spawnSquad(shooter::ai::FactionId::Raider,
                             target_node,
                             3,
                             shooter::ai::SquadGoal::AssaultNode);
            hud_state.pushKillFeed("A-LIFE: Raider assault squad triggered");
          }
        } else if (code == "KeyL") {
          if (alife_initialized) {
            alife_enabled = !alife_enabled;
            hud_state.pushKillFeed(alife_enabled ? "A-LIFE: SIMULATION ON"
                                                 : "A-LIFE: SIMULATION PAUSED");
          }
        } else if (code == "KeyO") {
          applyTimePreset(nextTimePreset(current_time_preset));
        } else if (code == "KeyK") {
          toggleFlashlight();
        } else if (code == "KeyN") {
          // Step 13: Shift+N sits right on the NVG key and toggles FLIR thermal too,
          // matching the binoculars hint and the WebAssembly build exactly.
          if (ev.shiftKey) {
            toggleThermalAction();
            ev.preventDefault();
            return;
          }
          toggleNvg();
        } else if (code == "KeyY") {
          cycleAmmoType();
          // Step 15: the ammo carousel now spans all five loads, so the reticle
          // re-calibrates immediately against the new drag/velocity profile.
          hud_state.subsonic_ammo = (ammo_type == shooter::gameplay::AmmoType::Subsonic);
        } else if (code == "PageDown" || code == "BracketLeft") {
          if (hud_state.binoculars_active) {
            cycleBinocularZoom(-1);
          } else if (action_map.isDown("ads") && !flyingDroneCamera()) {
            // Step 15: PageDown walks the LPVO down one magnification step in ADS.
            optics_ctrl.adjustZoom(-1);
            hud_state.lpvo_zoom = optics_ctrl.state().target_zoom;
            play2dUiChime("hm_body", 0.34);
          } else {
            cycleZeroing(-1);
          }
        } else if (code == "PageUp" || code == "BracketRight") {
          if (hud_state.binoculars_active) {
            cycleBinocularZoom(1);
          } else if (action_map.isDown("ads") && !flyingDroneCamera()) {
            // Step 15: PageUp walks the LPVO up one magnification step in ADS.
            optics_ctrl.adjustZoom(1);
            hud_state.lpvo_zoom = optics_ctrl.state().target_zoom;
            play2dUiChime("hm_body", 0.34);
          } else {
            cycleZeroing(1);
          }
        } else if (code == "KeyV") {
          const shooter::Vec3 pos = getLocalPlayerPos();
          rally_beacon_id = respawn.deploySquadRallyBeacon(
              local_player_id, 0, pos, 10.0);
          syncStep8UiLists();
          hud_state.pushKillFeed("[SQUAD] RALLY BEACON DEPLOYED (KEY 3 TO REDEPLOY)");
          play2dUiChime("hm_body", 0.65);
        } else if (code == "KeyR") {
          pending_key_taps.push_back("reload");
        } else if (code == "KeyG") {
          pending_key_taps.push_back("grenade");
        } else if (code == "KeyB") {
          pending_key_taps.push_back("fire_mode");
        } else if (code == "Digit1") {
          switchToWeapon(4);
        } else if (code == "Digit2") {
          switchToWeapon(1);
        } else if (code == "Digit3") {
          switchToWeapon(2);
        } else if (code == "Digit6") {
          switchToWeapon(5);
        } else if (code == "Digit7") {
          switchToWeapon(6);
        } else if (code == "Digit8") {
          switchToWeapon(7);
        } else if (code == "Digit9") {
          // Step 13: laser rangefinder binoculars.
          toggleBinocularsAction();
        } else if (code == "Digit0") {
          // Step 13: launch or recall the FPV recon drone.
          toggleDroneAction();
        } else if (code == "Minus") {
          // Step 13: arm a laser tripwire mine.
          placeTripwireAction();
        } else if (code == "Equal") {
          // Step 13: plant a remote C4 charge, or detonate an armed one.
          plantOrDetonateC4Action();
        } else if (code == "Backslash" || code == "Slash") {
          // Step 13: commo-rose radial squad order wheel.
          toggleCommoRoseAction();
        } else if (code == "Escape") {
          if (hud_state.inventory_open) {
            closeInventoryModal(false);
          } else if (fs::dom::pointerLockElement() == canvas) {
            fs::dom::exitPointerLock();
          } else {
            escape_requested = true;
          }
        }
      }
      if (code == "Space" || code == "Tab") {
        ev.preventDefault();
      }
    };

    auto on_keyup = [this](fs::dom::Event& ev) {
      const std::string code = toDomKeyCode(ev.code, ev.key);
      if (code == "KeyQ" || code == "ArrowLeft") {
        dev_orbit_key_left = false;
      } else if (code == "KeyE" || code == "ArrowRight") {
        dev_orbit_key_right = false;
      }
      action_map.feedKey(code, false);
    };
    auto on_pointer_down = [this](fs::dom::Event& ev) {
      syncCursorFromEvent(ev, true);
      if (hud_state.inventory_open) {
        handleInventoryMouseClick(ev.button, mouse_x, mouse_y);
        ev.preventDefault();
        return;
      }
      // Step 15: the lobby / scoreboard overlay sits above every other HUD layer,
      // so its mode, quick-ping, and close buttons take the pointer first.
      if (hud_state.lobby_scoreboard_open) {
        if (handleLobbyScoreboardMouseClick(ev.button, mouse_x, mouse_y)) {
          ev.preventDefault();
          return;
        }
      }
      // Step 11: clickable 3D Gunsmith workbench and scenario Map Editor take
      // pointer priority over the gameplay camera and Dev Sandbox panel.
      if (gunsmith_inspect.active) {
        if (handleGunsmithMouseClick(ev.button, mouse_x, mouse_y)) {
          ev.preventDefault();
          return;
        }
      }
      if (map_editor.isEnabled()) {
        if (handleMapEditorMouseClick(ev.button, mouse_x, mouse_y)) {
          ev.preventDefault();
          return;
        }
      }
      // Step 10: clickable Developer Sandbox panel takes pointer priority.
      if (dev_state.panel_open) {
        if (handleDevPanelMouseClick(ev.button, mouse_x, mouse_y)) {
          ev.preventDefault();
          return;
        }
      }
      // Right-mouse drag orbits the free 3P camera around the character.
      if (ev.button == 2 && dev_state.third_person && dev_state.free_orbit_cam) {
        dev_orbit_dragging = true;
        dev_last_drag_x = mouse_x;
        ev.preventDefault();
        return;
      }
      if (fs::dom::pointerLockElement() != canvas) {
        canvas.requestPointerLock();
      }
      // Step 13: while the FPV drone is airborne `LMB` is a designator, not a
      // trigger: it drops a 3D squad ping where the drone boresight lands instead
      // of firing the operator's weapon from the pilot seat.
      if (flyingDroneCamera()) {
        if (ev.button == 0) {
          dropDroneSquadPing();
        }
        ev.preventDefault();
        return;
      }
      action_map.feedMouseButton(ev.button, true);
      ev.preventDefault();
    };

    auto on_pointer_up = [this](fs::dom::Event& ev) {
      if (ev.button == 2) {
        dev_orbit_dragging = false;
      }
      if (gunsmith_dragging) {
        gunsmith_dragging = false;
        action_map.feedMouseButton(ev.button, false);
        return;
      }
      if (hud_state.inventory_open) {
        return;
      }
      action_map.feedMouseButton(ev.button, false);
    };

    auto on_pointer_move = [this](fs::dom::Event& ev) {
      syncCursorFromEvent(ev, false);
      // Step 15: the lobby scoreboard is a pure pointer surface, so look input is
      // suspended while it is open and only the cursor tracks the buttons.
      if (hud_state.lobby_scoreboard_open) {
        ev.preventDefault();
        return;
      }
      if (hud_state.inventory_open) {
        const auto layout =
            shooter::render::computeInventoryModalLayout(hud.width(), hud.height());
        int hovered = -1;
        for (int idx = 0; idx < 20; ++idx) {
          if (layout.grid_cells[idx].contains(mouse_x, mouse_y)) {
            hovered = idx;
            break;
          }
        }
        hud_state.hovered_grid_slot = hovered;
        ev.preventDefault();
        return;
      }
      // Step 11: dragging inside the 3D Gunsmith workbench rotates the inspected
      // weapon through full yaw and clamped pitch without moving the camera.
      if (gunsmith_inspect.active) {
        const shooter::render::GunsmithInspectLayout gs_layout =
            shooter::render::computeGunsmithInspectLayout(hud.width(), hud.height());
        if (gunsmith_dragging || gs_layout.panel.contains(mouse_x, mouse_y)) {
          const double dx = ev.movementX != 0.0
                                ? ev.movementX
                                : (mouse_x - gunsmith_last_drag_x);
          const double dy = ev.movementY != 0.0
                                ? ev.movementY
                                : (mouse_y - gunsmith_last_drag_y);
          gunsmith_last_drag_x = mouse_x;
          gunsmith_last_drag_y = mouse_y;
          if (dx != 0.0 || dy != 0.0) {
            gunsmith_inspect.dragRotate(dx * 0.010, dy * 0.008);
          }
          gunsmith_dragging = true;
          ev.preventDefault();
          return;
        }
      }
      // Right-mouse drag smoothly rotates the free-orbit 3D inspection camera.
      if (dev_orbit_dragging && dev_state.third_person && dev_state.free_orbit_cam) {
        const double dx = ev.movementX != 0.0 ? ev.movementX : (mouse_x - dev_last_drag_x);
        dev_last_drag_x = mouse_x;
        dev_orbit_drag_delta -= dx * 0.0060;
        ev.preventDefault();
        return;
      }
      if (ev.movementX == 0.0 && ev.movementY == 0.0) {
        return;
      }
      action_map.feedMouseDelta(ev.movementX, ev.movementY);
      // Step 13: while the FPV drone flies, the same mouse delta is buffered for
      // the drone yaw / pitch instead of being dropped with the player camera.
      if (flyingDroneCamera()) {
        drone_look_dyaw = -ev.movementX * kMouseSensitivity;
        drone_look_dpitch = -ev.movementY * kMouseSensitivity;
      }
      ev.preventDefault();
    };

    auto on_context_menu = [this](fs::dom::Event& ev) {
      syncCursorFromEvent(ev, true);
      ev.preventDefault();
    };

    auto on_wheel = [this](fs::dom::Event& ev) {
      if (hud_state.replay_active) {
        // Step 13: scrubbing the replay transport with the wheel.
        scrubReplay(ev.deltaY < 0.0 ? 3.0 : -3.0);
        ev.preventDefault();
        return;
      }
      if (hud_state.inventory_open || hud_state.player_dead || hud_state.player_downed) {
        return;
      }
      if (hud_state.binoculars_active) {
        // Step 13: wheel cycles the 2x / 4x / 8x optic while the binos are up.
        cycleBinocularZoom(ev.deltaY < 0.0 ? 1 : -1);
        ev.preventDefault();
        return;
      }
      // Step 15: the wheel owns the LPVO magnification while the operator is in
      // ADS, so `1.0x -> 6.0x` is a single scroll instead of a weapon swap.
      if (action_map.isDown("ads") && !flyingDroneCamera()) {
        if (ev.deltaY != 0.0) {
          optics_ctrl.adjustZoom(ev.deltaY < 0.0 ? 1 : -1);
          hud_state.lpvo_zoom = optics_ctrl.state().target_zoom;
          char zoom_buf[48];
          std::snprintf(zoom_buf, sizeof(zoom_buf), "[OPTICS] LPVO %.1fx",
                        optics_ctrl.state().target_zoom);
          hud_state.pushKillFeed(zoom_buf);
          ev.preventDefault();
          return;
        }
      }
      if (ev.deltaY < 0.0) {
        cycleWeapon(1);
        ev.preventDefault();
      } else if (ev.deltaY > 0.0) {
        cycleWeapon(-1);
        ev.preventDefault();
      }
    };

    // Keyboard events are dispatched to activeElement (canvas) or body and bubble to window.
    fs::dom::window().on("keydown", on_keydown);
    fs::dom::window().on("keyup", on_keyup);
    fs::dom::window().on("pointerup", on_pointer_up);
    fs::dom::window().on("blur", [this](fs::dom::Event&) {
      action_map.clearHeldState();
    });
    canvas.on("pointerdown", on_pointer_down);
    canvas.on("pointermove", on_pointer_move);
    canvas.on("contextmenu", on_context_menu);
    canvas.on("wheel", on_wheel);
    fs::dom::window().on("resize", [this](fs::dom::Event&) { resizeRenderer(); });
  }

  shooter::InputCmd buildInputCommand() {
    shooter::InputCmd cmd{};
    cmd.tick = sim_tick;
    // Step 15: the lobby overlay, the Optiwand probe, and any rig ride all freeze
    // ground locomotion so the operator never slides off a ladder mid-inspection.
    const bool locomotion_frozen = hud_state.inventory_open || hud_state.player_downed ||
                                   hud_state.lobby_scoreboard_open ||
                                   hud_state.optiwand_active ||
                                   hud_state.vertical_mode != 0;
    cmd.move_forward = locomotion_frozen
                           ? 0.0f
                           : static_cast<float>(action_map.axis("move_y"));
    cmd.move_right = locomotion_frozen
                         ? 0.0f
                         : static_cast<float>(action_map.axis("move_x"));
    cmd.yaw_rad = yaw_rad;
    cmd.pitch_rad = static_cast<float>(std::clamp(
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad, -1.45, 1.45));
    cmd.client_rtt_ms = emulated_rtt_ms;

    // Step 18: a heavy hunting haul drags every step, so the wish sticks are scaled
    // by the live bag encumbrance before the solver ever sees them.
    const double carry_scale = std::clamp(wildlife_encumbrance_scale, 0.5, 1.0);
    if (carry_scale < 0.999) {
      cmd.move_forward *= static_cast<float>(carry_scale);
      cmd.move_right *= static_cast<float>(carry_scale);
    }

    if (hud_state.inventory_open || hud_state.player_dead || hud_state.player_downed ||
        hud_state.lobby_scoreboard_open) {
      cmd.buttons = shooter::InputButton::kNone;
      return cmd;
    }

    std::uint16_t buttons = shooter::InputButton::kNone;
    if (flyingDroneCamera() || hud_state.optiwand_active) {
      // A drone pilot and the snake-cam probe neither fire nor aim, so the sticks
      // never double as a trigger and the operator weapon stays silent.
      pending_key_taps.clear();
      cmd.buttons = shooter::InputButton::kNone;
      return cmd;
    }
    if (action_map.isDown("fire")) {
      buttons |= shooter::InputButton::kFire;
    }
    if (action_map.isDown("ads")) {
      buttons |= shooter::InputButton::kAds;
    }
    if (action_map.isDown("jump") && !dev_jump_suppressed) {
      buttons |= shooter::InputButton::kJump;
    }
    if (action_map.isDown("sprint")) {
      buttons |= shooter::InputButton::kSprint;
    }
    if (action_map.isDown("crouch")) {
      buttons |= shooter::InputButton::kCrouch;
    }
    if (action_map.wasPressed("reload")) {
      buttons |= shooter::InputButton::kReload;
    }
    if (action_map.wasPressed("grenade")) {
      buttons |= shooter::InputButton::kThrowGrenade;
    }
    if (action_map.wasPressed("fire_mode")) {
      buttons |= shooter::InputButton::kToggleFireMode;
    }
    if (action_map.wasPressed("slot_1")) {
      buttons |= shooter::InputButton::kSwitchPrimary;
    }
    for (const std::string& tap_action : pending_key_taps) {
      if (tap_action == "reload") {
        buttons |= shooter::InputButton::kReload;
      } else if (tap_action == "grenade") {
        buttons |= shooter::InputButton::kThrowGrenade;
      } else if (tap_action == "fire_mode") {
        buttons |= shooter::InputButton::kToggleFireMode;
      }
    }
    pending_key_taps.clear();
    cmd.buttons = buttons;
    return cmd;
  }

  void initALife(const shooter::ArenaGeometrySpec& spec) {
    alife.clear();
    const shooter::Vec3 base = spec.player_spawn_pos;
    const std::uint32_t n_south = alife.addNode(
        "arena_south", {0.0, 0.0, 12.0}, 10.0, shooter::ai::FactionId::Neutral);
    const std::uint32_t n_west = alife.addNode(
        "arena_west_cover", {-10.0, 0.0, -6.0}, 10.0, shooter::ai::FactionId::Duty);
    const std::uint32_t n_east = alife.addNode(
        "arena_east_cover", {10.0, 0.0, -6.0}, 10.0, shooter::ai::FactionId::Stalker);
    const std::uint32_t n_north = alife.addNode(
        "arena_north_lane", {base.x, base.y, base.z - 18.0}, 10.0,
        shooter::ai::FactionId::Neutral);
    const std::uint32_t n_outer_n = alife.addNode(
        "outer_north_ridge", {0.0, 0.0, -135.0}, 16.0, shooter::ai::FactionId::Raider);
    const std::uint32_t n_outer_e = alife.addNode(
        "outer_east_outpost", {135.0, 0.0, 8.0}, 16.0, shooter::ai::FactionId::Duty);

    alife.connectBidirectional(n_south, n_west);
    alife.connectBidirectional(n_south, n_east);
    alife.connectBidirectional(n_west, n_north);
    alife.connectBidirectional(n_east, n_north);
    alife.connectBidirectional(n_west, n_east);
    alife.connectBidirectional(n_north, n_outer_n);
    alife.connectBidirectional(n_south, n_outer_e);

    // Online tactical squads near arena cover (within online switch radius of player spawn).
    alife.spawnSquad(shooter::ai::FactionId::Stalker,
                     n_east,
                     2,
                     shooter::ai::SquadGoal::HoldNode);
    alife.spawnSquad(shooter::ai::FactionId::Duty,
                     n_west,
                     2,
                     shooter::ai::SquadGoal::AssaultNode);
    // Offline squads roaming distant outer nodes (beyond switch_offline_m).
    alife.spawnSquad(shooter::ai::FactionId::Raider,
                     n_outer_n,
                     3,
                     shooter::ai::SquadGoal::PatrolRoute);
    alife.spawnSquad(shooter::ai::FactionId::Duty,
                     n_outer_e,
                     3,
                     shooter::ai::SquadGoal::PatrolRoute);

    alife.setOnlineSwitchDistances(48.0, 72.0);
    // Live-playtest guard: online A-Life squads must never pick the operator's own
    // spawn pad as a firing solution, otherwise the very first tick of a match
    // opens up on a player who has not even taken control yet.
    alife.setSafeZoneGuard(base, kALifeSpawnSafeRadiusM);
    (void)spec;
    alife_initialized = true;
    alife_enabled = true;
    last_alife_event_count = 0;
    hud_state.pushKillFeed("A-LIFE: 2 online / 2 offline squads initialized");
  }

  shooter::Vec3 getLocalPlayerPos() const {
    // Step 10: while a vault action animation drives the character, the arc position
    // takes precedence so both the 1P camera and the 3P rig follow it exactly.
    if (dev_vault_override_active) {
      return dev_vault_override_pos;
    }
    if (udp_client && udp_client->isSocketOpen()) {
      return udp_client->predicted().localPredictedState().position;
    }
    if (const auto* slot = server.findPlayer(local_player_id)) {
      return slot->character.position;
    }
    return spawn_safe_pos;
  }

  /**
   * Sweeps one local fired round through the security hardware (cameras and
   * turrets) with sparks, a kill hit-marker and audible feedback on a real hit.
   */
  void forwardLocalShotToSecurity(const shooter::Vec3& muzzle,
                                  const shooter::Vec3& dir) {
    std::string hit_log;
    if (!security_events.applyBulletHit(muzzle, dir, 140.0, 45.0, &hit_log)) {
      return;
    }
    if (!hit_log.empty()) {
      hud_state.pushKillFeed("[SECURITY] " + hit_log);
    }
    hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Kill, 0.26);
    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();
    // Spark burst exactly where the hardware sits along the bullet ray so the
    // destruction reads in 3D and not only in the kill feed.
    shooter::RayQuery query{};
    query.origin = muzzle;
    query.dir = shooter::normalized(dir);
    query.t_min = 0.0;
    query.t_max = 140.0;
    const shooter::RayHit hit = bvh.raycast(query);
    if (hit.hit) {
      pe_scene.vfx.spawnImpact(hit.point, hit.normal,
                               shooter::MaterialSurfaceId::SteelRha);
    }
    pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
    play2dUiChime("hm_armor", 0.84);
  }

  void recordHitFeedback(const shooter::CharacterProxyState& local_state,
                         shooter::EntityId local_id,
                         const shooter::combat::ProjectileImpactEvent& imp,
                         bool target_died,
                         bool headshot) {
    if (!imp.hit_character) {
      return;
    }
    if (imp.owner_id == local_id && imp.hit_entity_id != local_id) {
      auto prev_it = prev_entity_health.find(imp.hit_entity_id);
      const bool hit_armor = (prev_it != prev_entity_health.end() &&
                              prev_it->second.armor > 0.0f);
      shooter::render::HitMarkerKind kind = shooter::render::HitMarkerKind::Body;
      if (target_died) {
        kind = shooter::render::HitMarkerKind::Kill;
        hud_state.triggerHitMarker(kind, 0.34);
        const std::string text =
            headshot ? "YOU [HEADSHOT] -> TARGET" : "YOU -> TARGET";
        hud_state.pushKillFeed(text, headshot);
        play2dUiChime("hm_kill", 0.92);
        addCameraShake(0.16);
      } else if (headshot) {
        kind = shooter::render::HitMarkerKind::Headshot;
        hud_state.triggerHitMarker(kind);
        play2dUiChime("hm_headshot", 0.88);
      } else if (hit_armor) {
        kind = shooter::render::HitMarkerKind::Armor;
        hud_state.triggerHitMarker(kind);
        play2dUiChime("hm_armor", 0.82);
      } else {
        kind = shooter::render::HitMarkerKind::Body;
        hud_state.triggerHitMarker(kind);
        play2dUiChime("hm_body", 0.76);
      }
    } else if (imp.hit_entity_id == local_id) {
      shooter::Vec3 src = imp.point;
      if (imp.owner_id != shooter::kInvalidEntityId) {
        if (const auto* attacker = server.findPlayer(imp.owner_id)) {
          src = attacker->character.position;
        }
      }
      const shooter::Vec3 delta = src - local_state.position;
      const double sy = std::sin(static_cast<double>(local_state.yaw_rad));
      const double cy = std::cos(static_cast<double>(local_state.yaw_rad));
      const shooter::Vec3 fwd{-sy, 0.0, -cy};
      const shooter::Vec3 right{cy, 0.0, -sy};
      const double fwd_d = delta.x * fwd.x + delta.z * fwd.z;
      const double right_d = delta.x * right.x + delta.z * right.z;
      const double rel_angle = std::atan2(right_d, fwd_d);
      const double intensity =
          std::clamp(static_cast<double>(imp.damage) / 45.0, 0.35, 1.0);
      hud_state.addDamageDirection(rel_angle, intensity);
      addCameraShake(0.24 * intensity);
    }
  }

  void updatePrevHealthMaps() {
    prev_entity_health.clear();
    if (udp_client && udp_client->isSocketOpen()) {
      const auto& pred = udp_client->predicted();
      prev_entity_health[pred.localPredictedState().entity_id] =
          EntityHealthSnapshot{pred.localPredictedState().health,
                               pred.localPredictedState().armor,
                               pred.localPredictedState().alive};
      for (const auto& e : pred.remoteEntities()) {
        prev_entity_health[e.entity_id] = EntityHealthSnapshot{e.health, e.armor, e.alive};
      }
    } else {
      for (const auto& slot : server.players()) {
        prev_entity_health[slot.character.entity_id] =
            EntityHealthSnapshot{slot.character.health,
                                 slot.character.armor,
                                 slot.character.alive};
      }
    }
  }

  shooter::CharacterProxyState* findLocalCharacterMut() {
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id == local_player_id) {
        return &slot.character;
      }
    }
    return nullptr;
  }

  std::vector<shooter::CharacterProxyState> collectCharactersForModes() const {
    std::vector<shooter::CharacterProxyState> chars;
    if (udp_client && udp_client->isSocketOpen()) {
      const auto& pred = udp_client->predicted();
      chars.push_back(pred.localPredictedState());
      for (const auto& remote : pred.remoteEntities()) {
        shooter::CharacterProxyState st{};
        st.entity_id = remote.entity_id;
        st.position = remote.position;
        st.velocity = remote.velocity;
        st.yaw_rad = remote.yaw_rad;
        st.pitch_rad = remote.pitch_rad;
        st.stance = remote.stance;
        st.health = remote.health;
        st.armor = remote.armor;
        st.alive = remote.alive;
        st.team_id = remote.team_id;
        chars.push_back(st);
      }
    } else {
      chars.reserve(server.players().size());
      for (const auto& slot : server.players()) {
        chars.push_back(slot.character);
      }
    }
    return chars;
  }

  void triggerPlayerRespawn(std::uint32_t beacon_id = 0) {
    if (!hud_state.player_dead) {
      return;
    }
    pending_respawn_slot = 0;
    if (udp_client && udp_client->isSocketOpen()) {
      if (auto* slot = server.findPlayer(local_player_id)) {
        (void)slot;
      }
      if (auto* ch = findLocalCharacterMut()) {
        ch->alive = true;
        ch->health = 100.0f;
        ch->armor = 50.0f;
        ch->velocity = {};
        ch->grounded = true;
      }
      if (auto* pstate = respawn.findPlayerState(local_player_id)) {
        (void)pstate;
      }
      hud_state.player_dead = false;
      hud_state.spawn_grace_s = 3.0;
      syncStep8UiLists();
      hud_state.pushKillFeed("[SAFE ZONE] RESPAWNED (3S SPAWN GRACE)");
      play2dUiChime("hm_body", 0.65);
      return;
    }

    const std::uint32_t target_beacon =
        (beacon_id != 0u) ? beacon_id : safe_camp_beacon_id;
    std::string msg;
    if (!respawn.respawnAtBeacon(local_player_id, target_beacon, server,
                                 &wallet_credits, 3.0, &msg)) {
      hud_state.pushKillFeed(msg.empty() ? "[RESPAWN] CANNOT DEPLOY YET" : ("[RESPAWN] " + msg));
      return;
    }
    yaw_rad = 0.0f;
    pitch_rad = 0.0f;
    recoil_pitch_rad = 0.0;
    recoil_yaw_rad = 0.0;
    shake_trauma = 0.0;
    if (const auto* respawned = server.findPlayer(local_player_id)) {
      const shooter::Vec3 p = respawned->character.position;
      client.init(local_player_id, p);
      client.applyServerSnapshot(server.buildSnapshotFor(local_player_id), bvh);
    }
    hud_state.player_dead = false;
    hud_state.player_downed = false;
    downed_medic_called = false;
    syncStep8UiLists();
    hud_state.pushKillFeed(msg.empty() ? "[SAFE ZONE] RESPAWNED (3S SPAWN GRACE)"
                                       : ("[SAFE ZONE] " + msg));
    play2dUiChime("hm_body", 0.65);
  }

  /**
   * Performs the clean `[E]` interaction, in strict priority order:
   * landed rooftop airdrop crate -> powered doors / breakers -> Safe Zone NPC ->
   * supply crate -> ground loot drop.
   */
  void performInteractAction(const shooter::Vec3& player_pos) {
    // Step 12: a landed airdrop crate grants credits, a keycard, and a rare launcher.
    std::uint32_t drop_credits = 0u;
    std::uint16_t drop_weapon = 0u;
    const std::string drop_log = security_events.lootAirdropNearest(
        player_pos, &interactive_world, &drop_credits, &drop_weapon);
    if (!drop_log.empty()) {
      wallet_credits += drop_credits;
      if (drop_weapon != 0u) {
        (void)ground_weapons.spawnGroundWeapon(
            drop_weapon, player_pos + shooter::Vec3{0.9, 0.02, -1.1},
            static_cast<double>(yaw_rad));
        if (third_person_rig_ready) {
          third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
        }
      }
      hud_state.raid_event_banner.clear();
      hud_state.pushKillFeed(drop_log);
      pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
      play2dUiChime("hm_kill", 0.88);
      return;
    }

    // Step 11: powered doors and floor breakers take interaction priority so
    // cutting floor power or breaching a locked armory is always reachable.
    std::uint32_t opened_door_id = 0u;
    std::uint32_t toggled_breaker_id = 0u;
    const bool breach = action_map.isDown("sprint");
    const std::string world_log = interactive_world.interactNearest(
        player_pos, 2.8, breach, &opened_door_id, &toggled_breaker_id);
    if (!world_log.empty()) {
      hud_state.pushKillFeed(world_log);
      pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);
      applyFloorBreakerLighting();
      play2dUiChime("hm_body", 0.68);
      return;
    }

    if (const shooter::gameplay::SafeZoneNpc* npc =
            npc_registry.findNearest(player_pos, 3.4)) {
      // First check proximity to a Safe-Zone NPC to open their modal tab directly.
      openInventoryModal();
      hud_state.inventory_tab = std::clamp(npc->modal_tab_index, 0, 4);
      hud_state.pushKillFeed("[SAFE ZONE] " + npc->name + " (" + npc->title + ")");
      play2dUiChime("hm_body", 0.65);
      return;
    }

    std::string crate_lbl;
    std::vector<shooter::gameplay::LootItem> looted;
    if (crate_registry.searchAndLootNearest(player_pos, 2.8, inventory, &looted,
                                             &crate_lbl)) {
      for (const auto& item : looted) {
        if (item.kind == shooter::gameplay::LootItemKind::ValuableIntel ||
            item.kind == shooter::gameplay::LootItemKind::Attachment) {
          for (auto& bs : backpack_slots) {
            if (!bs.occupied) {
              bs.occupied = true;
              bs.item = item;
              break;
            }
          }
        }
      }
      notifyQuestProgress(shooter::gameplay::QuestObjectiveKind::SearchCrates, 1u);
      hud_state.pushKillFeed("LOOT: SEARCHED " + crate_lbl);
      play2dUiChime("hm_body", 0.65);
      return;
    }

    // Step 18: the Village butcher buys the whole hunting haul, and anywhere else
    // a carcass in reach is field dressed. It sits below the door / NPC / crate
    // lanes so a hub conversation is never stolen by a dead deer, but above the
    // generic ground loot so a fresh kill cannot be walked past.
    if (tryWildlifeInteractAction(player_pos)) {
      return;
    }

    shooter::gameplay::LootItem picked{};
    if (loot_registry.tryPickupNearest(player_pos, 3.0, inventory, &picked)) {
      for (auto& bs : backpack_slots) {
        if (!bs.occupied) {
          bs.occupied = true;
          bs.item = picked;
          break;
        }
      }
      hud_state.pushKillFeed("LOOT: " + picked.label);
      return;
    }

    // Step 15: nothing higher-priority took the interact, so a plain `[E]` mounts
    // the nearest steel ladder or tactical zipline (and dismounts an active ride).
    (void)tryVerticalTraversalAction();
  }

  void handleGameplayActions() {
    if (dev_jump_suppressed && !action_anim.state().isActive()) {
      dev_jump_suppressed = false;
    }
    if (action_map.wasPressed("inventory")) {
      if (hud_state.inventory_open) {
        closeInventoryModal(true);
        hud_state.pushKillFeed("INVENTORY: CLOSED");
      } else if (!hud_state.player_dead && !hud_state.player_downed) {
        openInventoryModal();
        hud_state.pushKillFeed("INVENTORY: OPEN");
      }
    }

    // Downed / bleedout actions: call medic or give up.
    if (hud_state.player_downed && !hud_state.player_dead) {
      if (downed_medic_called) {
        hud_state.pushKillFeed("[MEDIC] CALLING MEDIC...");
      }
      pending_respawn_slot = 0;
      return;
    }

    // Multi-beacon respawn selector when eliminated.
    if (hud_state.player_dead) {
      if (pending_respawn_slot > 0) {
        const int slot_idx = pending_respawn_slot - 1;
        pending_respawn_slot = 0;
        const auto beacons = respawn.availableBeaconsForTeam(0);
        std::uint32_t chosen = safe_camp_beacon_id;
        if (slot_idx >= 0 && static_cast<std::size_t>(slot_idx) < beacons.size()) {
          chosen = beacons[static_cast<std::size_t>(slot_idx)].beacon_id;
        } else if (slot_idx == 1) {
          chosen = clinic_beacon_id;
        } else if (slot_idx == 2) {
          chosen = rally_beacon_id;
        }
        triggerPlayerRespawn(chosen);
      }
      return;
    }

    if (hud_state.inventory_open) {
      return;
    }

    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const shooter::Vec3 eye_pos{player_pos.x, player_pos.y + 1.62, player_pos.z};
    const shooter::Vec3 look_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));

    if (action_map.wasPressed("ping")) {
      const shooter::gameplay::SquadPing ping = squad.placePingRaycast(
          local_player_id, 0, shooter::gameplay::PingKind::Enemy, eye_pos,
          look_dir, bvh, 180.0);
      // Step 12: squad radio push-to-talk click bracketing the ping.
      playRadioPtt(false);
      char buf[96];
      std::snprintf(buf, sizeof(buf), "[SQUAD] Ping placed at (%.1f, %.1f)",
                    ping.position.x, ping.position.z);
      hud_state.pushKillFeed(buf);
      if (action_map.isDown("sprint")) {
        // Held sprint turns the ping into a full squad radio transmission.
        sendSquadRadioMessage();
      }
      playRadioPtt(true);
    }

    if (action_map.wasPressed("smoke")) {
      const double sy = std::sin(static_cast<double>(yaw_rad));
      const double cy = std::cos(static_cast<double>(yaw_rad));
      const shooter::Vec3 smoke_pos{player_pos.x - sy * 6.5, player_pos.y + 0.2,
                                    player_pos.z - cy * 6.5};
      (void)tactical.deploySmoke(smoke_pos, 4.5, 14.0);
      hud_state.pushKillFeed("[TACTICAL] Smoke deployed");
    }

    if (action_map.wasPressed("flashbang")) {
      const shooter::Vec3 flash_pos = eye_pos + look_dir * 5.0;
      const shooter::gameplay::FlashbangResult res =
          shooter::gameplay::TacticalUtilitySystem::evaluateFlashbang(
              flash_pos, eye_pos, look_dir, bvh, 16.0);
      tactical.applyFlash(res);
      hud_state.pushKillFeed("[TACTICAL] Flashbang detonated");
    }

    // Q/E drive the free-orbit inspection camera, so they must not loot/open NPCs.
    const bool orbit_keys_reserved = dev_state.third_person && dev_state.free_orbit_cam;
    const bool interact_held = action_map.isDown("interact") && !orbit_keys_reserved;
    if (action_map.wasPressed("interact") && !orbit_keys_reserved) {
      interact_hold_s = 0.0;
      interact_started_near = isNearInteractable();
      // Step 17: an `[E]` tap next to an Arcane portal pad triggers the transfer
      // on the next biome fixed tick.
      biome_interact_latch = biome_interact_latch || is_biome_world_map;
    }
    if (interact_held) {
      interact_hold_s += shooter::kFixedDt;
    }
    // Step 12: a sustained `[E]` away from any interactable leans right, while a
    // quick sub-0.20 s tap still performs the normal interact cleanly on release.
    lean_right_active =
        interact_held && interact_hold_s > 0.16 && !interact_started_near;
    if (action_map.wasReleased("interact") && !orbit_keys_reserved) {
      // Near an interactable the release always interacts; in the open only a
      // short tap does, so a long hold is purely the Lean Right gesture.
      if (!lean_right_active && (interact_hold_s < 0.20 || interact_started_near)) {
        performInteractAction(player_pos);
      }
      interact_hold_s = 0.0;
      interact_started_near = false;
      lean_right_active = false;
    }

    // ---------------------------------------------------------------------
    // Step 12: tactical movement (lean / prone / slide / mount / mag check).
    // ---------------------------------------------------------------------
    // `[Q]` leans left while held; the free-orbit camera keeps priority.
    if (!orbit_keys_reserved) {
      double lean_target = 0.0;
      if (action_map.isDown("lean_left")) {
        lean_target -= 1.0;
      }
      if (lean_right_active) {
        lean_target += 1.0;
      }
      tactical_move.setLeanTarget(lean_target);
    } else {
      tactical_move.setLeanTarget(0.0);
    }

    if (action_map.wasPressed("stance_toggle")) {
      toggleProneStance();
    }
    if (action_map.wasPressed("mount_weapon")) {
      // Step 14: `Alt` + trigger while resting in cover is the blind-fire gesture,
      // so it must never also flip the bipod mount on the same press edge. A short
      // `Alt` tap with the trigger released still toggles the brace cleanly.
      const bool blind_fire_gesture =
          cover_ctrl.state().in_cover && action_map.isDown("fire");
      if (!blind_fire_gesture) {
        toggleWeaponMountAction();
      }
    }
    if (action_map.wasPressed("check_mag")) {
      checkMagAction();
    }

    if (action_map.wasPressed("cycle_attachment")) {
      // Step 10: [F] prioritizes a nearby floor weapon; falls back to attachment cycling.
      const shooter::Vec3 pos_now = getLocalPlayerPos();
      const shooter::gameplay::GroundWeaponItem* near_gw =
          action_anim.state().isActive() ? nullptr
                                         : ground_weapons.findNearest(pos_now, 2.6);
      if (near_gw != nullptr && action_anim.startPickupFloorWeapon(*near_gw)) {
        hud_state.pushKillFeed("[DEV] PICKING UP " + near_gw->label);
      } else {
        cycleAttachmentPreset();
      }
    }

    if (action_map.wasPressed("use_plate")) {
      if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
        if (inventory.startInsertArmorPlate(*ch)) {
          hud_state.pushKillFeed("PLATE: INSERTING");
        }
      }
    }

    if (action_map.wasPressed("use_medkit")) {
      if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
        if (inventory.startUseMedkit(*ch)) {
          hud_state.pushKillFeed("MEDKIT: APPLYING");
        }
      }
    }

    // Step 10: [SPACE] vaults a waist-high fence when one is directly ahead,
    // otherwise the regular jump input passes straight through unimpeded.
    if (action_map.wasPressed("jump") && !action_anim.state().isActive()) {
      const shooter::gameplay::VaultProbeResult probe =
          shooter::gameplay::probeVaultAhead(player_pos, static_cast<double>(yaw_rad), bvh);
      if (probe.can_vault && action_anim.startVault(probe)) {
        dev_jump_suppressed = true;
        char vb[64];
        std::snprintf(vb, sizeof(vb), "[DEV] VAULT FENCE (%.2fM)",
                      probe.obstacle_height_m);
        hud_state.pushKillFeed(vb);
      }
    }

    if (action_map.wasPressed("toggle_mode")) {
      const shooter::gameplay::GameModeKind next =
          (game_modes.mode() == shooter::gameplay::GameModeKind::Domination)
              ? shooter::gameplay::GameModeKind::Extraction
              : shooter::gameplay::GameModeKind::Domination;
      setupGameMode(next);
      hud_state.pushKillFeed(
          next == shooter::gameplay::GameModeKind::Domination
              ? "MODE: DOMINATION"
              : "MODE: EXTRACTION");
    }
  }

  void stepGameplayAndModes(double dt_s) {
    if (shooter::CharacterProxyState* ch = findLocalCharacterMut()) {
      inventory.stepConsumables(*ch, dt_s);
    }

    // Step 10: step the inspected character action animation on the fixed simulation
    // clock. Because `accum_s` already advances by `dev_state.time_scale`, 0.5x and
    // 0.25x produce genuine slow-motion vault/pickup inspection.
    stepDevActionAnimation(shooter::kFixedDt);

    // Step 8: respawn beacons, bleedout/revive ticks, spawn grace, and stealth environment.
    respawn.step(dt_s, server, &inventory, &mail_box, sim_time_s);
    if (respawn.isInSpawnGrace(local_player_id)) {
      if (auto* slot = findLocalCharacterMut()) {
        slot->health = std::max(slot->health, 100.0f);
        slot->armor = std::max(slot->armor, 50.0f);
        slot->alive = true;
      }
    }
    // Step 10: God Mode re-applies after respawn/bleedout ticks so nothing downskills it.
    applyDevGodMode();
    if (recent_shot_timer_s > 0.0) {
      recent_shot_timer_s = std::max(0.0, recent_shot_timer_s - dt_s);
    }

    // Step-6 squad, tactical utility, stamina, and stealth enemy awareness.
    {
      const shooter::CharacterProxyState* local_ch = findLocalCharacterMut();
      if (local_ch != nullptr) {
        const bool is_downed =
            hud_state.player_downed && !hud_state.player_dead;
        if (is_downed) {
          // Friendly squadmate rushes to revive the downed player.
          const shooter::Vec3 to_player = local_ch->position - friendly_member_pos;
          const double dist_to_player = shooter::length(to_player);
          const double rush_speed = downed_medic_called ? 8.0 : 4.2;
          if (dist_to_player > 1.8) {
            friendly_member_pos +=
                to_player * std::min(1.0, (rush_speed * dt_s) / std::max(1e-4, dist_to_player));
          }
          const bool ally_near = shooter::distance(friendly_member_pos, local_ch->position) <= 2.8;
          (void)respawn.stepAllyRevive(local_player_id, local_ch->position,
                                       friendly_member_pos, ally_near, dt_s, server);
        }

        squad.updateMemberFromState(*local_ch, local_ch->position);
        shooter::CharacterProxyState ally_state{};
        ally_state.entity_id = 9001u;
        ally_state.position = friendly_member_pos;
        ally_state.health = 92.0f;
        ally_state.armor = 38.0f;
        ally_state.alive = true;
        squad.updateMemberFromState(ally_state, local_ch->position);

        const double horiz_speed = std::hypot(
            static_cast<double>(local_ch->velocity.x),
            static_cast<double>(local_ch->velocity.z));
        const bool sprinting = action_map.isDown("sprint") && horiz_speed > 2.0;
        if (sprinting) {
          local_stamina = std::max(0.0f, local_stamina - 22.0f * static_cast<float>(dt_s));
        } else {
          local_stamina = std::min(100.0f, local_stamina + 16.0f * static_cast<float>(dt_s));
        }

        shooter::gameplay::StealthEnvironmentParams stealth{};
        stealth.ambient_darkness = std::clamp(
            day_night.darkness() +
                interactive_world.floorPowerDarknessBonus(local_ch->position) +
                weather.visibilityPenalty() +
                // Step 14: hugging a window sill or corner jamb hides the
                // silhouette, so live cover stacks onto the darkness channel.
                std::clamp(cover_ctrl.state().cover_stealth_bonus, 0.0, 0.72),
            0.0, 1.0);
        stealth.target_flashlight_on = flashlight_on;
        stealth.target_crouching =
            action_map.isDown("crouch") || local_ch->stance == shooter::Stance::Crouching;
        stealth.target_suppressed = active_loadout_mods.suppressed;
        stealth.target_firing_recently = (recent_shot_timer_s > 0.0);
        // Step 17: the live biome modulates how easy the operator is to spot and
        // how loud their footsteps read (Summer bushes hide, Winter snow rings out).
        if (is_biome_world_map) {
          const shooter::gameplay::BiomeCombatModifiers& bm =
              biome_world.sampleAt(local_ch->position).mods;
          const double vis_scale = std::clamp(bm.stealth_visibility_scale, 0.35, 1.65);
          const double step_scale = std::clamp(bm.footstep_noise_scale, 0.45, 1.85);
          stealth.base_vision_range_m *= vis_scale;
          stealth.base_hearing_range_m *= step_scale;
        }
        director.setStealthEnvironment(stealth);

        // Update nearby interact prompt (Step 12 airdrop, Step 11 doors/breakers,
        // NPC, supply crate, ground loot).
        const std::string airdrop_prompt =
            security_events.nearestAirdropPrompt(local_ch->position, 3.2);
        const std::string world_prompt =
            interactive_world.nearestInteractPrompt(local_ch->position, 2.8);
        const shooter::gameplay::SafeZoneNpc* near_npc =
            npc_registry.findNearest(local_ch->position, 3.4);
        if (!airdrop_prompt.empty()) {
          hud_state.interact_prompt = airdrop_prompt;
        } else if (!world_prompt.empty()) {
          hud_state.interact_prompt = world_prompt;
        } else if (near_npc != nullptr) {
          hud_state.interact_prompt =
              "[E] TALK TO " + near_npc->name + " (" + near_npc->title + ")";
        } else {
          const std::uint32_t near_crate =
              crate_registry.findNearestUnsearched(local_ch->position, 2.8);
          if (near_crate != 0u) {
            std::string crate_lbl = "SUPPLY CRATE";
            for (const auto& c : crate_registry.crates()) {
              if (c.crate_id == near_crate) {
                crate_lbl = c.label;
                break;
              }
            }
            hud_state.interact_prompt = "[E] SEARCH " + crate_lbl;
          } else {
            bool near_drop = false;
            std::string drop_lbl = "LOOT";
            for (const auto& d : loot_registry.drops()) {
              if (!d.picked_up && shooter::distance(local_ch->position, d.position) <= 3.0) {
                near_drop = true;
                drop_lbl = d.item.label;
                break;
              }
            }
            hud_state.interact_prompt = near_drop ? ("[E] PICKUP " + drop_lbl) : "";
          }
        }

        // Step 10: [F] ground-weapon pickup and [SPACE] fence-vault prompts take priority
        // so developers always see the exact action animation they are about to trigger.
        if (!action_anim.state().isActive() && !hud_state.inventory_open) {
          const shooter::gameplay::GroundWeaponItem* near_gw =
              ground_weapons.findNearest(local_ch->position, 2.6);
          if (near_gw != nullptr) {
            hud_state.interact_prompt = "[F] PICK UP " + near_gw->label;
          } else {
            const shooter::gameplay::VaultProbeResult vault_probe =
                shooter::gameplay::probeVaultAhead(
                    local_ch->position, static_cast<double>(yaw_rad), bvh);
            if (vault_probe.can_vault) {
              hud_state.interact_prompt = "[SPACE] VAULT FENCE";
            }
          }
        }

        // Track upper-deck visit quest objective once player reaches elevated deck.
        if (!upper_deck_visited &&
            local_ch->position.y > spawn_safe_pos.y + 2.5) {
          upper_deck_visited = true;
          notifyQuestProgress(shooter::gameplay::QuestObjectiveKind::VisitUpperDeck, 1u);
        }

        // Step 15: the ladder / zipline mount prompt is the lowest-priority `[E]`
        // hint, so a door, crate, NPC, or loot drop always wins the interact slot
        // and a plain `[E]` only mounts a rig when nothing else is in reach.
        if (hud_state.interact_prompt.empty()) {
          const std::string rig_prompt = vertical_ctrl.state().interact_prompt;
          if (!rig_prompt.empty()) {
            hud_state.interact_prompt = rig_prompt;
          } else if (vertical_ctrl.state().mode !=
                     shooter::gameplay::VerticalMoveMode::None) {
            hud_state.interact_prompt = "[E] DISMOUNT";
          }
        }
      }
      squad.step(dt_s);
      tactical.step(dt_s);
    }

    const std::vector<shooter::CharacterProxyState> chars = collectCharactersForModes();
    if (game_modes.mode() == shooter::gameplay::GameModeKind::Domination) {
      game_modes.stepDomination(chars, dt_s);
    } else {
      std::unordered_map<shooter::EntityId, shooter::gameplay::PlayerInventory> inv_map;
      inv_map[local_player_id] = inventory;
      std::vector<shooter::gameplay::ExtractionReceipt> receipts;
      game_modes.stepExtraction(chars, inv_map, dt_s, receipts);

      auto it = inv_map.find(local_player_id);
      if (it != inv_map.end()) {
        inventory = std::move(it->second);
      }
      for (const auto& r : receipts) {
        if (r.player_id == local_player_id && r.credits_extracted > 0u) {
          notifyQuestProgress(shooter::gameplay::QuestObjectiveKind::ExtractCredits,
                              r.credits_extracted);
          hud_state.pushKillFeed("EXTRACTED: " +
                                 std::to_string(r.credits_extracted) + " CR");
        }
      }
    }
  }

  /** Advances the tactical movement controller on the fixed simulation clock. */
  void stepTacticalMovement() {
    if (control_double_tap_s > 0.0) {
      control_double_tap_s = std::max(0.0, control_double_tap_s - shooter::kFixedDt);
    }
    shooter::CharacterProxyState* ch = findLocalCharacterMut();
    if (ch == nullptr) {
      // Networked UDP mode owns character authority; step a predicted copy so lean,
      // slide, and brace readouts still drive the camera and HUD.
      if (udp_client && udp_client->isSocketOpen()) {
        tactical_proxy = udp_client->predicted().localPredictedState();
        tactical_move.step(shooter::kFixedDt, tactical_proxy, bvh);
        publishTacticalMovementState();
      }
      return;
    }
    tactical_move.step(shooter::kFixedDt, *ch, bvh);
    publishTacticalMovementState();
  }

  /** Mirrors the tactical movement readouts into the HUD state. */
  void publishTacticalMovementState() {
    const shooter::gameplay::TacticalMovementState& st = tactical_move.state();
    hud_state.lean_amount = st.lean_amount;
    hud_state.prone_active = st.prone_active;
    hud_state.slide_active = st.sliding;
    hud_state.weapon_mounted = st.weapon_mounted;
    if (!st.last_mag_label.empty() && st.check_mag_timer_s > 0.0) {
      hud_state.mag_check_text = st.last_mag_label;
    }
    // Fade the tactile check-mag readout over its inspection window.
    hud_state.mag_check_alpha = std::clamp(st.check_mag_timer_s / 1.2, 0.0, 1.0);
    if (st.check_mag_timer_s <= 0.0) {
      hud_state.mag_check_text.clear();
    }
  }

  /** Read-only local character snapshot that also works in networked UDP mode. */
  [[nodiscard]] shooter::CharacterProxyState localProxySnapshot() const {
    if (udp_client && udp_client->isSocketOpen()) {
      return udp_client->predicted().localPredictedState();
    }
    if (const auto* slot = server.findPlayer(local_player_id)) {
      return slot->character;
    }
    shooter::CharacterProxyState fallback{};
    fallback.position = spawn_safe_pos;
    return fallback;
  }


  /**
   * Steps power-linked security cameras and auto turrets, forwards turret fire
   * damage (suppressed by God Mode / Safe Zone), plays `camera_alert` and
   * `turret_fire` spatial audio with tracers, and syncs the 3D hardware.
   */  void stepSecurityAndEvents(double dt_s) {
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;
    const bool safe = hud_state.in_safe_zone || dev_state.god_mode;
    const double stealth_scale = std::clamp(1.0 - tactical.suppressionAlpha() * 0.35,
                                           0.35, 1.0);
    const shooter::gameplay::SecurityEventTickOutput out =
        security_events.step(dt_s, player_pos, player_alive,
                             safe, stealth_scale, bvh,
                             interactive_world,
                             (udp_client && udp_client->isSocketOpen()) ? nullptr
                                                                       : &server);

    // Camera alarm: loud indoor-biased chirp plus a HUD log line.
    if (out.camera_alarm_triggered && audio && audio->initialized()) {
      fs::audio::SpatialSourceParams params{};
      params.position = fs::Vector3(static_cast<float>(out.alarm_pos.x),
                                    static_cast<float>(out.alarm_pos.y + 1.4),
                                    static_cast<float>(out.alarm_pos.z));
      params.gain = 0.68;
      params.refDistance = 6.0;
      params.maxDistance = 90.0;
      params.indoorFactor = zone_profile.indoor_factor;
      params.enableDoppler = false;
      (void)audio->playClip3D("camera_alert", params);
    }

    // Turret burst: tracer + spatial shot, then real damage unless protected.
    if (out.turret_fired) {
      pe_scene.vfx.addTracer(out.turret_muzzle, out.turret_target, 0xff8a3cu);
      if (audio && audio->initialized()) {
        fs::audio::SpatialSourceParams params{};
        params.position = fs::Vector3(static_cast<float>(out.turret_muzzle.x),
                                      static_cast<float>(out.turret_muzzle.y),
                                      static_cast<float>(out.turret_muzzle.z));
        params.gain = 0.72;
        params.refDistance = 7.0;
        params.maxDistance = 140.0;
        params.indoorFactor = zone_profile.indoor_factor;
        params.enableDoppler = false;
        (void)audio->playClip3D("turret_fire", params);
      }
      if (!safe && player_alive && out.player_damage_taken > 0.0) {
        for (auto& slot : server.playersMut()) {
          if (slot.character.entity_id != local_player_id) {
            continue;
          }
          const double new_health =
              std::max(0.0, static_cast<double>(slot.character.health) -
                                out.player_damage_taken);
          slot.character.health = static_cast<float>(new_health);
          if (!(new_health > 0.0)) {
            slot.character.alive = false;
          }
          break;
        }
        addCameraShake(0.12);
        const shooter::Vec3 delta = out.turret_muzzle - player_pos;
        hud_state.addDamageDirection(
            std::atan2(delta.x, -delta.z), 0.55);
      }
    }

    for (const std::string& msg : out.log_messages) {
      hud_state.pushKillFeed(msg);
    }
    if (out.airdrop_landed_now) {
      hud_state.raid_event_banner = "AIRDROP LANDED - LOOT THE CRATE";
      play2dUiChime("hm_kill", 0.82);
    }
    if (out.boss_defeated_now) {
      hud_state.raid_event_banner.clear();
      wallet_credits += security_events.bossEvent().bounty_credits;
      play2dUiChime("hm_kill", 0.95);
    }

    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();
    pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
  }

  void stepFixedTick() {
    action_map.beginTick();

    const bool ads_held = action_map.isDown("ads");
    const auto [d_yaw, d_pitch] = action_map.consumeLookDelta(ads_held);
    // Step 13: an airborne FPV drone owns the look stick, exactly like the
    // WebAssembly build, so the operator's own view stays frozen while flying.
    if (!flyingDroneCamera()) {
      yaw_rad = static_cast<float>(
          std::remainder(static_cast<double>(yaw_rad) + d_yaw, 2.0 * kPi));
      pitch_rad = static_cast<float>(std::clamp(
          static_cast<double>(pitch_rad) + d_pitch, -1.45, 1.45));
    }

    handleGameplayActions();

    const shooter::InputCmd raw_cmd = buildInputCommand();
    if (udp_client && udp_client->isSocketOpen()) {
      (void)udp_client->sendInputTick(raw_cmd, bvh, shooter::kFixedDt, sim_time_s);
      const std::size_t before = pending_combat_events.size();
      udp_client->poll(sim_time_s, bvh, pending_combat_events);
      const shooter::EntityId local_id = udp_client->localEntityId();
      const shooter::CharacterProxyState& local_state =
          udp_client->predicted().localPredictedState();
      const shooter::Vec3 listener_eye{local_state.position.x,
                                       local_state.position.y + 1.62,
                                       local_state.position.z};
      for (std::size_t ei = before; ei < pending_combat_events.size(); ++ei) {
        const auto& ev = pending_combat_events[ei];
        total_impacts += ev.impacts.size();
        total_detonations += ev.detonations.size();
        for (const auto& tracer : ev.tracers) {
          tactical.registerNearMiss(tracer.start, tracer.end, listener_eye, 3.0);
        }
        for (const auto& imp : ev.impacts) {
          if (imp.hit_character) {
            ++total_character_hits;
          }
          if (imp.penetrated) {
            ++total_penetrations;
          }
          if (imp.ricocheted) {
            ++total_ricochets;
          }
          const bool headshot = (imp.hit_zone == shooter::HitZone::Head);
          recordHitFeedback(local_state, local_id, imp, false, headshot);
        }
      }
      stepGameplayAndModes(shooter::kFixedDt);
      stepTacticalMovement();
      // Step 12: remote-authority servers own the world, so the client only steps
      // local camera state while the 3D hardware mirrors the replicated state.
      pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
      updatePrevHealthMaps();
      ++sim_tick;
      sim_time_s += shooter::kFixedDt;
      return;
    }

    const shooter::InputCmd predicted_cmd =
        client.sampleAndPredict(raw_cmd, bvh, shooter::kFixedDt);

    // Client -> Server binary serialization and loopback delivery.
    {
      shooter::net::BitWriter writer;
      shooter::net::encodeInputCmd(predicted_cmd, writer);
      c2s_channel.send(writer.bytes(), sim_time_s);

      std::vector<std::vector<std::uint8_t>> packets;
      c2s_channel.receiveReady(sim_time_s, packets);
      for (const auto& pkt : packets) {
        shooter::net::BitReader reader(pkt);
        shooter::InputCmd decoded{};
        if (shooter::net::decodeInputCmd(reader, decoded)) {
          server.submitInput(local_player_id, decoded);
        }
      }
    }

    if (alife_initialized && alife_enabled) {
      alife.step(shooter::kFixedDt,
                 client.localPredictedState().position,
                 &server,
                 &bvh);
      const auto& events = alife.recentEvents();
      if (events.size() > last_alife_event_count) {
        const std::size_t start =
            events.size() > 3u ? (events.size() - 3u) : 0u;
        for (std::size_t i = std::max(last_alife_event_count, start);
             i < events.size();
             ++i) {
          hud_state.pushKillFeed("A-LIFE: " + events[i].summary);
        }
        last_alife_event_count = events.size();
      }
    }

    // Step 7: snapshot Safe Zone players and step live TacticalCombatBrain bots before server tick.
    director.snapshotPreTickSafePlayers(server);
    director.stepTacticalBots(server, bvh, &tactical, shooter::kFixedDt);

    stepGameplayAndModes(shooter::kFixedDt);
    stepTacticalMovement();

    const auto& local_state = client.localPredictedState();
    server.stepTick();

    // Step 7: enforce Safe Zone invulnerability and process barrels, glass, bot loot drops.
    director.enforcePostTickSafeZoneProtection(server);
    pending_barrel_blasts.clear();
    director.processCombatEffects(server,
                                  bvh,
                                  loot_registry,
                                  match_stats,
                                  local_player_id,
                                  pending_barrel_blasts);
    for (const auto& blast : pending_barrel_blasts) {
      total_detonations += 1;
      pe_scene.vfx.spawnExplosion(blast.position, blast.blast_radius_m);
      play2dUiChime("hm_barrel", 0.95);
      const double dist = shooter::distance(local_state.position, blast.position);
      const double shake_amt =
          std::clamp(1.0 - dist / std::max(1.0, blast.blast_radius_m * 2.5), 0.18, 0.85);
      addCameraShake(shake_amt);
      notifyQuestProgress(shooter::gameplay::QuestObjectiveKind::DetonateBarrels, 1u);
      hud_state.pushKillFeed("BARREL DETONATED");
    }
    if (match_stats.kills > prev_kills_for_quest) {
      const std::uint32_t kills_delta =
          match_stats.kills - prev_kills_for_quest;
      prev_kills_for_quest = match_stats.kills;
      notifyQuestProgress(shooter::gameplay::QuestObjectiveKind::EliminateHostiles,
                          kills_delta);
    }

    // Track local weapon fire for stealth acoustic cues.
    for (const auto& shot : server.lastTickShots()) {
      if (shot.shooter_id == local_player_id) {
        recent_shot_timer_s = 2.5;
        // Step 15: each round dumps thermal energy into the barrel / suppressor, so
        // the heat bar climbs and the F9 FLIR signature blooms with it.
        optics_ctrl.onShotFired(shot.weapon_id, active_loadout_mods.suppressed);
        // Step 16: the same round sweeps every live mob, hovering Kinetic debris,
        // AegisBreacher front shield, and mob lair before the generic world hit.
        applyLocalShotToMobs(shot.muzzle_pos, shot.dir);
        // Step 17: the same operator round sweeps EMP transformers and SporePods.
        applyBiomeBulletDamage(shot.muzzle_pos, shot.dir);
        // Step 18: and the same round sweeps the live wildlife, spooking the
        // nearby herd with that load's own acoustic radius.
        applyLocalShotToWildlife(shot.muzzle_pos, shot.dir);
        // Step 12: EVERY operator round sweeps the security hardware, so a burst
        // never lets a camera or turret escape the hit registration.
        forwardLocalShotToSecurity(shot.muzzle_pos, shot.dir);
        // Step 13: the same bullet ray shatters ceiling lights and detonates
        // armed tripwire mines, and scores the shot in the killhouse trial.
        shooter::gameplay::GadgetTickOutput gadget_hit;
        if (gadgets.applyBulletHit(shot.muzzle_pos, shot.dir, 220.0, 34.0, bvh,
                                    &server, &gadget_hit)) {
          for (const std::string& msg : gadget_hit.log_messages) {
            hud_state.pushKillFeed(msg);
          }
          if (gadget_hit.light_shattered) {
            applyFloorBreakerLighting();
            pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, hideDroneMeshNow());
            play2dUiChime("hm_armor", 0.72);
          }
          for (const shooter::gameplay::GadgetDetonationEvent& det :
               gadget_hit.detonations) {
            pe_scene.vfx.spawnExplosion(det.position, det.radius_m);
            applyExplosionToMobs(det.position, det.radius_m, 120.0);
            applyExplosionToWildlife(det.position, det.radius_m, 120.0);
            addReplayMarker("tripwire", det.summary, 2);
          }
        }
        std::string kh_log;
        if (squad_contracts.recordKillhouseShot(shot.muzzle_pos, shot.dir, 220.0,
                                                &kh_log)) {
          if (!kh_log.empty()) {
            hud_state.pushKillFeed("[KILLHOUSE] " + kh_log);
          }
          play2dUiChime("hm_kill", 0.78);
        }
      }
    }

    for (const auto& imp : server.lastTickImpacts()) {
      ++total_impacts;
      if (imp.hit_character) {
        ++total_character_hits;
      }
      if (imp.penetrated) {
        ++total_penetrations;
      }
      if (imp.ricocheted) {
        ++total_ricochets;
      }
      bool target_died = false;
      if (imp.hit_character && imp.hit_entity_id != local_player_id) {
        const auto* target = server.findPlayer(imp.hit_entity_id);
        target_died = (target == nullptr || !target->character.alive ||
                       target->character.health <= 0.0f);
      }
      const bool headshot = (imp.hit_zone == shooter::HitZone::Head);
      recordHitFeedback(local_state, local_player_id, imp, target_died, headshot);
    }
    prev_local_health = local_state.health;
    // Step 16: frag grenades, 40 mm HE rounds, and every other authoritative
    // detonation in this tick blast the live mob layer too.
    for (const shooter::combat::GrenadeDetonationEvent& det :
         server.lastTickDetonations()) {
      applyExplosionToMobs(det.position, det.blast_radius_m, det.max_damage);
      applyExplosionToWildlife(det.position, det.blast_radius_m, det.max_damage);
    }
    total_detonations += server.lastTickDetonations().size();

    // Feed local authoritative combat events into 3D VFX, spatial audio, and suppression.
    {
      const shooter::Vec3 eye_pos{
          local_state.position.x,
          local_state.position.y + 1.62,
          local_state.position.z};
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      for (const auto& tracer : server.lastTickTracers()) {
        tactical.registerNearMiss(tracer.start, tracer.end, eye_pos, 3.0);
      }
      // Step 15: a subsonic load never produces a supersonic crack on the operator's
      // own rounds, so those tracers are pulled from the audio pipeline up front.
      const std::vector<shooter::combat::TracerSegment> audible_tracers =
          filterSupersonicTracers(server.lastTickTracers(), eye_pos);
      pe_scene.processCombatEvents(server.lastTickShots(),
                                   audible_tracers,
                                   server.lastTickImpacts(),
                                   server.lastTickDetonations(),
                                   bvh,
                                   eye_pos,
                                   fwd,
                                   audio.get(),
                                   zone_profile.indoor_factor,
                                   &door_obstacles);
    }

    // Step 12: cameras, turrets, airdrop descent, and boss defeat detection.
    stepSecurityAndEvents(shooter::kFixedDt);

    // Server -> Client snapshot serialization and loopback delivery.
    {
      const shooter::net::WorldSnapshotPacket snap =
          server.buildSnapshotFor(local_player_id);
      shooter::net::BitWriter writer;
      shooter::net::encodeSnapshot(snap, writer);
      s2c_channel.send(writer.bytes(), sim_time_s);

      std::vector<std::vector<std::uint8_t>> packets;
      s2c_channel.receiveReady(sim_time_s, packets);
      for (const auto& pkt : packets) {
        shooter::net::BitReader reader(pkt);
        shooter::net::WorldSnapshotPacket decoded{};
        if (shooter::net::decodeSnapshot(reader, decoded)) {
          interpolator.pushSnapshot(decoded, sim_time_s);
          client.applyServerSnapshot(decoded, bvh);
        }
      }
    }

    updatePrevHealthMaps();
    {
      // Step 10: God Mode resurrects immediately after authoritative damage so bot
      // shots, explosions, and fall damage can never reach the eliminated screen.
      applyDevGodMode();
      const bool now_dead = !client.localPredictedState().alive && !dev_state.god_mode;
      if (!prev_local_dead && now_dead) {
        hud_state.player_dead = true;
        hud_state.inventory_open = false;
        hud_state.hovered_grid_slot = -1;
        const bool was_insured =
            respawn.findPlayerState(local_player_id) != nullptr &&
            respawn.findPlayerState(local_player_id)->gear_insured;
        respawn.confirmDeath(local_player_id, &inventory, &mail_box, sim_time_s, 1.2);
        syncStep8UiLists();
        // Step 13: a player death always drops a replay marker, so the killcam
        // tail can be scrubbed straight back to the moment of elimination.
        addReplayMarker("death", was_insured ? "ELIMINATED (GEAR INSURED)"
                                             : "ELIMINATED", 3);
        if (was_insured) {
          hud_state.pushKillFeed("[COMBAT] ELIMINATED - INSURED GEAR SHIPPED TO MAIL");
        } else {
          hud_state.pushKillFeed("[COMBAT] ELIMINATED - SELECT DEPLOYMENT BEACON [1-3]");
        }
        setSdlRelativeMouseMode(false);
        // Auto-jump into the 8 s slow-mo Killcam tail unless the player already
        // opened the viewer or God Mode keeps them alive.
        if (!hud_state.replay_active && !killcam_auto_entered) {
          killcam_auto_entered = true;
          enterKillcamTail();
        }
      } else if (prev_local_dead && !now_dead) {
        hud_state.player_dead = false;
        killcam_auto_entered = false;
        if (hud_state.replay_active) {
          toggleReplayAction();
        }
        syncStep8UiLists();
      }
      prev_local_dead = now_dead;
    }
    ++sim_tick;
    sim_time_s += shooter::kFixedDt;
  }

  /**
   * Step 11 per-frame driver: advances dynamic weather (rain, fog, lightning and
   * speed-of-sound thunder), syncs the 3D door/breaker/hazard props, evaluates
   * portal-cell visibility for the HUD telemetry, samples hazard exposure with
   * respirator filtering, and rebuilds the gunsmith stat bars + chat lines.
   */
  void stepStep11Systems(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);

    // --- Dynamic weather: rain streaks, fog scale, lightning flashes, thunder. ---
    if (pe_scene.camera) {
      weather.update(scaled_dt, *pe_scene.camera, &day_night, &weather_audio);
      if (weather_audio.thunder_now && audio && audio->initialized()) {
        // Distant thunder rumbles on a delayed speed-of-sound trigger.
        fs::audio::SpatialSourceParams params{};
        params.position = audio->listener().position;
        const double dist_gain = std::clamp(
            1.0 - weather_audio.lightning_distance_m / 900.0, 0.18, 0.62);
        params.gain = std::clamp(dist_gain * (0.55 + 0.45 * weather_audio.intensity),
                                 0.15, 0.70);
        params.refDistance = 6.0;
        params.maxDistance = 400.0;
        params.rolloff = 0.0;
        params.enableDoppler = false;
        (void)audio->playClip3D("explosion", params);
        hud_state.pushKillFeed("[WEATHER] DISTANT THUNDER");
      }
    }
    hud_state.weather_label = weather.presetName();

    // --- Animate door hinges and drive the linked portal gates 10 / 20. ---
    interactive_world.step(scaled_dt, &portal_culler);
    pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);

    // Step 17: season palettes, biome atmosphere blend, EMP/portal/spore prop
    // state, overhead energy arcs and the seismic Rift shockwave rings.
    if (is_biome_world_map) {
      pe_scene.syncBiomesAndSeason(biome_world,
                                   last_biome_tick,
                                   getLocalPlayerPos(),
                                   sim_time_s,
                                   scaled_dt,
                                   &day_night);
    }

    // Keep each floor ceiling lamp matched to its breaker power state.
    floor_power_timer_s += scaled_dt;
    if (floor_power_timer_s >= 0.25) {
      floor_power_timer_s = 0.0;
      applyFloorBreakerLighting();
    }

    // --- Portal-cell visibility for the top telemetry badge. ---
    if (pe_scene.camera) {
      const shooter::Vec3 ppos = getLocalPlayerPos();
      const fs::Vector3 eye(static_cast<float>(ppos.x),
                            static_cast<float>(ppos.y + 1.62),
                            static_cast<float>(ppos.z));
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      const fs::Vector3 fwd_vec(static_cast<float>(fwd.x),
                                static_cast<float>(fwd.y),
                                static_cast<float>(fwd.z));
      const double fov_rad = pe_scene.camera->fov * (kPi / 180.0);
      const double aspect = std::max(0.25, pe_scene.camera->aspect);
      const fs::spatial::PortalQueryResult query =
          portal_culler.evaluateVisibility(eye, fwd_vec, fov_rad, aspect, 6);
      portal_visible_rooms = query.visible_rooms.size();
      portal_culled_rooms = query.rooms_culled;
    }
    hud_state.portal_visible_rooms = portal_visible_rooms;
    hud_state.portal_culled_rooms = portal_culled_rooms;

    // --- Hazard exposure: damage unless God Mode or standing in a Safe Zone. ---
    if (hazard_geiger_cooldown_s > 0.0) {
      hazard_geiger_cooldown_s = std::max(0.0, hazard_geiger_cooldown_s - scaled_dt);
    }
    const shooter::Vec3 hazard_pos = getLocalPlayerPos();
    const shooter::gameplay::HazardSampleResult haz =
        interactive_world.sampleHazards(hazard_pos, scaled_dt, gas_mask);
    hud_state.hazard_intensity = std::clamp(haz.intensity, 0.0, 1.0);
    hud_state.hazard_label = haz.label;

    const bool hazard_immune = dev_state.god_mode || hud_state.in_safe_zone;
    const bool authoritative_locally = !(udp_client && udp_client->isSocketOpen());
    if (haz.in_hazard && haz.damage_this_tick > 0.0 && !hazard_immune &&
        authoritative_locally) {
      // Hazard dose lands on the local authoritative slot; in networked UDP mode
      // the dedicated server owns health authority and reconciliation.
      for (auto& slot : server.playersMut()) {
        if (slot.character.entity_id != local_player_id) {
          continue;
        }
        const double new_health = std::max(
            0.0, static_cast<double>(slot.character.health) - haz.damage_this_tick);
        slot.character.health = static_cast<float>(new_health);
        if (!(new_health > 0.0)) {
          slot.character.alive = false;
        }
        break;
      }
    }

    // Subtle Geiger tick: crisp click while the detector is being irradiated.
    if (haz.geiger_click_now && hazard_geiger_cooldown_s <= 0.0 &&
        audio && audio->initialized()) {
      fs::audio::SpatialSourceParams click{};
      click.position = audio->listener().position;
      click.gain = std::clamp(0.10 + 0.22 * std::clamp(haz.intensity, 0.0, 1.0),
                              0.08, 0.34);
      click.refDistance = 3.0;
      click.maxDistance = 60.0;
      click.rolloff = 0.0;
      click.enableDoppler = false;
      (void)audio->playClip3D("shell_casing", click);
      hazard_geiger_cooldown_s = 0.08;
    }

    // Respirator filter state shown both in the top telemetry and the mask bar.
    hud_state.gas_mask_on = gas_mask.equipped;
    hud_state.gas_mask_filter = std::clamp(gas_mask.filter_ratio, 0.0, 1.0);

    // --- Live 3D Gunsmith stat bars evaluated from the live attachment loadout. ---
    if (gunsmith_inspect.active) {
      const shooter::weapons::WeaponSpec base_spec =
          shooter::weapons::findWeaponPreset(selected_weapon_id);
      const shooter::gameplay::GunsmithStatBars bars =
          shooter::gameplay::evaluateGunsmithStats(base_spec,
                                                  inventory.primary_attachments);
      hud_state.gs_damage_norm = bars.damage_norm;
      hud_state.gs_rpm_norm = bars.rpm_norm;
      hud_state.gs_accuracy_norm = bars.accuracy_norm;
      hud_state.gs_control_norm = bars.control_norm;
      hud_state.gs_stealth_norm = bars.stealth_norm;
    }
    hud_state.gunsmith_inspect_open = gunsmith_inspect.active;
    hud_state.map_editor_open = map_editor.isEnabled();
    hud_state.map_editor_brush =
        shooter::gameplay::scenarioPropKindName(map_editor.activeBrush());
    hud_state.map_editor_count = map_editor.objectCount();

    // --- Networked UDP chat pump into the bottom-left tactical log. ---
    if (udp_client && udp_client->isSocketOpen()) {
      const std::vector<shooter::net::ChatMessagePacket> chat_msgs =
          udp_client->takeChatMessages();
      for (const auto& msg : chat_msgs) {
        std::string line;
        switch (msg.channel) {
          case shooter::net::ChatChannel::Squad:
            line = "[SQUAD] ";
            break;
          case shooter::net::ChatChannel::Trade:
            line = "[TRADE] ";
            break;
          case shooter::net::ChatChannel::All:
          default:
            line = "[ALL] ";
            break;
        }
        const std::string callsign =
            msg.sender_callsign.empty() ? std::string("UNKNOWN")
                                        : msg.sender_callsign;
        line += callsign + ": " + msg.text;
        pushChatLine(line);
        hud_state.pushKillFeed(line);
      }
    }
    hud_state.chat_lines = chat_log;
  }

  /**
   * Step 12 per-frame driver: advances PBR wetness from the live rain front,
   * re-classifies the acoustic zone, emits surface-aware procedural footsteps,
   * and pushes the smoothed post-FX channels into the renderer.
   */
  void stepStep12Systems(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);

    // --- PBR rain wetness accumulation / drying on static world surfaces. ---
    pe_scene.updateSurfaceWetness(scaled_dt, weather.rainIntensity());
    hud_state.surface_wetness = pe_scene.wetness_system.wetness();

    // --- Acoustic Environment 2.0 zone classification + door blockers. ---
    updateAcousticZone(scaled_dt);

    // --- Surface-aware procedural footsteps. ---
    emitSurfaceFootsteps(scaled_dt);

    // --- Post-FX preset, suppression, concussion, and storm exposure channels. ---
    fs::env::PostFxFrameParams fx{};
    fx.dt_s = scaled_dt;
    fx.base_exposure = 0.85;
    fx.suppression_alpha = std::clamp(
        std::max(tactical.suppressionAlpha(),
                 squad_ai2.blackboard().suppression_pressure),
        0.0, 1.0);
    fx.concussion_alpha = std::clamp(shake_trauma * 0.85, 0.0, 1.0);
    fx.lightning_flash = std::clamp(weather.lightningFlashAlpha(), 0.0, 1.0);
    fx.rain_wetness = std::clamp(weather.rainIntensity(), 0.0, 1.0);
    fx.nvg_active = nvg_enabled;
    postfx_ctrl.applyToRenderer(renderer, fx);
    hud_state.postfx_label = postfx_ctrl.presetName();
    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();
  }

  /**
   * Step 14: true when `Alt` (or `[;]`) is held together with the trigger while
   * the operator is resting in cover, requesting a head-sheltered blind-fire.
   * A short `Alt` tap with no trigger still falls through to the bipod mount.
   */
  [[nodiscard]] bool blindFireHeld() const noexcept {
    if (!cover_ctrl.state().in_cover) {
      return false;
    }
    return action_map.isDown("fire") && action_map.isDown("mount_weapon");
  }

  /** Active weapon id used for barrel length / wall-tuck clearance. */
  [[nodiscard]] std::uint16_t coverWeaponId() const noexcept {
    if (!(udp_client && udp_client->isSocketOpen())) {
      if (const auto* slot = server.findPlayer(local_player_id)) {
        return (slot->active_slot == 0u) ? slot->primary_weapon.weapon_id
                                         : slot->secondary_weapon.weapon_id;
      }
    }
    return selected_weapon_id;
  }

  /** Projects a world point into HUD viewport pixels (`false` when off-camera). */
  [[nodiscard]] bool projectWorldToViewport(const shooter::Vec3& world,
                                            double& sx,
                                            double& sy) const {
    if (!pe_scene.camera) {
      return false;
    }
    const int vw = hud.width();
    const int vh = hud.height();
    if (vw <= 0 || vh <= 0) {
      return false;
    }
    const fs::Matrix4& view = pe_scene.camera->matrixWorldInverse;
    fs::Vector3 cam(world.x, world.y, world.z);
    cam.applyMatrix4(view);
    if (cam.z > -pe_scene.camera->near) {
      return false;
    }
    fs::Vector3 ndc(world.x, world.y, world.z);
    fs::project(ndc, *pe_scene.camera);
    if (!(ndc.z >= -1.0 && ndc.z <= 1.0)) {
      return false;
    }
    sx = (ndc.x * 0.5 + 0.5) * static_cast<double>(vw);
    sy = (-ndc.y * 0.5 + 0.5) * static_cast<double>(vh);
    return true;
  }

  /**
   * Step 14: advances cover detection, context auto-peek, cover bracing,
   * blind-fire, height-over-bore clearance, and close-wall weapon tuck, then
   * mirrors the 3D window frames / debug rays and the HUD readouts.
   */
  void stepCoverAndAperture(double dt_s) {
    // Base eye origin before lean/peek so the clearance probe is reproducible.
    const shooter::CharacterProxyState ch = localProxySnapshot();
    cover_active_eye = shooter::Vec3{ch.position.x, ch.position.y + 1.62,
                                     ch.position.z};
    const shooter::Vec3 aim_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        std::clamp(static_cast<double>(pitch_rad), -1.45, 1.45));
    const bool ads_held = action_map.isDown("ads") && !flyingDroneCamera();

    cover_ctrl.step(dt_s, ch, cover_active_eye, aim_dir, coverWeaponId(),
                    ads_held, blindFireHeld(), bvh);
    cover_ctrl.syncWindowGlassState(director);
    publishCoverHudState();

    pe_scene.syncTacticalWindows(cover_ctrl.windows());
    pe_scene.syncCoverDebugLines(cover_ctrl.state(), cover_active_eye,
                                 show_hitboxes || dev_state.panel_open);
  }

  /** Mirrors the cover / aperture controller readouts into the native HUD state. */
  void publishCoverHudState() {
    const shooter::gameplay::CoverApertureCombatState& cov = cover_ctrl.state();
    hud_state.cover_active = cov.in_cover && !flyingDroneCamera();
    hud_state.cover_auto_peeking = cov.auto_peeking;
    hud_state.cover_braced = cov.cover_braced;
    hud_state.blind_fire_active = cov.blind_fire_active;
    hud_state.cover_badge = cov.cover_badge;
    hud_state.cover_prompt = cov.cover_prompt;
    hud_state.weapon_tuck_alpha =
        std::clamp(cov.weapon_tuck_alpha, 0.0, 1.0);

    // Project the physical intercept point so the reticle can pin it exactly.
    double sx = 0.0;
    double sy = 0.0;
    if (cov.bore_blocked &&
        projectWorldToViewport(cov.bore_block_point, sx, sy)) {
      hud_state.bore_blocked = true;
      hud_state.bore_block_screen_x = sx;
      hud_state.bore_block_screen_y = sy;
    } else {
      hud_state.bore_blocked = false;
      hud_state.bore_block_screen_x = 0.0;
      hud_state.bore_block_screen_y = 0.0;
    }
  }

  /**
   * Refreshes the projected Height-over-Bore marker from the finalized camera for
   * this frame, so the reticle pins the true intercept pixel instead of a stale one.
   */
  void refreshBoreBlockProjection() {
    const shooter::gameplay::CoverApertureCombatState& cov = cover_ctrl.state();
    if (!cov.bore_blocked) {
      hud_state.bore_blocked = false;
      hud_state.bore_block_screen_x = 0.0;
      hud_state.bore_block_screen_y = 0.0;
      return;
    }
    double sx = 0.0;
    double sy = 0.0;
    hud_state.bore_blocked = projectWorldToViewport(cov.bore_block_point, sx, sy);
    hud_state.bore_block_screen_x = hud_state.bore_blocked ? sx : 0.0;
    hud_state.bore_block_screen_y = hud_state.bore_blocked ? sy : 0.0;
  }

  /**
   * Step 15 per-frame driver: advances the LPVO optics solver (zoom, canted roll,
   * calibrated reticle ladder, thermal barrel cooldown, scope glints), the vertical
   * traversal rig (ladder climb / zipline descent / Optiwand probe), the hostile
   * Squad AI 2.0 coordinator (blackboard suppression, light hunting, callouts), and
   * the online raid UX (scoreboard rows and 3D radio ping aging).
   */
  void stepStep15Systems(double dt_s) {
    const double scaled_dt = std::max(0.0, dt_s);
    const shooter::Vec3 player_pos = getLocalPlayerPos();
    const bool player_alive = !hud_state.player_dead && !hud_state.player_downed;
    const bool ads_held = action_map.isDown("ads") && !flyingDroneCamera();
    const bool other_layer_owns_view =
        flyingDroneCamera() || hud_state.replay_active || gadgets.binoculars().active ||
        dev_state.third_person;
    const bool has_magnified_optic =
        std::find(inventory.primary_attachments.begin(),
                  inventory.primary_attachments.end(),
                  shooter::gameplay::AttachmentKind::Scope4x) !=
        inventory.primary_attachments.end();

    // --- Optics 2.0: zoom smoothing, canted roll, reticle solve, thermal cooling. ---
    optics_ctrl.step(scaled_dt, active_primary_spec, ammo_type, hud_state.zeroing_m,
                     has_magnified_optic, ads_held && !other_layer_owns_view);
    const shooter::gameplay::OpticsBallisticsState& optics = optics_ctrl.state();
    hud_state.lpvo_zoom = std::clamp(optics.current_zoom, 1.0, 6.0);
    hud_state.canted_sight_active = optics.canted_active;
    hud_state.barrel_heat = std::clamp(optics.barrel_heat, 0.0, 1.0);
    hud_state.subsonic_ammo = optics.subsonic_active;
    hud_state.reticle_drops.clear();
    hud_state.reticle_drops.reserve(optics.reticle_drops.size());
    for (const auto& drop : optics.reticle_drops) {
      shooter::render::HudBallisticDropTick tick{};
      tick.distance_m = drop.distance_m;
      tick.drop_mrad = drop.drop_mrad;
      tick.is_zero_mark = drop.is_zero_mark;
      hud_state.reticle_drops.push_back(tick);
    }

    // --- Vertical traversal: override locomotion while riding rigs / probing doors. ---
    const shooter::Vec3 aim_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        std::clamp(static_cast<double>(pitch_rad), -1.45, 1.45));
    const double forward_input = static_cast<double>(action_map.axis("move_y"));
    const bool jump_pressed = action_map.wasPressed("jump");
    vertical_ctrl.step(scaled_dt, player_pos, static_cast<double>(yaw_rad),
                       static_cast<double>(pitch_rad), forward_input, jump_pressed,
                       coverWeaponId(), cover_ctrl.state(), bvh,
                       &interactive_world,
                       (udp_client && udp_client->isSocketOpen()) ? nullptr : &server,
                       &security_events, &gadgets, local_player_id);
    const shooter::gameplay::VerticalBreachState& vert = vertical_ctrl.state();
    hud_state.vertical_mode = static_cast<int>(vert.mode);
    hud_state.one_handed_zipline =
        vert.mode == shooter::gameplay::VerticalMoveMode::RidingZipline &&
        (vert.one_handed_fire_allowed ||
         shooter::gameplay::isOneHandedZiplineWeapon(coverWeaponId()));
    hud_state.optiwand_active =
        vert.optiwand.mode != shooter::gameplay::OptiwandMode::Inactive;
    optiwand_camera_active = hud_state.optiwand_active;
    hud_state.optiwand_status =
        hud_state.optiwand_active ? vert.optiwand.status_label : std::string();

    // Rig rides drive the authoritative character pose so the 3D body, hitbox, and
    // camera all leave the floor together instead of sliding through the ladder.
    if (vert.mode != shooter::gameplay::VerticalMoveMode::None) {
      for (auto& slot : server.playersMut()) {
        if (slot.character.entity_id != local_player_id) {
          continue;
        }
        slot.character.position = vert.override_position;
        slot.character.velocity = vert.override_velocity;
        slot.character.grounded = false;
        break;
      }
    }

    // --- Squad AI 2.0: shared blackboard, roles, light/sound hunting, callouts. ---
    const bool dark_env = day_night.darkness() > 0.55;
    const std::vector<shooter::CharacterProxyState> combatants =
        collectCharactersForModes();
    squad_ai2.step(scaled_dt, player_pos, aim_dir, player_alive,
                   cover_ctrl.state().in_cover, hud_state.in_safe_zone,
                   flashlight_on, laser_enabled, dark_env, combatants, bvh,
                   local_player_id);
    hud_state.suppression_alpha =
        std::clamp(squad_ai2.blackboard().suppression_pressure, 0.0, 1.0);
    hud_state.ai_radio_callout = squad_ai2.latestCalloutText();

    // --- Collect scoping sniper glint candidates and resolve their visibility. ---
    active_glints.clear();
    {
      const shooter::Vec3 viewer_eye{player_pos.x, player_pos.y + 1.62, player_pos.z};
      for (const auto& directive : squad_ai2.directives()) {
        if (!directive.scoping_glint) {
          continue;
        }
        shooter::gameplay::ScopeGlintSource glint{};
        glint.owner_id = directive.entity_id;
        glint.eye_pos = directive.look_target;
        glint.aim_dir = viewer_eye - glint.eye_pos;
        const double aim_len = std::sqrt(glint.aim_dir.x * glint.aim_dir.x +
                                         glint.aim_dir.y * glint.aim_dir.y +
                                         glint.aim_dir.z * glint.aim_dir.z);
        glint.aim_dir = aim_len > 1e-6
                            ? shooter::Vec3{glint.aim_dir.x / aim_len,
                                            glint.aim_dir.y / aim_len,
                                            glint.aim_dir.z / aim_len}
                            : shooter::Vec3{0.0, 0.0, -1.0};
        glint.magnification = 4.0;
        glint.hostile = true;
        glint.glint_intensity = 0.0;
        active_glints.push_back(glint);
      }
      const double sun_factor =
          1.0 - 0.65 * std::clamp(day_night.darkness(), 0.0, 1.0);
      optics_ctrl.updateScopeGlints(active_glints, viewer_eye, bvh, sun_factor);
    }

    // --- Replicate the local tactical posture into the authoritative world snapshot. ---
    {
      std::uint16_t flags = shooter::net::TacticalNetFlag::kNone;
      if (ads_held) {
        flags |= shooter::net::TacticalNetFlag::kAds;
      }
      if (flashlight_on) {
        flags |= shooter::net::TacticalNetFlag::kFlashlight;
      }
      if (laser_enabled) {
        flags |= shooter::net::TacticalNetFlag::kLaser;
      }
      if (cover_ctrl.state().blind_fire_active) {
        flags |= shooter::net::TacticalNetFlag::kBlindFire;
      }
      if (cover_ctrl.state().auto_peeking) {
        flags |= shooter::net::TacticalNetFlag::kAutoPeek;
      }
      if (optics.canted_active) {
        flags |= shooter::net::TacticalNetFlag::kCantedSight;
      }
      if (vert.mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder) {
        flags |= shooter::net::TacticalNetFlag::kOnLadder;
      }
      if (vert.mode == shooter::gameplay::VerticalMoveMode::RidingZipline) {
        flags |= shooter::net::TacticalNetFlag::kOnZipline;
      }
      if (tactical_move.state().sliding) {
        flags |= shooter::net::TacticalNetFlag::kSliding;
      }
      if (tactical_move.state().weapon_mounted) {
        flags |= shooter::net::TacticalNetFlag::kMounted;
      }
      if (gadgets.drone().active) {
        flags |= shooter::net::TacticalNetFlag::kDroneActive;
      }
      const double lean_norm = std::clamp(tactical_move.state().lean_amount, -1.0, 1.0);
      const auto lean_q = static_cast<std::int8_t>(
          std::lround(std::clamp(lean_norm * 100.0, -100.0, 100.0)));
      const auto peek_y_q = static_cast<std::uint8_t>(std::lround(
          std::clamp(cover_ctrl.state().peek_eye_offset.y / 0.60, 0.0, 1.0) * 255.0));
      server.setPlayerTacticalState(local_player_id, flags, lean_q, peek_y_q);
    }

    // --- Online raid UX: live scoreboard rows, radio ping aging, lobby mirror. ---
    syncOnlineScoreboard();
    online_ux.step(scaled_dt);
    hud_state.selected_online_mode =
        static_cast<int>(online_ux.lobby().selected_mode);
    hud_state.lobby_room_code = online_ux.lobby().room_code;
    hud_state.lobby_scoreboard_open = online_ux.lobby().overlay_open;

    // --- 3D hardware mirrors for the new Step-15 layer. ---
    pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
    const shooter::Vec3 sync_eye{player_pos.x, player_pos.y + 1.62, player_pos.z};
    pe_scene.syncScopeGlints(active_glints, sync_eye, sim_time_s);
    pe_scene.syncBotFlashlights(squad_ai2.directives(), combatants);
    pe_scene.syncOptiwandAndRadioPings(vert.optiwand.marked_targets,
                                       online_ux.radioPings(), sim_time_s);
  }

  /** Rebuilds the live scoreboard rows (local operator, ally, and every hostile). */
  void syncOnlineScoreboard() {
    const bool networked = (udp_client && udp_client->isSocketOpen());
    shooter::gameplay::ScoreboardRow local_row{};
    local_row.entity_id = local_player_id;
    local_row.callsign = player_callsign.empty() ? "OPERATOR" : player_callsign;
    local_row.team_id = 0u;
    local_row.role_tag = "LEADER";
    local_row.kills = match_stats.kills;
    local_row.deaths = match_stats.deaths;
    local_row.headshots = match_stats.headshots;
    local_row.ping_ms = static_cast<int>(std::lround(
        networked ? udp_client->measuredRttMs()
                  : static_cast<double>(emulated_rtt_ms)));
    local_row.alive = !hud_state.player_dead;
    local_row.is_local = true;
    online_ux.upsertScoreboardRow(local_row);

    const shooter::gameplay::AlliedSquadmate& ally = squad_contracts.squadmate();
    if (ally.active || ally.alive) {
      shooter::gameplay::ScoreboardRow ally_row{};
      ally_row.entity_id = ally.entity_id;
      ally_row.callsign = ally.callsign.empty() ? "ALPHA-2" : ally.callsign;
      ally_row.team_id = 0u;
      ally_row.role_tag = "ALLY";
      ally_row.ping_ms = std::max(4, local_row.ping_ms - 6);
      ally_row.alive = ally.alive;
      online_ux.upsertScoreboardRow(ally_row);
    }

    std::size_t bot_idx = 0u;
    for (const auto& slot : server.players()) {
      if (slot.character.entity_id == local_player_id ||
          slot.character.team_id == 0u) {
        continue;
      }
      shooter::gameplay::ScoreboardRow bot_row{};
      bot_row.entity_id = slot.character.entity_id;
      bot_row.callsign = "HOSTILE-" + std::to_string(++bot_idx);
      bot_row.team_id = slot.character.team_id;
      bot_row.role_tag = "REMOTE";
      bot_row.alive = slot.character.alive;
      if (const shooter::ai::SquadBotDirective* dir =
              squad_ai2.findDirective(slot.character.entity_id)) {
        bot_row.role_tag = shooter::ai::botTacticalRoleName(dir->role);
      }
      bot_row.ping_ms =
          std::max(6, local_row.ping_ms + 12 + static_cast<int>(bot_idx) * 4);
      online_ux.upsertScoreboardRow(bot_row);
    }
    online_ux.sortScoreboard();
  }

  /**
   * Step 15: mirrors the optics / verticality / recon readouts plus the projected
   * Optiwand tags and 3D radio ping markers into the native HUD state.
   */
  void syncStep15Hud() {
    const shooter::gameplay::VerticalBreachState& vert = vertical_ctrl.state();
    const shooter::gameplay::OpticsBallisticsState& optics = optics_ctrl.state();

    hud_state.lpvo_zoom = std::clamp(optics.current_zoom, 1.0, 6.0);
    hud_state.canted_sight_active = optics.canted_active;
    hud_state.barrel_heat = std::clamp(optics.barrel_heat, 0.0, 1.0);
    hud_state.subsonic_ammo = optics.subsonic_active;
    hud_state.vertical_mode = static_cast<int>(vert.mode);
    hud_state.one_handed_zipline =
        vert.mode == shooter::gameplay::VerticalMoveMode::RidingZipline &&
        (vert.one_handed_fire_allowed ||
         shooter::gameplay::isOneHandedZiplineWeapon(coverWeaponId()));
    hud_state.optiwand_active =
        vert.optiwand.mode != shooter::gameplay::OptiwandMode::Inactive;
    hud_state.optiwand_status =
        hud_state.optiwand_active ? vert.optiwand.status_label : std::string();
    hud_state.ai_radio_callout = squad_ai2.latestCalloutText();
    hud_state.lobby_scoreboard_open = online_ux.lobby().overlay_open;
    hud_state.selected_online_mode =
        static_cast<int>(online_ux.lobby().selected_mode);
    hud_state.lobby_room_code = online_ux.lobby().room_code;

    if (hud_state.reticle_drops.empty()) {
      hud_state.reticle_drops.reserve(optics.reticle_drops.size());
      for (const auto& drop : optics.reticle_drops) {
        shooter::render::HudBallisticDropTick tick{};
        tick.distance_m = drop.distance_m;
        tick.drop_mrad = drop.drop_mrad;
        tick.is_zero_mark = drop.is_zero_mark;
        hud_state.reticle_drops.push_back(tick);
      }
    }

    const shooter::Vec3 ppos = getLocalPlayerPos();
    const shooter::Vec3 eye{ppos.x, ppos.y + 1.62, ppos.z};

    // Optiwand tag diamonds: projected from the tagged world positions.
    hud_state.optiwand_tags.clear();
    hud_state.optiwand_tags.reserve(vert.optiwand.marked_targets.size());
    for (const auto& tag : vert.optiwand.marked_targets) {
      double sx = 0.0;
      double sy = 0.0;
      if (!projectWorldToViewport(tag.position, sx, sy)) {
        continue;
      }
      shooter::render::HudOptiwandTag out{};
      out.screen_x = sx;
      out.screen_y = sy;
      out.label = tag.label;
      out.distance_m = shooter::distance(eye, tag.position);
      out.is_gadget = tag.is_gadget;
      hud_state.optiwand_tags.push_back(std::move(out));
    }

    // 3D tactical radio pings: projected pills with sender and range.
    hud_state.radio_ping_markers.clear();
    hud_state.radio_ping_markers.reserve(online_ux.radioPings().size());
    for (const auto& ping : online_ux.radioPings()) {
      double sx = 0.0;
      double sy = 0.0;
      if (!projectWorldToViewport(ping.position, sx, sy)) {
        continue;
      }
      shooter::render::HudRadioPingMarker out{};
      out.screen_x = sx;
      out.screen_y = sy;
      out.label = shooter::gameplay::tacticalRadioPingLabel(ping.kind);
      out.sender = ping.sender_callsign;
      out.distance_m = shooter::distance(eye, ping.position);
      out.kind = static_cast<int>(ping.kind);
      hud_state.radio_ping_markers.push_back(std::move(out));
    }

    // Scoreboard rows for the `F12` overlay, already sorted by score.
    hud_state.scoreboard_rows.clear();
    hud_state.scoreboard_rows.reserve(online_ux.scoreboard().size());
    for (const auto& row : online_ux.scoreboard()) {
      shooter::render::HudScoreboardRow out{};
      out.callsign = row.callsign;
      out.team_id = row.team_id;
      out.role_tag = row.role_tag;
      out.kills = row.kills;
      out.deaths = row.deaths;
      out.headshots = row.headshots;
      out.ping_ms = row.ping_ms;
      out.alive = row.alive;
      out.is_local = row.is_local;
      hud_state.scoreboard_rows.push_back(std::move(out));
    }
  }

  /**
   * Step 15: a subsonic load physically cannot generate a supersonic bullet crack,
   * so the operator's own rounds are stripped out of the tracer list handed to the
   * spatial audio / VFX pipeline while their visual trails are re-added directly.
   */
  std::vector<shooter::combat::TracerSegment> filterSupersonicTracers(
      const std::vector<shooter::combat::TracerSegment>& tracers,
      const shooter::Vec3& eye) {
    if (!optics_ctrl.state().subsonic_active) {
      return tracers;
    }
    std::vector<shooter::combat::TracerSegment> out;
    out.reserve(tracers.size());
    for (const auto& tracer : tracers) {
      if (shooter::distance(eye, tracer.start) <= 2.5) {
        // Local subsonic round: the muted trail still reads on screen.
        pe_scene.vfx.addTracer(tracer.start, tracer.end, 0xbfe8d0u);
        continue;
      }
      out.push_back(tracer);
    }
    return out;
  }

  void updateHudState(double dt_s) {
    const bool networked = (udp_client != nullptr && udp_client->isSocketOpen());
    const shooter::net::PredictedClient& pred =
        networked ? udp_client->predicted() : client;
    const auto& ch = pred.localPredictedState();
    const auto* lslot = networked ? nullptr : server.findPlayer(local_player_id);
    const auto& ws = (lslot != nullptr)
                         ? ((lslot->active_slot == 0u) ? lslot->primary_weapon
                                                       : lslot->secondary_weapon)
                         : pred.localWeaponState();
    const shooter::weapons::WeaponSpec& spec =
        (!networked && ws.weapon_id == selected_weapon_id)
            ? active_primary_spec
            : shooter::weapons::findWeaponPreset(ws.weapon_id);
    const double phase_dur =
        (ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty)
            ? spec.reload_empty_s
            : spec.reload_tactical_s;

    hud_state.health = ch.health;
    hud_state.max_health = 100.0f;
    hud_state.armor = ch.armor;
    hud_state.max_armor = 50.0f;
    hud_state.stamina = local_stamina;
    hud_state.max_stamina = 100.0f;
    const double yaw_for_heading = static_cast<double>(ch.yaw_rad);
    const double raw_heading_deg = (-yaw_for_heading * 180.0 / kPi);
    hud_state.heading_deg = std::fmod(std::fmod(raw_heading_deg, 360.0) + 360.0, 360.0);
    switch (ws.weapon_id) {
      case 4:
        hud_state.weapon_name = "BOLT-ACTION 7.62x54R";
        hud_state.caliber_label = "7.62x54R";
        break;
      case 2:
        hud_state.weapon_name = "PISTOL 9MM";
        hud_state.caliber_label = "9x19";
        break;
      case 3:
        hud_state.weapon_name = "DMR 7.62";
        hud_state.caliber_label = "7.62x51";
        break;
      case 5:
        hud_state.weapon_name = "SHOTGUN 12G";
        hud_state.caliber_label = "12GA";
        break;
      case 6:
        hud_state.weapon_name = "SMG 9MM";
        hud_state.caliber_label = "9x19";
        break;
      case 7:
        hud_state.weapon_name = "40MM LAUNCHER";
        hud_state.caliber_label = "40MM HE";
        break;
      case 1:
      default:
        hud_state.weapon_name = "CARBINE 5.56";
        hud_state.caliber_label = "5.56x45";
        break;
    }
    hud_state.fire_mode = ws.fire_mode;
    hud_state.weapon_phase = ws.phase;
    hud_state.ammo_in_mag = ws.ammo_in_mag;
    hud_state.round_in_chamber = ws.round_in_chamber;
    hud_state.reserve_ammo = ws.reserve_ammo;
    if (ws.phase == shooter::weapons::WeaponPhase::ReloadingTactical ||
        ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty) {
      hud_state.reload_progress =
          std::clamp(1.0 - ws.phase_timer_s / std::max(0.05, phase_dur), 0.0, 1.0);
    } else {
      hud_state.reload_progress = 0.0;
    }
    hud_state.ads_alpha = ws.ads_alpha;
    const double base_spread =
        spec.spread_hip_base_rad * (1.0 - ws.ads_alpha) +
        spec.spread_ads_base_rad * ws.ads_alpha;
    hud_state.effective_spread_rad =
        (base_spread + ws.spread_bloom_rad) *
        (cover_ctrl.state().blind_fire_active
             ? std::max(1.0, cover_ctrl.state().blind_fire_spread_mult)
             : 1.0);
    hud_state.is_networked_udp = networked;
    hud_state.rtt_ms = networked
                           ? std::clamp(udp_client->measuredRttMs(), 0.0, 9999.0)
                           : static_cast<double>(emulated_rtt_ms);
    hud_state.aoi_entity_count =
        networked ? (pred.remoteEntities().size() + 1u)
                  : server.players().size();
    if (alife_initialized) {
      hud_state.alife_online_squads = alife.onlineSquadCount();
      hud_state.alife_offline_squads = alife.offlineSquadCount();
    } else {
      hud_state.alife_online_squads = 0;
      hud_state.alife_offline_squads = 0;
    }

    // Step 7: Safe Zone, weapon condition/jam, 4x scope, match stats, and respawn.
    hud_state.in_safe_zone = director.isInsideAnySafeZone(ch.position);
    hud_state.weapon_condition = std::clamp(ws.condition, 0.0, 1.0);
    hud_state.weapon_jammed = (ws.phase == shooter::weapons::WeaponPhase::Jammed);
    hud_state.holding_breath = ws.holding_breath;
    const bool has_scope_att = std::find(
        inventory.primary_attachments.begin(),
        inventory.primary_attachments.end(),
        shooter::gameplay::AttachmentKind::Scope4x) != inventory.primary_attachments.end();
    // Step 15: the Optics 2.0 solver owns the scope decision, so a magnified optic on
    // any weapon (not only the bolt gun) renders the calibrated LPVO lens.
    hud_state.scope_4x_overlay = optics_ctrl.shouldShowScopeOverlay(
        std::clamp(static_cast<double>(ws.ads_alpha), 0.0, 1.0),
        has_scope_att && !hud_state.inventory_open && !hud_state.player_dead &&
            !flyingDroneCamera() && !hud_state.binoculars_active);
    hud_state.player_dead = !ch.alive;
    hud_state.respawn_countdown_s = match_stats.respawn_timer_s;
    hud_state.kills = match_stats.kills;
    hud_state.deaths = match_stats.deaths;
    hud_state.headshots = match_stats.headshots;

    // Step 5: mode, objective badges, inventory consumables, and extraction telemetry.
    hud_state.map_label =
        use_baunatal ? "BAUNATAL ZOB"
                     : (use_custom_glb
                            ? "CUSTOM GLB"
                            : (use_parkhaus ? "PARKHAUS" : "RANGE"));
    const bool is_domination =
        (game_modes.mode() == shooter::gameplay::GameModeKind::Domination);
    hud_state.mode_label = is_domination ? "DOMINATION" : "EXTRACTION";
    hud_state.team0_score = game_modes.teamScore(0);
    hud_state.team1_score = game_modes.teamScore(1);
    hud_state.winner_team = game_modes.winnerTeam();
    hud_state.zones.clear();
    if (is_domination) {
      for (const auto& z : game_modes.captureZones()) {
        shooter::render::HudZoneBadge badge{};
        badge.label = z.label;
        badge.owner_team = z.owner_team;
        badge.progress = z.progress;
        badge.contested = z.contested;
        hud_state.zones.push_back(std::move(badge));
      }
    }

    hud_state.attachment_summary = formatAttachmentSummary(inventory.primary_attachments);
    hud_state.armor_plates = inventory.armor_plates;
    hud_state.medkits = inventory.medkits;
    if (inventory.using_plate) {
      hud_state.consumable_progress =
          std::clamp(1.0 - inventory.plate_timer_s / 1.8, 0.0, 1.0);
      hud_state.consumable_label = "INSERTING ARMOR PLATE";
    } else if (inventory.using_medkit) {
      hud_state.consumable_progress =
          std::clamp(1.0 - inventory.medkit_timer_s / 2.5, 0.0, 1.0);
      hud_state.consumable_label = "APPLYING MEDKIT";
    } else {
      hud_state.consumable_progress = 0.0;
      hud_state.consumable_label.clear();
    }

    // Compute backpack value from grid slots plus inventory.backpack.
    std::uint32_t bp_credits = 0;
    for (const auto& bs : backpack_slots) {
      if (bs.occupied) {
        bp_credits += bs.item.value_credits * std::max<std::uint32_t>(1u, bs.item.quantity);
      }
    }
    for (const auto& item : inventory.backpack) {
      bp_credits += item.value_credits * std::max<std::uint32_t>(1u, item.quantity);
    }
    const std::uint32_t stash_credits =
        (stash_store.find(kLocalAccountId) != nullptr)
            ? stash_store.find(kLocalAccountId)->stash_credits
            : 0u;
    hud_state.backpack_credits = bp_credits + mob_bounty_credits;
    hud_state.extracted_credits = std::max(inventory.extracted_credits, stash_credits);
    hud_state.extraction_progress = 0.0;
    if (!is_domination && !game_modes.extractionZones().empty()) {
      const auto& ez = game_modes.extractionZones().front();
      auto it = ez.player_progress_s.find(local_player_id);
      if (it != ez.player_progress_s.end() && ez.hold_required_s > 0.0) {
        hud_state.extraction_progress =
            std::clamp(it->second / ez.hold_required_s, 0.0, 1.0);
      }
    }

    // Step-6 Tactical Survival MMO HUD population.
    hud_state.cluster_cell_label = "CELL 0";
    hud_state.radar_range_m = 60.0;
    hud_state.flash_blind_alpha = std::max(tactical.flashAlpha(),
                                           std::clamp(mob_strobe_flash_alpha, 0.0, 1.0));
    // Step 15: the hostile Squad AI 2.0 blackboard pressure composes with the local
    // tactical near-miss suppression, so a pinned-down operator reads the heavier
    // of the two vignettes instead of losing the squad-driven pressure entirely.
    hud_state.suppression_alpha =
        std::clamp(std::max(tactical.suppressionAlpha(),
                            squad_ai2.blackboard().suppression_pressure),
                   0.0, 1.0);
    hud_state.max_carry_weight_kg =
        std::max(1.0, active_mod_pack.rules.max_carry_weight_kg);
    {
      double weight = 4.2 + static_cast<double>(inventory.armor_plates) * 2.5 +
                      static_cast<double>(inventory.medkits) * 1.5;
      for (const auto& bs : backpack_slots) {
        if (bs.occupied) {
          weight += static_cast<double>(bs.item.quantity) * 0.4;
        }
      }
      for (const auto& item : inventory.backpack) {
        weight += static_cast<double>(item.quantity) * 0.4;
      }
      hud_state.carry_weight_kg = std::clamp(weight, 0.0, hud_state.max_carry_weight_kg);
    }

    // Radar blips relative to player yaw (yaw=0 faces -Z; +right = +X).
    hud_state.radar_blips.clear();
    {
      const double sy = std::sin(yaw_for_heading);
      const double cy = std::cos(yaw_for_heading);
      const shooter::Vec3 fwd{-sy, 0.0, -cy};
      const shooter::Vec3 right{cy, 0.0, -sy};
      auto pushWorldBlip = [&](const shooter::Vec3& world_pos,
                               shooter::render::RadarBlipKind kind,
                               std::string tag) {
        const shooter::Vec3 delta = world_pos - ch.position;
        shooter::render::HudRadarBlip blip{};
        blip.rel_forward_m = delta.x * fwd.x + delta.z * fwd.z;
        blip.rel_right_m = delta.x * right.x + delta.y * 0.0 + delta.z * right.z;
        blip.kind = kind;
        blip.tag = std::move(tag);
        hud_state.radar_blips.push_back(std::move(blip));
      };

      if (networked) {
        for (const auto& rem : pred.remoteEntities()) {
          if (!rem.alive) {
            continue;
          }
          pushWorldBlip(rem.position,
                        rem.team_id == 0
                            ? shooter::render::RadarBlipKind::Friendly
                            : shooter::render::RadarBlipKind::Hostile,
                        "");
        }
      } else {
        for (const auto& slot : server.players()) {
          if (slot.character.entity_id == local_player_id || !slot.character.alive) {
            continue;
          }
          pushWorldBlip(slot.character.position,
                        slot.character.team_id == 0
                            ? shooter::render::RadarBlipKind::Friendly
                            : shooter::render::RadarBlipKind::Hostile,
                        "");
        }
      }

      for (const auto& z : game_modes.captureZones()) {
        pushWorldBlip(z.position, shooter::render::RadarBlipKind::Objective, z.label);
      }
      for (const auto& ez : game_modes.extractionZones()) {
        pushWorldBlip(ez.position, shooter::render::RadarBlipKind::Extraction, ez.label);
      }
      for (const auto& drop : loot_registry.drops()) {
        if (!drop.picked_up) {
          pushWorldBlip(drop.position, shooter::render::RadarBlipKind::Loot, "");
        }
      }
      for (const auto& ping : squad.pings()) {
        pushWorldBlip(ping.position, shooter::render::RadarBlipKind::Ping, ping.label);
      }

      // Step 17: biome footprints share the exact same player-yaw frame as every
      // radar blip above, so the minimap zones and blips stay consistent.
      syncBiomeHudState(ch.position, fwd.x, fwd.z, right.x, right.z);
      // Step 18: optic-tagged animals and harvestable carcasses ride the same frame.
      pushWildlifeRadarBlips(ch.position, fwd.x, fwd.z, right.x, right.z);
    }

    // Squad party frame.
    hud_state.squad_members.clear();
    for (const auto& m : squad.members()) {
      shooter::render::HudSquadMember out{};
      out.callsign = m.callsign;
      out.health_ratio = m.max_health > 0.0f ? m.health / m.max_health : 0.0f;
      out.armor_ratio = m.max_armor > 0.0f ? m.armor / m.max_armor : 0.0f;
      out.distance_m = m.distance_m;
      out.alive = m.alive;
      out.is_leader = m.is_leader;
      hud_state.squad_members.push_back(std::move(out));
    }

    // 6-slot quick-access hotbar with exact studio PNG icon keys.
    hud_state.quick_slots.clear();
    const bool smoke_cd = !tactical.smokeClouds().empty();
    const bool is_pistol_active = (ws.weapon_id == 2);
    const bool is_carbine_active = (ws.weapon_id == 1);
    const bool is_bolt_active =
        (ws.weapon_id == 4 || (!is_pistol_active && !is_carbine_active));
    hud_state.quick_slots = {
        shooter::render::HudQuickSlot{1, "BOLT", "bolt_action_rifle_7_62", -1, is_bolt_active, 0.0},
        shooter::render::HudQuickSlot{2, "CARB", "carbine_556", -1, is_carbine_active, 0.0},
        shooter::render::HudQuickSlot{3, "PISTOL", "pistol_9mm", -1, is_pistol_active, 0.0},
        shooter::render::HudQuickSlot{4, "PLATE", "armor_plate", static_cast<int>(inventory.armor_plates), false,
                                      inventory.using_plate
                                          ? std::clamp(1.0 - inventory.plate_timer_s / 1.8, 0.0, 1.0)
                                          : 0.0},
        shooter::render::HudQuickSlot{5, "MEDKIT", "medical_box", static_cast<int>(inventory.medkits), false,
                                      inventory.using_medkit
                                          ? std::clamp(1.0 - inventory.medkit_timer_s / 2.5, 0.0, 1.0)
                                          : 0.0},
        shooter::render::HudQuickSlot{6, "SMOKE", "smoke_can", smoke_cd ? 1 : 2, tactical.flashAlpha() > 0.05, tactical.flashAlpha()},
    };

    // Grid Inventory 5x4 cells from live backpack_slots (with exact icon_key + equipped flag).
    hud_state.backpack_cells.clear();
    visible_backpack_slots.clear();
    for (int i = 0; i < static_cast<int>(backpack_slots.size()); ++i) {
      const BackpackSlot& bs = backpack_slots[static_cast<std::size_t>(i)];
      if (!bs.occupied) {
        continue;
      }
      visible_backpack_slots.push_back(i);
      shooter::render::HudInventoryCell cell = inventoryCellFromLoot(bs.item);
      cell.equipped = bs.equipped;
      hud_state.backpack_cells.push_back(std::move(cell));
    }
    for (const auto& item : inventory.backpack) {
      if (hud_state.backpack_cells.size() >= 20u) {
        break;
      }
      shooter::render::HudInventoryCell cell = inventoryCellFromLoot(item);
      hud_state.backpack_cells.push_back(std::move(cell));
    }

    // Stash cells from PlayerStashStore persistent profile.
    hud_state.stash_cells.clear();
    if (const auto* prof = stash_store.find(kLocalAccountId)) {
      for (const auto& item : prof->stash_items) {
        if (hud_state.stash_cells.size() >= 20u) {
          break;
        }
        shooter::render::HudInventoryCell cell = inventoryCellFromLoot(item);
        cell.equipped = false;
        hud_state.stash_cells.push_back(std::move(cell));
      }
    }

    // Step 8: Day/Night, NVG, flashlight, zeroing, ammo types, economy, mail, respawn.
    syncStep8UiLists();

    // Step 10: Developer Sandbox flags, projected Enemy ESP markers, action label.
    syncDevHudState();
    syncEnemyEsp();

    // Step 15: optics / verticality / recon readouts, projected Optiwand tag
    // diamonds, 3D radio ping markers, and the sorted lobby scoreboard rows.
    syncStep15Hud();

    // Step 16: mob / lair / trophy telemetry, boss phase, telegraph banner, psy /
    // EMP / acid screen effects, and the seven-row bestiary codex mirror.
    syncStep16Hud();

    // Step 18: wind & scent compass, wildlife / carcass counters, hunting bag,
    // venom load, ghillie badge, hunting prompt, threat banner and codex rows.
    syncStep18Hud();

    // Step 13: gadget charges, replay transport, squad contract / killhouse
    // telemetry, the fighter profile, and the LOD streaming counters.
    hud_state.tripwire_ammo = gadgets.tripwireAmmo();
    hud_state.c4_ammo = gadgets.c4Ammo();
    hud_state.c4_armed = gadgets.hasArmedC4();
    hud_state.drone_battery = std::clamp(gadgets.drone().battery_ratio, 0.0, 1.0);
    if (hud_state.replay_active) {
      hud_state.replay_progress = replay_playback.normalizedProgress();
      hud_state.replay_playing = replay_playback.playing();
      hud_state.replay_speed = replay_playback.speed();
      hud_state.replay_cam_label =
          fs::replay::replayCameraModeName(replay_playback.cameraMode());
    }

    hud_state.step(dt_s);
    if (hud_initialized) {
      hud.paint(hud_state);
    }
  }

  void updateTitle() {
    const bool networked = (udp_client != nullptr);
    const shooter::net::PredictedClient& pred =
        networked ? udp_client->predicted() : client;
    const auto& ws = pred.localWeaponState();
    const double rewind_s =
        std::clamp(0.5 * static_cast<double>(emulated_rtt_ms) * 0.001, 0.0, 0.45);
    const std::uint16_t rtt_ms =
        networked ? static_cast<std::uint16_t>(std::clamp(udp_client->measuredRttMs(), 0.0, 9999.0))
                  : emulated_rtt_ms;
    char buf[360];
    std::snprintf(
        buf,
        sizeof(buf),
        "Progressive Engine Shooter Sandbox [%s/%s] | FPS: %.0f | RTT: %u ms | Ammo: %u/%u | Hits: %zu | Recon: %.3f m | Hitbox: %s | ALife: %zu/%zu",
        use_baunatal ? "BAUNATAL"
                     : (use_custom_glb
                            ? "CUSTOM GLB"
                            : (use_parkhaus
                                   ? "PARKHAUS"
                                   : (is_biome_world_map ? "WORLD BIOMES" : "RANGE"))),
        hud_state.mode_label.c_str(),
        fps_ema,
        static_cast<unsigned>(rtt_ms),
        static_cast<unsigned>(ws.ammo_in_mag),
        static_cast<unsigned>(ws.reserve_ammo),
        total_character_hits,
        pred.lastReconciliationErrorMeters(),
        show_hitboxes ? "ON" : "OFF",
        hud_state.alife_online_squads,
        hud_state.alife_offline_squads);
    fs::sdl::setTitle(buf);
    (void)rewind_s;
  }

  void onFrame(double now_ms) {
    if (last_frame_ms < 0.0) {
      last_frame_ms = now_ms;
    }
    double dt_s = (now_ms - last_frame_ms) * 0.001;
    last_frame_ms = now_ms;
    if (dt_s < 0.0) {
      dt_s = 0.0;
    }
    if (dt_s > 0.1) {
      dt_s = 0.1;
    }

    if (dt_s > 1e-5) {
      const double inst_fps = 1.0 / dt_s;
      fps_ema = fps_ema * 0.92 + inst_fps * 0.08;
    }

    // Decay camera recoil and explosion trauma smoothly.
    const double recoil_decay = std::exp(-8.5 * dt_s);
    recoil_pitch_rad *= recoil_decay;
    recoil_yaw_rad *= recoil_decay;
    if (std::abs(recoil_pitch_rad) < 1e-5) recoil_pitch_rad = 0.0;
    if (std::abs(recoil_yaw_rad) < 1e-5) recoil_yaw_rad = 0.0;
    shake_trauma = std::max(0.0, shake_trauma - 1.8 * dt_s);
    shake_clock_s += dt_s;

    // Step 10: slow motion scales the whole fixed-step simulation and the inspected
    // character action animation identically (1.0x / 0.5x / 0.25x).
    const double dev_time_scale = std::clamp(dev_state.time_scale, 0.05, 4.0);
    accum_s += dt_s * dev_time_scale;
    int steps = 0;
    constexpr int kMaxStepsPerFrame = 6;
    // Step 13: while the replay viewer owns the camera the live simulation is
    // frozen, so a paused killcam frame stays pixel-identical to the recorded one.
    if (!hud_state.replay_active) {
      while (accum_s >= shooter::kFixedDt && steps < kMaxStepsPerFrame) {
        stepFixedTick();
        accum_s -= shooter::kFixedDt;
        ++steps;
      }
    } else {
      accum_s = 0.0;
    }
    if (steps == kMaxStepsPerFrame) {
      accum_s = 0.0;
    }

    const double rewind_preview_s =
        std::clamp(0.5 * static_cast<double>(emulated_rtt_ms) * 0.001, 0.0, 0.45);
    if (udp_client && udp_client->isSocketOpen()) {
      const shooter::net::PredictedClient& pred = udp_client->predicted();
      const shooter::Vec3 eye_pos{pred.localPredictedState().position.x,
                                  pred.localPredictedState().position.y + 1.62,
                                  pred.localPredictedState().position.z};
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      for (const auto& ev : pending_combat_events) {
        // Step 15: subsonic rounds fired by the local operator never crack, so those
        // tracers are pulled before the spatial-audio pipeline sees them.
        const std::vector<shooter::combat::TracerSegment> audible_remote =
            filterSupersonicTracers(ev.tracers, eye_pos);
        pe_scene.processCombatEvents(ev.shots,
                                     audible_remote,
                                     ev.impacts,
                                     ev.detonations,
                                     bvh,
                                     eye_pos,
                                     fwd,
                                     audio.get(),
                                     zone_profile.indoor_factor,
                                     &door_obstacles);
        // Step 12: remote shots also damage live security hardware.
        for (const auto& shot : ev.shots) {
          std::string hit_log;
          if (security_events.applyBulletHit(shot.muzzle_pos, shot.dir, 220.0,
                                             28.0, &hit_log)) {
            hud_state.pushKillFeed(hit_log);
          }
        }
      }
      pending_combat_events.clear();
      hud_state.active_cameras = security_events.activeCameraCount();
      hud_state.active_turrets = security_events.activeTurretCount();
      pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
      pe_scene.syncFromRemoteEntities(pred, &bvh, show_hitboxes, 0.0, dt_s);
      // Step 11: render every remote player through full articulated 3P rigs.
      pe_scene.syncRemotePlayers3P(pred.remoteEntities(),
                                   udp_client->localEntityId(),
                                   dt_s);
    } else {
      std::vector<shooter::net::InterpEntityView> interp_views;
      interpolator.sample(sim_time_s, local_player_id, interp_views);
      pe_scene.syncFromWorld(server, client, show_hitboxes, rewind_preview_s, dt_s);
    }

    // Step 10: visual slow-motion ratio reused by the third-person inspection rig.
    const double dev_scaled_dt = dt_s;
    stepDevOrbitCamera(dt_s);
    // Step 14: cover detection, context auto-peek, and clearance must be settled
    // before the camera, viewmodel, and HUD sample them this frame.
    stepCoverAndAperture(dt_s);

    // ADS blend drives the third-person aiming pose and the camera FOV zoom.
    const shooter::weapons::WeaponState* active_ws_ptr = nullptr;
    if (const auto* lslot = server.findPlayer(local_player_id)) {
      active_ws_ptr = (lslot->active_slot == 0u) ? &lslot->primary_weapon
                                                : &lslot->secondary_weapon;
    }
    const double ads_alpha =
        std::clamp(active_ws_ptr ? active_ws_ptr->ads_alpha
                                 : client.localWeaponState().ads_alpha,
                   0.0, 1.0);

    // Step 15: advance the optics solver, the vertical traversal rig, the Squad AI
    // 2.0 coordinator, and the online raid UX BEFORE the camera / viewmodel / HUD
    // sample them, so the LPVO FOV, canted roll, and rig pose land on this frame.
    stepStep15Systems(dt_s);
    // Step 16: advance every mob / lair / boss phase AFTER the Step-15 layer so the
    // gravity pull and status effects land on this frame's camera and HUD.
    mob_clock_s += dt_s;
    stepStep16Mobs(dt_s);
    // Step 17: biome sampling, Arcane portal teleports and Rift / spore exposure.
    stepStep17Biomes(dt_s);
    stepEditorArcanePortals(dt_s);
    // Step 18: wildlife brains, wind & scent, venom, hunting bag, animal rigs.
    stepStep18Wildlife(dt_s);
    // Step 19: subterranean dungeon simulation, hazards & 5 tactical buildables.
    stepStep19Dungeon(dt_s);
    const bool has_magnified_optic =
        std::find(inventory.primary_attachments.begin(),
                  inventory.primary_attachments.end(),
                  shooter::gameplay::AttachmentKind::Scope4x) !=
        inventory.primary_attachments.end();
    hud_state.scope_4x_overlay = optics_ctrl.shouldShowScopeOverlay(
        ads_alpha, has_magnified_optic && !flyingDroneCamera() &&
                       !hud_state.inventory_open && !hud_state.player_dead);

    // Step 10: third-person operator rig + over-the-shoulder / 360 orbit camera.
    if (dev_state.third_person && third_person_rig_ready && pe_scene.camera) {
      const shooter::Vec3 ppos = getLocalPlayerPos();
      const shooter::CharacterProxyState* local_ch = findLocalCharacterMut();
      const shooter::Vec3 velocity =
          local_ch != nullptr ? local_ch->velocity : shooter::Vec3{};
      const double horiz_speed = std::hypot(velocity.x, velocity.z);
      dev_walk_phase_rad += horiz_speed * dev_scaled_dt * 2.5;

      shooter::render::ThirdPersonPoseInput pose{};
      pose.position = ppos;
      pose.yaw_rad = static_cast<double>(yaw_rad);
      pose.pitch_rad = static_cast<double>(pitch_rad);
      pose.horiz_speed_mps = horiz_speed;
      pose.walk_phase_rad = dev_walk_phase_rad;
      pose.stance = local_ch != nullptr ? local_ch->stance : shooter::Stance::Standing;
      pose.grounded = local_ch != nullptr ? local_ch->grounded : true;
      pose.aiming_ads = ads_alpha > 0.5;
      // Step 12: forward the tactical lean, slide, and brace into the 3P rig.
      pose.lean_amount = tactical_move.state().lean_amount;
      pose.sliding = tactical_move.state().sliding;
      pose.weapon_mounted = tactical_move.state().weapon_mounted;
      // Step 14: the rig physically leans out of the aperture with the weapon
      // and rises over the sill when the controller auto-peeks for the operator.
      pose.blind_fire_active = cover_ctrl.state().blind_fire_active;
      pose.blind_fire_side = cover_ctrl.state().blind_fire_side;
      pose.cover_peek_y_m = cover_ctrl.state().peek_eye_offset.y;
      // Step 15: 45-degree canted roll, ladder / zipline poses, and the visible
      // tactical flashlight + laser gear on the operator proxy.
      pose.canted_sight = optics_ctrl.state().canted_active;
      pose.on_ladder =
          vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder;
      pose.on_zipline =
          vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::RidingZipline;
      pose.flashlight_on = flashlight_on;
      pose.laser_on = laser_enabled;
      pose.scoping_glint = false;
      pose.visible = true;
      pose.action_anim = action_anim.state();
      pose.carried_weapons = mount_loadout.entries();
      third_person_rig.update(pose, dev_scaled_dt);

      const shooter::render::ThirdPersonCameraPose cam_pose =
          shooter::render::computeThirdPersonCamera(
              ppos, static_cast<double>(yaw_rad), static_cast<double>(pitch_rad),
              dev_state, bvh);
      pe_scene.camera->position.set(cam_pose.eye.x, cam_pose.eye.y, cam_pose.eye.z);
      pe_scene.camera->rotation.order(fs::Euler::YXZ);
      const double cam_dx = cam_pose.look_at.x - cam_pose.eye.x;
      const double cam_dy = cam_pose.look_at.y - cam_pose.eye.y;
      const double cam_dz = cam_pose.look_at.z - cam_pose.eye.z;
      const double cam_len =
          std::sqrt(cam_dx * cam_dx + cam_dy * cam_dy + cam_dz * cam_dz);
      if (cam_len > 1e-6) {
        const double cam_yaw = std::atan2(-cam_dx / cam_len, -cam_dz / cam_len);
        const double cam_pitch = std::asin(std::clamp(cam_dy / cam_len, -1.0, 1.0));
        pe_scene.camera->rotation.set(cam_pitch, cam_yaw, 0.0);
      }
      pe_scene.camera->updateMatrixWorld(true);
    } else if (third_person_rig_ready) {
      // Hide the inspection rig cleanly whenever first-person mode is active.
      shooter::render::ThirdPersonPoseInput pose{};
      pose.position = getLocalPlayerPos();
      pose.yaw_rad = static_cast<double>(yaw_rad);
      pose.pitch_rad = static_cast<double>(pitch_rad);
      pose.visible = false;
      pose.action_anim = action_anim.state();
      pose.carried_weapons = mount_loadout.entries();
      third_person_rig.update(pose, dev_scaled_dt);
    }

    // Step 10: keep the 3D ground weapons and fences in sync with their registries.
    if (third_person_rig_ready) {
      third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
    }

    // Apply attachment-tuned ADS FOV scale, recoil, and explosion shake onto the camera.
    // While the FPV drone owns the view the lens widens to a 88 deg pilot FOV so the
    // whole downlink frame is usable, and the normal lens snaps back on recall.
    const bool drone_camera = flyingDroneCamera();
    const double ads_fov =
        75.0 * std::clamp(active_primary_spec.ads_fov_scale, 0.15, 1.0);
    // Step 15: the Optics 2.0 solver owns the live vertical FOV so the LPVO
    // magnification (1.0x .. 6.0x), the canted roll, and ADS blend all resolve
    // through one calibrated path instead of a fixed 4x lens scale.
    const double optics_fov = optics_ctrl.effectiveFovDeg(75.0, ads_alpha,
                                                          has_magnified_optic);
    const double fov_deg = drone_camera
                               ? kDroneFlightFovDeg
                               : (hud_state.optiwand_active
                                      ? 88.0
                                      : (has_magnified_optic ? optics_fov
                                                             : (75.0 + (ads_fov - 75.0) * ads_alpha)));
    if (pe_scene.camera) {
      if (std::abs(pe_scene.camera->fov - fov_deg) > 1e-4) {
        pe_scene.camera->fov = fov_deg;
        pe_scene.camera->updateProjectionMatrix();
      }
      if (drone_camera) {
        // The pilot looks straight out of the drone gimbal, so the quadcopter body
        // never blocks the FPV feed and no operator recoil / lean offsets apply.
        const shooter::gameplay::FpvReconDrone& drone = gadgets.drone();
        pe_scene.camera->position.set(drone.position.x, drone.position.y,
                                     drone.position.z);
        pe_scene.camera->rotation.order(fs::Euler::YXZ);
        pe_scene.camera->rotation.set(
            std::clamp(static_cast<double>(drone.pitch_rad), -1.45, 1.45),
            static_cast<double>(drone.yaw_rad), 0.0);
        pe_scene.camera->updateMatrixWorld(true);
      } else if (optiwand_camera_active) {
        // Step 15: the snake-cam probe owns the lens while deployed, so the view
        // slides under the door / around the corner the wand is threaded into.
        const shooter::gameplay::OptiwandState& wand = vertical_ctrl.state().optiwand;
        pe_scene.camera->position.set(wand.camera_eye.x, wand.camera_eye.y,
                                     wand.camera_eye.z);
        pe_scene.camera->rotation.order(fs::Euler::YXZ);
        pe_scene.camera->rotation.set(
            std::clamp(wand.camera_pitch_rad, -1.35, 1.35),
            wand.camera_yaw_rad, 0.0);
        pe_scene.camera->updateMatrixWorld(true);
      } else if (!dev_state.third_person) {
        // Recoil kick + explosion shake offsets on top of synced camera orientation.
        const double shake_sq = shake_trauma * shake_trauma;
        const double sh_yaw = 0.032 * shake_sq * std::sin(shake_clock_s * 41.3);
        const double sh_pitch = 0.028 * shake_sq * std::cos(shake_clock_s * 53.7);
        // Step 12: Q/E lean rolls and laterally offsets the first-person eye so the
        // operator peeks around hard cover without exposing the whole hitbox.
        const shooter::gameplay::TacticalMovementState& tm = tactical_move.state();
        // Step 14: the context auto-peek adds its own sill rise / corner shift and
        // lean roll on top of the manual Q/E lean instead of replacing it.
        const shooter::gameplay::CoverApertureCombatState& cov = cover_ctrl.state();
        const shooter::Vec3 peek_offset = cov.peek_eye_offset;
        const double sh_roll = 0.025 * shake_sq * std::sin(shake_clock_s * 37.1) +
                               dev_fp_camera_roll_rad + tm.lean_roll_rad +
                               cov.peek_lean_roll_rad;
        const double total_yaw = static_cast<double>(yaw_rad) + recoil_yaw_rad + sh_yaw;
        const double total_pitch = std::clamp(
            static_cast<double>(pitch_rad) + recoil_pitch_rad + sh_pitch, -1.50, 1.50);
        pe_scene.camera->rotation.order(fs::Euler::YXZ);
        pe_scene.camera->rotation.set(total_pitch, total_yaw, sh_roll);
        pe_scene.camera->position.x += tm.lean_eye_offset.x + peek_offset.x;
        pe_scene.camera->position.y += dev_fp_camera_dip_m + tm.lean_eye_offset.y +
                                      peek_offset.y;
        pe_scene.camera->position.z += tm.lean_eye_offset.z + peek_offset.z;
        pe_scene.camera->updateMatrixWorld(true);
      }
    }

    // Step 8: Day/Night sky dome follow and weapon-mounted flashlight spotlight.
    if (pe_scene.camera && pe_scene.scene) {
      const shooter::Vec3 ppos = getLocalPlayerPos();
      const fs::Vector3 player_pos_vec3(
          static_cast<float>(ppos.x),
          static_cast<float>(ppos.y),
          static_cast<float>(ppos.z));
      day_night.follow(*pe_scene.camera, player_pos_vec3);

      const fs::Vector3 eye(
          static_cast<float>(pe_scene.camera->position.x),
          static_cast<float>(pe_scene.camera->position.y),
          static_cast<float>(pe_scene.camera->position.z));
      const shooter::Vec3 cam_fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad),
          static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
      const fs::Vector3 fwd(
          static_cast<float>(cam_fwd.x),
          static_cast<float>(cam_fwd.y),
          static_cast<float>(cam_fwd.z));
      flashlight.update(eye, fwd, day_night.darkness());
    }

    // --- Step 11: dynamic weather, 3D interactive world, hazards, portals. ---
    stepStep11Systems(dt_s);

    pe_scene.syncObjectivesAndLoot(game_modes, loot_registry, sim_time_s);
    pe_scene.syncStep7WorldEffects(director, squad, tactical, sim_time_s);
    pe_scene.syncSafeZoneNpcs(npc_registry, sim_time_s);

    // Progressive Engine DebugDrawer: visualize NavMesh nodes, edges, and active bot paths when [H] debug is ON,
    // plus X-ray crimson Enemy ESP capsules through walls whenever Developer Mode ESP is enabled.
    if (pe_scene.scene) {
      const bool dev_esp_active = dev_state.enemy_esp;
      debug_drawer.setEnabled(show_hitboxes || dev_esp_active);
      if (show_hitboxes || dev_esp_active) {
        debug_drawer.beginFrame();
#if SH_HAS_PROGRESSIVE_ENGINE
        if (show_hitboxes && director.hasNavMesh()) {
          const auto& navmesh = director.navMesh();
          const auto& nav_nodes = navmesh.nodes();
          const fs::Color node_col(0.25, 0.88, 0.56);
          const fs::Color edge_col(0.20, 0.62, 0.44);
          const std::size_t max_vis_nodes = std::min<std::size_t>(nav_nodes.size(), 240u);
          for (std::size_t i = 0; i < max_vis_nodes; ++i) {
            const auto& n = nav_nodes[i];
            const fs::Vector3 p(n.position.x, n.position.y + 0.08, n.position.z);
            debug_drawer.addCross(p, 0.22, node_col, true);
            for (std::uint32_t nbr_id : n.neighbors) {
              if (static_cast<std::size_t>(nbr_id) <= i ||
                  static_cast<std::size_t>(nbr_id) >= nav_nodes.size()) {
                continue;
              }
              if (nbr_id >= max_vis_nodes) {
                continue;
              }
              const auto& nb = nav_nodes[nbr_id];
              const fs::Vector3 q(nb.position.x, nb.position.y + 0.08, nb.position.z);
              debug_drawer.addLine(p, q, edge_col, true);
            }
          }
          const fs::Color path_col(0.98, 0.80, 0.22);
          const shooter::Vec3 player_pos_now = getLocalPlayerPos();
          for (const auto& slot : server.players()) {
            if (slot.character.entity_id == local_player_id || !slot.character.alive) {
              continue;
            }
            std::vector<shooter::Vec3> wps;
            if (director.findNavPath(slot.character.position, player_pos_now, wps) &&
                wps.size() >= 2u) {
              std::vector<fs::Vector3> pe_wps;
              pe_wps.reserve(wps.size());
              for (const auto& w : wps) {
                pe_wps.emplace_back(w.x, w.y, w.z);
              }
              debug_drawer.addPath(pe_wps, path_col, 0.16, true);
            }
          }
        }
#endif
        queueEnemyEspCapsules();
        debug_drawer.flush();
      } else if (debug_drawer.isEnabled()) {
        debug_drawer.beginFrame();
        debug_drawer.flush();
      }
    }

    // First-person 3D weapon viewmodel rig update.
    if (pe_scene.camera && pe_scene.scene) {
      shooter::render::WeaponViewmodelState wm_state{};
      const bool has_scope_att = std::find(
          inventory.primary_attachments.begin(),
          inventory.primary_attachments.end(),
          shooter::gameplay::AttachmentKind::Scope4x) != inventory.primary_attachments.end();
      const bool has_supp_att = std::find(
          inventory.primary_attachments.begin(),
          inventory.primary_attachments.end(),
          shooter::gameplay::AttachmentKind::Suppressor) != inventory.primary_attachments.end();
      const bool has_reddot_att = std::find(
          inventory.primary_attachments.begin(),
          inventory.primary_attachments.end(),
          shooter::gameplay::AttachmentKind::RedDotOptic) != inventory.primary_attachments.end();
      const bool has_grip_att = std::find(
          inventory.primary_attachments.begin(),
          inventory.primary_attachments.end(),
          shooter::gameplay::AttachmentKind::VerticalGrip) != inventory.primary_attachments.end();
      const bool has_extmag_att = std::find(
          inventory.primary_attachments.begin(),
          inventory.primary_attachments.end(),
          shooter::gameplay::AttachmentKind::ExtendedMag) != inventory.primary_attachments.end();
      const bool has_laser_att =
          active_loadout_mods.has_laser_sight ||
          std::find(inventory.primary_attachments.begin(),
                    inventory.primary_attachments.end(),
                    shooter::gameplay::AttachmentKind::LaserSight) !=
              inventory.primary_attachments.end();

      // Compute exact BVH raycast distance from eye along aim direction for the 3D laser beam.
      double laser_len_m = 60.0;
      if (pe_scene.camera) {
        const shooter::Vec3 eye_pos{
            pe_scene.camera->position.x,
            pe_scene.camera->position.y,
            pe_scene.camera->position.z};
        const shooter::Vec3 aim_dir = shooter::lookDirection(
            static_cast<double>(yaw_rad) + recoil_yaw_rad,
            std::clamp(static_cast<double>(pitch_rad) + recoil_pitch_rad, -1.45, 1.45));
        shooter::RayQuery rq{};
        rq.origin = eye_pos;
        rq.dir = aim_dir;
        rq.t_min = 0.0;
        rq.t_max = 80.0;
        rq.layer_mask = shooter::CollisionLayer::kAll;
        const shooter::RayHit hit = bvh.raycast(rq);
        if (hit.hit && hit.t > 0.2) {
          laser_len_m = std::clamp(hit.t, 0.3, 80.0);
        }
      }

      wm_state.ads_alpha = ads_alpha;
      wm_state.in_safe_zone = hud_state.in_safe_zone;
      wm_state.has_scope_4x = has_scope_att;
      wm_state.has_red_dot = has_reddot_att;
      wm_state.has_suppressor = has_supp_att;
      wm_state.has_vertical_grip = has_grip_att;
      wm_state.has_ext_mag = has_extmag_att;
      wm_state.has_laser_sight = has_laser_att;
      wm_state.laser_enabled = laser_enabled && has_laser_att;
      wm_state.laser_beam_length_m = laser_len_m;
      // Step 10: hide the first-person viewmodel whenever the 4x scope lens OR the
      // third-person inspection camera takes over the view.
      // Step 13: the FPV drone feed also owns the camera, so the operator weapon
      // must never float inside the downlink frame.
      wm_state.hide_for_scope_overlay = hud_state.scope_4x_overlay ||
                                        dev_state.third_person ||
                                        flyingDroneCamera() ||
                                        gadgets.binoculars().active;
      // Step 11: the 3D Gunsmith workbench orbits the live weapon model in place.
      wm_state.gunsmith_inspect = gunsmith_inspect.active;
      if (gunsmith_inspect.active) {
        wm_state.inspect_yaw_rad = gunsmith_inspect.orbit_yaw_rad;
        wm_state.inspect_pitch_rad = gunsmith_inspect.orbit_pitch_rad;
        wm_state.inspect_zoom = gunsmith_inspect.zoom;
      }
      if (active_ws_ptr != nullptr) {
        wm_state.weapon_id = active_ws_ptr->weapon_id;
        wm_state.reload_progress =
            (active_ws_ptr->phase == shooter::weapons::WeaponPhase::ReloadingTactical ||
             active_ws_ptr->phase == shooter::weapons::WeaponPhase::ReloadingEmpty)
                ? std::clamp(1.0 - active_ws_ptr->phase_timer_s / 2.0, 0.0, 1.0)
                : 0.0;
        wm_state.bolt_cycle_progress = active_ws_ptr->bolt_cycle_progress;
        wm_state.jam_clear_progress =
            (active_ws_ptr->phase == shooter::weapons::WeaponPhase::ClearingJam)
                ? std::clamp(1.0 - active_ws_ptr->phase_timer_s / 0.85, 0.0, 1.0)
                : 0.0;
        wm_state.has_round_in_chamber = active_ws_ptr->round_in_chamber;
        // Step 12 + 14: brace sway damping composes with the cover brace, so the
        // tighter of the bipod and the window-sill stabilizer wins.
        const double sway_mult = std::clamp(
            std::min(tactical_move.state().mount_sway_mult,
                     cover_ctrl.state().sway_mult),
            0.0, 1.0);
        wm_state.sway_yaw_rad = active_ws_ptr->sway_yaw_rad * sway_mult;
        wm_state.sway_pitch_rad = active_ws_ptr->sway_pitch_rad * sway_mult;
        wm_state.trigger_pulled =
            (active_ws_ptr->phase == shooter::weapons::WeaponPhase::Cycling ||
             active_ws_ptr->phase == shooter::weapons::WeaponPhase::BoltCycling);
      }
      wm_state.walk_bob_phase = sim_time_s * 7.5;
      // Step 14: close-wall barrel tuck, sill/corner bracing, and the blind-fire
      // thrust are fed straight from the cover controller.
      wm_state.wall_tuck_alpha =
          std::clamp(cover_ctrl.state().weapon_tuck_alpha, 0.0, 1.0);
      wm_state.blind_fire_active = cover_ctrl.state().blind_fire_active;
      wm_state.blind_fire_side = cover_ctrl.state().blind_fire_side;
      wm_state.cover_braced = cover_ctrl.state().cover_braced;
      wm_state.move_speed_norm = static_cast<double>(action_map.axis("move_y")) != 0.0 ||
                                         static_cast<double>(action_map.axis("move_x")) != 0.0
                                     ? 0.7
                                     : 0.0;
      // Step 15: 45-degree canted roll, suppressor/barrel thermal glow, and the
      // one-handed pistol/SMG posture while descending a zipline.
      wm_state.canted_alpha = std::clamp(optics_ctrl.state().canted_alpha, 0.0, 1.0);
      wm_state.barrel_heat = std::clamp(optics_ctrl.state().barrel_heat, 0.0, 1.0);
      wm_state.one_handed_ride = hud_state.one_handed_zipline;
      viewmodel.update(*pe_scene.camera, wm_state, dt_s);
      if (wm_state.trigger_pulled) {
        // Step 12: a braced weapon/bipod cuts camera recoil kick by ~65%.
        // Step 14: an auto-stabilized window sill / corner brace cuts it further,
        // so the two reductions compose through the tighter of the two.
        const double mount_mult = std::clamp(
            std::min(tactical_move.state().mount_recoil_mult,
                     cover_ctrl.state().recoil_mult),
            0.0, 1.0);
        recoil_pitch_rad += viewmodel.cameraPunchPitchRad() * 0.35 * mount_mult;
        recoil_yaw_rad +=
            viewmodel.cameraPunchRollRad() * 0.18 * mount_mult;
      }
    }

    pe_scene.vfx.step(dt_s);
    pe_scene.vfx.syncToScene();

    if (audio && audio->initialized() && pe_scene.camera) {
      fs::audio::Listener3D listener{};
      listener.position = fs::Vector3(pe_scene.camera->position.x,
                                      pe_scene.camera->position.y,
                                      pe_scene.camera->position.z);
      listener.forward = fs::Vector3(0.0, 0.0, -1.0);
      pe_scene.camera->getWorldDirection(listener.forward);
      listener.up = fs::Vector3(0.0, 1.0, 0.0);
      audio->setListener(listener);
      audio->updateAll();
    }

    // Step 12: wetness, acoustic zone, footsteps, and post-FX channels per frame.
    stepStep12Systems(dt_s);

    // Step 13: gadgets, allied squadmate, market drift, and LOD streaming.
    stepStep13Systems(dt_s);
    // Step 13: live 10 Hz replay recording, or playback that owns the camera.
    stepReplaySystem(dt_s);

    if (pe_scene.scene && pe_scene.camera) {
      if (postfx_ctrl.giPipelineEnabled()) {
        // HDR scene -> GTAO/SSGI -> bilateral denoise -> bloom -> ACES + FXAA.
        const double sun_elev_rad = day_night.sunElevationDeg() * (kPi / 180.0);
        const double sun_azim_rad = day_night.sunAzimuthDeg() * (kPi / 180.0);
        const fs::Vector3 sun_dir(
            std::sin(sun_azim_rad) * std::cos(sun_elev_rad),
            std::sin(sun_elev_rad),
            -std::cos(sun_azim_rad) * std::cos(sun_elev_rad));
        const double sun_intensity =
            std::clamp(1.35 * (1.0 - 0.75 * day_night.darkness()), 0.10, 1.60);
        gi_pipeline.render(renderer, *pe_scene.scene, *pe_scene.camera, sun_dir,
                           fs::Color(1.0, 0.96, 0.90), sun_intensity);
      } else {
        // Stock CLASSIC preset: zero offscreen passes, bit-identical direct render.
        gi_pipeline.dispose();
        renderer.render(*pe_scene.scene, *pe_scene.camera);
      }
    }

    // Step 14: the camera is final for this frame now, so the bore marker lands
    // on the exact sill/jamb pixel the barrel is actually buried in.
    refreshBoreBlockProjection();
    updateHudState(dt_s);

    title_timer_s += dt_s;
    if (title_timer_s >= 0.20) {
      title_timer_s = 0.0;
      updateTitle();
    }

    fs::plat::requestAnimationFrame([this](double next_ms) { onFrame(next_ms); });
  }
};

}  // namespace

int main(int argc, char** argv) {
  std::string glb_path;
  std::string connect_addr;
  int headless_frames = 0;
  bool use_parkhaus = false;
  bool use_baunatal = false;
  bool use_biome_world = false;
  bool use_dungeon = false;
  std::uint32_t dungeon_floor_arg = 1u;
  std::string dungeon_key_arg = "deep_rift";
  std::string dungeon_tier_arg = "normal";
  std::string season_arg = "spring";
  std::string mode_arg = "domination";
  std::string mod_path;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--glb" && i + 1 < argc) {
      glb_path = argv[++i];
    } else if (arg == "--connect" && i + 1 < argc) {
      connect_addr = argv[++i];
    } else if (arg == "--headless-frames" && i + 1 < argc) {
      headless_frames = std::atoi(argv[++i]);
    } else if (arg == "--map" && i + 1 < argc) {
      const std::string map_arg = argv[++i];
      if (map_arg == "dungeon") {
        use_dungeon = true;
      } else if (map_arg == "world" || map_arg == "biomes") {
        use_biome_world = true;
      } else if (map_arg == "baunatal") {
        use_parkhaus = true;
        use_baunatal = true;
      } else if (map_arg == "parkhaus") {
        use_parkhaus = true;
      }
    } else if (arg == "--floor" && i + 1 < argc) {
      const int f = std::atoi(argv[++i]);
      if (f >= 1 && f <= 8) {
        dungeon_floor_arg = static_cast<std::uint32_t>(f);
      }
    } else if (arg == "--dungeon" && i + 1 < argc) {
      dungeon_key_arg = argv[++i];
      use_dungeon = true;
    } else if (arg == "--tier" && i + 1 < argc) {
      dungeon_tier_arg = argv[++i];
    } else if (arg == "--season" && i + 1 < argc) {
      season_arg = argv[++i];
    } else if (arg == "--parkhaus") {
      use_parkhaus = true;
    } else if (arg == "--baunatal") {
      use_parkhaus = true;
      use_baunatal = true;
    } else if (arg == "--mode" && i + 1 < argc) {
      mode_arg = argv[++i];
    } else if (arg == "--mod" && i + 1 < argc) {
      mod_path = argv[++i];
    } else if (arg == "--help" || arg == "-h") {
      std::printf(
          "Usage: sh_sandbox [--glb <path.glb>] [--map range|parkhaus|baunatal|world|biomes]\n"
          "                  [--season spring|summer|autumn|winter] [--parkhaus] [--baunatal]\n"
          "                  [--mode domination|extraction] [--mod <path.json>]\n"
          "                  [--connect <host:port>] [--headless-frames N]\n");
      return 0;
    }
  }
  if (use_biome_world || use_dungeon) {
    // The biome world and subterranean dungeon own their own geometry, so building flags yield.
    use_parkhaus = false;
    use_baunatal = false;
  }

  const bool headless_mode = (headless_frames > 0);
  // Step 12: any authored `.glb` building can replace the built-in arena. The bytes
  // are ingested by `buildBaunatalParkhausArenaFromFile`, which auto-discovers
  // walkable floor bands, a clear spawn, a rooftop overlook, and cover positions.
  const bool use_custom_glb = !glb_path.empty();

  auto app = std::make_unique<SandboxApp>();
  app->use_parkhaus = !use_biome_world && (use_parkhaus || use_custom_glb);
  app->use_baunatal = use_baunatal;
  app->use_custom_glb = use_custom_glb;
  app->launched_glb_name =
      use_custom_glb && !use_biome_world
          ? std::filesystem::path(glb_path).filename().string()
          : std::string();
  app->initial_mode = (mode_arg == "extraction")
                          ? shooter::gameplay::GameModeKind::Extraction
                          : shooter::gameplay::GameModeKind::Domination;

  shooter::ArenaGeometrySpec spec{};
  // Shared metadata projection out of a generated / ingested building arena.
  auto applyParkhausSpec = [&spec](const shooter::spatial::ParkhausArenaInfo& info) {
    spec.bvh_triangle_count = info.bvh_triangle_count;
    spec.pe_static_mesh_count = info.static_mesh_count;
    spec.glb_loaded = true;
    spec.glb_triangle_count = info.bvh_triangle_count;
    spec.player_spawn_pos = info.player_spawn;
    if (!info.bot_spawns.empty()) {
      spec.bot_patrol_20m_a = info.bot_spawns[0];
      spec.bot_patrol_20m_b = info.bot_spawns[
          std::min<std::size_t>(1u, info.bot_spawns.size() - 1u)];
    }
    if (info.bot_spawns.size() >= 4u) {
      spec.bot_patrol_40m_a = info.bot_spawns[2];
      spec.bot_patrol_40m_b = info.bot_spawns[3];
    }
    if (info.bot_spawns.size() >= 6u) {
      spec.bot_patrol_65m_a = info.bot_spawns[4];
      spec.bot_patrol_65m_b = info.bot_spawns[5];
    }
    if (shooter::distance(spec.bot_patrol_20m_a, spec.bot_patrol_20m_b) < 1.0) {
      spec.bot_patrol_20m_b = spec.bot_patrol_20m_a + shooter::Vec3{2.4, 0.0, 0.0};
    }
    if (shooter::distance(spec.bot_patrol_40m_a, spec.bot_patrol_40m_b) < 1.0) {
      spec.bot_patrol_40m_b = spec.bot_patrol_40m_a + shooter::Vec3{2.4, 0.0, 0.0};
    }
    if (shooter::distance(spec.bot_patrol_65m_a, spec.bot_patrol_65m_b) < 1.0) {
      spec.bot_patrol_65m_b = spec.bot_patrol_65m_a + shooter::Vec3{2.4, 0.0, 0.0};
    }
  };

  if (use_dungeon) {
    auto tier = shooter::gameplay::DungeonDifficultyTier::Normal;
    if (dungeon_tier_arg == "hard") {
      tier = shooter::gameplay::DungeonDifficultyTier::Hard;
    } else if (dungeon_tier_arg == "surge" || dungeon_tier_arg == "anomaly_surge") {
      tier = shooter::gameplay::DungeonDifficultyTier::AnomalySurge;
    }
    app->setupDungeonMap(dungeon_floor_arg, dungeon_key_arg, tier);
    if (const auto* fl = app->dungeon_sys.currentFloor()) {
      spec.player_spawn_pos = fl->spawn_pos;
    }
    spec.arena_half_extent_m = 48.0;
    spec.bvh_triangle_count = app->bvh.triangles().size();
    spec.pe_static_mesh_count = app->pe_scene.dungeon_renderer.stats().static_arch_mesh_count;
  } else if (use_biome_world) {
    // Step 17: open-world biomes, seasons and the playable Deep Rift Chasm.
    app->setupBiomeWorldMap();
    app->applyInitialBiomeSeason(season_arg);
    spec.player_spawn_pos = app->biome_world.villageSpawnPos();
    spec.arena_half_extent_m = 120.0;
    spec.bvh_triangle_count = app->bvh.triangles().size();
    spec.pe_static_mesh_count = app->bvh.triangles().size();
    spec.bot_patrol_20m_a = {-8.0, 0.0, 56.0};
    spec.bot_patrol_20m_b = {8.0, 0.0, 56.0};
    spec.bot_patrol_40m_a = {-48.0, 0.0, 58.0};
    spec.bot_patrol_40m_b = {-40.0, 0.0, 58.0};
    spec.bot_patrol_65m_a = {-64.0, 0.0, -50.0};
    spec.bot_patrol_65m_b = {-72.0, 0.0, -56.0};
  } else if (use_baunatal) {
    std::string baunatal_path;
#ifdef SH_SOURCE_DIR
    baunatal_path =
        std::string(SH_SOURCE_DIR) + "/assets/models/bz_zob_parkhaus_interior.glb";
#endif
    app->parkhaus_info = shooter::spatial::buildBaunatalParkhausArenaFromFile(
        app->bvh, &app->pe_scene, baunatal_path);
    applyParkhausSpec(app->parkhaus_info);
  } else if (use_custom_glb) {
    app->parkhaus_info = shooter::spatial::buildBaunatalParkhausArenaFromFile(
        app->bvh, &app->pe_scene, glb_path);
    applyParkhausSpec(app->parkhaus_info);
    std::printf("[sh_sandbox] --glb '%s': floors=%zu spawn=(%.2f, %.2f, %.2f)\n",
                glb_path.c_str(), app->parkhaus_info.floor_y_m.size(),
                app->parkhaus_info.player_spawn.x,
                app->parkhaus_info.player_spawn.y,
                app->parkhaus_info.player_spawn.z);
  } else if (use_parkhaus) {
    app->parkhaus_info =
        shooter::spatial::buildParkhausArena(app->bvh, &app->pe_scene);
    applyParkhausSpec(app->parkhaus_info);
  } else {
    spec = shooter::buildMultiStoryRangeArena(app->bvh, &app->pe_scene, glb_path);
  }
  std::printf(
      "[sh_sandbox] arena ready (%s): bvh_tris=%zu static_meshes=%zu glb_loaded=%d glb_tris=%zu\n",
      use_biome_world
          ? "world-biomes"
          : (use_baunatal ? "baunatal"
                          : (use_custom_glb ? "custom-glb"
                                            : (use_parkhaus ? "parkhaus" : "range"))),
      spec.bvh_triangle_count,
      spec.pe_static_mesh_count,
      spec.glb_loaded ? 1 : 0,
      spec.glb_triangle_count);

  fs::sdl::Options sdl_opts{};
  sdl_opts.title = "Progressive Engine Shooter Sandbox";
  sdl_opts.width = 1280;
  sdl_opts.height = 720;
  sdl_opts.vsync = true;
  sdl_opts.audio = !headless_mode;

  std::string why;
  if (!fs::sdl::open(sdl_opts, &why)) {
    std::fprintf(stderr, "[sh_sandbox] failed to open SDL3 window: %s\n", why.c_str());
    return 1;
  }

  app->canvas = fs::dom::el("canvas");
  app->canvas.id("view");
  fs::sdl::attach(app->canvas);

  if (!app->renderer.init()) {
    std::fprintf(stderr, "[sh_sandbox] Renderer::init() failed\n");
    fs::sdl::close();
    return 1;
  }
  app->renderer.toneMapping = true;
  app->renderer.toneMappingExposure = 0.85;
  app->renderer.shadowMap.enabled = true;
  app->renderer.shadowMap.every = 2;
  app->resizeRenderer();
  app->initLoadAssets();

  // Step 17: attach the biome atmosphere once the SDL renderer is live, so the
  // pooled particle/arc mesh is built against a real GL context.
  if (app->is_biome_world_map) {
    app->pe_scene.initBiomeAtmosphere(app->biome_world);
  }

  if (!headless_mode) {
    auto audio_engine = std::make_unique<fs::audio::SpatialAudioEngine>();
    if (audio_engine->init()) {
      audio_engine->registerDefaultCombatClips();
      app->audio = std::move(audio_engine);
    }
    app->hud.installSdlOverlay();
  }

  app->setupInputActionMap();
  app->applyAttachmentPreset(0);
  app->initBackpackSlots();
  app->rebuildPrimarySpecFromInventory();
  if (!mod_path.empty()) {
    shooter::gameplay::ModPack loaded_pack{};
    std::string mod_why;
    if (shooter::gameplay::ModPackLoader::loadFromFile(mod_path, loaded_pack, &mod_why)) {
      app->active_mod_pack = std::move(loaded_pack);
      std::printf("[sh_sandbox] loaded mod pack '%s' v%s (weapons=%zu loot=%zu)\n",
                  app->active_mod_pack.pack_id.c_str(),
                  app->active_mod_pack.version.c_str(),
                  app->active_mod_pack.weapons.size(),
                  app->active_mod_pack.loot_table.size());
    } else {
      std::fprintf(stderr, "[sh_sandbox] mod pack load failed (%s); using default pack\n",
                   mod_why.c_str());
      app->active_mod_pack = shooter::gameplay::ModPackLoader::makeDefaultPack();
    }
  } else {
    app->active_mod_pack = shooter::gameplay::ModPackLoader::makeDefaultPack();
  }
  app->populateArenaGameplayData();

  if (!connect_addr.empty()) {
    shooter::net::UdpEndpoint ep{};
    if (!shooter::net::parseUdpEndpoint(connect_addr, ep)) {
      std::fprintf(stderr, "[sh_sandbox] invalid --connect endpoint: %s\n",
                   connect_addr.c_str());
      if (!headless_mode) {
        app->hud.uninstallSdlOverlay();
      }
      fs::sdl::close();
      return 1;
    }
    std::string conn_why;
    app->udp_client = std::make_unique<shooter::net::UdpShooterClient>();
    if (!app->udp_client->connect(ep, 0, &conn_why)) {
      std::fprintf(stderr, "[sh_sandbox] failed to connect to %s: %s\n",
                   connect_addr.c_str(), conn_why.c_str());
      if (!headless_mode) {
        app->hud.uninstallSdlOverlay();
      }
      fs::sdl::close();
      return 1;
    }
    std::printf("[sh_sandbox] connecting via UDP to %s\n",
                shooter::net::formatUdpEndpoint(ep).c_str());
    app->spawn_safe_pos = spec.player_spawn_pos;
    app->setupWorldCombatDirector(spec.player_spawn_pos, spec);
    app->setupStep10Systems(spec.player_spawn_pos);
    app->setupStep8Systems(spec.player_spawn_pos, app->loot_drop_positions);
    app->setupStep9Systems(spec.player_spawn_pos);
    app->setupStep11Systems(spec.player_spawn_pos);
    app->setupStep12Systems(spec.player_spawn_pos);
    app->setupStep13Systems(spec.player_spawn_pos);
  } else {
    app->server.setWorldBvh(&app->bvh);
    app->server.setImpactBallistics(&app->ballistics_adapter);
    app->server.setCharacterProxy(&app->rig_adapter);
    app->server.setLagCompensationEnabled(true);
    app->local_player_id = app->server.spawnPlayer(spec.player_spawn_pos, 0);
    app->server.spawnPatrolBot(spec.bot_patrol_20m_a, spec.bot_patrol_20m_b, 3.2, 1);
    app->server.spawnPatrolBot(spec.bot_patrol_40m_a, spec.bot_patrol_40m_b, 4.0, 1);
    app->server.spawnPatrolBot(spec.bot_patrol_65m_a, spec.bot_patrol_65m_b, 4.8, 1);
    // Configure local player 3-slot weapon loadout:
    // slot 1 = Poly Haven Bolt-Action 7.62x54R, slot 2 = Carbine 5.56, slot 3 = Pistol 9mm.
    for (auto& slot : app->server.playersMut()) {
      if (slot.character.entity_id != app->local_player_id) {
        continue;
      }
      slot.primary_weapon = shooter::weapons::makeInitialWeaponState(
          shooter::weapons::presetBoltRifle762(), 40);
      slot.secondary_weapon = shooter::weapons::makeInitialWeaponState(
          shooter::weapons::presetCarbine556(), 120);
      slot.active_slot = 0;
      break;
    }
    app->cached_carbine_weapon = shooter::weapons::makeInitialWeaponState(
        shooter::weapons::presetCarbine556(), 120);
    app->cached_pistol_weapon = shooter::weapons::makeInitialWeaponState(
        shooter::weapons::presetPistol9mm(), 60);
    app->cache_initialized = true;
    app->client.init(app->local_player_id, spec.player_spawn_pos);
    shooter::net::InterpolatorConfig interp_cfg{};
    app->interpolator.configure(interp_cfg);
    app->interpolator.clear();
    app->setupSquadRoster(spec.player_spawn_pos);
    app->configureNetworkLatency(0);
    app->initALife(spec);
    app->setupWorldCombatDirector(spec.player_spawn_pos, spec);
    app->setupStep10Systems(spec.player_spawn_pos);
    app->setupStep8Systems(spec.player_spawn_pos, app->loot_drop_positions);
    app->setupStep9Systems(spec.player_spawn_pos);
    app->setupStep11Systems(spec.player_spawn_pos);
    app->setupStep12Systems(spec.player_spawn_pos);
    app->setupStep13Systems(spec.player_spawn_pos);
  }

  app->attachInputHandlers();
  if (app->udp_client) {
    app->pe_scene.syncFromRemoteEntities(
        app->udp_client->predicted(), &app->bvh, app->show_hitboxes, 0.0);
  } else {
    app->pe_scene.syncFromWorld(app->server, app->client, app->show_hitboxes, 0.0);
  }
  app->pe_scene.syncObjectivesAndLoot(app->game_modes, app->loot_registry, 0.0);
  app->pe_scene.syncStep7WorldEffects(app->director, app->squad, app->tactical, 0.0);
  app->pe_scene.syncSafeZoneNpcs(app->npc_registry, 0.0);
  app->updateHudState(0.0);

  fs::plat::requestAnimationFrame([app_ptr = app.get()](double now_ms) {
    app_ptr->onFrame(now_ms);
  });

  int frames_run = 0;
  while (!app->escape_requested) {
    if (!fs::sdl::frame()) {
      break;
    }
    ++frames_run;
    if (headless_frames > 0 && frames_run >= headless_frames) {
      break;
    }
  }

  std::printf(
      "[sh_sandbox] exited cleanly after %d frames (sim_tick=%u, impacts=%zu, char_hits=%zu, detonations=%zu)\n",
      frames_run,
      app->sim_tick - 1,
      app->total_impacts,
      app->total_character_hits,
      app->total_detonations);

  if (app->udp_client) {
    app->udp_client->disconnect();
  }
  if (!headless_mode) {
    app->hud.uninstallSdlOverlay();
  }
  if (app->audio) {
    app->audio->shutdown();
  }
  fs::sdl::close();
  return 0;
}

#else

int main() {
  shooter::spatial::Bvh3D bvh;
  const shooter::ArenaGeometrySpec spec =
      shooter::buildMultiStoryRangeArena(bvh, nullptr, "");
  std::printf("[sh_sandbox] built without Progressive Engine (bvh_tris=%zu)\n",
              spec.bvh_triangle_count);
  return 0;
}

#endif
