// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__EMSCRIPTEN__) && __has_include(<emscripten.h>)
#include <emscripten.h>
#define SH_WASM_EXPORT extern "C" EMSCRIPTEN_KEEPALIVE
#define SH_HAS_EMSCRIPTEN_BRIDGE 1
#else
// Host syntax checks (`g++-14 -D__EMSCRIPTEN__`) have no Emscripten SDK
// installed, so the export macro becomes plain C linkage without the
// keepalive attribute and the file still compiles cleanly.
#define SH_WASM_EXPORT extern "C"
#define SH_HAS_EMSCRIPTEN_BRIDGE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "adapters/ecosystem_bridges.hpp"
#include "ai/tactical_ai_alife.hpp"
#include "audio/spatial3d.h"
#include "engine/atmosphere.h"
#include "engine/debug_draw.h"
#include "engine/engine.h"
#include "engine/lighting_gi.h"
#include "engine/renderer.h"
#include "engine/surface_fx.h"
#include "engine/weather.h"
#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/cover_and_aperture.hpp"
#include "gameplay/dev_sandbox_and_anim.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "gameplay/hideout_craft_market.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/map_editor_and_gunsmith.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/mod_pack.hpp"
#include "gameplay/online_raid_ux.hpp"
#include "gameplay/optics_and_ballistics2.hpp"
#include "gameplay/quests_and_factions.hpp"
#include "gameplay/respawn_and_stealth.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "gameplay/security_and_events.hpp"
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
#include "net/sim_loopback.hpp"
#include "net/ws_bridge.hpp"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/glhost.h"
#include "platform/plat.h"
#include "render/biome_world_builder.hpp"
#include "render/combat_hud.hpp"
#include "render/third_person_rig.hpp"
#include "render/weapon_viewmodel.hpp"
#include "render/wildlife_3d_renderer.hpp"
#include "spatial/parkhaus_glb.hpp"
#include "spatial/portal_culler.h"

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPlateActionDurationS = 1.8;
constexpr double kMedkitActionDurationS = 2.5;
constexpr double kSmokeCooldownS = 2.5;
constexpr double kFlashCooldownS = 2.0;
// Step 18: natural-wildlife tuning shared by the shot, blast and optic paths.
constexpr double kWildlifeShotRangeM = 220.0;
constexpr double kWildlifeOpticHalfAngleRad = 0.30;
constexpr double kWildlifeKnockbackScale = 0.11;
constexpr double kWildlifeSpawnSafeZoneM = 9.0;
// Distinct high object ids so Step-10 vault fences can be stripped from the BVH safely.
constexpr shooter::EntityId kDevFenceObjectIdA = 0x5F10DE01ULL;
constexpr shooter::EntityId kDevFenceObjectIdB = 0x5F10DE02ULL;

// Step-11 editor-created vault fences occupy their own object id band.
constexpr shooter::EntityId kEditorFenceFirstObjectId = 0x5F11E001ULL;
constexpr shooter::EntityId kEditorFenceLastObjectId = 0x5F11EFFFULL;
constexpr const char* kEditorStorageKey = "shooter_custom_scenario_json";
// Compact single-line share payload kept beside the pretty JSON so the
// collapsible web menu can restore the scenario after a page refresh.
constexpr const char* kEditorCompactStorageKey = "shooter_scenario_json";
// Step 13: persistent Fighter Profile payload shared with the web frontend, so
// level, XP, kills, stash credits, hideout upgrades and the Killhouse record
// survive a browser refresh.
constexpr const char* kFighterProfileStorageKey = "shooter_fighter_profile";

bool isEditorFenceObjectId(shooter::EntityId id) noexcept {
  return id >= kEditorFenceFirstObjectId && id <= kEditorFenceLastObjectId;
}

bool isVaultFenceObjectId(shooter::EntityId id) noexcept {
  return id == kDevFenceObjectIdA || id == kDevFenceObjectIdB ||
         isEditorFenceObjectId(id);
}

// Step-14 tactical concrete window frames occupy object id band 9400..9999.
constexpr shooter::EntityId kTacticalWindowBaseObjectId = 9400ULL;
constexpr shooter::EntityId kTacticalWindowMaxObjectId = 9999ULL;

bool isTacticalWindowObjectId(shooter::EntityId id) noexcept {
  return id >= kTacticalWindowBaseObjectId && id <= kTacticalWindowMaxObjectId;
}

/** Split the Scenario Editor footer row into EXPORT JSON / IMPORT JSON halves. */
struct MapEditorFooterRects {
  shooter::render::HudRect export_json{};
  shooter::render::HudRect import_json{};
};

MapEditorFooterRects splitMapEditorFooter(
    const shooter::render::MapEditorLayout& layout) {
  MapEditorFooterRects out{};
  const shooter::render::HudRect& row = layout.btn_export_json;
  constexpr double kGap = 6.0;
  const double half_w = std::max(1.0, (row.w - kGap) * 0.5);
  out.export_json = shooter::render::HudRect{row.x, row.y, half_w, row.h};
  out.import_json =
      shooter::render::HudRect{row.x + half_w + kGap, row.y, half_w, row.h};
  return out;
}

std::string fitTextLabel(const std::string& text, std::size_t max_chars) {
  if (text.size() <= max_chars) {
    return text;
  }
  if (max_chars <= 1u) {
    return text.substr(0, max_chars);
  }
  return text.substr(0, max_chars - 1u) + ".";
}

const char* compassCardinalLabel(int deg) noexcept {
  const int d = ((deg % 360) + 360) % 360;
  switch (d) {
    case 0:
      return "N";
    case 45:
      return "NE";
    case 90:
      return "E";
    case 135:
      return "SE";
    case 180:
      return "S";
    case 225:
      return "SW";
    case 270:
      return "W";
    case 315:
      return "NW";
    default:
      return "";
  }
}

double wrapHeadingDeg(double deg) noexcept {
  double h = std::fmod(deg, 360.0);
  if (h < 0.0) {
    h += 360.0;
  }
  return h;
}

double angleDiffDeg(double a_deg, double b_deg) noexcept {
  double d = std::fmod(a_deg - b_deg, 360.0);
  if (d > 180.0) {
    d -= 360.0;
  } else if (d < -180.0) {
    d += 360.0;
  }
  return d;
}

struct EntityHealthSnapshot {
  float health = 100.0f;
  float armor = 50.0f;
  bool alive = true;
};

int clampInt(int v, int lo, int hi) noexcept {
  return std::max(lo, std::min(hi, v));
}

std::string rgbaCss(int r, int g, int b, double a) {
  const double clamped_a = std::clamp(a, 0.0, 1.0);
  char buf[64];
  std::snprintf(buf,
                sizeof(buf),
                "rgba(%d, %d, %d, %.3f)",
                clampInt(r, 0, 255),
                clampInt(g, 0, 255),
                clampInt(b, 0, 255),
                clamped_a);
  return std::string(buf);
}

const char* fireModeLabel(shooter::weapons::FireMode mode) noexcept {
  switch (mode) {
    case shooter::weapons::FireMode::Semi:
      return "SEMI";
    case shooter::weapons::FireMode::Burst:
      return "BURST";
    case shooter::weapons::FireMode::Auto:
      return "AUTO";
  }
  return "AUTO";
}

const char* gunshotClipForWeapon(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 2:
    case 6:
      return "gunshot_pistol9mm";
    case 3:
    case 4:
    case 5:
    case 7:
      return "gunshot_dmr762";
    case 1:
    default:
      return "gunshot_carbine556";
  }
}

const shooter::weapons::WeaponSpec& weaponSpecForId(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 4:
      return shooter::weapons::presetBoltRifle762();
    case 2:
      return shooter::weapons::presetPistol9mm();
    case 3:
      return shooter::weapons::presetDmr762();
    case 5:
      return shooter::weapons::presetShotgun12g();
    case 6:
      return shooter::weapons::presetSmg9mm();
    case 7:
      return shooter::weapons::presetGrenadeLauncher40mm();
    case 1:
    default:
      return shooter::weapons::presetCarbine556();
  }
}

std::uint16_t initialReserveAmmoForWeapon(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 4:
      return 60;
    case 5:
      return 32;
    case 6:
      return 128;
    case 7:
      return 12;
    default:
      return 120;
  }
}

const char* weaponDisplayName(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 4:
      return "BOLT RIFLE 7.62";
    case 2:
      return "PISTOL 9MM";
    case 3:
      return "DMR 7.62";
    case 5:
      return "SHOTGUN 12G";
    case 6:
      return "SMG 9MM";
    case 7:
      return "40MM HE LAUNCHER";
    case 1:
    default:
      return "CARBINE 5.56";
  }
}

const char* weaponCaliberLabel(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 4:
      return "7.62x54R";
    case 2:
      return "9x19";
    case 3:
      return "7.62x51";
    case 5:
      return "12GA";
    case 6:
      return "9x19";
    case 7:
      return "40MM HE";
    case 1:
    default:
      return "5.56x45";
  }
}

const char* attachmentShortName(shooter::gameplay::AttachmentKind kind) noexcept {
  switch (kind) {
    case shooter::gameplay::AttachmentKind::Suppressor:
      return "SUPP";
    case shooter::gameplay::AttachmentKind::RedDotOptic:
      return "REDDOT";
    case shooter::gameplay::AttachmentKind::Scope4x:
      return "SCOPE4X";
    case shooter::gameplay::AttachmentKind::ExtendedMag:
      return "EXTMAG";
    case shooter::gameplay::AttachmentKind::VerticalGrip:
      return "GRIP";
    case shooter::gameplay::AttachmentKind::LaserSight:
      return "LASER";
    case shooter::gameplay::AttachmentKind::None:
    default:
      return "";
  }
}

std::string attachmentSummaryLabel(const std::vector<shooter::gameplay::AttachmentKind>& atts) {
  if (atts.empty()) {
    return "STOCK";
  }
  std::string out;
  for (std::size_t i = 0; i < atts.size(); ++i) {
    const char* name = attachmentShortName(atts[i]);
    if (name[0] == '\0') {
      continue;
    }
    if (!out.empty()) {
      out += "+";
    }
    out += name;
  }
  return out.empty() ? "STOCK" : out;
}

const char* lootIconKeyForKind(shooter::gameplay::LootItemKind kind, std::uint16_t subtype) noexcept {
  switch (kind) {
    case shooter::gameplay::LootItemKind::AmmoBox:
      return "ammo_box";
    case shooter::gameplay::LootItemKind::ArmorPlate:
      return "armor_plate";
    case shooter::gameplay::LootItemKind::Medkit:
      return "medical_box";
    case shooter::gameplay::LootItemKind::Attachment:
      switch (static_cast<shooter::gameplay::AttachmentKind>(subtype)) {
        case shooter::gameplay::AttachmentKind::Suppressor:
          return "suppressor";
        case shooter::gameplay::AttachmentKind::RedDotOptic:
          return "red_dot";
        case shooter::gameplay::AttachmentKind::Scope4x:
          return "scope_4x";
        case shooter::gameplay::AttachmentKind::ExtendedMag:
          return "ext_mag";
        case shooter::gameplay::AttachmentKind::VerticalGrip:
          return "vertical_grip";
        case shooter::gameplay::AttachmentKind::LaserSight:
          return "red_dot";
        case shooter::gameplay::AttachmentKind::None:
        default:
          return "scope_4x";
      }
    case shooter::gameplay::LootItemKind::ValuableIntel:
    default:
      return (subtype % 2u == 0u) ? "binoculars" : "old_gas_mask";
  }
}

bool isReloadingPhase(shooter::weapons::WeaponPhase phase,
                      double reload_progress) noexcept {
  return phase == shooter::weapons::WeaponPhase::ReloadingTactical ||
         phase == shooter::weapons::WeaponPhase::ReloadingEmpty ||
         reload_progress > 0.0;
}

int hexDigitValue(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

std::string urlDecode(const std::string& val) {
  std::string decoded;
  decoded.reserve(val.size());
  for (std::size_t i = 0; i < val.size(); ++i) {
    if (val[i] == '%' && i + 2 < val.size()) {
      const int hi = hexDigitValue(val[i + 1]);
      const int lo = hexDigitValue(val[i + 2]);
      if (hi >= 0 && lo >= 0) {
        decoded.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    } else if (val[i] == '+') {
      decoded.push_back(' ');
      continue;
    }
    decoded.push_back(val[i]);
  }
  return decoded;
}

std::string extractQueryParam(const std::string& search, const std::string& key) {
  std::string q = search;
  if (!q.empty() && q[0] == '?') {
    q.erase(0, 1);
  }
  std::size_t pos = 0;
  while (pos <= q.size()) {
    std::size_t amp = q.find('&', pos);
    if (amp == std::string::npos) {
      amp = q.size();
    }
    const std::string part = q.substr(pos, amp - pos);
    const std::size_t eq = part.find('=');
    if (eq != std::string::npos && part.substr(0, eq) == key) {
      return urlDecode(part.substr(eq + 1));
    }
    if (amp >= q.size()) {
      break;
    }
    pos = amp + 1;
  }
  return {};
}

std::string toLowerAscii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return s;
}

std::string toUpperAscii(std::string s) {
  for (char& c : s) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return s;
}

/** Step 17: maps a `?season=` token onto the four-season biome enum. */
bool parseSeasonParam(const std::string& param,
                      shooter::gameplay::SeasonKind* out) noexcept {
  if (out == nullptr) {
    return false;
  }
  if (param == "spring") {
    *out = shooter::gameplay::SeasonKind::Spring;
    return true;
  }
  if (param == "summer") {
    *out = shooter::gameplay::SeasonKind::Summer;
    return true;
  }
  if (param == "autumn" || param == "fall") {
    *out = shooter::gameplay::SeasonKind::Autumn;
    return true;
  }
  if (param == "winter") {
    *out = shooter::gameplay::SeasonKind::Winter;
    return true;
  }
  return false;
}

const char* attachmentLoadoutLabel(int idx) noexcept {
  switch (((idx % 4) + 4) % 4) {
    case 1:
      return "SUPP";
    case 2:
      return "SUPP + REDDOT + GRIP";
    case 3:
      return "SCOPE4X + EXTMAG + SUPP";
    case 0:
    default:
      return "STOCK";
  }
}

const char* timePresetLabel(fs::env::TimePreset preset) noexcept {
  switch (preset) {
    case fs::env::TimePreset::Dawn:
      return "DAWN";
    case fs::env::TimePreset::Noon:
      return "NOON";
    case fs::env::TimePreset::Dusk:
      return "DUSK";
    case fs::env::TimePreset::Night:
      return "NIGHT";
  }
  return "NOON";
}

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

fs::env::TimePreset timePresetFromParam(const std::string& param) {
  const std::string p = toLowerAscii(param);
  if (p == "dawn") {
    return fs::env::TimePreset::Dawn;
  }
  if (p == "dusk") {
    return fs::env::TimePreset::Dusk;
  }
  if (p == "night") {
    return fs::env::TimePreset::Night;
  }
  return fs::env::TimePreset::Noon;
}

shooter::gameplay::AmmoType nextAmmoType(shooter::gameplay::AmmoType cur) noexcept {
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

std::vector<shooter::gameplay::AttachmentKind> attachmentLoadoutList(int idx) {
  switch (((idx % 4) + 4) % 4) {
    case 1:
      return {shooter::gameplay::AttachmentKind::Suppressor};
    case 2:
      return {shooter::gameplay::AttachmentKind::Suppressor,
              shooter::gameplay::AttachmentKind::RedDotOptic,
              shooter::gameplay::AttachmentKind::VerticalGrip};
    case 3:
      return {shooter::gameplay::AttachmentKind::Scope4x,
              shooter::gameplay::AttachmentKind::ExtendedMag,
              shooter::gameplay::AttachmentKind::Suppressor};
    case 0:
    default:
      return {};
  }
}

struct WebShooterApp {
  shooter::spatial::Bvh3D bvh;
  shooter::ShooterPeScene pe_scene;
  shooter::net::AuthoritativeCellWorld server;
  shooter::net::PredictedClient client;
  shooter::net::LoopbackNetChannel c2s_channel;
  shooter::net::LoopbackNetChannel s2c_channel;
  std::unique_ptr<shooter::net::WsShooterClient> ws_client;
  std::string ws_url;
  bool ws_was_live = false;
  double ws_ping_timer_s = 0.0;
  std::vector<shooter::net::ServerCombatEventsPacket> pending_combat_events;

  // Step 4 / Step 5 bridges wired into the local authoritative cell world.
  shooter::adapters::CalibratedBallisticsAdapter ballistics_adapter;
  shooter::adapters::BodySimRigAdapter body_rig_adapter;

  // Step 5 gameplay state: input map, inventory, loot, modes, attachments.
  fs::input::ActionMap action_map;
  shooter::gameplay::PlayerInventory player_inventory;
  shooter::gameplay::WorldLootRegistry loot_registry;
  shooter::gameplay::GameModeController game_modes;
  shooter::gameplay::WeaponLoadoutModifiers attachment_mods{};
  shooter::weapons::WeaponSpec active_carbine_spec;
  shooter::weapons::WeaponSpec active_primary_spec;
  int attachment_loadout_index = 0;
  std::uint16_t primary_weapon_id = 4;
  bool has_scope_4x = false;
  bool has_suppressor = false;
  bool has_red_dot = false;
  bool has_vertical_grip = false;
  bool has_ext_mag = false;
  bool has_laser_sight = false;
  bool laser_enabled = false;

  // Step 7 state: articulated 3D weapon viewmodel, Safe Zone, tactical bots, barrels, stash.
  shooter::render::WeaponViewmodelRig weapon_viewmodel;
  std::unordered_map<std::string, fs::Image> hud_icons;
  shooter::gameplay::WorldCombatDirector director;
  shooter::gameplay::PlayerMatchStats match_stats;
  std::vector<shooter::gameplay::BarrelDetonationEvent> pending_barrel_blasts;
  std::vector<shooter::render::HudInventoryCell> backpack_attachments;
  std::vector<shooter::render::HudInventoryCell> backpack_loot;
  std::vector<shooter::render::HudInventoryCell> stash_cells_storage;
  std::uint32_t stash_credits = 0;
  std::uint32_t local_kills = 0;
  std::uint32_t local_deaths = 0;
  std::uint32_t local_headshots = 0;
  double respawn_timer_s = 0.0;
  bool was_local_alive = true;
  double walk_bob_phase = 0.0;
  double smooth_move_speed_norm = 0.0;
  double vm_lag_x = 0.0;
  double vm_lag_y = 0.0;
  shooter::weapons::WeaponPhase prev_local_weapon_phase = shooter::weapons::WeaponPhase::Ready;
  std::vector<shooter::weapons::WeaponPhase> prev_bot_phases;

  // Step 9 state: QuestJournal, Faction Reputation, Safe-Zone NPCs, and cached GLB/textures.
  shooter::gameplay::QuestJournal quest_journal;
  shooter::gameplay::FactionReputationTracker faction_rep;
  shooter::gameplay::SafeZoneNpcRegistry npc_registry;
  bool visit_upper_deck_recorded = false;
  struct CachedWorldTex {
    fs::Image img{};
    double repeat_u = 6.0;
    double repeat_v = 6.0;
  };
  std::unordered_map<std::string, CachedWorldTex> cached_world_textures;
  std::vector<std::uint8_t> cached_bolt_glb_bytes;

  // Step 10 state: Developer Sandbox Mode (God, ESP, 3P/Orbit, Anim, Holster Mounts).
  shooter::gameplay::DevSandboxState dev_state;
  shooter::gameplay::WeaponMountLoadout mount_loadout;
  shooter::gameplay::GroundWeaponRegistry ground_weapons;
  shooter::gameplay::PlayerActionAnimController action_anim;
  std::vector<shooter::gameplay::VaultableFence> vault_fences;
  shooter::render::ThirdPersonCharacterRig third_person_rig;
  fs::DebugDrawer debug_drawer;
  bool vault_override_active = false;
  shooter::Vec3 vault_override_pos{};
  double fp_cam_dip_m = 0.0;
  double fp_cam_roll_rad = 0.0;
  bool orbit_key_left = false;
  bool orbit_key_right = false;
  bool suppress_attach_cycle = false;
  bool space_vault_suppress = false;
  bool orbit_drag_active = false;
  double orbit_drag_last_x = 0.0;
  double third_person_sync_timer_s = 0.0;

  // Step 11 state: Dynamic Weather, Portal Occlusion Culling, Interactive Doors/Breakers/Hazards,
  // Wearable Gas Mask, 3D Gunsmith Inspect Workbench, Scenario Map Editor, and Live Chat.
  fs::env::DynamicWeather weather;
  fs::env::WeatherAudioEvent weather_audio{};
  fs::spatial::PortalCuller portal_culler;
  fs::spatial::PortalQueryResult portal_visibility{};
  shooter::gameplay::InteractiveWorldSystem interactive_world;
  shooter::gameplay::GasMaskState gas_mask;
  shooter::gameplay::HazardSampleResult last_hazard_sample{};
  bool was_in_hazard = false;
  bool mask_filter_warned = false;
  double hazard_pulse_phase_s = 0.0;
  float ws_hazard_health_debt = 0.0f;
  shooter::gameplay::GunsmithInspectState gunsmith_inspect;
  shooter::gameplay::ScenarioMapEditor map_editor;
  std::unordered_map<const fs::Light*, double> point_light_base_intensity;
  bool gunsmith_drag_active = false;
  double gunsmith_drag_last_x = 0.0;
  double gunsmith_drag_last_y = 0.0;
  bool map_editor_drag_active = false;
  double map_editor_drag_last_x = 0.0;
  double map_editor_drag_last_y = 0.0;
  std::unordered_map<std::uint32_t, shooter::EntityId> editor_bot_ids;
  int chat_channel = 0;
  std::string last_sent_chat_text;
  double last_sent_chat_time_s = -10.0;

  // Step 12 state: tactical movement (lean/prone/slide/mount/mag-check),
  // power-linked security cameras and auto turrets, dynamic raid events, PBR
  // surface wetness, Post-FX tiers, and Combat Audio 2.0 acoustic environments.
  shooter::gameplay::TacticalMovementController tactical_move;
  shooter::gameplay::SecurityAndEventsSystem security_events;
  fs::env::PostFxController postfx_ctrl;
  fs::LightingGiPipeline gi_pipeline;
  fs::audio::AcousticZoneProfile acoustic_zone =
      fs::audio::presetAcousticZone(fs::audio::AcousticZoneKind::OpenAir);
  bool acoustics_registered = false;
  bool lean_left_key = false;
  bool e_key_down = false;
  double e_key_down_time_s = 0.0;
  double e_lean_hold_s = 0.0;
  bool e_tap_interact_pending = false;
  double ctrl_tap_time_s = -10.0;
  double footstep_travel_m = 0.0;
  double mag_check_hold_s = 0.0;
  std::string raid_banner;
  double raid_banner_timer_s = 0.0;
  std::string custom_glb_name;
  std::size_t custom_glb_floor_count = 0u;
  std::size_t custom_glb_triangle_count = 0u;
  std::vector<double> arena_floor_ys;
  shooter::Vec3 arena_rooftop_pos{};
  shooter::Vec3 airdrop_pad_pos{0.0, 0.0, -18.0};
  int raid_event_cycle = 0;

  // Step 13 state: FPV drone / rangefinder binos / thermal / tripwire / C4
  // gadgets, a 10 Hz replay timeline with killcam playback, the hideout economy
  // and Flea Market, ALPHA-2 squad orders with Raid Contracts and the Killhouse
  // trial, plus distance-based LOD chunk streaming.
  shooter::gameplay::GadgetsAndReconSystem gadgets;
  shooter::gameplay::HideoutAndEconomySystem hideout_econ;
  shooter::gameplay::SquadAiAndContractsSystem squad_contracts;
  shooter::gameplay::HideoutBonuses hideout_bonuses{};
  fs::replay::ReplayTimeline replay_timeline{180.0};
  fs::replay::ReplayPlayback replay_playback;
  fs::replay::ReplayCadence replay_cadence;
  bool replay_open = false;
  bool commo_rose_open = false;
  bool awaiting_ally_revive = false;
  double ally_revive_window_s = 0.0;
  bool killhouse_was_active = false;
  int last_contract_stage = 0;
  std::size_t lod_loaded_chunks = 0u;
  std::size_t lod_visible_chunks = 0u;
  double market_elapsed_s = 0.0;
  double step13_list_refresh_s = 0.0;
  bool killhouse_recorded = false;
  std::pair<double, double> tick_look_delta_{0.0, 0.0};
  double replay_look_dx = 0.0;
  double replay_look_dy = 0.0;

  // Step 14 state: tactical cover detection, auto-peek, bore clearance & blind-fire.
  shooter::gameplay::CoverApertureController cover_ctrl;
  bool alt_key_down = false;
  bool alt_blind_fire_used = false;
  double blind_fire_kick_rad_ = 0.0;

  // Step 15 state: Optics 2.0 (LPVO 1x-6x, 45-deg canted RDS, calibrated BDC reticle,
  // barrel thermal heat), Vertical Traversal (ladders/ziplines), Optiwand snake cam,
  // Squad Tactics AI 2.0 and Online Raid Lobby / Scoreboard / Radio Pings.
  shooter::gameplay::OpticsBallisticsController optics_ctrl;
  shooter::gameplay::VerticalAndBreachController vertical_ctrl;
  shooter::ai::SquadTacticsCoordinator squad_ai2;
  shooter::gameplay::OnlineRaidUxSystem online_ux;
  std::vector<shooter::gameplay::ScopeGlintSource> active_glints;
  bool rmb_down = false;

  // Step 16 state: unique-ability mobs, boss phases, dynamic lairs, optical
  // codex scanning, trophy market and the Canvas2D boss / telegraph overlays.
  shooter::gameplay::MobsAndLairsSystem mobs_sys;
  int web_mob_cycle_idx = 0;
  double step16_strobe_alpha = 0.0;
  double step16_pull_timer_s = 0.0;
  shooter::Vec3 step16_pull_vel{};
  std::string step16_codex_toast;
  double step16_codex_toast_s = 0.0;

  // Step 17 state: open-world biomes, 4 seasons, the playable Deep Rift Chasm,
  // EMP transformers / spore pods / arcane portals, and the biome HUD pill.
  shooter::gameplay::BiomeWorldSystem biome_world;
  shooter::gameplay::BiomeTickOutput last_biome_tick{};
  bool is_biome_world_map = false;
  bool biome_world_populated = false;
  bool biome_interact_latch = false;
  std::vector<shooter::Vec3> editor_arcane_portals;
  std::vector<double> editor_arcane_portal_cooldowns;

  // Step 18 state: natural forest wildlife, wind/scent stealth, seasonal tracking,
  // field dressing, the trophy bag, spider venom and the Village hunter trade.
  shooter::gameplay::WildlifeAndHuntingSystem wildlife_sys;
  shooter::render::Wildlife3DRenderer wildlife_renderer;
  shooter::gameplay::WildlifeTickOutput last_wildlife_tick{};
  double wildlife_speed_scale = 1.0;
  std::string wildlife_codex_toast;
  double wildlife_codex_toast_s = 0.0;
  std::string wildlife_rangefinder_tag;
  double wildlife_rangefinder_tag_s = 0.0;

  // Step 19: Multi-Level Subterranean Dungeon Framework & Tactical Building.
  shooter::gameplay::DungeonSystem dungeon_sys;
  shooter::gameplay::DungeonCodexTracker dungeon_codex;
  shooter::gameplay::DungeonTickOutput last_dungeon_tick{};
  bool is_dungeon_map = false;
  bool dungeon_interact_latch = false;
  bool dungeon_bvh_dirty = false;
  std::uint32_t dungeon_last_floor_num = 0;
  std::size_t dungeon_last_built_count = 0;
  std::size_t dungeon_last_open_airlocks = 0;
  std::size_t dungeon_last_broken_ice = 0;
  bool dungeon_extra_props_requested = false;

  // Step 6 tactical survival state: snapshot interpolation, squad pings, utility, mod pack.
  shooter::net::SnapshotInterpolator interpolator;
  shooter::gameplay::SquadCoordinator squad;
  shooter::gameplay::TacticalUtilitySystem tactical;
  shooter::gameplay::ModPack mod_pack = shooter::gameplay::ModPackLoader::makeDefaultPack();

  // Step 8 state: Day/Night sky dome, flashlight, NVG, zeroing, ammo types,
  // trader/warehouses/crates/mail/gunsmith, and multi-beacon respawn.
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
  std::string player_callsign = "PLAYER";
  shooter::weapons::WeaponState ws_local_weapon_mut{};
  bool was_dead_awaiting_respawn = false;

  double stamina = 100.0;
  int frag_grenades = 2;
  int smoke_charges = 3;
  double smoke_cooldown_s = 0.0;
  double flash_cooldown_s = 0.0;
  bool interp_was_live = false;
  shooter::Vec3 player_spawn_pos{};
  shooter::EntityId squadmate_entity_id = 9001ULL;
  shooter::CharacterProxyState squadmate_state{};
  double squadmate_patrol_phase = 0.0;

  std::vector<shooter::Vec3> capture_zone_positions;
  shooter::Vec3 extraction_zone_pos{};
  bool is_parkhaus_map = false;
  bool is_baunatal_map = false;
  std::string map_label = "RANGE";
  std::uint16_t pickup_ammo_bonus = 0;
  shooter::CharacterProxyState ws_consumable_state{};
  bool ws_consumable_initialized = false;

  std::unique_ptr<fs::audio::SpatialAudioEngine> audio;
  fs::Renderer renderer;

  ~WebShooterApp() {
    for (auto& kv : cached_world_textures) {
      if (kv.second.img) {
        fs::freeImage(kv.second.img);
      }
    }
    cached_world_textures.clear();
  }
  fs::dom::El canvas;
  fs::dom::El hud_el;
  fs::dom::El boot_el;
  fs::Canvas hud_canvas;
  fs::Ctx2D hud_ctx;
  int hud_w = 0;
  int hud_h = 0;
  int hud_css_w = 1;
  int hud_css_h = 1;
  double hud_dpr = 1.0;

  shooter::render::CombatHudState hud_state;

  shooter::ai::ALifeWorldSimulator alife;
  bool alife_initialized = false;
  bool alife_enabled = true;
  std::size_t last_alife_event_count = 0;

  shooter::EntityId local_player_id = shooter::kInvalidEntityId;
  std::uint32_t sim_tick = 1;
  double sim_time_s = 0.0;
  double accum_s = 0.0;
  double last_frame_ms = -1.0;
  double fps_ema = 60.0;

  std::uint16_t emulated_rtt_ms = 0;
  bool show_hitboxes = false;
  std::uint16_t pending_tap_buttons = shooter::InputButton::kNone;

  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;

  std::size_t total_impacts = 0;
  std::size_t total_character_hits = 0;
  std::size_t total_penetrations = 0;
  std::size_t total_ricochets = 0;
  std::size_t total_detonations = 0;

  std::unordered_map<shooter::EntityId, EntityHealthSnapshot> prev_entity_health;

  void setBootStatus(const std::string& text) {
    if (!boot_el) {
      boot_el = fs::dom::getElementById("boot-status");
    }
    if (!boot_el) {
      return;
    }
    if (text.empty()) {
      boot_el.hidden(true);
    } else {
      boot_el.hidden(false);
      boot_el.textContent(text);
    }
  }

  void configureNetworkLatency(std::uint16_t rtt_ms) {
    emulated_rtt_ms = rtt_ms;
    shooter::net::NetEmulationConfig cfg{};
    cfg.one_way_latency_ms = 0.5 * static_cast<double>(rtt_ms);
    c2s_channel.configure(cfg);
    s2c_channel.configure(cfg);
  }

  void configureActionMap() {
    action_map.loadDefaultShooterProfile();
    action_map.clearActionBindings("on_foot", "plate");
    action_map.clearActionBindings("on_foot", "medkit");
    // Step 12: `E` is tap-for-interact / hold-for-lean-right, resolved by the
    // tactical movement controller instead of an instant action binding.
    action_map.clearActionBindings("on_foot", "interact");
    action_map.bindKey("on_foot", "cycle_attachment", "KeyF");
    action_map.bindKey("on_foot", "use_plate", "Digit4");
    action_map.bindKey("on_foot", "use_medkit", "Digit5");
    action_map.bindKey("on_foot", "toggle_mode", "KeyM");
    action_map.bindKey("on_foot", "ping", "KeyZ");
    action_map.clearActionBindings("on_foot", "smoke");
    action_map.bindKey("on_foot", "smoke", "KeyX");
    action_map.clearActionBindings("on_foot", "flashbang");
    action_map.bindKey("on_foot", "flashbang", "KeyC");
    action_map.clearActionBindings("on_foot", "inventory");
    action_map.bindKey("on_foot", "inventory", "Tab");
    action_map.bindKey("on_foot", "inventory", "KeyI");
    action_map.defineAxis("move_forward", "move_forward", "move_back");
    action_map.defineAxis("move_right", "move_right", "move_left");
  }

  void applyAttachmentFlagsFromInventory() {
    has_scope_4x = false;
    has_suppressor = false;
    has_red_dot = false;
    has_vertical_grip = false;
    has_ext_mag = false;
    has_laser_sight = false;
    for (const auto kind : player_inventory.primary_attachments) {
      switch (kind) {
        case shooter::gameplay::AttachmentKind::Scope4x:
          has_scope_4x = true;
          break;
        case shooter::gameplay::AttachmentKind::Suppressor:
          has_suppressor = true;
          break;
        case shooter::gameplay::AttachmentKind::RedDotOptic:
          has_red_dot = true;
          break;
        case shooter::gameplay::AttachmentKind::VerticalGrip:
          has_vertical_grip = true;
          break;
        case shooter::gameplay::AttachmentKind::ExtendedMag:
          has_ext_mag = true;
          break;
        case shooter::gameplay::AttachmentKind::LaserSight:
          has_laser_sight = true;
          break;
        case shooter::gameplay::AttachmentKind::None:
        default:
          break;
      }
    }
    const shooter::weapons::WeaponSpec att_primary = shooter::gameplay::applyAttachments(
        weaponSpecForId(primary_weapon_id), player_inventory.primary_attachments, &attachment_mods);
    active_primary_spec =
        shooter::gameplay::applyAmmoModifiers(att_primary, ammo_type);
    const shooter::weapons::WeaponSpec att_carbine = shooter::gameplay::applyAttachments(
        shooter::weapons::presetCarbine556(), player_inventory.primary_attachments, &attachment_mods);
    active_carbine_spec =
        shooter::gameplay::applyAmmoModifiers(att_carbine, ammo_type);
    // Step 13: the Shooting Range module's recoil-control bonus tightens both the
    // reported recoil impulse and the live bloom so Hideout investment is felt.
    {
      const double control = std::clamp(hideout_bonuses.recoil_control_scale, 0.5, 1.0);
      if (control < 0.999) {
        for (shooter::weapons::WeaponSpec* sp : {&active_primary_spec,
                                                 &active_carbine_spec}) {
          sp->recoil_pitch_rad *= control;
          sp->recoil_yaw_std_rad *= control;
          sp->spread_per_shot_rad *= control;
          sp->spread_max_bloom_rad *= control;
        }
        attachment_mods.recoil_scale *= control;
        attachment_mods.spread_scale *= control;
      }
    }
    recomputeZeroingPitch();
    hud_state.attachment_summary = attachmentSummaryLabel(player_inventory.primary_attachments);
  }

  void recomputeZeroingPitch() {
    const std::uint32_t idx = static_cast<std::uint32_t>(
        ((zeroing_index % 4) + 4) % 4);
    const double dist_m = shooter::gameplay::kZeroingDistancesM[idx];
    zeroing_pitch_offset_rad = shooter::gameplay::computeZeroingPitchRad(
        active_carbine_spec, ammo_type, dist_m, 9.81);
    hud_state.zeroing_m = dist_m;
  }

  void cycleZeroing(int delta) {
    zeroing_index = (((zeroing_index + delta) % 4) + 4) % 4;
    recomputeZeroingPitch();
    hud_state.pushKillFeed("[ALL] OPTIC ZEROING: " +
                           std::to_string(static_cast<int>(std::lround(hud_state.zeroing_m))) +
                           "M");
    playSfxTone("ui_click");
  }

  void cycleAmmoType() {
    ammo_type = nextAmmoType(ammo_type);
    hud_state.ammo_type_label = shooter::gameplay::ammoTypeLabel(ammo_type);
    applyAttachmentFlagsFromInventory();
    hud_state.pushKillFeed(std::string("[ALL] AMMO TYPE: ") + hud_state.ammo_type_label);
    playSfxTone("ui_click");
  }

  void applyTimePreset(fs::env::TimePreset preset) {
    current_time_preset = preset;
    day_night.setPreset(preset);
    hud_state.time_of_day_label = timePresetClockLabel(preset);
    hud_state.pushKillFeed(std::string("[ALL] TIME OF DAY: ") + timePresetLabel(preset));
  }

  void toggleFlashlight() {
    flashlight_on = !flashlight_on;
    flashlight.setEnabled(flashlight_on);
    hud_state.flashlight_on = flashlight_on;
    hud_state.pushKillFeed(flashlight_on ? "[ALL] FLASHLIGHT: ON" : "[ALL] FLASHLIGHT: OFF");
    playSfxTone("ui_click");
  }

  void toggleNvg() {
    nvg_enabled = !nvg_enabled;
    hud_state.nvg_enabled = nvg_enabled;
    hud_state.pushKillFeed(nvg_enabled ? "[ALL] NVG: ON" : "[ALL] NVG: OFF");
    playSfxTone("ui_click");
  }

  void toggleLaser() {
    laser_enabled = !laser_enabled;
    hud_state.laser_enabled = laser_enabled;
    hud_state.pushKillFeed(laser_enabled ? "[ALL] LASER SIGHT: ON" : "[ALL] LASER SIGHT: OFF");
    playSfxTone("ui_click");
  }

  std::uint32_t factionAdjustedTraderPrice(std::uint32_t base_price) const noexcept {
    const double scale =
        faction_rep.traderPriceScale(shooter::gameplay::TradeFaction::FreeTraders);
    return std::max<std::uint32_t>(
        1u, static_cast<std::uint32_t>(std::lround(static_cast<double>(base_price) * scale)));
  }

  void advanceQuest(shooter::gameplay::QuestObjectiveKind kind, std::uint32_t delta = 1u) {
    if (delta == 0u) {
      return;
    }
    const std::size_t newly_done = quest_journal.recordProgress(kind, delta);
    syncStep9UiLists();
    if (newly_done > 0u) {
      hud_state.pushKillFeed("[QUESTS] CONTRACT COMPLETE - CLAIM IN [QUESTS]");
      playSfxTone("ui_click");
    }
  }

  void syncStep9UiLists() {
    hud_state.laser_enabled = laser_enabled;
    hud_state.faction_summary = faction_rep.formatSummary();
    hud_state.quests.clear();
    const auto& contracts = quest_journal.contracts();
    for (std::size_t i = 0; i < contracts.size() && i < 20u; ++i) {
      const auto& c = contracts[i];
      hud_state.quests.push_back(shooter::render::HudQuestEntry{
          c.quest_id,
          c.title,
          c.description,
          shooter::gameplay::FactionReputationTracker::factionName(c.issuer),
          c.current_count,
          c.target_count,
          c.reward_credits,
          static_cast<int>(c.status)});
    }
  }

  void syncStep8UiLists() {
    hud_state.extracted_credits = wallet_credits;
    hud_state.time_of_day_label = timePresetClockLabel(current_time_preset);
    hud_state.ammo_type_label = shooter::gameplay::ammoTypeLabel(ammo_type);
    hud_state.zeroing_m = shooter::gameplay::kZeroingDistancesM[
        static_cast<std::size_t>(((zeroing_index % 4) + 4) % 4)];
    hud_state.nvg_enabled = nvg_enabled;
    hud_state.flashlight_on = flashlight_on;
    hud_state.clean_cost_credits = gunsmith.fieldCleanCost();
    const double cur_cond = std::clamp(activeLocalWeaponState().condition, 0.0, 1.0);
    hud_state.repair_cost_credits = static_cast<std::uint32_t>(std::lround(
        static_cast<double>(gunsmith.estimateFullRepairCost(cur_cond)) *
        hideout_bonuses.repair_cost_scale));
    hud_state.unread_mail_count = static_cast<std::uint32_t>(mail_box.unclaimedCountFor(player_callsign));
    if (const auto* pstate = respawn.findPlayerState(local_player_id)) {
      hud_state.gear_insured = pstate->gear_insured;
      hud_state.spawn_grace_s = pstate->spawn_grace_remaining_s;
      hud_state.player_downed = (pstate->phase == shooter::gameplay::PlayerLifePhase::Downed);
      hud_state.bleedout_remaining_s = pstate->bleedout_remaining_s;
      hud_state.revive_progress = pstate->revive_progress;
    }

    hud_state.trader_offers.clear();
    const auto& offers = trader.catalog();
    for (std::size_t i = 0; i < offers.size() && i < 20u; ++i) {
      hud_state.trader_offers.push_back(shooter::render::HudTraderOffer{
          offers[i].offer_id,
          offers[i].item.label,
          offers[i].icon_key.empty()
              ? std::string(lootIconKeyForKind(offers[i].item.kind, offers[i].item.subtype))
              : offers[i].icon_key,
          factionAdjustedTraderPrice(offers[i].buy_price_credits),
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
      if (hotkey > 9) {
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
    syncStep9UiLists();
  }

  void saveWalletPersistence() {
    (void)fs::plat::localStorage().setItem("shooter_wallet_credits",
                                           std::to_string(wallet_credits));
  }

  void loadWalletPersistence() {
    if (const auto val = fs::plat::localStorage().getItem("shooter_wallet_credits")) {
      try {
        wallet_credits = static_cast<std::uint32_t>(std::stoul(*val));
      } catch (...) {
        wallet_credits = 500u;
      }
    } else {
      wallet_credits = 500u;
    }
  }

  void setupStep8Systems(const shooter::Vec3& spawn_pos,
                         const std::vector<shooter::Vec3>& extra_crates) {
    // Day/night sky dome and weapon flashlight rig.
    if (pe_scene.scene) {
      // Mute legacy static hemisphere/sun/ambient lights while keeping PointLights intact.
      if (is_dungeon_map) {
        // Keep the dungeon's own subterranean base lighting and fog intact; attach flashlight only.
        flashlight.attachToScene(pe_scene.scene);
        flashlight.setEnabled(false);
      } else {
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
        weather.attachToScene(pe_scene.scene);
        flashlight.attachToScene(pe_scene.scene);
        flashlight.setEnabled(false);
      }
    }

    // Trader, Warehouses, Crates, Mail, Gunsmith.
    trader.loadDefaultCatalog();
    warehouses.clear();
    warehouses.getOrCreate("safe_camp", "SAFE CAMP WAREHOUSE", 40);
    loadWalletPersistence();

    crate_registry.clear();
    if (!is_dungeon_map) {
      const std::string target = "SAFE CAMP CRATE";
      (void)target;
      {
        shooter::gameplay::LootItem a{};
        a.item_id = 1; a.kind = shooter::gameplay::LootItemKind::AmmoBox; a.subtype = 1;
        a.quantity = 60; a.value_credits = 60; a.label = "5.56 AMMO BOX";
        shooter::gameplay::LootItem b{};
        b.item_id = 2; b.kind = shooter::gameplay::LootItemKind::Medkit; b.subtype = 0;
        b.quantity = 1; b.value_credits = 200; b.label = "FIELD MEDKIT";
        (void)crate_registry.addCrate("SAFE CAMP CRATE",
                                      spawn_pos + shooter::Vec3{3.2, 0.0, 2.4},
                                      {a, b});
      }
      {
        shooter::gameplay::LootItem a{};
        a.item_id = 3; a.kind = shooter::gameplay::LootItemKind::ArmorPlate; a.subtype = 0;
        a.quantity = 1; a.value_credits = 150; a.label = "ARMOR PLATE";
        shooter::gameplay::LootItem b{};
        b.item_id = 4; b.kind = shooter::gameplay::LootItemKind::Attachment;
        b.subtype = static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::Suppressor);
        b.quantity = 1; b.value_credits = 500; b.label = "SUPPRESSOR";
        (void)crate_registry.addCrate("RANGE SUPPLY CRATE",
                                      spawn_pos + shooter::Vec3{-6.5, 0.0, -12.0},
                                      {a, b});
      }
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
            extra_crates[i], {a});
      }
    } else {
      // Range upper deck crate (4th crate).
      shooter::gameplay::LootItem a{};
      a.item_id = 12; a.kind = shooter::gameplay::LootItemKind::ValuableIntel; a.subtype = 0;
      a.quantity = 1; a.value_credits = 800; a.label = "INTEL CACHE";
      (void)crate_registry.addCrate("UPPER DECK CRATE", {0.0, 4.0, -16.0}, {a});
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

    // Multi-beacon respawn system.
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

    // Build multi-floor 3D NavMesh once from world BVH.
    const shooter::Aabb3 bounds = bvh.worldBounds();
    if (bounds.min.x < bounds.max.x) {
      const shooter::Vec3 nav_min{bounds.min.x - 2.0, bounds.min.y - 1.0, bounds.min.z - 2.0};
      const shooter::Vec3 nav_max{bounds.max.x + 2.0, bounds.max.y + 2.0, bounds.max.z + 2.0};
      director.buildNavMeshFromBvh(bvh, nav_min, nav_max, 2.0);
    }

    if (!is_dungeon_map) {
      npc_registry.spawnDefaultCampNpcs(spawn_pos);
      applyTimePreset(current_time_preset);
    } else {
      npc_registry.clear();
    }
    visit_upper_deck_recorded = false;
    syncStep8UiLists();
  }

  void searchNearestCrateOrPickupLoot(const shooter::Vec3& player_pos) {
    const std::uint32_t near_crate_id = crate_registry.findNearestUnsearched(player_pos, 3.2);
    std::string crate_lbl;
    if (crate_registry.searchAndLootNearest(player_pos, 3.2, player_inventory, nullptr, &crate_lbl)) {
      // Mirror newly looted items into backpack display cells.
      for (const auto& it : player_inventory.backpack) {
        bool found = false;
        for (const auto& c : backpack_loot) {
          if (c.label == it.label) {
            found = true;
            break;
          }
        }
        if (!found && backpack_attachments.size() + backpack_loot.size() < 20u) {
          std::uint8_t cat = 4u;
          switch (it.kind) {
            case shooter::gameplay::LootItemKind::AmmoBox: cat = 0u; break;
            case shooter::gameplay::LootItemKind::ArmorPlate: cat = 1u; break;
            case shooter::gameplay::LootItemKind::Medkit: cat = 2u; break;
            case shooter::gameplay::LootItemKind::Attachment: cat = 3u; break;
            default: cat = 4u; break;
          }
          backpack_loot.push_back(shooter::render::HudInventoryCell{
              it.label, lootIconKeyForKind(it.kind, it.subtype), it.quantity,
              it.value_credits, cat, it.subtype, false});
        }
      }
      hud_state.pushKillFeed("[LOOT] SEARCHED " + crate_lbl);
      if (!interactive_world.hasKeycard(101)) {
        interactive_world.grantKeycard(101);
        hud_state.pushKillFeed("[KEYCARD] ARMORY KEYCARD 101 ACQUIRED");
      }
      advanceQuest(shooter::gameplay::QuestObjectiveKind::SearchCrates, 1u);
      if (ws_client && ws_client->isConnected()) {
        shooter::net::WorldSyncEvent ev{};
        ev.kind = shooter::net::WorldSyncEventKind::CrateSearched;
        ev.target_id = near_crate_id;
        ev.actor_id = local_player_id;
        ev.position = player_pos;
        ev.team_id = 0;
        ws_client->sendWorldAction(ev);
      }
      playSfxTone("ui_click");
      return;
    }

    shooter::gameplay::LootItem picked{};
    if (loot_registry.tryPickupNearest(player_pos, 3.0, player_inventory, &picked)) {
      hud_state.pushKillFeed("[LOOT] PICKED: " + picked.label);
      if (picked.kind == shooter::gameplay::LootItemKind::AmmoBox) {
        pickup_ammo_bonus = static_cast<std::uint16_t>(std::min<int>(
            9999,
            static_cast<int>(pickup_ammo_bonus) + static_cast<int>(picked.quantity)));
        backpack_loot.push_back(shooter::render::HudInventoryCell{
            picked.label, "ammo_box", picked.quantity, picked.value_credits, 0u,
            picked.subtype, false});
        if (!isWsLive()) {
          if (auto* slot = findLocalServerSlotMut()) {
            if (slot->active_slot == 0) {
              slot->primary_weapon.reserve_ammo = static_cast<std::uint16_t>(
                  std::min<int>(9999,
                                static_cast<int>(slot->primary_weapon.reserve_ammo) +
                                    static_cast<int>(picked.quantity)));
            }
          }
        }
      } else if (picked.kind == shooter::gameplay::LootItemKind::ArmorPlate) {
        hud_state.pushKillFeed("[LOOT] +ARMOR PLATE (" +
                               std::to_string(player_inventory.armor_plates) + ")");
      } else if (picked.kind == shooter::gameplay::LootItemKind::Medkit) {
        hud_state.pushKillFeed("[LOOT] +MEDKIT (" +
                               std::to_string(player_inventory.medkits) + ")");
      } else if (picked.kind == shooter::gameplay::LootItemKind::Attachment) {
        const std::string icon_k = lootIconKeyForKind(picked.kind, picked.subtype);
        const bool eq = std::find(player_inventory.primary_attachments.begin(),
                                  player_inventory.primary_attachments.end(),
                                  static_cast<shooter::gameplay::AttachmentKind>(picked.subtype)) !=
                        player_inventory.primary_attachments.end();
        if (backpack_attachments.size() + backpack_loot.size() < 20u) {
          backpack_attachments.push_back(shooter::render::HudInventoryCell{
              picked.label, icon_k, picked.quantity, picked.value_credits, 3u,
              picked.subtype, eq});
        }
        applyAttachmentFlagsFromInventory();
      } else if (picked.kind == shooter::gameplay::LootItemKind::ValuableIntel) {
        const std::string icon_k = lootIconKeyForKind(picked.kind, picked.subtype);
        if (backpack_attachments.size() + backpack_loot.size() < 20u) {
          backpack_loot.push_back(shooter::render::HudInventoryCell{
              picked.label, icon_k, picked.quantity, picked.value_credits, 4u,
              picked.subtype, false});
        }
        hud_state.pushKillFeed("[LOOT] +INTEL " + std::to_string(picked.value_credits) +
                               " CR");
      }
      playSfxTone("ui_click");
    }
  }

  void deployRallyBeaconAt(const shooter::Vec3& pos) {
    rally_beacon_id = respawn.deploySquadRallyBeacon(local_player_id, 0, pos, 10.0);
    hud_state.pushKillFeed("[SQUAD] RALLY BEACON DEPLOYED (KEY 3 TO REDEPLOY)");
    if (ws_client && ws_client->isConnected()) {
      shooter::net::WorldSyncEvent ev{};
      ev.kind = shooter::net::WorldSyncEventKind::RallyBeaconDeployed;
      ev.target_id = rally_beacon_id;
      ev.actor_id = local_player_id;
      ev.position = pos;
      ev.team_id = 0;
      ws_client->sendWorldAction(ev);
    }
    playSfxTone("ui_click");
  }

  void applyCurrentAttachmentLoadout() {
    attachment_loadout_index = ((attachment_loadout_index % 4) + 4) % 4;
    std::vector<shooter::gameplay::AttachmentKind> atts =
        attachmentLoadoutList(attachment_loadout_index);
    if (primary_weapon_id == 4u && player_inventory.primary_attachments.empty()) {
      // Keep starter Scope4x available on the default bolt-action rifle.
      atts = {shooter::gameplay::AttachmentKind::Scope4x};
    }
    player_inventory.primary_attachments = std::move(atts);
    applyAttachmentFlagsFromInventory();
  }

  void cycleAttachmentLoadout() {
    attachment_loadout_index = (attachment_loadout_index + 1) % 4;
    applyCurrentAttachmentLoadout();
    hud_state.pushKillFeed(std::string("[ALL] ATTACHMENTS: ") + hud_state.attachment_summary);
  }

  void saveStashPersistence() {
    if (!fs::plat::localStorage().setItem("shooter_stash_credits",
                                          std::to_string(stash_credits))) {
      return;
    }
    std::ostringstream items;
    for (std::size_t i = 0; i < stash_cells_storage.size(); ++i) {
      if (i > 0u) {
        items << ';';
      }
      items << static_cast<int>(stash_cells_storage[i].category) << ','
            << static_cast<int>(stash_cells_storage[i].subtype) << ','
            << stash_cells_storage[i].quantity << ','
            << stash_cells_storage[i].value_credits << ','
            << stash_cells_storage[i].label;
    }
    (void)fs::plat::localStorage().setItem("shooter_stash_items", items.str());
  }

  void loadStashPersistence() {
    if (const auto cred_str = fs::plat::localStorage().getItem("shooter_stash_credits")) {
      try {
        const unsigned long val = std::stoul(*cred_str);
        stash_credits = static_cast<std::uint32_t>(val);
      } catch (...) {
        stash_credits = 0u;
      }
    }
    if (const auto items_str = fs::plat::localStorage().getItem("shooter_stash_items")) {
      stash_cells_storage.clear();
      std::size_t pos = 0;
      while (pos < items_str->size() && stash_cells_storage.size() < 20u) {
        const std::size_t semi = items_str->find(';', pos);
        const std::string row = items_str->substr(
            pos, semi == std::string::npos ? std::string::npos : (semi - pos));
        if (!row.empty()) {
          std::istringstream iss(row);
          std::string cat_s, sub_s, qty_s, val_s, lbl;
          if (std::getline(iss, cat_s, ',') && std::getline(iss, sub_s, ',') &&
              std::getline(iss, qty_s, ',') && std::getline(iss, val_s, ',') &&
              std::getline(iss, lbl)) {
            shooter::render::HudInventoryCell cell{};
            try {
              cell.category = static_cast<std::uint8_t>(std::stoi(cat_s));
              cell.subtype = static_cast<std::uint16_t>(std::stoi(sub_s));
              cell.quantity = static_cast<std::uint16_t>(std::stoi(qty_s));
              cell.value_credits = static_cast<std::uint32_t>(std::stoul(val_s));
            } catch (...) {
              cell = shooter::render::HudInventoryCell{};
            }
            cell.label = lbl;
            if (cell.category == 3u) {
              cell.icon_key = lootIconKeyForKind(
                  shooter::gameplay::LootItemKind::Attachment, cell.subtype);
            } else if (cell.category == 1u) {
              cell.icon_key = "armor_plate";
            } else if (cell.category == 2u) {
              cell.icon_key = "medical_box";
            } else if (cell.category == 0u) {
              cell.icon_key = "ammo_box";
            } else {
              cell.icon_key = (cell.subtype % 2u == 0u) ? "binoculars" : "old_gas_mask";
            }
            if (!cell.label.empty()) {
              stash_cells_storage.push_back(std::move(cell));
            }
          }
        }
        if (semi == std::string::npos) {
          break;
        }
        pos = semi + 1u;
      }
    }
    if (stash_cells_storage.empty()) {
      stash_cells_storage.push_back(shooter::render::HudInventoryCell{
          "SPARE SCOPE 4X", "scope_4x", 1u, 450u, 3u,
          static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::Scope4x), false});
      stash_cells_storage.push_back(shooter::render::HudInventoryCell{
          "FIELD MEDKIT", "medical_box", 2u, 200u, 2u, 0u, false});
      stash_cells_storage.push_back(shooter::render::HudInventoryCell{
          "ARMOR PLATE", "armor_plate", 2u, 150u, 1u, 0u, false});
      stash_cells_storage.push_back(shooter::render::HudInventoryCell{
          "5.56 AMMO", "ammo_box", 120u, 50u, 0u, 1u, false});
      stash_cells_storage.push_back(shooter::render::HudInventoryCell{
          "BINOCULARS", "binoculars", 1u, 600u, 4u, 0u, false});
      saveStashPersistence();
    }
  }

  void playSfxTone(const char* kind) {
    if (!audio || !audio->initialized()) {
      return;
    }
    const std::string clip_name = std::string("sfx_") + kind;
    if (audio->hasClip(clip_name)) {
      fs::audio::SpatialSourceParams params{};
      params.position = audio->listener().position;
      params.gain = 0.65;
      params.refDistance = 2.0;
      params.maxDistance = 80.0;
      params.enableDoppler = false;
      audio->playClip3D(clip_name, params);
    }
  }

  /**
   * Plays a registered clip as a 3D source at `pos` (silently skipped when the clip
   * is missing), so impact audio is anchored to the surface that was actually hit.
   */
  void playClipAt(const char* clip_name, const shooter::Vec3& pos, double gain) {
    if (!audio || !audio->initialized() || clip_name == nullptr) {
      return;
    }
    if (!audio->hasClip(clip_name)) {
      return;
    }
    fs::audio::SpatialSourceParams params{};
    params.position = fs::Vector3(static_cast<float>(pos.x),
                                  static_cast<float>(pos.y),
                                  static_cast<float>(pos.z));
    params.gain = std::clamp(gain, 0.0, 2.0);
    params.refDistance = 2.0;
    params.maxDistance = 70.0;
    params.enableDoppler = false;
    params.indoorFactor = acoustic_zone.indoor_factor;
    audio->playClip3D(clip_name, params);
  }

  void registerProceduralSfxClips() {
    if (!audio || !audio->initialized()) {
      return;
    }
    struct ToneDef {
      const char* name;
      double freq0;
      double freq1;
      double dur_s;
      double gain;
      bool noise_burst;
    };
    static const ToneDef kTones[] = {
        {"sfx_hit_body", 580.0, 420.0, 0.055, 0.45, false},
        {"sfx_hit_armor", 1420.0, 980.0, 0.075, 0.52, false},
        {"sfx_hit_head", 1760.0, 2240.0, 0.095, 0.62, false},
        {"sfx_kill", 1320.0, 660.0, 0.16, 0.72, false},
        // Shattering light diffuser: a brittle high glass burst with noise debris.
        {"sfx_impact_glass", 2640.0, 1480.0, 0.11, 0.58, true},
        {"sfx_bolt_cycle", 340.0, 210.0, 0.11, 0.48, true},
        {"sfx_jam", 190.0, 110.0, 0.14, 0.55, true},
        {"sfx_barrel_boom", 120.0, 38.0, 0.55, 0.95, true},
        {"sfx_thunder_boom", 95.0, 26.0, 1.25, 1.00, true},
        {"sfx_geiger_click", 1480.0, 620.0, 0.024, 0.75, false},
        {"sfx_ui_click", 860.0, 740.0, 0.04, 0.35, false},
    };
    const fs::AudioContext& ctx = audio->context();
    const double sr = ctx.sampleRate() > 0.0 ? ctx.sampleRate() : 44100.0;
    std::uint32_t rng = 0x5A17C0DEu;
    for (const auto& td : kTones) {
      const int n = std::max(64, static_cast<int>(std::lround(td.dur_s * sr)));
      const fs::AudioBuffer buf = ctx.createBuffer(1, n, sr);
      if (!buf) {
        continue;
      }
      std::vector<float> samples(static_cast<std::size_t>(n), 0.0f);
      double phase = 0.0;
      float lp = 0.0f;
      for (int i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(n);
        const double freq = td.freq0 + (td.freq1 - td.freq0) * t;
        phase += (2.0 * kPi * freq) / sr;
        const float env = static_cast<float>(std::pow(1.0 - t, 1.7));
        float val = static_cast<float>(std::sin(phase)) * 0.72f;
        if (td.noise_burst) {
          rng = rng * 1664525u + 1013904223u;
          const float nz = static_cast<float>((static_cast<int>(rng >> 16) % 2001) - 1000) / 1000.0f;
          lp = lp * 0.62f + nz * 0.38f;
          val = val * 0.45f + lp * 0.85f;
        }
        samples[static_cast<std::size_t>(i)] = val * env * static_cast<float>(td.gain);
      }
      buf.copyToChannel(samples, 0, 0);
      audio->registerClip(td.name, buf);
    }
  }

  std::string resolveAssetUrl(const std::string& rel_path) const {
    const std::string base = fs::plat::locationBase();
    std::string dir = base;
    const std::size_t slash = dir.rfind('/');
    if (slash != std::string::npos) {
      dir.resize(slash + 1u);
    } else {
      dir.clear();
    }
    return dir + rel_path;
  }

  fs::Task<void> loadGlbAssetCoroutine(std::string rel_path,
                                       int target_kind,
                                       std::string key) {
    const fs::plat::Response resp =
        co_await fs::plat::fetch(resolveAssetUrl(rel_path));
    if (!resp.ok() || resp.body.empty()) {
      fs::plat::warn("[shooter_web] failed to fetch asset " + rel_path +
                     " status=" + std::to_string(resp.status));
      co_return;
    }
    if (target_kind == 0) {
      cached_bolt_glb_bytes = resp.body;
      std::string why;
      if (weapon_viewmodel.loadBoltRifleGlbBytes(resp.body, &why)) {
        fs::plat::log("[shooter_web] loaded bolt rifle GLB bytes=" +
                      std::to_string(resp.body.size()));
      } else {
        fs::plat::warn("[shooter_web] bolt rifle GLB parse failed: " + why);
      }
    } else if (target_kind == 2) {
      std::string why;
      if (key == "anomaly_lair") {
        if (pe_scene.registerLairGlbBytes(resp.body, &why)) {
          fs::plat::log("[shooter_web] loaded sculpted lair GLB " + key +
                        " bytes=" + std::to_string(resp.body.size()));
        } else {
          fs::plat::warn("[shooter_web] lair GLB parse failed (" + key + "): " + why);
        }
      } else {
        shooter::gameplay::MobKind mob_kind = shooter::gameplay::MobKind::AcidHusk;
        if (key == "grav_behemoth") {
          mob_kind = shooter::gameplay::MobKind::GravBehemoth;
        } else if (key == "volt_pack") {
          mob_kind = shooter::gameplay::MobKind::VoltPack;
        } else if (key == "kinetic") {
          mob_kind = shooter::gameplay::MobKind::Kinetic;
        } else if (key == "psy_weaver") {
          mob_kind = shooter::gameplay::MobKind::PsyWeaver;
        } else if (key == "aegis_breacher") {
          mob_kind = shooter::gameplay::MobKind::AegisBreacher;
        } else if (key == "phantom") {
          mob_kind = shooter::gameplay::MobKind::Phantom;
        }
        if (pe_scene.registerMobGlbBytes(mob_kind, resp.body, &why)) {
          fs::plat::log("[shooter_web] loaded sculpted mob GLB " + key +
                        " bytes=" + std::to_string(resp.body.size()));
        } else {
          fs::plat::warn("[shooter_web] mob GLB parse failed (" + key + "): " + why);
        }
      }
    } else if (target_kind == 3) {
      std::string why;
      shooter::gameplay::WildlifeKind wkind = shooter::gameplay::WildlifeKind::RoeDeer;
      if (key == "mountain_ram" || key == "wild_ram") {
        wkind = shooter::gameplay::WildlifeKind::WildRam;
      } else if (key == "capercaillie") {
        wkind = shooter::gameplay::WildlifeKind::Capercaillie;
      } else if (key == "feral_dog") {
        wkind = shooter::gameplay::WildlifeKind::FeralDog;
      } else if (key == "wolf") {
        wkind = shooter::gameplay::WildlifeKind::Wolf;
      } else if (key == "wild_boar") {
        wkind = shooter::gameplay::WildlifeKind::WildBoar;
      } else if (key == "brown_bear") {
        wkind = shooter::gameplay::WildlifeKind::BrownBear;
      } else if (key == "forest_spider") {
        wkind = shooter::gameplay::WildlifeKind::ForestSpider;
      }
      if (wildlife_renderer.registerWildlifeGlbBytes(wkind, resp.body, &why)) {
        fs::plat::log("[shooter_web] loaded sculpted wildlife GLB " + key +
                      " bytes=" + std::to_string(resp.body.size()));
      } else {
        fs::plat::warn("[shooter_web] wildlife GLB parse failed (" + key + "): " + why);
      }
    } else if (target_kind == 4) {
      std::string why;
      shooter::render::HeroEntityKind hkind = shooter::render::HeroEntityKind::RiftLeviathan;
      if (key == "slag_golem") {
        hkind = shooter::render::HeroEntityKind::SlagGolem;
      } else if (key == "polar_bear") {
        hkind = shooter::render::HeroEntityKind::PolarBear;
      } else if (key == "yeti") {
        hkind = shooter::render::HeroEntityKind::Yeti;
      } else if (key == "corrupted_factory_bot") {
        hkind = shooter::render::HeroEntityKind::CorruptedFactoryBot;
      } else if (key == "fpv_fiber_drone") {
        hkind = shooter::render::HeroEntityKind::FpvFiberDrone;
      } else if (key == "union_mech") {
        hkind = shooter::render::HeroEntityKind::UnionMech;
      }
      if (pe_scene.registerHeroGlbBytes(hkind, resp.body, &why)) {
        fs::plat::log("[shooter_web] loaded sculpted hero/robot GLB " + key +
                      " bytes=" + std::to_string(resp.body.size()));
      } else {
        fs::plat::warn("[shooter_web] hero/robot GLB parse failed (" + key + "): " + why);
      }
    } else if (target_kind == 5) {
      std::string why;
      if (pe_scene.registerDungeonPropGlbBytes(key, resp.body, &why)) {
        fs::plat::log("[shooter_web] loaded CC0 dungeon prop GLB " + key +
                      " bytes=" + std::to_string(resp.body.size()));
      } else {
        fs::plat::warn("[shooter_web] dungeon prop GLB parse failed (" + key + "): " + why);
      }
    } else {
      if (pe_scene.registerPropGlbBytes(key, resp.body)) {
        fs::plat::log("[shooter_web] loaded prop GLB " + key +
                      " bytes=" + std::to_string(resp.body.size()));
      }
    }
  }

  fs::Task<void> loadBaunatalParkhausCoroutine() {
    const fs::plat::Response resp = co_await fs::plat::fetch(
        resolveAssetUrl("assets/models/bz_zob_parkhaus_interior.glb"));
    if (!resp.ok() || resp.body.empty()) {
      fs::plat::warn("[shooter_web] failed to fetch baunatal GLB status=" +
                     std::to_string(resp.status));
      hud_state.pushKillFeed("[MAP] BAUNATAL GLB FAILED - STAYING ON GENERATED PARKHAUS");
      co_return;
    }
    hotSwapToBaunatalParkhaus(resp.body);
  }

  void hotSwapToBaunatalParkhaus(const std::vector<std::uint8_t>& glb_bytes) {
    // Reset VFX attachment so the new GLB scene gets its own combat VFX group.
    pe_scene.vfx = shooter::render::CombatVfxSystem{};
    const shooter::spatial::ParkhausArenaInfo baunatal_info =
        shooter::spatial::buildBaunatalParkhausArena(bvh, &pe_scene, glb_bytes);
    const shooter::Vec3 spawn_pos = baunatal_info.player_spawn;

    // Re-apply cached world textures onto the newly constructed GLB scene.
    for (const auto& kv : cached_world_textures) {
      if (kv.second.img) {
        pe_scene.registerWorldTexture(
            kv.first, kv.second.img, kv.second.repeat_u, kv.second.repeat_v);
      }
    }

    // Re-attach 3D weapon viewmodel to the new scene and reload cached bolt GLB.
    weapon_viewmodel.init(pe_scene.scene);
    if (!cached_bolt_glb_bytes.empty()) {
      std::string why;
      if (!weapon_viewmodel.loadBoltRifleGlbBytes(cached_bolt_glb_bytes, &why)) {
        fs::plat::warn("[shooter_web] baunatal swap bolt reload failed: " + why);
      }
    }

    is_parkhaus_map = true;
    is_baunatal_map = true;
    is_biome_world_map = false;
    map_label = "BAUNATAL ZOB";
    populateGameplayForParkhaus(baunatal_info);
    configureGameMode(game_modes.mode() == shooter::gameplay::GameModeKind::Extraction);

    // Reset authoritative cell world cleanly for the new Baunatal geometry.
    server = shooter::net::AuthoritativeCellWorld{};
    server.setWorldBvh(&bvh);
    server.setImpactBallistics(&ballistics_adapter);
    server.setCharacterProxy(&body_rig_adapter);
    server.setLagCompensationEnabled(true);

    local_player_id = server.spawnPlayer(spawn_pos, 0);
    for (std::size_t i = 0; i < baunatal_info.bot_spawns.size() && i < 6u; ++i) {
      const shooter::Vec3& p = baunatal_info.bot_spawns[i];
      const double dir_x = (i % 2 == 0) ? 1.0 : -1.0;
      server.spawnPatrolBot({p.x - 4.0 * dir_x, p.y, p.z},
                            {p.x + 4.0 * dir_x, p.y, p.z},
                            3.2 + 0.4 * static_cast<double>(i % 3),
                            1);
    }

    primary_weapon_id = 4u;
    if (auto* slot0 = findLocalServerSlotMut()) {
      slot0->primary_weapon = shooter::weapons::makeInitialWeaponState(
          shooter::weapons::presetBoltRifle762(), 60);
      slot0->secondary_weapon = shooter::weapons::makeInitialWeaponState(
          shooter::weapons::presetPistol9mm(), 60);
      slot0->active_slot = 0;
    }

    player_spawn_pos = spawn_pos;
    yaw_rad = 0.0f;
    pitch_rad = 0.0f;
    client.init(local_player_id, spawn_pos);
    c2s_channel.clear();
    s2c_channel.clear();
    interpolator.clear();
    applyAttachmentFlagsFromInventory();
    setupStep7Director(spawn_pos);

    std::vector<shooter::Vec3> extra_crates;
    if (baunatal_info.loot_spawns.size() >= 1u) {
      extra_crates.push_back(baunatal_info.loot_spawns[0]);
    }
    if (baunatal_info.loot_spawns.size() >= 2u) {
      extra_crates.push_back(baunatal_info.loot_spawns[1]);
    }
    setupStep8Systems(spawn_pos, extra_crates);
    npc_registry.spawnDefaultCampNpcs(spawn_pos);
    pe_scene.syncSafeZoneNpcs(npc_registry, sim_time_s);
    // Step 10: rebuild the developer sandbox arena on the hot-swapped GLB geometry.
    setupStep10DevArena(spawn_pos);
    // Step 11: attach weather rain streaks, portal cells, and interactive props.
    setupStep11World(spawn_pos);
    // Step 12: rebuild wetness surfaces, security cameras/turrets and tactical state.
    setupStep12Systems(spawn_pos);
    // Step 13: respawn ceiling lights, ALPHA-2, contract anchors and LOD chunks.
    setupStep13Systems(spawn_pos);
    // Step 14: spawn fortified tactical concrete window frames and sync BVH + scene.
    setupStep14CoverWindows(spawn_pos);
    // Step 15: reset Optics 2.0, ladders/ziplines, Optiwand, Squad AI 2.0 and Raid UX.
    setupStep15Systems(spawn_pos, arena_floor_ys);
    // Step 16: Safe-Zone-guarded mobs, dynamic lairs and the Bestiary codex.
    setupStep16Mobs(spawn_pos, arena_floor_ys);
    // Step 18: seed the natural-wildlife ecology (all eight species on the open
    // world) or clear it for an interior arena while the spawn Safe Zone stays a
    // permanent no-animal guard so editor-placed herds always respect it.
    setupStep18Wildlife();

    squadmate_state = shooter::CharacterProxyState{};
    squadmate_state.entity_id = squadmate_entity_id;
    squadmate_state.position = spawn_pos + shooter::Vec3{3.6, 0.0, -3.0};
    squadmate_state.team_id = 0;
    squadmate_state.alive = true;
    squadmate_state.health = 100.0f;
    squadmate_state.armor = 50.0f;
    squad.clear();
    shooter::gameplay::SquadMemberStatus op_status{};
    op_status.entity_id = local_player_id;
    op_status.callsign = "OP-1";
    op_status.position = spawn_pos;
    op_status.is_leader = true;
    squad.setMember(op_status);
    squad.updateMemberFromState(squadmate_state, spawn_pos);

    was_local_alive = true;
    prev_local_weapon_phase = shooter::weapons::WeaponPhase::Ready;
    hud_state.player_dead = false;
    pe_scene.syncObjectivesAndLoot(game_modes, loot_registry, sim_time_s);
    pe_scene.syncFromWorld(server, client, show_hitboxes, 0.0, 0.0);
    hud_state.pushKillFeed("[MAP] LOADED BAUNATAL ZOB PARKHAUS GLB (MULTI-DECK)");
    fs::plat::log("[shooter_web] Baunatal ZOB hot-swapped: glb_bytes=" +
                  std::to_string(baunatal_info.glb_byte_size) +
                  " bvh_tris=" + std::to_string(baunatal_info.bvh_triangle_count) +
                  " meshes=" + std::to_string(baunatal_info.static_mesh_count));
  }

  /**
   * Step 12 drag & drop raid launcher: builds any user-supplied `.glb` building into
   * the active world BVH + Progressive Engine scene, re-seats the player on the
   * discovered spawn, and re-initializes wetness, props, cameras and turrets.
   */
  void loadCustomGlbBuilding(const std::vector<std::uint8_t>& glb_bytes,
                             const std::string& filename) {
    if (glb_bytes.empty()) {
      hud_state.pushKillFeed("[GLB] EMPTY FILE REJECTED");
      return;
    }
    const std::string label =
        filename.empty() ? std::string("custom_building.glb") : filename;

    // Reset VFX attachment so the rebuilt scene gets its own combat VFX group.
    pe_scene.vfx = shooter::render::CombatVfxSystem{};
    const shooter::spatial::ParkhausArenaInfo info =
        shooter::spatial::buildBaunatalParkhausArena(bvh, &pe_scene, glb_bytes);
    const shooter::Vec3 spawn_pos = info.player_spawn;

    for (const auto& kv : cached_world_textures) {
      if (kv.second.img) {
        pe_scene.registerWorldTexture(
            kv.first, kv.second.img, kv.second.repeat_u, kv.second.repeat_v);
      }
    }

    weapon_viewmodel.init(pe_scene.scene);
    if (!cached_bolt_glb_bytes.empty()) {
      std::string why;
      if (!weapon_viewmodel.loadBoltRifleGlbBytes(cached_bolt_glb_bytes, &why)) {
        fs::plat::warn("[shooter_web] custom glb bolt reload failed: " + why);
      }
    }

    is_parkhaus_map = true;
    is_baunatal_map = false;
    map_label = "CUSTOM GLB";
    custom_glb_name = label.substr(0, 40);
    custom_glb_floor_count = info.floor_y_m.size();
    custom_glb_triangle_count = info.bvh_triangle_count;
    populateGameplayForParkhaus(info);
    configureGameMode(game_modes.mode() == shooter::gameplay::GameModeKind::Extraction);

    server = shooter::net::AuthoritativeCellWorld{};
    server.setWorldBvh(&bvh);
    server.setImpactBallistics(&ballistics_adapter);
    server.setCharacterProxy(&body_rig_adapter);
    server.setLagCompensationEnabled(true);

    local_player_id = server.spawnPlayer(spawn_pos, 0);
    for (std::size_t i = 0; i < info.bot_spawns.size() && i < 6u; ++i) {
      const shooter::Vec3& p = info.bot_spawns[i];
      const double dir_x = (i % 2 == 0) ? 1.0 : -1.0;
      server.spawnPatrolBot({p.x - 4.0 * dir_x, p.y, p.z},
                            {p.x + 4.0 * dir_x, p.y, p.z},
                            3.2 + 0.4 * static_cast<double>(i % 3),
                            1);
    }

    player_spawn_pos = spawn_pos;
    yaw_rad = 0.0f;
    pitch_rad = 0.0f;
    client.init(local_player_id, spawn_pos);
    c2s_channel.clear();
    s2c_channel.clear();
    interpolator.clear();
    applyAttachmentFlagsFromInventory();
    setupStep7Director(spawn_pos);

    std::vector<shooter::Vec3> extra_crates;
    if (info.loot_spawns.size() >= 1u) {
      extra_crates.push_back(info.loot_spawns[0]);
    }
    if (info.loot_spawns.size() >= 2u) {
      extra_crates.push_back(info.loot_spawns[1]);
    }
    setupStep8Systems(spawn_pos, extra_crates);
    npc_registry.spawnDefaultCampNpcs(spawn_pos);
    pe_scene.syncSafeZoneNpcs(npc_registry, sim_time_s);
    setupStep10DevArena(spawn_pos);
    setupStep11World(spawn_pos);
    // Step 12: rebuild wetness surfaces, cameras, turrets and tactical state.
    setupStep12Systems(spawn_pos);
    // Step 13: respawn ceiling lights, ALPHA-2, contract anchors and LOD chunks.
    setupStep13Systems(spawn_pos);
    // Step 14: spawn fortified tactical concrete window frames and sync BVH + scene.
    setupStep14CoverWindows(spawn_pos);
    // Step 15: reset Optics 2.0, ladders/ziplines, Optiwand, Squad AI 2.0 and Raid UX.
    setupStep15Systems(spawn_pos, arena_floor_ys);
    // Step 16: Safe-Zone-guarded mobs, dynamic lairs and the Bestiary codex.
    setupStep16Mobs(spawn_pos, arena_floor_ys);
    // Step 18: seed the natural-wildlife ecology (all eight species on the open
    // world) or clear it for an interior arena while the spawn Safe Zone stays a
    // permanent no-animal guard so editor-placed herds always respect it.
    setupStep18Wildlife();

    squadmate_state = shooter::CharacterProxyState{};
    squadmate_state.entity_id = squadmate_entity_id;
    squadmate_state.position = spawn_pos + shooter::Vec3{3.6, 0.0, -3.0};
    squadmate_state.team_id = 0;
    squadmate_state.alive = true;
    squadmate_state.health = 100.0f;
    squadmate_state.armor = 50.0f;
    squad.clear();
    shooter::gameplay::SquadMemberStatus op_status{};
    op_status.entity_id = local_player_id;
    op_status.callsign = "OP-1";
    op_status.position = spawn_pos;
    op_status.is_leader = true;
    squad.setMember(op_status);
    squad.updateMemberFromState(squadmate_state, spawn_pos);

    was_local_alive = true;
    prev_local_weapon_phase = shooter::weapons::WeaponPhase::Ready;
    hud_state.player_dead = false;
    pe_scene.syncObjectivesAndLoot(game_modes, loot_registry, sim_time_s);
    pe_scene.syncFromWorld(server, client, show_hitboxes, 0.0, 0.0);
    hud_state.custom_glb_name = custom_glb_name;

    char banner[160];
    std::snprintf(banner,
                  sizeof(banner),
                  "[GLB LOADED] %s (%zu floors, %zu tris)",
                  custom_glb_name.c_str(),
                  custom_glb_floor_count,
                  custom_glb_triangle_count);
    hud_state.pushKillFeed(banner);
    pushRaidBanner(banner, 7.0);
    fs::plat::log(std::string("[shooter_web] custom glb loaded: ") + banner);
  }

  /**
   * Step 17: authoring brush for an EMP transformer. `BiomeWorldSystem` owns its
   * three Power Station transformers privately, so an authored pad becomes a live
   * Electric Anomaly hazard in `InteractiveWorldSystem` (same EMP field, gas-mask
   * and hazard-HUD pipeline) plus a wireframe shockwave marker.
   */
  std::string addEditorEmpTransformer(const shooter::Vec3& position) {
    shooter::gameplay::HazardZone hz{};
    hz.kind = shooter::gameplay::HazardKind::ElectricAnomaly;
    hz.label = "EDITOR EMP TRANSFORMER";
    hz.center = position;
    hz.radius_m = 4.5;
    hz.dps = 10.0;
    (void)interactive_world.addHazard(hz);
    pe_scene.mob_renderer.spawnShockwaveRing(position, 15.0, 0x38bdf8u, 0.9);
    return std::string("[EDITOR] EMP TRANSFORMER @ (") +
           std::to_string(static_cast<int>(std::lround(position.x))) + ", " +
           std::to_string(static_cast<int>(std::lround(position.y))) + ", " +
           std::to_string(static_cast<int>(std::lround(position.z))) +
           ") - LIVE 4.5m EMP FIELD";
  }

  /**
   * Step 18: resolves an editor-placed wildlife anchor onto legal ground. The
   * wildlife controller refuses to place an animal inside the Village Safe Zone or
   * the Deep Rift footprint, so the authored point is pushed radially clear of the
   * active safe zone until the herd can actually stand there.
   */
  shooter::Vec3 resolveWildlifeSpawnPoint(const shooter::Vec3& requested) const {
    shooter::Vec3 out = requested;
    if (out.y < 0.0) {
      out.y = 0.0;
    }
    const shooter::Vec3 guard_center =
        is_biome_world_map ? oakridgeVillageCenter() : player_spawn_pos;
    const double guard_radius = is_biome_world_map ? 24.0 : kWildlifeSpawnSafeZoneM;
    const shooter::Vec3 delta{out.x - guard_center.x, 0.0, out.z - guard_center.z};
    const double dist = shooter::length(delta);
    if (dist >= guard_radius) {
      return out;
    }
    const double push = guard_radius + 1.5;
    if (dist < 1e-3) {
      return shooter::Vec3{guard_center.x + push, out.y, guard_center.z};
    }
    const double k = push / dist;
    return shooter::Vec3{guard_center.x + delta.x * k,
                         out.y,
                         guard_center.z + delta.z * k};
  }

  /**
   * Step 18: true when `pos` sits inside a permanent no-animal Safe Zone. The
   * step-7 spawn volume always counts; on the open-world map the whole Oakridge
   * Village hub does too, matching the guard the wildlife controller itself uses.
   */
  bool isInsideWildlifeSafeZone(const shooter::Vec3& pos) const {
    if (director.isInsideAnySafeZone(pos)) {
      return true;
    }
    if (!is_biome_world_map) {
      return false;
    }
    const shooter::Vec3 village = oakridgeVillageCenter();
    const shooter::Vec3 delta{pos.x - village.x, 0.0, pos.z - village.z};
    return shooter::length(delta) <= 24.0;
  }

  /**
   * Step 18: authoring brush for a Wildlife Prey Zone. Lands a Roe Deer pair plus
   * a Capercaillie on legal open forest ground outside every Safe Zone.
   */
  std::string addEditorWildlifePreyZone(const shooter::Vec3& position) {
    const shooter::Vec3 spot = resolveWildlifeSpawnPoint(position);
    (void)wildlife_sys.spawnPack(
        shooter::gameplay::WildlifeKind::RoeDeer, spot, 2u);
    (void)wildlife_sys.spawnAnimal(shooter::gameplay::WildlifeKind::Capercaillie,
                                   spot + shooter::Vec3{1.8, 0.0, 1.4});
    wildlife_renderer.sync(wildlife_sys, thermalActive(), sim_time_s, 0.0);
    return std::string("Placed Wildlife Prey Zone (Roe Deer + Capercaillie)");
  }

  /**
   * Step 18: authoring brush for a Wildlife Predator Den. Lands a Wolf pair plus
   * a Wild Boar on legal open forest ground outside every Safe Zone.
   */
  std::string addEditorWildlifePredatorDen(const shooter::Vec3& position) {
    const shooter::Vec3 spot = resolveWildlifeSpawnPoint(position);
    (void)wildlife_sys.spawnPack(shooter::gameplay::WildlifeKind::Wolf, spot, 2u);
    (void)wildlife_sys.spawnAnimal(shooter::gameplay::WildlifeKind::WildBoar,
                                   spot + shooter::Vec3{-2.2, 0.0, 1.9});
    wildlife_renderer.sync(wildlife_sys, thermalActive(), sim_time_s, 0.0);
    return std::string("Placed Wildlife Predator Den (Wolves + Boar)");
  }

  /**
   * Step 17: authoring brush for an Arcane portal pad. The pad is registered as a
   * two-way link back to Oakridge Village and driven by `stepEditorArcanePortals`.
   */
  std::string addEditorArcanePortal(const shooter::Vec3& position) {
    editor_arcane_portals.push_back(position);
    editor_arcane_portal_cooldowns.push_back(0.0);
    pe_scene.mob_renderer.spawnShockwaveRing(position, 3.2, 0xc084fcu, 0.8);
    return std::string("[EDITOR] ARCANE PORTAL @ (") +
           std::to_string(static_cast<int>(std::lround(position.x))) + ", " +
           std::to_string(static_cast<int>(std::lround(position.y))) + ", " +
           std::to_string(static_cast<int>(std::lround(position.z))) +
           ") - LINKS TO OAKRIDGE VILLAGE";
  }

  /**
   * Step 17: advances every authored Arcane portal pad and transfers the operator
   * back to Oakridge Village when they step onto one.
   */
  void stepEditorArcanePortals(const shooter::Vec3& player_pos, bool player_alive,
                               double dt_s) {
    const std::size_t count = std::min(editor_arcane_portals.size(),
                                       editor_arcane_portal_cooldowns.size());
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

  /**
   * Spawns one placed scenario object live into the running world. Shared by the
   * in-game map editor brush and the JSON import path so both stay identical.
   */
  std::string spawnScenarioObjectLive(
      const shooter::gameplay::PlacedScenarioObject& placed) {
    using shooter::gameplay::ScenarioPropKind;
    const ScenarioPropKind kind = placed.kind;
    const std::string label =
        placed.label.empty()
            ? std::string(shooter::gameplay::scenarioPropKindName(kind))
            : placed.label;
    switch (kind) {
      case ScenarioPropKind::ExplosiveBarrel:
        director.addExplosiveBarrel(placed.position, 35.0f);
        break;
      case ScenarioPropKind::VaultFence: {
        shooter::gameplay::VaultableFence f{};
        f.fence_id = 9200u + placed.object_id;
        f.center = {placed.position.x, placed.position.y + 0.52, placed.position.z};
        f.half_extents = {2.2, 0.52, 0.14};
        vault_fences.push_back(f);
        syncVaultFencesToBvh();
        third_person_rig.syncVaultFences(vault_fences);
        break;
      }
      case ScenarioPropKind::SupplyCrate: {
        shooter::gameplay::LootItem a{};
        a.item_id = 500u + placed.object_id;
        a.kind = shooter::gameplay::LootItemKind::AmmoBox;
        a.subtype = 1;
        a.quantity = 45;
        a.value_credits = 50;
        a.label = "5.56 AMMO BOX";
        shooter::gameplay::LootItem b{};
        b.item_id = 600u + placed.object_id;
        b.kind = shooter::gameplay::LootItemKind::Medkit;
        b.subtype = 0;
        b.quantity = 1;
        b.value_credits = 200;
        b.label = "FIELD MEDKIT";
        (void)crate_registry.addCrate("EDITOR SUPPLY CRATE", placed.position, {a, b});
        break;
      }
      case ScenarioPropKind::GroundWeapon: {
        const std::uint16_t wid =
            (placed.subtype >= 1u && placed.subtype <= 7u) ? placed.subtype : 5u;
        (void)ground_weapons.spawnGroundWeapon(wid, placed.position, placed.yaw_rad);
        third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
        break;
      }
      case ScenarioPropKind::HazardPocket: {
        shooter::gameplay::HazardZone hz{};
        hz.kind = (placed.subtype == static_cast<std::uint16_t>(
                                      shooter::gameplay::HazardKind::Radiation))
                      ? shooter::gameplay::HazardKind::Radiation
                      : shooter::gameplay::HazardKind::ToxicGas;
        hz.label = label;
        hz.center = placed.position;
        hz.radius_m = 3.5;
        hz.dps = (hz.kind == shooter::gameplay::HazardKind::Radiation) ? 10.0 : 12.0;
        (void)interactive_world.addHazard(hz);
        break;
      }
      case ScenarioPropKind::BotSpawn: {
        static std::uint16_t editor_bot_seq = 0u;
        if (editor_bot_seq < 65000u) {
          ++editor_bot_seq;
        }
        const shooter::EntityId bot_id = server.spawnPatrolBotWithId(
            0x7000ULL + editor_bot_seq,
            placed.position + shooter::Vec3{-2.0, 0.0, 0.0},
            placed.position + shooter::Vec3{2.0, 0.0, 0.0},
            3.2,
            1);
        editor_bot_ids[placed.object_id] = bot_id;
        director.registerTacticalBot(bot_id, placed.position);
        prev_bot_phases.push_back(shooter::weapons::WeaponPhase::Ready);
        break;
      }
      case ScenarioPropKind::SafeZoneAnchor: {
        shooter::gameplay::SafeZoneVolume sz{};
        sz.id = 100u + placed.object_id;
        sz.center = placed.position;
        sz.radius_m = 5.0;
        sz.min_y = placed.position.y - 2.0;
        sz.max_y = placed.position.y + 6.0;
        sz.stash_access = true;
        director.addSafeZone(sz);
        break;
      }
      case ScenarioPropKind::InteractiveDoor: {
        shooter::gameplay::InteractiveDoor door{};
        door.label = "EDITOR DOOR";
        door.hinge_pos = placed.position;
        door.base_yaw_rad = placed.yaw_rad;
        door.locked = false;
        (void)interactive_world.addDoor(door);
        break;
      }
      case ScenarioPropKind::SecurityCamera: {
        shooter::gameplay::SecurityCamera cam{};
        cam.label = "EDITOR CCTV";
        cam.mount_pos = {placed.position.x, placed.position.y + 2.45, placed.position.z};
        cam.base_yaw_rad = placed.yaw_rad;
        cam.current_yaw_rad = placed.yaw_rad;
        for (std::size_t i = 0; i < arena_floor_ys.size(); ++i) {
          if (placed.position.y >= arena_floor_ys[i] - 0.4) {
            cam.floor_index = static_cast<int>(i);
          }
        }
        (void)security_events.addCamera(cam);
        break;
      }
      case ScenarioPropKind::AutoTurret: {
        shooter::gameplay::AutoTurret tur{};
        tur.label = "EDITOR TURRET";
        tur.base_pos = {placed.position.x, placed.position.y + 1.05, placed.position.z};
        tur.yaw_rad = placed.yaw_rad;
        for (std::size_t i = 0; i < arena_floor_ys.size(); ++i) {
          if (placed.position.y >= arena_floor_ys[i] - 0.4) {
            tur.floor_index = static_cast<int>(i);
          }
        }
        (void)security_events.addTurret(tur);
        break;
      }
      case ScenarioPropKind::AirdropPad: {
        airdrop_pad_pos = placed.position;
        pushRaidBanner("[RAID] AIRDROP PAD MARKED - PRESS F8");
        break;
      }
      case ScenarioPropKind::TacticalWindow: {
        shooter::gameplay::TacticalWindowProp win{};
        win.center = placed.position;
        win.yaw_rad = placed.yaw_rad;
        win.width_m = 2.6;
        win.aperture_width_m = 1.25;
        win.sill_height_m = 1.05;
        win.aperture_height_m = 1.05;
        win.wall_height_m = 2.65;
        win.thickness_m = 0.24;
        win.has_glass = true;
        win.glass_broken = false;
        std::vector<shooter::spatial::Triangle> tris = bvh.triangles();
        tris.reserve(tris.size() + 96u);
        (void)cover_ctrl.addTacticalWindow(win, &tris, &director);
        bvh.build(std::move(tris));
        pe_scene.syncTacticalWindows(cover_ctrl.windows());
        break;
      }
      case ScenarioPropKind::Ladder: {
        (void)vertical_ctrl.addLadder(placed.position, 3.4, placed.yaw_rad, label);
        pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
        break;
      }
      case ScenarioPropKind::Zipline: {
        const shooter::Vec3 start_pos{placed.position.x,
                                      placed.position.y + 2.4,
                                      placed.position.z};
        const shooter::Vec3 end_pos{
            placed.position.x - std::sin(placed.yaw_rad) * 9.0,
            placed.position.y + 1.2,
            placed.position.z - std::cos(placed.yaw_rad) * 9.0};
        (void)vertical_ctrl.addZipline(start_pos, end_pos, 12.5, 0.55, label);
        pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
        break;
      }
      case ScenarioPropKind::MobLair: {
        const std::uint32_t lair_id = mobs_sys.addLair(
            placed.position,
            shooter::gameplay::MobKind::VoltPack,
            shooter::gameplay::MobKind::Phantom,
            label.empty() ? std::string("EDITOR ANOMALY LAIR") : label);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
        hud_state.pushKillFeed("[MOBS] LAIR #" + std::to_string(lair_id) +
                               " SPAWNED: " + label);
        break;
      }
      case ScenarioPropKind::MobPhantom: {
        (void)mobs_sys.spawnMob(shooter::gameplay::MobKind::Phantom, placed.position);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
        break;
      }
      case ScenarioPropKind::MobKineticPsy: {
        (void)mobs_sys.spawnMob(placed.subtype == 1u
                                    ? shooter::gameplay::MobKind::PsyWeaver
                                    : shooter::gameplay::MobKind::Kinetic,
                                placed.position);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
        break;
      }
      case ScenarioPropKind::MobHeavyBoss: {
        (void)mobs_sys.spawnMob(shooter::gameplay::MobKind::GravBehemoth,
                                placed.position);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
        hud_state.pushKillFeed("[MOBS] GRAV-BEHEMOTH BREACHED THE SECTOR");
        pushRaidBanner("[MOBS] GRAV-BEHEMOTH - 3-PHASE APEX THREAT", 5.0);
        break;
      }
      // Step 17: four biome & Deep Rift Chasm authoring brushes.
      case ScenarioPropKind::BiomeAnchor: {
        const shooter::gameplay::BiomeSample sample =
            biome_world.sampleAt(placed.position);
        hud_state.pushKillFeed(std::string("[EDITOR] BIOME ANCHOR: ") +
                               shooter::gameplay::biomeKindName(sample.dominant) +
                               " - " + sample.region_label);
        pe_scene.mob_renderer.spawnShockwaveRing(
            placed.position, 8.0, shooter::gameplay::biomeAccentHex(sample.dominant), 0.9);
        break;
      }
      case ScenarioPropKind::EmpTransformer: {
        // The editor brush authors the live hazard; the three Power Station
        // transformers owned by BiomeWorldSystem stay on their own recharge cycle.
        hud_state.pushKillFeed(addEditorEmpTransformer(placed.position));
        break;
      }
      case ScenarioPropKind::ArcanePortal: {
        const std::string portal_msg = addEditorArcanePortal(placed.position);
        hud_state.pushKillFeed(portal_msg);
        break;
      }
      case ScenarioPropKind::RiftBossLair: {
        const std::uint32_t lair_id = mobs_sys.addLair(
            placed.position,
            shooter::gameplay::MobKind::GravBehemoth,
            shooter::gameplay::MobKind::Kinetic,
            "EDITOR RIFT BOSS LAIR");
        (void)mobs_sys.scaleLairHealth(lair_id, 2.5f);
        pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
        hud_state.pushKillFeed("[EDITOR] RIFT BOSS LAIR #" + std::to_string(lair_id) +
                               " - 2.5x HP GRAV-BEHEMOTH RAID NEST");
        pushRaidBanner("[RAID] EDITOR RIFT BOSS LAIR ONLINE", 5.0);
        break;
      }
      case ScenarioPropKind::WildlifePreyZone: {
        const std::string prey_msg = addEditorWildlifePreyZone(placed.position);
        hud_state.pushKillFeed("[EDITOR] " + prey_msg);
        break;
      }
      case ScenarioPropKind::WildlifePredatorDen: {
        const std::string den_msg = addEditorWildlifePredatorDen(placed.position);
        hud_state.pushKillFeed("[EDITOR] " + den_msg);
        pushRaidBanner("[HUNT] PREDATOR DEN MARKED - MIND THE WIND", 4.0);
        break;
      }
      default:
        break;
    }
    return label;
  }

  /**
   * Step 12 Scenario Editor 2.0 import: parses scenario JSON, rebuilds every placed
   * object live in the running world, and reports a confirmation toast.
   */
  bool importScenarioJsonLive(const std::string& json_text) {
    // Validate into a staging editor first so a malformed payload never destroys
    // the live world.
    shooter::gameplay::ScenarioMapEditor staging;
    std::size_t loaded = 0u;
    std::string why;
    if (!staging.importScenarioJson(json_text, &loaded, &why)) {
      hud_state.pushKillFeed("[EDITOR] JSON IMPORT REJECTED: " +
                             (why.empty() ? std::string("PARSE ERROR") : why));
      return false;
    }

    // Tear down the previous live scenario objects (bots, fences, placed props).
    clearEditorProps();
    syncVaultFencesToBvh();

    // Restore the parsed list on the live editor so a later EXPORT JSON keeps it.
    if (!map_editor.importScenarioJson(json_text, &loaded, &why)) {
      hud_state.pushKillFeed("[EDITOR] JSON IMPORT REJECTED: " +
                             (why.empty() ? std::string("PARSE ERROR") : why));
      return false;
    }

    std::size_t spawned = 0u;
    for (const auto& placed : map_editor.objects()) {
      (void)spawnScenarioObjectLive(placed);
      ++spawned;
    }
    map_editor.setEnabled(false);
    syncStep11Buttons();

    hud_state.pushKillFeed("[EDITOR] IMPORTED " + std::to_string(spawned) + " OBJECTS");
    pushRaidBanner("[SCENARIO] IMPORTED " + std::to_string(spawned) + " OBJECTS", 5.0);
    playSfxTone("ui_click");
    return true;
  }

  fs::Task<void> loadTextureAssetCoroutine(std::string rel_path,
                                           std::string key,
                                           double repeat_u,
                                           double repeat_v) {
    fs::Image img = co_await fs::loadImage(resolveAssetUrl(rel_path));
    if (!img) {
      fs::plat::warn("[shooter_web] failed to decode texture " + rel_path);
      co_return;
    }
    cached_world_textures[key] = CachedWorldTex{img, repeat_u, repeat_v};
    pe_scene.registerWorldTexture(key, img, repeat_u, repeat_v);
  }

  fs::Task<void> loadIconAssetCoroutine(std::string key) {
    const std::string rel = "assets/icons/" + key + ".png";
    fs::Image img = co_await fs::loadImage(resolveAssetUrl(rel));
    if (!img) {
      co_return;
    }
    hud_icons.insert_or_assign(key, img);
  }

  void startAsyncAssetLoading() {
    // 1. Articulated Poly Haven bolt-action rifle GLB for first-person viewmodel.
    loadGlbAssetCoroutine("assets/models/bolt_action_rifle_7_62.glb", 0, "bolt_action_rifle_7_62").detach();

    // 2. Poly Haven CC0 world prop models.
    loadGlbAssetCoroutine("assets/models/barrel_explosive.glb", 1, "barrel_explosive").detach();
    loadGlbAssetCoroutine("assets/models/ammo_box.glb", 1, "ammo_box").detach();
    loadGlbAssetCoroutine("assets/models/medical_box.glb", 1, "medical_box").detach();
    loadGlbAssetCoroutine("assets/models/old_gas_mask.glb", 1, "old_gas_mask").detach();
    loadGlbAssetCoroutine("assets/models/binoculars.glb", 1, "binoculars").detach();
    loadGlbAssetCoroutine("assets/models/mobs/acid_husk.glb", 2, "acid_husk").detach();
    loadGlbAssetCoroutine("assets/models/mobs/grav_behemoth.glb", 2, "grav_behemoth").detach();
    loadGlbAssetCoroutine("assets/models/mobs/kinetic.glb", 2, "kinetic").detach();
    loadGlbAssetCoroutine("assets/models/mobs/psy_weaver.glb", 2, "psy_weaver").detach();
    loadGlbAssetCoroutine("assets/models/mobs/volt_pack.glb", 2, "volt_pack").detach();
    loadGlbAssetCoroutine("assets/models/mobs/aegis_breacher.glb", 2, "aegis_breacher").detach();
    loadGlbAssetCoroutine("assets/models/mobs/phantom.glb", 2, "phantom").detach();
    loadGlbAssetCoroutine("assets/models/mobs/anomaly_lair.glb", 2, "anomaly_lair").detach();

    // 2b. Sculpted Step-18 Natural Biome wildlife GLB models (8/8 species).
    loadGlbAssetCoroutine("assets/models/wildlife/wolf.glb", 3, "wolf").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/wild_boar.glb", 3, "wild_boar").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/brown_bear.glb", 3, "brown_bear").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/roe_deer.glb", 3, "roe_deer").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/forest_spider.glb", 3, "forest_spider").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/feral_dog.glb", 3, "feral_dog").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/mountain_ram.glb", 3, "mountain_ram").detach();
    loadGlbAssetCoroutine("assets/models/wildlife/capercaillie.glb", 3, "capercaillie").detach();

    // 2c. Phase-2 sculpted Dungeon Bosses, Cryo Elites & Union/Factory Robots (7/7).
    loadGlbAssetCoroutine("assets/models/mobs/rift_leviathan.glb", 4, "rift_leviathan").detach();
    loadGlbAssetCoroutine("assets/models/mobs/slag_golem.glb", 4, "slag_golem").detach();
    loadGlbAssetCoroutine("assets/models/mobs/polar_bear.glb", 4, "polar_bear").detach();
    loadGlbAssetCoroutine("assets/models/mobs/yeti.glb", 4, "yeti").detach();
    loadGlbAssetCoroutine("assets/models/robots/corrupted_factory_bot.glb", 4, "corrupted_factory_bot").detach();
    loadGlbAssetCoroutine("assets/models/robots/fpv_fiber_drone.glb", 4, "fpv_fiber_drone").detach();
    loadGlbAssetCoroutine("assets/models/robots/union_mech.glb", 4, "union_mech").detach();

    // 2d. Phase-3 core Poly Haven CC0 dungeon prop kit preload (streamed cleanly under 350 KiB each).
    loadGlbAssetCoroutine("assets/models/dungeon_props/rock_face_01.glb", 5, "rock_face_01").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/boulder_01.glb", 5, "boulder_01").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/barrel_stove.glb", 5, "barrel_stove").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/flood_lights.glb", 5, "flood_lights").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/old_military_crate.glb", 5, "old_military_crate").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/concrete_road_barrier.glb", 5, "concrete_road_barrier").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/portable_generator.glb", 5, "portable_generator").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/modular_pipes.glb", 5, "modular_pipes").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/modular_chainlink_fence.glb", 5, "modular_chainlink_fence").detach();
    loadGlbAssetCoroutine("assets/models/dungeon_props/power_box_01.glb", 5, "power_box_01").detach();
    if (is_dungeon_map) {
      loadExtendedDungeonProps();
    }

    // 3. Poly Haven CC0 world surface textures.
    loadTextureAssetCoroutine("assets/textures/concrete_floor.jpg", "concrete_floor", 6.0, 6.0).detach();
    loadTextureAssetCoroutine("assets/textures/concrete_wall.jpg", "concrete_wall", 4.0, 2.0).detach();
    loadTextureAssetCoroutine("assets/textures/rusty_metal.jpg", "rusty_metal", 3.0, 3.0).detach();
    loadTextureAssetCoroutine("assets/textures/asphalt_road.jpg", "asphalt_road", 8.0, 8.0).detach();

    // 4. All 16 baked studio PNG icons for quickbar and 5x4 inventory/stash grids.
    static const char* kIconKeys[] = {
        "ammo_box",
        "armor_plate",
        "barrel_explosive",
        "binoculars",
        "bolt_action_rifle_7_62",
        "carbine_556",
        "ext_mag",
        "fish_knife",
        "medical_box",
        "old_gas_mask",
        "pistol_9mm",
        "red_dot",
        "scope_4x",
        "smoke_can",
        "suppressor",
        "vertical_grip",
    };
    for (const char* key : kIconKeys) {
      loadIconAssetCoroutine(key).detach();
    }
  }

  void equipPrimaryWeapon(std::uint16_t weapon_id) {
    primary_weapon_id = weapon_id;
    applyAttachmentFlagsFromInventory();
    // Keep the third-person holster sling loadout in sync with every weapon switch.
    mount_loadout.setActiveWeapon(weapon_id);
    if (!isWsLive()) {
      if (auto* slot = findLocalServerSlotMut()) {
        if (weapon_id == 2u) {
          slot->active_slot = 1;
        } else {
          slot->active_slot = 0;
          if (slot->primary_weapon.weapon_id != weapon_id) {
            const std::uint16_t reserve = initialReserveAmmoForWeapon(weapon_id);
            slot->primary_weapon = shooter::weapons::makeInitialWeaponState(
                active_primary_spec, reserve);
          } else {
            slot->primary_weapon.ammo_in_mag = std::min<std::uint16_t>(
                active_primary_spec.mag_capacity, slot->primary_weapon.ammo_in_mag);
          }
        }
      }
    }
    hud_state.pushKillFeed(std::string("[ALL] EQUIPPED ") + weaponDisplayName(weapon_id));
    playSfxTone("ui_click");
  }

  shooter::weapons::WeaponState activeLocalWeaponState() const {
    if (isWsLive() && ws_client) {
      return ws_client->predicted().localWeaponState();
    }
    if (const auto* sslot = server.findPlayer(local_player_id)) {
      return (sslot->active_slot == 0) ? sslot->primary_weapon : sslot->secondary_weapon;
    }
    return client.localWeaponState();
  }

  void toggleAttachmentEquip(shooter::gameplay::AttachmentKind kind) {
    if (kind == shooter::gameplay::AttachmentKind::None) {
      return;
    }
    auto it = std::find(player_inventory.primary_attachments.begin(),
                        player_inventory.primary_attachments.end(), kind);
    if (it != player_inventory.primary_attachments.end()) {
      player_inventory.primary_attachments.erase(it);
      hud_state.pushKillFeed(std::string("[ALL] UNEQUIPPED ") + attachmentShortName(kind));
    } else {
      player_inventory.primary_attachments.push_back(kind);
      hud_state.pushKillFeed(std::string("[ALL] EQUIPPED ") + attachmentShortName(kind));
    }
    applyAttachmentFlagsFromInventory();
    playSfxTone("ui_click");
  }

  void dropBackpackCellToWorld(std::size_t idx) {
    if (idx >= backpack_attachments.size() && idx >= backpack_loot.size()) {
      return;
    }
    shooter::gameplay::LootItem drop{};
    drop.item_id = static_cast<std::uint32_t>(idx + 100u);
    if (idx < backpack_attachments.size()) {
      const auto& cell = backpack_attachments[idx];
      drop.kind = shooter::gameplay::LootItemKind::Attachment;
      drop.subtype = cell.subtype;
      drop.quantity = 1u;
      drop.value_credits = cell.value_credits;
      drop.label = cell.label;
      const auto kind = static_cast<shooter::gameplay::AttachmentKind>(cell.subtype);
      auto it = std::find(player_inventory.primary_attachments.begin(),
                          player_inventory.primary_attachments.end(), kind);
      if (it != player_inventory.primary_attachments.end()) {
        player_inventory.primary_attachments.erase(it);
        applyAttachmentFlagsFromInventory();
      }
      backpack_attachments.erase(backpack_attachments.begin() + static_cast<std::ptrdiff_t>(idx));
    } else {
      const std::size_t loot_idx = idx - backpack_attachments.size();
      if (loot_idx < backpack_loot.size()) {
        const auto& cell = backpack_loot[loot_idx];
        drop.kind = static_cast<shooter::gameplay::LootItemKind>(cell.category);
        drop.subtype = cell.subtype;
        drop.quantity = cell.quantity;
        drop.value_credits = cell.value_credits;
        drop.label = cell.label;
        backpack_loot.erase(backpack_loot.begin() + static_cast<std::ptrdiff_t>(loot_idx));
        for (auto it = player_inventory.backpack.begin(); it != player_inventory.backpack.end(); ++it) {
          if (it->label == cell.label) {
            player_inventory.backpack.erase(it);
            break;
          }
        }
      }
    }
    const shooter::Vec3 fwd = shooter::lookDirection(yaw_rad, 0.0);
    const shooter::Vec3 drop_pos = player_spawn_pos + fwd * 1.8;
    (void)loot_registry.spawnDrop(drop_pos, drop);
    hud_state.pushKillFeed("[LOOT] DROPPED " + drop.label);
    playSfxTone("ui_click");
  }

  void activateInventoryCell(std::size_t idx) {
    if (hud_state.inventory_tab == 0) {
      // Attachments (in backpack_attachments) always toggle equip/unequip directly onto the 3D rifle.
      if (idx < backpack_attachments.size()) {
        const auto& cell = backpack_attachments[idx];
        toggleAttachmentEquip(static_cast<shooter::gameplay::AttachmentKind>(cell.subtype));
        return;
      }
      const std::size_t loot_idx = idx - backpack_attachments.size();
      // Loot / consumables in Safe Zone bank to persistent Stash on LMB click.
      if (hud_state.in_safe_zone && loot_idx < backpack_loot.size()) {
        const auto cell = backpack_loot[loot_idx];
        if (stash_cells_storage.size() < 20u) {
          stash_cells_storage.push_back(cell);
          backpack_loot.erase(backpack_loot.begin() + static_cast<std::ptrdiff_t>(loot_idx));
          for (auto it = player_inventory.backpack.begin(); it != player_inventory.backpack.end(); ++it) {
            if (it->label == cell.label) {
              player_inventory.backpack.erase(it);
              break;
            }
          }
          stash_credits += cell.value_credits;
          // Step 13: banking loot also strips reusable scrap / electronics parts
          // for Workbench crafting and Hideout upgrades.
          salvageLootValue(cell.value_credits);
          saveStashPersistence();
          saveFighterProfileWeb();
          hud_state.pushKillFeed("[STASH] BANKED " + cell.label + " +" +
                                 std::to_string(cell.value_credits) + " CR");
          playSfxTone("ui_click");
          return;
        }
      }
      if (loot_idx < backpack_loot.size()) {
        const auto& cell = backpack_loot[loot_idx];
        if (cell.category == 1u) {
          if (player_inventory.armor_plates > 0u) {
            --player_inventory.armor_plates;
            if (auto* slot = findLocalServerSlotMut()) {
              slot->character.armor = std::min(100.0f, slot->character.armor + 50.0f);
            }
            hud_state.pushKillFeed("[ALL] APPLIED ARMOR PLATE");
            playSfxTone("ui_click");
          }
        } else if (cell.category == 2u) {
          if (player_inventory.medkits > 0u) {
            --player_inventory.medkits;
            if (auto* slot = findLocalServerSlotMut()) {
              slot->character.health = std::min(100.0f, slot->character.health + 60.0f);
            }
            hud_state.pushKillFeed("[ALL] USED FIELD MEDKIT");
            playSfxTone("ui_click");
          }
        } else if (cell.category == 0u) {
          pickup_ammo_bonus = static_cast<std::uint16_t>(std::min<int>(
              9999, static_cast<int>(pickup_ammo_bonus) + static_cast<int>(cell.quantity)));
          if (auto* slot = findLocalServerSlotMut()) {
            slot->primary_weapon.reserve_ammo = static_cast<std::uint16_t>(std::min<int>(
                9999, static_cast<int>(slot->primary_weapon.reserve_ammo) +
                          static_cast<int>(cell.quantity)));
          }
          hud_state.pushKillFeed("[LOOT] LOADED +" + std::to_string(cell.quantity) + " AMMO");
          playSfxTone("ui_click");
        } else if (cell.category == 3u) {
          toggleAttachmentEquip(static_cast<shooter::gameplay::AttachmentKind>(cell.subtype));
        }
      }
    } else if (hud_state.inventory_tab == 1) {
      // Stash tab: left click withdraws item into backpack.
      if (idx < stash_cells_storage.size() && backpack_attachments.size() + backpack_loot.size() < 20u) {
        const auto cell = stash_cells_storage[idx];
        if (cell.category == 3u) {
          const auto kind = static_cast<shooter::gameplay::AttachmentKind>(cell.subtype);
          if (std::find(player_inventory.primary_attachments.begin(),
                        player_inventory.primary_attachments.end(), kind) ==
              player_inventory.primary_attachments.end()) {
            player_inventory.primary_attachments.push_back(kind);
            applyAttachmentFlagsFromInventory();
            backpack_attachments.push_back(cell);
          }
        } else {
          backpack_loot.push_back(cell);
        }
        stash_cells_storage.erase(stash_cells_storage.begin() + static_cast<std::ptrdiff_t>(idx));
        saveStashPersistence();
        hud_state.pushKillFeed("[STASH] WITHDREW " + cell.label);
        playSfxTone("ui_click");
      }
    } else if (hud_state.inventory_tab == 2) {
      // Trader tab: left click buys trader_offers[idx] with Faction Reputation pricing.
      const auto& offers = trader.catalog();
      if (idx < offers.size()) {
        const auto& offer = offers[idx];
        const std::uint32_t final_price = factionAdjustedTraderPrice(offer.buy_price_credits);
        if (wallet_credits < final_price) {
          hud_state.pushKillFeed("[TRADER] NEED " + std::to_string(final_price) + " CR");
        } else if (player_inventory.pickupItem(offer.item)) {
          wallet_credits -= final_price;
          saveWalletPersistence();
          syncStep8UiLists();
          hud_state.pushKillFeed("[TRADER] BOUGHT " + offer.item.label + " (-" +
                                 std::to_string(final_price) + " CR)");
          playSfxTone("ui_click");
        } else {
          hud_state.pushKillFeed("[TRADER] CANNOT ACQUIRE ITEM");
        }
      }
    } else if (hud_state.inventory_tab == 3) {
      // Mail tab: left click claims mail_parcels[idx].
      const auto inbox = mail_box.inboxFor(player_callsign);
      if (idx < inbox.size()) {
        std::string err;
        const auto parcel = inbox[idx];
        if (mail_box.claimParcel(parcel.parcel_id, player_callsign,
                                 player_inventory, wallet_credits, &err)) {
          saveWalletPersistence();
          syncStep8UiLists();
          hud_state.pushKillFeed("[MAIL] CLAIMED " + parcel.subject);
          playSfxTone("ui_click");
        } else {
          hud_state.pushKillFeed(err.empty() ? "[MAIL] CANNOT CLAIM PARCEL"
                                             : ("[MAIL] " + err));
        }
      }
    } else if (hud_state.inventory_tab == 4) {
      // Quests tab: left click accepts Available or claims Completed contracts.
      const auto& contracts = quest_journal.contracts();
      if (idx < contracts.size()) {
        const shooter::gameplay::QuestContract contract = contracts[idx];
        if (contract.status == shooter::gameplay::QuestStatus::Available ||
            contract.status == shooter::gameplay::QuestStatus::Rewarded) {
          if (quest_journal.acceptQuest(contract.quest_id)) {
            syncStep9UiLists();
            hud_state.pushKillFeed("[QUESTS] ACCEPTED: " + contract.title);
            playSfxTone("ui_click");
          }
        } else if (contract.status == shooter::gameplay::QuestStatus::Completed) {
          std::string msg;
          if (quest_journal.claimCompletedReward(contract.quest_id,
                                                 player_callsign,
                                                 mail_box,
                                                 faction_rep,
                                                 sim_time_s,
                                                 &msg)) {
            syncStep8UiLists();
            hud_state.pushKillFeed(msg.empty()
                                       ? ("[QUESTS] REWARD SENT: " + contract.title)
                                       : ("[QUESTS] " + msg));
            playSfxTone("ui_click");
          } else {
            hud_state.pushKillFeed("[QUESTS] REWARD NOT READY");
          }
        } else if (contract.status == shooter::gameplay::QuestStatus::Active) {
          hud_state.pushKillFeed("[QUESTS] ACTIVE: " + contract.title + " (" +
                                 std::to_string(contract.current_count) + "/" +
                                 std::to_string(contract.target_count) + ")");
        }
      }
    } else if (hud_state.inventory_tab == 5) {
      // HIDEOUT tab: click a module card to buy its next upgrade level.
      const auto& mods = hideout_econ.modules();
      if (idx < mods.size()) {
        const shooter::gameplay::HideoutModuleKind kind = mods[idx].kind;
        std::string log;
        std::uint32_t wallet = stash_credits;
        if (hideout_econ.upgradeModule(kind, wallet, &log)) {
          stash_credits = wallet;
          hideout_bonuses = hideout_econ.computeBonuses();
          saveStashPersistence();
          saveFighterProfileWeb();
          refreshStep13UiLists();
          hud_state.pushKillFeed("[HIDEOUT] " + log);
          pushRaidBanner("[HIDEOUT] " + log, 4.0);
          playSfxTone("ui_click");
        } else {
          hud_state.pushKillFeed("[HIDEOUT] " +
                                 (log.empty() ? std::string("UPGRADE FAILED") : log));
        }
      }
    } else if (hud_state.inventory_tab == 6) {
      // CRAFT/MKT tab: offer_id 1..99 crafts a recipe, 100+ buys a listing.
      const auto& offers = hud_state.craft_market_offers;
      if (idx < offers.size()) {
        const std::uint32_t offer_id = offers[idx].offer_id;
        std::uint32_t wallet = stash_credits;
        std::string log;
        if (offer_id < 100u) {
          shooter::gameplay::CraftOutputKind kind =
              shooter::gameplay::CraftOutputKind::AmmoAp;
          std::uint16_t qty = 0u;
          if (hideout_econ.craftRecipe(offer_id, wallet, &kind, &qty, &log)) {
            stash_credits = wallet;
            applyCraftedOutput(kind, qty);
            saveStashPersistence();
            saveFighterProfileWeb();
            refreshStep13UiLists();
            hud_state.pushKillFeed("[CRAFT] " + log);
            playSfxTone("ui_click");
          } else {
            hud_state.pushKillFeed("[CRAFT] " +
                                   (log.empty() ? std::string("CRAFT FAILED") : log));
          }
        } else {
          shooter::gameplay::CraftOutputKind kind =
              shooter::gameplay::CraftOutputKind::AmmoAp;
          const std::uint32_t listing_id = offer_id - 100u;
          if (hideout_econ.buyMarketListing(listing_id, wallet, &kind, &log)) {
            stash_credits = wallet;
            applyCraftedOutput(kind, 1u);
            saveStashPersistence();
            saveFighterProfileWeb();
            refreshStep13UiLists();
            hud_state.pushKillFeed("[MARKET] " + log);
            playSfxTone("ui_click");
          } else {
            hud_state.pushKillFeed("[MARKET] " +
                                   (log.empty() ? std::string("PURCHASE FAILED") : log));
          }
        }
      }
    }
  }

  /** Routes a crafted or purchased output into the live inventory / gadget stock. */
  void applyCraftedOutput(shooter::gameplay::CraftOutputKind kind, std::uint16_t qty) {
    const int amount = static_cast<int>(std::max<std::uint16_t>(1u, qty));
    switch (kind) {
      case shooter::gameplay::CraftOutputKind::AmmoAp:
        ammo_type = shooter::gameplay::AmmoType::AP;
        pickup_ammo_bonus = static_cast<std::uint16_t>(
            std::min<int>(9999, static_cast<int>(pickup_ammo_bonus) + amount));
        hud_state.pushKillFeed("[CRAFT] " + std::to_string(amount) + " AP ROUNDS LOADED");
        break;
      case shooter::gameplay::CraftOutputKind::AmmoTracer:
        ammo_type = shooter::gameplay::AmmoType::Tracer;
        pickup_ammo_bonus = static_cast<std::uint16_t>(
            std::min<int>(9999, static_cast<int>(pickup_ammo_bonus) + amount));
        hud_state.pushKillFeed("[CRAFT] " + std::to_string(amount) + " TRACER ROUNDS LOADED");
        break;
      case shooter::gameplay::CraftOutputKind::GasMaskFilter:
        gas_mask.owned = true;
        gas_mask.filter_ratio = 1.0;
        mask_filter_warned = false;
        hud_state.pushKillFeed("[CRAFT] GAS MASK FILTER REPLACED");
        break;
      case shooter::gameplay::CraftOutputKind::Medkit:
        player_inventory.medkits = static_cast<std::uint8_t>(
            std::min<int>(9, static_cast<int>(player_inventory.medkits) + amount));
        hud_state.pushKillFeed("[CRAFT] +" + std::to_string(amount) + " MEDKIT");
        break;
      case shooter::gameplay::CraftOutputKind::TripwireMine:
        gadgets.addInventoryCharges(amount, 0);
        hud_state.pushKillFeed("[CRAFT] +" + std::to_string(amount) +
                               " TRIPWIRE MINE (- TO PLACE)");
        break;
      case shooter::gameplay::CraftOutputKind::RemoteC4:
        gadgets.addInventoryCharges(0, amount);
        hud_state.pushKillFeed("[CRAFT] +" + std::to_string(amount) +
                               " REMOTE C4 CHARGE (= TO PLANT)");
        break;
      case shooter::gameplay::CraftOutputKind::PsyBlocker:
        // `activatePsyBlocker` keeps the longest remaining window, so a stacked
        // craft extends coverage instead of shortening it.
        mobs_sys.activatePsyBlocker(45.0);
        hud_state.psy_blocker_s = mobs_sys.psyBlockerRemainingSec();
        hud_state.pushKillFeed("[CRAFT] PSY-BLOCKER ACTIVE 45S - PSY-LOCK IMMUNE");
        pushRaidBanner("[CRAFT] PSY-BLOCKER ONLINE", 3.5);
        break;
      case shooter::gameplay::CraftOutputKind::AntiShock:
        mobs_sys.activateAntiShock(45.0);
        hud_state.anti_shock_s = mobs_sys.antiShockRemainingSec();
        hud_state.pushKillFeed("[CRAFT] ANTI-SHOCK ACTIVE 45S - EMP CHAINING BLOCKED");
        pushRaidBanner("[CRAFT] ANTI-SHOCK ONLINE", 3.5);
        break;
      case shooter::gameplay::CraftOutputKind::EliteApRounds:
        ammo_type = shooter::gameplay::AmmoType::AP;
        applyAttachmentFlagsFromInventory();
        pickup_ammo_bonus = static_cast<std::uint16_t>(
            std::min<int>(9999, static_cast<int>(pickup_ammo_bonus) + 30));
        hud_state.ammo_type_label = shooter::gameplay::ammoTypeLabel(ammo_type);
        hud_state.pushKillFeed("[CRAFT] ELITE AP ROUNDS LOADED (+30 RESERVE)");
        break;
      // Step 18: the three field-craft recipes rendered from harvested wildlife.
      case shooter::gameplay::CraftOutputKind::HuntingRation:
        restoreLocalVitals(40.0f, 1.0);
        hud_state.pushKillFeed("VENISON RATION: +40 HP & FULL STAMINA");
        playSfxTone("ui_click");
        break;
      case shooter::gameplay::CraftOutputKind::GhillieWrap:
        wildlife_sys.applyGhillieBuff(45.0);
        hud_state.ghillie_buff_s = wildlife_sys.ghillieRemainingS();
        hud_state.pushKillFeed("GHILLIE WRAP: 45s WILDLIFE STEALTH");
        pushRaidBanner("[HUNT] GHILLIE WRAP ONLINE - SCENT AND PROFILE CUT", 3.5);
        break;
      case shooter::gameplay::CraftOutputKind::VenomAntidote:
        wildlife_sys.cureVenom(20.0);
        hud_state.venom_intensity = wildlife_sys.venomIntensity();
        hud_state.pushKillFeed("VENOM ANTIDOTE: VENOM CURED + 20s RESIST");
        playSfxTone("ui_click");
        break;
    }
  }

  /**
   * Step 18: heals and refreshes the local operator through whichever proxy is
   * live (WebSocket prediction, the authoritative slot, or the loopback client),
   * so a crafted ration behaves exactly like a picked-up medkit.
   */
  void restoreLocalVitals(float health_gain, double stamina_norm) {
    // Full stamina on a 1.0 ration; never drains an already-higher bar.
    const double stamina_floor = std::clamp(stamina_norm, 0.0, 1.0) * 100.0;
    stamina = std::clamp(std::max(stamina, stamina_floor), 0.0, 100.0);
    const float gain = std::max(0.0f, health_gain);
    if (isWsLive()) {
      ws_consumable_state.health = std::min(100.0f, ws_consumable_state.health + gain);
      if (ws_consumable_state.health > 0.15f) {
        ws_consumable_state.alive = true;
      }
      return;
    }
    if (auto* slot = findLocalServerSlotMut()) {
      slot->character.health = std::min(100.0f, slot->character.health + gain);
      if (slot->character.health > 0.0f) {
        slot->character.alive = true;
      }
    }
  }

  /** Sells scrap / electronics parts on the Flea Market for stash credits. */
  void sellPartsOnFleaMarket() {
    const auto& prof = hideout_econ.profile();
    if (prof.scrap_parts == 0u && prof.electronics_parts == 0u) {
      hud_state.pushKillFeed("[MARKET] NO SCRAP OR ELECTRONICS TO SELL");
      return;
    }
    const std::uint32_t scrap = std::min<std::uint32_t>(prof.scrap_parts, 4u);
    const std::uint32_t elec = std::min<std::uint32_t>(prof.electronics_parts, 2u);
    std::uint32_t wallet = stash_credits;
    const std::uint32_t earned =
        hideout_econ.sellPartsOnMarket(scrap, elec, wallet);
    stash_credits = wallet;
    saveStashPersistence();
    saveFighterProfileWeb();
    refreshStep13UiLists();
    hud_state.pushKillFeed("[MARKET] SOLD " + std::to_string(scrap) + " SCRAP + " +
                           std::to_string(elec) + " ELEC FOR " +
                           std::to_string(earned) + " CR");
    playSfxTone("ui_click");
  }

  void dropStashCellToWorld(std::size_t idx) {
    if (idx >= stash_cells_storage.size()) {
      return;
    }
    const auto cell = stash_cells_storage[idx];
    shooter::gameplay::LootItem drop{};
    drop.item_id = static_cast<std::uint32_t>(200u + idx);
    drop.kind = static_cast<shooter::gameplay::LootItemKind>(cell.category);
    drop.subtype = cell.subtype;
    drop.quantity = cell.quantity;
    drop.value_credits = cell.value_credits;
    drop.label = cell.label;
    stash_cells_storage.erase(stash_cells_storage.begin() + static_cast<std::ptrdiff_t>(idx));
    saveStashPersistence();
    const shooter::Vec3 fwd = shooter::lookDirection(yaw_rad, 0.0);
    (void)loot_registry.spawnDrop(player_spawn_pos + fwd * 1.8, drop);
    hud_state.pushKillFeed("[STASH] DROPPED " + drop.label);
    playSfxTone("ui_click");
  }

  void setupSuppressedAudioClip() {
    if (!audio || !audio->initialized()) {
      return;
    }
    const fs::AudioBuffer base_clip = audio->getClip("gunshot_carbine556");
    if (!base_clip) {
      return;
    }
    const int channels = std::max(1, base_clip.numberOfChannels());
    const int length = base_clip.length();
    if (length <= 0 || base_clip.sampleRate() <= 0.0) {
      return;
    }
    fs::AudioBuffer sup_clip =
        audio->context().createBuffer(channels, length, base_clip.sampleRate());
    if (!sup_clip) {
      return;
    }
    for (int c = 0; c < channels; ++c) {
      std::vector<float> samples = base_clip.getChannelData(c);
      float lp = 0.0f;
      for (float& s : samples) {
        lp = lp * 0.78f + s * 0.22f;
        s = lp * 0.42f;
      }
      sup_clip.copyToChannel(samples, c, 0);
    }
    audio->registerClip("gunshot_carbine556_suppressed", sup_clip);
  }

  bool isWsLive() const noexcept {
    return (ws_client != nullptr && ws_client->isConnected());
  }

  bool isTextInputFocused() const {
    const fs::dom::El active = fs::dom::activeElement();
    if (!active) {
      return false;
    }
    const std::string tag = active.get("tagName");
    return tag == "INPUT" || tag == "SELECT" || tag == "TEXTAREA";
  }

  shooter::net::AuthoritativeCellWorld::PlayerSlot* findLocalServerSlotMut() {
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id == local_player_id) {
        return &slot;
      }
    }
    return nullptr;
  }

  /** Copy of the live local character proxy used by stance/lean/mount queries. */
  shooter::CharacterProxyState currentCharacterCopy() const {
    if (isWsLive() && ws_client) {
      return ws_client->predicted().localPredictedState();
    }
    if (const auto* slot = server.findPlayer(local_player_id)) {
      return slot->character;
    }
    return client.localPredictedState();
  }

  void unlockAudio() {
    if (audio && audio->initialized()) {
      if (audio->context().state() == "suspended") {
        audio->context().resume();
      }
    }
  }

  void resizeRenderer() {
    const double cw = canvas ? canvas.clientWidth() : 0.0;
    const double ch = canvas ? canvas.clientHeight() : 0.0;
    const int w = std::max(1, static_cast<int>(cw > 0.0 ? cw : fs::plat::innerWidth()));
    const int h = std::max(1, static_cast<int>(ch > 0.0 ? ch : fs::plat::innerHeight()));
    const double dpr = std::clamp(fs::plat::devicePixelRatio(), 1.0, 2.0);
    renderer.setPixelRatio(dpr);
    renderer.setSize(w, h);
    if (pe_scene.camera) {
      pe_scene.camera->aspect = static_cast<double>(w) / static_cast<double>(h);
      pe_scene.camera->updateProjectionMatrix();
    }
    hud_css_w = w;
    hud_css_h = h;
    hud_dpr = dpr;
    if (hud_canvas) {
      const int hw = std::max(1, static_cast<int>(std::lround(static_cast<double>(w) * dpr)));
      const int hh = std::max(1, static_cast<int>(std::lround(static_cast<double>(h) * dpr)));
      if (hud_w != hw || hud_h != hh) {
        hud_canvas.width(hw);
        hud_canvas.height(hh);
        hud_w = hw;
        hud_h = hh;
      }
      if (!hud_ctx) {
        hud_ctx = hud_canvas.getContext2D();
      }
    }
  }

  void setInventoryOpen(bool open) {
    hud_state.inventory_open = open;
    if (open) {
      if (gunsmith_inspect.active) {
        gunsmith_inspect.active = false;
        syncStep11Buttons();
      }
      if (map_editor.isEnabled()) {
        map_editor.setEnabled(false);
        syncStep11Buttons();
      }
      // Step 13: the modal owns the pointer, so close the replay and the wheel.
      if (replay_open) {
        toggleReplayViewer();
      }
      if (commo_rose_open) {
        toggleCommoRose();
      }
      refreshStep13UiLists();
      action_map.clearHeldState();
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      hud_state.pushKillFeed("[ALL] INVENTORY & STASH OPENED");
      playSfxTone("ui_click");
    } else {
      hud_state.hovered_grid_slot = -1;
      hud_state.pushKillFeed("[ALL] INVENTORY & STASH CLOSED");
      playSfxTone("ui_click");
    }
  }

  void setDevPanelOpen(bool open) {
    dev_state.panel_open = open;
    if (open) {
      if (hud_state.inventory_open) {
        hud_state.inventory_open = false;
      }
      if (gunsmith_inspect.active) {
        gunsmith_inspect.active = false;
      }
      if (map_editor.isEnabled()) {
        map_editor.setEnabled(false);
      }
      syncStep11Buttons();
      action_map.clearHeldState();
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      hud_state.pushKillFeed("[DEV] SANDBOX PANEL OPENED (F1 CLOSE)");
      playSfxTone("ui_click");
    } else {
      hud_state.pushKillFeed("[DEV] SANDBOX PANEL CLOSED");
      playSfxTone("ui_click");
    }
    if (auto btn = fs::dom::getElementById("dev-mode-btn")) {
      btn.toggleClass("active", open);
      btn.textContent(open ? "Dev Mode ON [F1]" : "Dev Mode [F1]");
    }
  }

  // ---------------------------------------------------------------------------
  // Step 11: Dynamic Weather, Portal Culling, Interactive World, Gas Mask,
  // 3D Gunsmith Inspect Workbench, Scenario Map Editor, and Live Chat.
  // ---------------------------------------------------------------------------

  void pushChatLine(const std::string& line) {
    if (line.empty()) {
      return;
    }
    hud_state.chat_lines.push_back(line);
    constexpr std::size_t kMaxChatLines = 6u;
    while (hud_state.chat_lines.size() > kMaxChatLines) {
      hud_state.chat_lines.erase(hud_state.chat_lines.begin());
    }
  }

  const char* chatChannelLabel(int ch) const noexcept {
    switch (ch) {
      case 1:
        return "SQUAD";
      case 2:
        return "TRADE";
      case 0:
      default:
        return "ALL";
    }
  }

  shooter::net::ChatChannel chatChannelEnum(int ch) const noexcept {
    switch (ch) {
      case 1:
        return shooter::net::ChatChannel::Squad;
      case 2:
        return shooter::net::ChatChannel::Trade;
      case 0:
      default:
        return shooter::net::ChatChannel::All;
    }
  }

  const char* chatChannelLabelFromEnum(shooter::net::ChatChannel ch) const noexcept {
    switch (ch) {
      case shooter::net::ChatChannel::Squad:
        return "SQUAD";
      case shooter::net::ChatChannel::Trade:
        return "TRADE";
      case shooter::net::ChatChannel::All:
      default:
        return "ALL";
    }
  }

  /** Keeps the Step-12 menu pills in sync with the live Post-FX preset label. */
  void syncStep12Buttons() {
    if (auto btn = fs::dom::getElementById("postfx-btn")) {
      btn.textContent(std::string("Post-FX [F4]: ") + postfx_ctrl.presetName());
      btn.toggleClass("active", postfx_ctrl.preset() != fs::env::PostFxPreset::Classic);
    }
    if (auto btn = fs::dom::getElementById("raid-event-btn")) {
      const bool active = security_events.airdrop().active ||
                           security_events.bossEvent().active;
      btn.toggleClass("active", active);
    }
  }

  void syncStep11Buttons() {
    if (auto btn = fs::dom::getElementById("gunsmith-btn")) {
      btn.toggleClass("active", gunsmith_inspect.active);
    }
    if (auto btn = fs::dom::getElementById("map-editor-btn")) {
      btn.toggleClass("active", map_editor.isEnabled());
    }
    if (auto btn = fs::dom::getElementById("weather-btn")) {
      const bool bad = (weather.preset() != fs::env::WeatherPreset::Clear);
      btn.toggleClass("active", bad);
    }
    if (auto btn = fs::dom::getElementById("gas-mask-btn")) {
      btn.toggleClass("active", gas_mask.equipped);
    }
  }

  void setupStep11World(const shooter::Vec3& spawn_pos) {
    interactive_world.spawnDefaultProps(spawn_pos);
    interactive_world.grantKeycard(101);

    // Build multi-room / multi-floor portal culling cells linked to door portals 10 and 20.
    portal_culler.clear();
    const double sx = spawn_pos.x;
    const double sy = spawn_pos.y;
    const double sz = spawn_pos.z;

    portal_culler.addRoom(
        1u,
        fs::Box3(fs::Vector3(sx - 6.0, sy - 1.5, sz - 6.2),
                 fs::Vector3(sx + 6.0, sy + 2.8, sz + 24.0)),
        "MAIN_HALL");
    portal_culler.addRoom(
        2u,
        fs::Box3(fs::Vector3(sx - 18.0, sy - 1.5, sz - 22.0),
                 fs::Vector3(sx - 2.2, sy + 2.8, sz - 6.2)),
        "SECURITY_WING");
    portal_culler.addRoom(
        3u,
        fs::Box3(fs::Vector3(sx + 2.2, sy - 1.5, sz - 22.0),
                 fs::Vector3(sx + 18.0, sy + 2.8, sz - 6.2)),
        "ARMORY_WING");
    portal_culler.addRoom(
        4u,
        fs::Box3(fs::Vector3(sx - 14.0, sy + 2.8, sz - 22.0),
                 fs::Vector3(sx + 14.0, sy + 9.0, sz + 4.0)),
        "UPPER_DECK");

    // Portal 10: Security Door (Main Hall <-> Security Wing).
    {
      fs::spatial::PortalGate p{};
      p.portal_id = 10u;
      p.room_a = 1u;
      p.room_b = 2u;
      p.center.set(sx - 3.18, sy + 1.15, sz - 6.2);
      p.right.set(1.0, 0.0, 0.0);
      p.up.set(0.0, 1.0, 0.0);
      p.half_width = 0.95;
      p.half_height = 1.18;
      p.open = false;
      portal_culler.addPortal(p);
    }
    // Portal 20: Armory Door (Main Hall <-> Armory Wing).
    {
      fs::spatial::PortalGate p{};
      p.portal_id = 20u;
      p.room_a = 1u;
      p.room_b = 3u;
      p.center.set(sx + 4.42, sy + 1.15, sz - 6.2);
      p.right.set(1.0, 0.0, 0.0);
      p.up.set(0.0, 1.0, 0.0);
      p.half_width = 0.95;
      p.half_height = 1.18;
      p.open = false;
      portal_culler.addPortal(p);
    }
    // Portal 30: Main Hall <-> Upper Deck ramp opening.
    {
      fs::spatial::PortalGate p{};
      p.portal_id = 30u;
      p.room_a = 1u;
      p.room_b = 4u;
      p.center.set(sx, sy + 1.5, sz - 3.2);
      p.right.set(1.0, 0.0, 0.0);
      p.up.set(0.0, 1.0, 0.0);
      p.half_width = 2.2;
      p.half_height = 1.15;
      p.open = true;
      portal_culler.addPortal(p);
    }
    // Portal 31: Security Wing <-> Upper Deck passage.
    {
      fs::spatial::PortalGate p{};
      p.portal_id = 31u;
      p.room_a = 2u;
      p.room_b = 4u;
      p.center.set(sx - 5.5, sy + 1.5, sz - 10.0);
      p.right.set(0.0, 0.0, 1.0);
      p.up.set(0.0, 1.0, 0.0);
      p.half_width = 2.2;
      p.half_height = 1.15;
      p.open = true;
      portal_culler.addPortal(p);
    }
    // Portal 32: Armory Wing <-> Upper Deck passage.
    {
      fs::spatial::PortalGate p{};
      p.portal_id = 32u;
      p.room_a = 3u;
      p.room_b = 4u;
      p.center.set(sx + 5.5, sy + 1.5, sz - 10.0);
      p.right.set(0.0, 0.0, 1.0);
      p.up.set(0.0, 1.0, 0.0);
      p.half_width = 2.2;
      p.half_height = 1.15;
      p.open = true;
      portal_culler.addPortal(p);
    }
    portal_visibility = fs::spatial::PortalQueryResult{};

    // Attach rain streaks and cache/base-spawn interior PointLights per floor band.
    if (pe_scene.scene) {
      weather.attachToScene(pe_scene.scene);
      point_light_base_intensity.clear();
      std::size_t existing_point_count = 0u;
      for (const auto& child : pe_scene.scene->children) {
        if (!child || child->type != fs::ObjectType::Light) {
          continue;
        }
        auto* light = dynamic_cast<fs::Light*>(child.get());
        if (!light || light->lightType != fs::LightType::Point) {
          continue;
        }
        if (light->name == "vfx_dynamic_flash_light") {
          continue;
        }
        point_light_base_intensity.emplace(light, light->intensity);
        ++existing_point_count;
      }
      if (existing_point_count == 0u) {
        struct LampSpec {
          const char* name;
          double dx;
          double dy;
          double dz;
          double intensity;
        };
        static const LampSpec kLamps[] = {
            {"interior_band_lamp_g0", -4.2, 2.55, -2.0, 4.0},
            {"interior_band_lamp_g1", 4.2, 2.55, -2.0, 4.0},
            {"interior_band_lamp_g2", 0.0, 2.55, -10.0, 4.2},
            {"interior_band_lamp_u0", -4.0, 5.65, -2.0, 3.8},
            {"interior_band_lamp_u1", 4.0, 5.65, -2.0, 3.8},
        };
        for (const auto& ls : kLamps) {
          auto lamp = fs::pointLight(
              fs::Color(0xffdfb2u), ls.intensity, 20.0, 1.8);
          lamp->name = ls.name;
          lamp->position.set(sx + ls.dx, sy + ls.dy, sz + ls.dz);
          pe_scene.scene->add(lamp);
          point_light_base_intensity.emplace(lamp.get(), ls.intensity);
        }
      }
    }

    gas_mask = shooter::gameplay::GasMaskState{};
    was_in_hazard = false;
    mask_filter_warned = false;
    last_hazard_sample = shooter::gameplay::HazardSampleResult{};
    hazard_pulse_phase_s = 0.0;
    ws_hazard_health_debt = 0.0f;
    gunsmith_inspect = shooter::gameplay::GunsmithInspectState{};
    gunsmith_drag_active = false;
    map_editor.setEnabled(false);
    map_editor.clear();
    map_editor_drag_active = false;
    editor_bot_ids.clear();
    syncStep11Buttons();
  }

  void toggleWeather() {
    weather.cyclePreset();
    if (weather.preset() == fs::env::WeatherPreset::Storm) {
      weather_audio = fs::env::WeatherAudioEvent{};
    }
    hud_state.pushKillFeed(std::string("[WEATHER] PRESET: ") + weather.presetName());
    playSfxTone("ui_click");
    syncStep11Buttons();
  }

  void toggleGasMask() {
    gas_mask.equipped = !gas_mask.equipped;
    hud_state.pushKillFeed(gas_mask.equipped ? "[MASK] WEARING GAS MASK" : "[MASK] GAS MASK REMOVED");
    playSfxTone("ui_click");
    syncStep11Buttons();
  }

  void setGunsmithOpen(bool open) {
    gunsmith_inspect.active = open;
    if (open) {
      if (hud_state.inventory_open) {
        setInventoryOpen(false);
      }
      if (dev_state.panel_open) {
        setDevPanelOpen(false);
      }
      if (map_editor.isEnabled()) {
        map_editor.setEnabled(false);
      }
      action_map.clearHeldState();
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      hud_state.pushKillFeed("[GUNSMITH] 3D INSPECT WORKBENCH OPENED (F2 CLOSE)");
      playSfxTone("ui_click");
    } else {
      gunsmith_drag_active = false;
      hud_state.pushKillFeed("[GUNSMITH] 3D INSPECT WORKBENCH CLOSED");
      playSfxTone("ui_click");
    }
    syncStep11Buttons();
  }

  void setMapEditorOpen(bool open) {
    map_editor.setEnabled(open);
    if (open) {
      if (hud_state.inventory_open) {
        setInventoryOpen(false);
      }
      if (dev_state.panel_open) {
        setDevPanelOpen(false);
      }
      if (gunsmith_inspect.active) {
        gunsmith_inspect.active = false;
      }
      action_map.clearHeldState();
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      hud_state.pushKillFeed("[EDITOR] SCENARIO MAP EDITOR OPENED (F3 CLOSE)");
      playSfxTone("ui_click");
    } else {
      map_editor_drag_active = false;
      hud_state.pushKillFeed("[EDITOR] SCENARIO MAP EDITOR CLOSED");
      playSfxTone("ui_click");
    }
    syncStep11Buttons();
  }

  void cycleMapEditorBrush(int delta) {
    if (delta == 0) {
      map_editor.cycleBrush();
    } else {
      const int cur = static_cast<int>(map_editor.activeBrush());
      // Step 18: 24 brushes (22 Step-12..17 brushes + WildlifePreyZone /
      // WildlifePredatorDen).
      constexpr int kEditorBrushCount = 24;
      const int next = ((cur + delta) % kEditorBrushCount + kEditorBrushCount) %
                       kEditorBrushCount;
      map_editor.setBrush(static_cast<shooter::gameplay::ScenarioPropKind>(next));
    }
    hud_state.pushKillFeed(std::string("[EDITOR] BRUSH: ") +
                           shooter::gameplay::scenarioPropKindName(map_editor.activeBrush()));
    playSfxTone("ui_click");
  }

  void sendOrEchoChatMessage(const std::string& raw_text) {
    std::size_t b = 0u;
    std::size_t e = raw_text.size();
    while (b < e && (raw_text[b] == ' ' || raw_text[b] == '\t' || raw_text[b] == '\r' || raw_text[b] == '\n')) {
      ++b;
    }
    while (e > b && (raw_text[e - 1u] == ' ' || raw_text[e - 1u] == '\t' || raw_text[e - 1u] == '\r' || raw_text[e - 1u] == '\n')) {
      --e;
    }
    if (b >= e) {
      return;
    }
    // Step 12: SQUAD chat keys the radio PTT squelch around the transmission.
    if (chat_channel == 1) {
      ensureExtendedCombatAudio();
      playRadioClick(false);
    }
    const std::string text = raw_text.substr(b, e - b);
    const char* ch_lbl = chatChannelLabel(chat_channel);
    if (ws_client && ws_client->isConnected()) {
      ws_client->sendChatMessage(chatChannelEnum(chat_channel), player_callsign, text);
      last_sent_chat_text = text;
      last_sent_chat_time_s = sim_time_s;
    }
    pushChatLine(std::string("[") + ch_lbl + "] " + player_callsign + ": " + text);
    if (chat_channel == 1) {
      playRadioClick(true);
    }
    playSfxTone("ui_click");
  }

  void handleGunsmithPointerDown(const fs::dom::Event& ev) {
    const double px = ev.clientX;
    const double py = ev.clientY;
    const shooter::render::GunsmithInspectLayout layout =
        shooter::render::computeGunsmithInspectLayout(hud_css_w, hud_css_h);
    if (layout.btn_close.contains(px, py)) {
      setGunsmithOpen(false);
      return;
    }
    const shooter::render::HudRect* const slots[5] = {
        &layout.btn_slot_muzzle,
        &layout.btn_slot_optic,
        &layout.btn_slot_grip,
        &layout.btn_slot_mag,
        &layout.btn_slot_laser,
    };
    for (int i = 0; i < 5; ++i) {
      if (slots[i]->contains(px, py)) {
        gunsmith_inspect.selected_slot = i;
        const std::string msg = shooter::gameplay::cycleGunsmithHardpoint(
            i, player_inventory.primary_attachments);
        applyAttachmentFlagsFromInventory();
        hud_state.pushKillFeed("[GUNSMITH] " + msg);
        playSfxTone("ui_click");
        return;
      }
    }
    if (layout.btn_reset_view.contains(px, py)) {
      gunsmith_inspect.resetView();
      hud_state.pushKillFeed("[GUNSMITH] INSPECT VIEW RESET");
      playSfxTone("ui_click");
      return;
    }
    if (!layout.panel.contains(px, py)) {
      gunsmith_drag_active = true;
      gunsmith_drag_last_x = px;
      gunsmith_drag_last_y = py;
      action_map.clearHeldState();
    }
  }

  void handleMapEditorPointerDown(const fs::dom::Event& ev) {
    const double px = ev.clientX;
    const double py = ev.clientY;
    const shooter::render::MapEditorLayout layout =
        shooter::render::computeMapEditorLayout(hud_css_w, hud_css_h);
    if (layout.btn_close.contains(px, py)) {
      setMapEditorOpen(false);
      return;
    }
    if (layout.btn_prev_brush.contains(px, py)) {
      cycleMapEditorBrush(-1);
      return;
    }
    if (layout.btn_next_brush.contains(px, py)) {
      cycleMapEditorBrush(1);
      return;
    }
    if (layout.btn_place.contains(px, py)) {
      placeEditorPropAtAim();
      return;
    }
    if (layout.btn_undo.contains(px, py)) {
      undoEditorProp();
      return;
    }
    if (layout.btn_clear.contains(px, py)) {
      clearEditorProps();
      return;
    }
    const MapEditorFooterRects footer = splitMapEditorFooter(layout);
    if (footer.export_json.contains(px, py)) {
      exportEditorJson();
      return;
    }
    if (footer.import_json.contains(px, py)) {
      importScenarioJsonFromStorage();
      return;
    }
    if (!layout.panel.contains(px, py)) {
      map_editor_drag_active = true;
      map_editor_drag_last_x = px;
      map_editor_drag_last_y = py;
    }
  }

  void handleLobbyScoreboardPointerDown(const fs::dom::Event& ev) {
    const double px = ev.clientX;
    const double py = ev.clientY;
    const shooter::render::LobbyScoreboardLayout layout =
        shooter::render::computeLobbyScoreboardLayout(hud_css_w, hud_css_h);
    if (layout.btn_close.contains(px, py)) {
      online_ux.setOverlayOpen(false);
      playSfxTone("ui_click");
      return;
    }
    for (int i = 0; i < 4; ++i) {
      if (layout.btn_mode[i].contains(px, py)) {
        selectLobbyMode(i);
        return;
      }
    }
    for (int i = 0; i < 5; ++i) {
      if (layout.btn_ping[i].contains(px, py)) {
        sendTacticalRadioPing(i);
        return;
      }
    }
    // Step 16 5th mode: LAIR PURGE tails the four standard lobby modes.
    const Step16LobbyModeRects mode_row = step16LobbyModeRects(layout);
    for (int i = 0; i < 5; ++i) {
      if (mode_row.buttons[static_cast<std::size_t>(i)].contains(px, py)) {
        selectLobbyMode(i);
        return;
      }
    }
  }

  void syncVaultFencesToBvh() {
    std::vector<shooter::spatial::Triangle> tris;
    tris.reserve(bvh.triangles().size() + 32u);
    for (const auto& tri : bvh.triangles()) {
      if (!isVaultFenceObjectId(tri.object_id)) {
        tris.push_back(tri);
      }
    }
    std::size_t editor_idx = 0u;
    for (const auto& fence : vault_fences) {
      shooter::EntityId obj_id = kDevFenceObjectIdA;
      if (fence.fence_id == 9101u) {
        obj_id = kDevFenceObjectIdA;
      } else if (fence.fence_id == 9102u) {
        obj_id = kDevFenceObjectIdB;
      } else {
        obj_id = kEditorFenceFirstObjectId + (editor_idx++);
      }
      shooter::gameplay::appendVaultableFenceTriangles(tris, fence, obj_id);
    }
    bvh.build(std::move(tris));
  }

  void placeEditorPropAtAim() {
    const shooter::Vec3 ppos = currentLocalPlayerPos();
    const shooter::Vec3 eye{ppos.x, ppos.y + 1.62, ppos.z};
    const shooter::Vec3 fwd = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
    const shooter::Vec3 flat = shooter::normalized(
        shooter::Vec3{fwd.x, 0.0, fwd.z}, {0.0, 0.0, -1.0});
    shooter::Vec3 target = ppos + flat * 4.0;
    if (!bvh.empty()) {
      shooter::RayQuery q{};
      q.origin = eye;
      q.dir = fwd;
      q.t_min = 0.25;
      q.t_max = 45.0;
      q.layer_mask = shooter::CollisionLayer::kWorldStatic;
      const shooter::RayHit hit = bvh.raycast(q);
      if (hit.hit && hit.t > 0.25 && hit.t <= 45.0) {
        target = hit.point;
      }
    }

    const shooter::gameplay::ScenarioPropKind kind = map_editor.activeBrush();
    std::uint16_t subtype = 0u;
    std::string label = shooter::gameplay::scenarioPropKindName(kind);
    if (kind == shooter::gameplay::ScenarioPropKind::GroundWeapon) {
      static const std::uint16_t kEditorWeapons[] = {5u, 1u, 6u, 7u, 2u, 3u};
      subtype = kEditorWeapons[map_editor.objectCount() % 6u];
      label = weaponDisplayName(subtype);
    } else if (kind == shooter::gameplay::ScenarioPropKind::HazardPocket) {
      const bool rad = ((map_editor.objectCount() % 2u) == 1u);
      subtype = static_cast<std::uint16_t>(
          rad ? shooter::gameplay::HazardKind::Radiation
              : shooter::gameplay::HazardKind::ToxicGas);
      label = rad ? "RADIATION HOTSPOT" : "TOXIC GAS POCKET";
    }

    const shooter::gameplay::PlacedScenarioObject placed = map_editor.placeAt(
        kind, target, static_cast<double>(yaw_rad), subtype, label);

    // Step 12: one shared spawner keeps editor placement and JSON import identical.
    (void)spawnScenarioObjectLive(placed);

    hud_state.pushKillFeed("[EDITOR] PLACED " + label);
    playSfxTone("ui_click");
  }

  void undoEditorProp() {
    shooter::gameplay::PlacedScenarioObject removed{};
    if (!map_editor.undoLast(&removed)) {
      hud_state.pushKillFeed("[EDITOR] NOTHING TO UNDO");
      return;
    }
    if (removed.kind == shooter::gameplay::ScenarioPropKind::VaultFence) {
      const std::uint32_t fid = 9200u + removed.object_id;
      for (auto it = vault_fences.begin(); it != vault_fences.end(); ++it) {
        if (it->fence_id == fid) {
          vault_fences.erase(it);
          syncVaultFencesToBvh();
          third_person_rig.syncVaultFences(vault_fences);
          break;
        }
      }
    } else if (removed.kind == shooter::gameplay::ScenarioPropKind::GroundWeapon) {
      const auto& items = ground_weapons.items();
      for (auto it = items.rbegin(); it != items.rend(); ++it) {
        if (!it->picked_up &&
            shooter::distance(it->position, removed.position) < 0.35) {
          (void)ground_weapons.markPickedUp(it->ground_id);
          third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
          break;
        }
      }
    } else if (removed.kind == shooter::gameplay::ScenarioPropKind::BotSpawn) {
      const auto bit = editor_bot_ids.find(removed.object_id);
      if (bit != editor_bot_ids.end()) {
        (void)server.removePlayer(bit->second);
        editor_bot_ids.erase(bit);
      }
    }
    hud_state.pushKillFeed(
        std::string("[EDITOR] UNDO ") +
        shooter::gameplay::scenarioPropKindName(removed.kind));
    playSfxTone("ui_click");
  }

  void clearEditorProps() {
    const std::size_t removed_count = map_editor.objectCount();
    map_editor.clear();
    for (const auto& kv : editor_bot_ids) {
      (void)server.removePlayer(kv.second);
    }
    editor_bot_ids.clear();
    const std::size_t before_fences = vault_fences.size();
    vault_fences.erase(
        std::remove_if(vault_fences.begin(),
                       vault_fences.end(),
                       [](const shooter::gameplay::VaultableFence& f) {
                         return f.fence_id >= 9200u;
                       }),
        vault_fences.end());
    if (vault_fences.size() != before_fences) {
      syncVaultFencesToBvh();
      third_person_rig.syncVaultFences(vault_fences);
    }
    hud_state.pushKillFeed("[EDITOR] CLEARED " + std::to_string(removed_count) + " OBJECTS");
    playSfxTone("ui_click");
  }

  void exportEditorJson() {
    const std::string json = map_editor.toJson(map_label);
    const bool saved = fs::plat::localStorage().setItem(kEditorStorageKey, json);
    // Step 12: keep a compact share payload beside the pretty JSON so the web panel
    // can restore the scenario with one click after a page refresh.
    const bool compact_saved = fs::plat::localStorage().setItem(
        kEditorCompactStorageKey, map_editor.exportCompactJson(map_label));
    // Mirror the payload into the page's own auto-save slot for one-click restore.
    pushScenarioJsonToPage(json);
    hud_state.pushKillFeed("[EDITOR] SAVED " + std::to_string(map_editor.objectCount()) +
                           " OBJECTS TO JSON");
    fs::plat::log("[shooter_web] scenario json exported bytes=" +
                  std::to_string(json.size()) + " saved=" + (saved ? "1" : "0") +
                  " compact_saved=" + (compact_saved ? "1" : "0"));
    playSfxTone("ui_click");
  }

  /**
   * Hands the freshly exported scenario JSON to the page's `shExportScenarioJson`
   * hook so `localStorage` keeps the compact payload for one-click restore. This is
   * the only place that reaches into JavaScript, and it disappears entirely when the
   * Emscripten SDK is absent (host syntax checks).
   */
  void pushScenarioJsonToPage(const std::string& json) {
#if SH_HAS_EMSCRIPTEN_BRIDGE
    if (json.empty()) {
      return;
    }
    EM_ASM(
        {
          if (typeof window !== 'undefined' &&
              typeof window.shExportScenarioJson === 'function') {
            window.shExportScenarioJson(UTF8ToString($0));
          }
        },
        json.c_str());
#else
    (void)json;
#endif
  }

  /** Restores the auto-saved scenario JSON from `localStorage` with one click. */
  void importScenarioJsonFromStorage() {
    std::string json;
    if (const auto stored = fs::plat::localStorage().getItem(kEditorCompactStorageKey)) {
      json = *stored;
    }
    if (json.empty()) {
      if (const auto stored = fs::plat::localStorage().getItem(kEditorStorageKey)) {
        json = *stored;
      }
    }
    if (json.empty()) {
      hud_state.pushKillFeed("[EDITOR] NO SAVED SCENARIO JSON - PRESS EXPORT JSON FIRST");
      return;
    }
    (void)importScenarioJsonLive(json);
  }

  // -------------------------------------------------------------------------
  // Step 12: Tactical Movement, Security/Events, Post-FX, Wetness & Acoustics 2.0.
  // -------------------------------------------------------------------------

  /** Shows a short-lived centered raid banner (airdrop, boss squad, GLB load). */
  void pushRaidBanner(const std::string& text, double duration_s = 6.0) {
    raid_banner = text;
    raid_banner_timer_s = duration_s;
  }

  /** Registers Combat Audio 2.0 clips (footsteps, radio PTT, camera chirp, turret). */
  void ensureExtendedCombatAudio() {
    if (acoustics_registered || !audio || !audio->initialized()) {
      return;
    }
    fs::audio::registerExtendedCombatClips(*audio);
    acoustics_registered = true;
  }

  /** Plays a short tactical radio PTT click (squad pings and SQUAD chat). */
  void playRadioClick(bool closing_squelch) {
    if (!audio || !audio->initialized()) {
      return;
    }
    const char* clip = closing_squelch ? "radio_ptt_close" : "radio_ptt_open";
    if (!audio->hasClip(clip)) {
      return;
    }
    fs::audio::SpatialSourceParams params{};
    params.position = audio->listener().position;
    params.gain = 0.42;
    params.refDistance = 1.4;
    params.maxDistance = 24.0;
    params.enableDoppler = false;
    params.indoorFactor = 0.35;
    audio->playClip3D(clip, params);
  }

  /** Schedules the Step-12 default security force, wetness surfaces and acoustics. */
  void setupStep12Systems(const shooter::Vec3& spawn_pos) {
    ensureExtendedCombatAudio();

    // Collect one walkable Y band per power breaker so cameras and turrets sit on
    // real decks and go dark whenever their floor breaker is switched off.
    arena_floor_ys.clear();
    for (const auto& breaker : interactive_world.breakers()) {
      if (std::abs(breaker.min_y - spawn_pos.y) > 0.6) {
        arena_floor_ys.push_back(breaker.min_y);
      }
    }
    if (arena_floor_ys.empty()) {
      arena_floor_ys.push_back(spawn_pos.y);
      arena_floor_ys.push_back(spawn_pos.y + 3.2);
    }
    std::sort(arena_floor_ys.begin(), arena_floor_ys.end());

    const shooter::Aabb3 bounds = bvh.worldBounds();
    const double roof_y = std::max(bounds.max.y, arena_floor_ys.back() + 0.1);
    arena_rooftop_pos = {spawn_pos.x, roof_y, spawn_pos.z - 6.0};
    airdrop_pad_pos = {spawn_pos.x + 2.0, roof_y, spawn_pos.z - 12.0};

    security_events.clear();
    security_events.spawnDefaultSecurity(spawn_pos, arena_floor_ys, arena_rooftop_pos);
    raid_event_cycle = 0;

    tactical_move.reset();
    lean_left_key = false;
    e_key_down = false;
    e_lean_hold_s = 0.0;
    e_tap_interact_pending = false;
    ctrl_tap_time_s = -10.0;
    footstep_travel_m = 0.0;
    mag_check_hold_s = 0.0;
    alt_key_down = false;
    alt_blind_fire_used = false;
    blind_fire_kick_rad_ = 0.0;

    // PBR rain-wetness registration for every opaque concrete/metal world surface.
    const std::size_t wet_surfaces = pe_scene.initWetnessSurfaces(true);
    fs::plat::log("[shooter_web] step12 wetness surfaces=" +
                  std::to_string(wet_surfaces) + " cameras=" +
                  std::to_string(security_events.cameras().size()) + " turrets=" +
                  std::to_string(security_events.turrets().size()));
    syncStep12Buttons();
  }

  // -------------------------------------------------------------------------
  // Step 13: Persistent Fighter Profile, Gadgets & Recon, 3D Replay/Killcam,
  // Hideout/Flea Market economy, ALPHA-2 Squad AI, Raid Contracts, Killhouse
  // time trial, and distance-based LOD chunk streaming.
  // -------------------------------------------------------------------------

  /** Packs a character proxy into the replay Pose7 layout (x, y, z, qx, qy, qz, qw). */
  static fs::replay::Pose7 pose7FromCharacter(const shooter::CharacterProxyState& ch) {
    fs::Euler euler{};
    euler.order = fs::Euler::YXZ;
    euler.x = std::isfinite(ch.pitch_rad) ? static_cast<double>(ch.pitch_rad) : 0.0;
    euler.y = std::isfinite(ch.yaw_rad) ? static_cast<double>(ch.yaw_rad) : 0.0;
    euler.z = 0.0;
    fs::Quaternion q{};
    q.setFromEuler(euler);
    return fs::replay::Pose7{static_cast<float>(ch.position.x),
                             static_cast<float>(ch.position.y),
                             static_cast<float>(ch.position.z),
                             static_cast<float>(q.x),
                             static_cast<float>(q.y),
                             static_cast<float>(q.z),
                             static_cast<float>(q.w)};
  }

  /** Eye position of the local operator (1.62 m above the feet). */
  shooter::Vec3 localEyePos() const {
    const shooter::Vec3 p = currentLocalPlayerPos();
    return shooter::Vec3{p.x, p.y + 1.62, p.z};
  }

  /** Aim point where the crosshair hits the world BVH, else 14 m straight ahead. */
  shooter::Vec3 localAimPoint() const {
    const shooter::Vec3 eye = localEyePos();
    const shooter::Vec3 dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    shooter::RayQuery q{};
    q.origin = eye;
    q.dir = dir;
    q.t_min = 0.0;
    q.t_max = 120.0;
    const shooter::RayHit hit = bvh.raycast(q);
    return hit.hit ? hit.point : eye + dir * 14.0;
  }

  static const char* hideoutModuleIconKey(
      shooter::gameplay::HideoutModuleKind kind) noexcept {
    switch (kind) {
      case shooter::gameplay::HideoutModuleKind::Workbench:
        return "ext_mag";
      case shooter::gameplay::HideoutModuleKind::MedStation:
        return "medical_box";
      case shooter::gameplay::HideoutModuleKind::Generator:
        return "smoke_can";
      case shooter::gameplay::HideoutModuleKind::StashVault:
        return "ammo_box";
      case shooter::gameplay::HideoutModuleKind::ShootingRange:
        return "scope_4x";
    }
    return "ammo_box";
  }

  /**
   * Writes the persistent Fighter Profile through `window.shSaveFighterProfile`
   * (and straight into `localStorage`) so level, XP, kills, stash credits,
   * hideout upgrades and the Killhouse record survive a browser refresh.
   */
  void saveFighterProfileWeb() {
    const std::string json = hideout_econ.saveProfileJson(stash_credits);
    (void)fs::plat::localStorage().setItem(kFighterProfileStorageKey, json);
#if SH_HAS_EMSCRIPTEN_BRIDGE
    EM_ASM(
        {
          if (typeof window !== 'undefined' &&
              typeof window.shSaveFighterProfile === 'function') {
            window.shSaveFighterProfile(UTF8ToString($0));
          }
        },
        json.c_str());
#endif
  }

  /** Restores a Fighter Profile JSON payload coming from the page or storage. */
  bool loadFighterProfileJson(const std::string& json_text) {
    if (json_text.empty()) {
      return false;
    }
    std::uint32_t restored_credits = stash_credits;
    std::string why;
    if (!hideout_econ.loadProfileJson(json_text, &restored_credits, &why)) {
      hud_state.pushKillFeed("[PROFILE] RESTORE REJECTED: " +
                             (why.empty() ? std::string("PARSE ERROR") : why));
      return false;
    }
    stash_credits = restored_credits;
    saveStashPersistence();
    local_kills = hideout_econ.profile().kills_total;
    local_headshots = hideout_econ.profile().headshots_total;
    hideout_bonuses = hideout_econ.computeBonuses();
    refreshStep13UiLists();
    const shooter::gameplay::FighterProfile& prof = hideout_econ.profile();
    hud_state.pushKillFeed("[PROFILE] RESTORED " + prof.callsign + " LV" +
                           std::to_string(prof.level) + " | KILLS " +
                           std::to_string(prof.kills_total) + " | STASH " +
                           std::to_string(stash_credits) + " CR");
    return true;
  }

  /** One-shot restore of the auto-saved Fighter Profile after a page refresh. */
  void restoreFighterProfileFromStorage() {
    if (const auto stored = fs::plat::localStorage().getItem(kFighterProfileStorageKey)) {
      (void)loadFighterProfileJson(*stored);
    }
  }

  /** Awards Fighter XP (announcing level-ups) and persists the profile. */
  void awardFighterXp(std::uint32_t xp, const std::string& reason,
                      bool persist = true) {
    if (xp == 0u) {
      return;
    }
    const std::uint32_t levels = hideout_econ.profileMut().addXp(xp);
    if (levels > 0u) {
      const std::string banner = "[PROFILE] FIGHTER LEVEL " +
                                 std::to_string(hideout_econ.profile().level) +
                                 " - " + reason;
      hud_state.pushKillFeed(banner);
      pushRaidBanner(banner, 4.5);
      playSfxTone("kill");
    }
    if (persist) {
      saveFighterProfileWeb();
    }
  }

  /** Converts looted credit value into scrap/electronics parts for the Workbench. */
  void salvageLootValue(std::uint32_t value_credits) {
    if (value_credits == 0u) {
      return;
    }
    std::uint32_t scrap = 0u;
    std::uint32_t elec = 0u;
    hideout_econ.salvageLootIntoParts(value_credits, &scrap, &elec);
    if (scrap == 0u && elec == 0u) {
      return;
    }
    hud_state.pushKillFeed("[SALVAGE] +" + std::to_string(scrap) + " SCRAP +" +
                           std::to_string(elec) + " ELECTRONICS");
  }

  /** Builds the Step-13 arena state: lights, ALPHA-2, contract anchors and LOD. */
  void setupStep13Systems(const shooter::Vec3& spawn_pos) {
    gadgets.clear();
    std::vector<double> light_bands = arena_floor_ys;
    if (light_bands.empty()) {
      light_bands.push_back(spawn_pos.y);
      light_bands.push_back(spawn_pos.y + 3.2);
    }
    gadgets.spawnDefaultLights(spawn_pos, light_bands);

    const shooter::Vec3 mid_floor_pos{spawn_pos.x, spawn_pos.y + 0.05, spawn_pos.z - 16.0};
    squad_contracts.clear();
    squad_contracts.initForArena(spawn_pos, mid_floor_pos, arena_rooftop_pos);
    last_contract_stage = 0;
    killhouse_recorded = false;
    killhouse_was_active = false;

    replay_timeline.clear(map_label);
    replay_timeline.setMaxKeepSeconds(180.0);
    replay_cadence.primary_step_s = 0.1;
    replay_cadence.secondary_step_s = 0.2;
    replay_cadence.tertiary_step_s = 0.5;
    replay_cadence.reset();
    replay_playback.unbind();
    replay_playback.setSpeed(1.0);
    replay_playback.setCameraMode(fs::replay::ReplayCameraMode::FollowBehind);
    replay_open = false;
    commo_rose_open = false;
    awaiting_ally_revive = false;
    ally_revive_window_s = 0.0;

    market_elapsed_s = 0.0;
    hideout_bonuses = hideout_econ.computeBonuses();

    // Register every static world mesh with the distance-hysteresis LOD streamer.
    const std::size_t lod_chunks = pe_scene.initLodStreaming();
    lod_loaded_chunks = lod_chunks;
    lod_visible_chunks = lod_chunks;

    pe_scene.syncGadgetsAndLights(gadgets, sim_time_s);
    pe_scene.syncSquadAndContracts(squad_contracts, sim_time_s, 0.0);

    refreshStep13UiLists();
    syncStep13Buttons();
    fs::plat::log("[shooter_web] step13 ready: lights=" +
                  std::to_string(gadgets.lights().size()) + " lod_chunks=" +
                  std::to_string(lod_chunks) + " servers=" +
                  std::to_string(squad_contracts.serverBrowser().size()));
  }

  /** Builds the Step-14 fortified concrete window frames into BVH and 3D scene. */
  void setupStep14CoverWindows(const shooter::Vec3& spawn_pos) {
    std::vector<shooter::spatial::Triangle> tris;
    tris.reserve(bvh.triangles().size() + 256u);
    for (const auto& tri : bvh.triangles()) {
      if (!isTacticalWindowObjectId(tri.object_id)) {
        tris.push_back(tri);
      }
    }
    cover_ctrl.reset();
    std::vector<double> floor_ys;
    floor_ys.push_back(spawn_pos.y);
    for (double fy : arena_floor_ys) {
      if (std::abs(fy - spawn_pos.y) > 0.5) {
        floor_ys.push_back(fy);
      }
    }
    std::sort(floor_ys.begin(), floor_ys.end());
    cover_ctrl.spawnDefaultTacticalWindows(spawn_pos, floor_ys, tris, &director);
    bvh.build(std::move(tris));
    pe_scene.syncTacticalWindows(cover_ctrl.windows());
    fs::plat::log("[shooter_web] step14 cover windows=" +
                  std::to_string(cover_ctrl.windows().size()));
  }

  /** Step 15: resets Optics 2.0, vertical ladders/ziplines, Optiwand, Squad AI 2.0 & Raid UX. */
  void setupStep15Systems(const shooter::Vec3& spawn_pos,
                          const std::vector<double>& floor_ys) {
    optics_ctrl.reset();
    squad_ai2.clear();
    // Step 17: the biome world ships its own Rift Chasm cliff ladders / abyss
    // ziplines, so the generic range rig must not overwrite them.
    if (!is_biome_world_map) {
      vertical_ctrl.clear();
      vertical_ctrl.spawnDefaultVerticalRig(spawn_pos, floor_ys);
    }
    pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
    active_glints.clear();
    online_ux.reset(map_label);
    rmb_down = false;
    fs::plat::log("[shooter_web] step15 ready: ladders=" +
                  std::to_string(vertical_ctrl.ladders().size()) +
                  " ziplines=" + std::to_string(vertical_ctrl.ziplines().size()));
  }

  /**
   * Step 16: resets the Mob / Lair / Bestiary controller for the active arena so
   * the permanent Safe Zone around `spawn_pos` never holds a hostile mob, and the
   * 3D mob rigs are re-synced onto the freshly built scene graph.
   */
  void setupStep16Mobs(const shooter::Vec3& spawn_pos,
                       const std::vector<double>& floor_ys) {
    mobs_sys.clear();
    web_mob_cycle_idx = 0;
    step16_strobe_alpha = 0.0;
    step16_pull_timer_s = 0.0;
    step16_pull_vel = shooter::Vec3{};
    step16_codex_toast.clear();
    step16_codex_toast_s = 0.0;
    mobs_sys.setSafeZoneGuard(spawn_pos, 10.5);
    std::string mode_tag;
    if (is_dungeon_map) {
      // Step 19: subterranean dungeon waves own all enemies & hazards on dungeon floors.
      mode_tag = " Dungeon";
    } else if (is_biome_world_map) {
      // Step 17: biome-native lairs, roaming guards, Rift raid bosses and hazards.
      mobs_sys.setSafeZoneGuard(oakridgeVillageCenter(), 24.0);
      populateBiomeWorldMobs();
      mode_tag = " BiomeWorld";
    } else {
      const bool lair_purge =
          (online_ux.lobby().selected_mode ==
           shooter::gameplay::OnlineMatchMode::LairPurge);
      mobs_sys.initForArena(spawn_pos, floor_ys, lair_purge);
      mode_tag = lair_purge ? " LairPurge" : " Standard";
    }
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, 0.0);
    fs::plat::log("[shooter_web] step16 ready: mobs=" +
                  std::to_string(mobs_sys.aliveMobCount()) +
                  " lairs=" + std::to_string(mobs_sys.activeLairCount()) + mode_tag);
  }

  /**
   * Step 18: resets the natural-wildlife ecology for the active map. The open-world
   * biome map seeds all eight native species through `initForBiomeWorld`; every
   * interior arena (range / parkhaus / custom GLB) clears the field and keeps the
   * step-7 spawn Safe Zone as a permanent no-animal guard so editor-placed herds
   * always respect it.
   */
  void setupStep18Wildlife() {
    wildlife_codex_toast.clear();
    wildlife_codex_toast_s = 0.0;
    wildlife_rangefinder_tag.clear();
    wildlife_rangefinder_tag_s = 0.0;
    wildlife_speed_scale = 1.0;
    last_wildlife_tick = shooter::gameplay::WildlifeTickOutput{};
    hud_state.wildlife_hud_active = false;

    if (is_biome_world_map) {
      wildlife_sys.initForBiomeWorld(biome_world);
      // Wind follows the live season: autumn gales carry scent furthest, summer
      // thermals keep it high, and winter snow pins the air near the ground.
      const shooter::gameplay::SeasonKind season = biome_world.season();
      const double wind_yaw = -2.25;
      double wind_speed = 3.2;
      switch (season) {
        case shooter::gameplay::SeasonKind::Spring:
          wind_speed = 3.0;
          break;
        case shooter::gameplay::SeasonKind::Summer:
          wind_speed = 2.2;
          break;
        case shooter::gameplay::SeasonKind::Autumn:
          wind_speed = 5.4;
          break;
        case shooter::gameplay::SeasonKind::Winter:
          wind_speed = 4.1;
          break;
      }
      wildlife_sys.setWind(wind_yaw, wind_speed);
    } else {
      wildlife_sys.clear();
      wildlife_sys.setSafeZoneGuard(player_spawn_pos, kWildlifeSpawnSafeZoneM);
      wildlife_sys.setWind(-2.25, 2.4);
    }

    wildlife_renderer.init(pe_scene.scene);
    wildlife_renderer.sync(wildlife_sys, thermalActive(), sim_time_s, 0.0);
    fs::plat::log("[shooter_web] step18 ready: wildlife=" +
                  std::to_string(wildlife_sys.aliveCount()) +
                  " carcasses=" +
                  std::to_string(wildlife_sys.harvestableCarcassCount()) +
                  " rigs=" + std::to_string(wildlife_renderer.activeAnimalRigCount()) +
                  (is_biome_world_map ? " BiomeWorld" : " GuardedArena"));
  }

  /**
   * Step 16: one bullet through the mob field. Resolves hovering Kinetic debris,
   * mob lairs and every mob capsule (weakpoint crits, AegisBreacher front-shield
   * ricochets vs FMJ, PsyWeaver cast interrupts) and reports the feedback.
   */
  void applyMobBulletDamage(const shooter::Vec3& muzzle,
                            const shooter::Vec3& dir,
                            std::uint16_t weapon_id) {
    if (mobs_sys.mobs().empty() && mobs_sys.lairs().empty()) {
      return;
    }
    const shooter::weapons::WeaponSpec& spec = weaponSpecForId(weapon_id);
    const double base_damage = std::clamp(spec.base_damage, 8.0, 220.0);
    const shooter::gameplay::MobShotHitResult hit = mobs_sys.applyBulletRay(
        muzzle,
        dir,
        220.0,
        base_damage,
        ammo_type,
        isWsLive() ? nullptr : &server);
    if (!hit.hit) {
      return;
    }

    // The mob controller resolves its own capsule tests, so a static wall between
    // the muzzle and the mob still has to swallow the round.
    const double hit_dist = shooter::distance(muzzle, hit.hit_point);
    if (bvh.empty() || hit_dist > 1.0) {
      shooter::RayQuery occl{};
      occl.origin = muzzle;
      occl.dir = shooter::normalized(dir, {0.0, 0.0, -1.0});
      occl.t_min = 0.05;
      occl.t_max = std::max(0.10, hit_dist - 0.35);
      occl.layer_mask = shooter::CollisionLayer::kWorldStatic;
      if (bvh.raycast(occl).hit) {
        return;
      }
    }

    if (hit.hit_kinetic_debris) {
      pe_scene.vfx.spawnImpact(hit.hit_point,
                               shooter::Vec3{-dir.x, -dir.y, -dir.z},
                               shooter::MaterialSurfaceId::Concrete);
      playClipAt("sfx_hit_armor", hit.hit_point, 0.70);
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Armor, 0.18);
      hud_state.pushKillFeed("[MOBS] TELEKINETIC DEBRIS SHOT DOWN");
      return;
    }

    if (hit.shield_ricochet) {
      pe_scene.vfx.spawnRicochet(hit.hit_point,
                                 shooter::Vec3{-dir.x, dir.y, -dir.z},
                                 shooter::MaterialSurfaceId::SteelRha);
      playClipAt("sfx_hit_armor", hit.hit_point, 0.95);
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Armor, 0.26);
      hud_state.pushKillFeed(hit.feedback_message.empty()
                                 ? std::string("[MOBS] SHIELD RICOCHET - SWITCH AP (Y) OR FLANK")
                                 : hit.feedback_message);
      return;
    }

    if (hit.weakpoint_hit) {
      pe_scene.vfx.spawnImpact(hit.hit_point,
                               shooter::Vec3{-dir.x, -dir.y, -dir.z},
                               shooter::MaterialSurfaceId::SoftTissue);
      playClipAt("sfx_hit_head", hit.hit_point, 1.0);
    } else {
      pe_scene.vfx.spawnImpact(hit.hit_point,
                               shooter::Vec3{-dir.x, -dir.y, -dir.z},
                               shooter::MaterialSurfaceId::ArmorCeramic);
      playClipAt("sfx_hit_body", hit.hit_point, 0.85);
    }

    if (!hit.feedback_message.empty()) {
      hud_state.pushKillFeed(hit.feedback_message);
    }

    if (hit.killed) {
      hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Kill, 0.30);
      playClipAt("sfx_kill", hit.hit_point, 1.0);
      if (hit.credits_awarded > 0u) {
        wallet_credits += hit.credits_awarded;
        saveWalletPersistence();
      }
      if (hit.xp_awarded > 0u) {
        awardFighterXp(hit.xp_awarded,
                       std::string("MOB KILL: ") +
                           shooter::gameplay::mobKindName(hit.mob_kind));
      }
      hud_state.pushKillFeed(std::string("[MOBS] ") +
                             shooter::gameplay::mobKindName(hit.mob_kind) +
                             " DOWN  +" + std::to_string(hit.credits_awarded) +
                             " CR  +" + std::to_string(hit.xp_awarded) + " XP");
      addReplayMarker("mob_kill",
                      std::string("MOB KILL: ") +
                          shooter::gameplay::mobKindName(hit.mob_kind),
                      2);
    } else {
      hud_state.triggerHitMarker(hit.weakpoint_hit
                                     ? shooter::render::HitMarkerKind::Headshot
                                     : shooter::render::HitMarkerKind::Body,
                                 0.20);
    }
  }

  /** Step 16: routes one blast (grenade / C4 / 40mm HE / barrel) into mobs and lairs. */
  void applyMobExplosionAt(const shooter::Vec3& center,
                           double radius_m,
                           double max_damage) {
    if (mobs_sys.mobs().empty() && mobs_sys.lairs().empty()) {
      return;
    }
    const std::vector<std::string> log = mobs_sys.applyExplosion(
        center, radius_m, max_damage, isWsLive() ? nullptr : &server);
    for (const auto& msg : log) {
      hud_state.pushKillFeed(msg);
    }
    if (!log.empty()) {
      playClipAt("sfx_kill", center, 0.75);
    }
  }

  // -------------------------------------------------------------------
  // Step 18: natural forest wildlife, wind/scent stealth and hunting loop.
  // -------------------------------------------------------------------

  /**
   * Step 18 `[E]`: trades the whole hunting bag at the Oakridge Village butcher.
   * Returns false when the operator is not standing in the Village hub or the bag
   * is empty, so the normal `E` chain keeps its priority everywhere else.
   */
  bool trySellHuntingHaulAtVillage(const shooter::Vec3& player_pos) {
    if (!is_biome_world_map) {
      return false;
    }
    if (!last_biome_tick.player_sample.in_village_safe_zone &&
        !isInsideWildlifeSafeZone(player_pos)) {
      return false;
    }
    const std::uint32_t bag_value = wildlife_sys.bag().total_value_credits;
    if (bag_value == 0u) {
      return false;
    }
    std::uint32_t xp = 0u;
    std::string log;
    std::uint32_t wallet = wallet_credits;
    const std::uint32_t earned =
        wildlife_sys.sellHuntingHaulAtVillage(wallet, &xp, &log);
    wallet_credits = wallet;
    saveWalletPersistence();
    if (!log.empty()) {
      hud_state.pushKillFeed(log);
    }
    if (earned > 0u) {
      pushRaidBanner("[HUNT] VILLAGE TRADE +" + std::to_string(earned) + " CR", 4.0);
      addReplayMarker("wildlife",
                      "HUNTING HAUL SOLD +" + std::to_string(earned) + " CR",
                      2);
    }
    if (xp > 0u) {
      awardFighterXp(xp, "HUNTING HAUL");
    }
    playSfxTone("kill");
    return true;
  }

  /**
   * Step 18 `[E]`: field-dresses the harvestable carcass in reach. Returns false
   * when there is nothing to dress so the crate / loot pass still runs.
   */
  bool tryFieldDressWildlife(const shooter::Vec3& player_pos) {
    if (last_wildlife_tick.nearest_carcass_id == 0u) {
      return false;
    }
    const shooter::gameplay::WildlifeFieldDressResult dressed =
        wildlife_sys.fieldDressNearestCarcass(player_pos);
    if (!dressed.feedback_message.empty()) {
      hud_state.pushKillFeed("[HUNT] " + dressed.feedback_message);
    }
    if (!dressed.success) {
      return false;
    }
    pushRaidBanner("[HUNT] " + std::to_string(dressed.meat_gained) +
                       " MEAT  " + std::to_string(dressed.hide_gained) +
                       " HIDE  " + std::to_string(dressed.credits_value) + " CR",
                   3.5);
    addReplayMarker("wildlife",
                    std::string("FIELD-DRESSED ") +
                        shooter::gameplay::wildlifeKindName(dressed.kind),
                    1);
    playSfxTone("ui_click");
    return true;
  }

  /** Wakes the canopy on a gunshot: a suppressor plus subsonic rounds barely carry. */
  void notifyWildlifeGunshot(const shooter::Vec3& origin) {
    if (wildlife_sys.animals().empty()) {
      return;
    }
    const bool subsonic =
        shooter::gameplay::ammoModifiers(ammo_type).is_subsonic;
    wildlife_sys.notifyGunshot(origin, has_suppressor, subsonic);
  }

  /**
   * Step 18: one local round through the wildlife field. The animal hit is only
   * credited when it sits closer than the static wall behind it, then the vital /
   * midair kill feeds the hit marker, the XP profile and the kill feed.
   */
  void applyWildlifeBulletDamage(const shooter::Vec3& muzzle,
                                 const shooter::Vec3& dir,
                                 std::uint16_t weapon_id) {
    if (wildlife_sys.animals().empty() || shooter::lengthSq(dir) <= 1e-12) {
      return;
    }
    const shooter::weapons::WeaponSpec& spec = weaponSpecForId(weapon_id);
    const double base_damage = std::clamp(spec.base_damage, 8.0, 220.0);
    const shooter::Vec3 aim = shooter::normalized(dir, {0.0, 0.0, -1.0});

    // Wall distance along the same ray: an animal behind concrete is not hit.
    double wall_t = kWildlifeShotRangeM;
    if (!bvh.empty()) {
      shooter::RayQuery q{};
      q.origin = muzzle;
      q.dir = aim;
      q.t_min = 0.05;
      q.t_max = kWildlifeShotRangeM;
      q.layer_mask = shooter::CollisionLayer::kWorldStatic;
      const shooter::RayHit wall = bvh.raycast(q);
      if (wall.hit && wall.t > 0.05) {
        wall_t = wall.t;
      }
    }

    const shooter::gameplay::WildlifeShotResult hit = wildlife_sys.applyBulletRay(
        muzzle, aim, std::max(0.10, wall_t), base_damage, ammo_type);
    if (!hit.hit) {
      return;
    }

    const shooter::Vec3 back_dir{-aim.x, -aim.y, -aim.z};
    pe_scene.vfx.spawnImpact(hit.hit_point,
                             back_dir,
                             hit.vital_hit ? shooter::MaterialSurfaceId::SoftTissue
                                           : shooter::MaterialSurfaceId::Generic);
    if (hit.vital_hit) {
      playClipAt("sfx_hit_head", hit.hit_point, 0.95);
    } else {
      playClipAt("sfx_hit_body", hit.hit_point, 0.80);
    }

    if (!hit.killed) {
      hud_state.triggerHitMarker(hit.vital_hit
                                     ? shooter::render::HitMarkerKind::Headshot
                                     : shooter::render::HitMarkerKind::Body,
                                 0.20);
      if (!hit.feedback_message.empty()) {
        hud_state.pushKillFeed("[HUNT] " + hit.feedback_message);
      }
      return;
    }

    hud_state.triggerHitMarker((hit.vital_hit || hit.midair_kill)
                                   ? shooter::render::HitMarkerKind::Headshot
                                   : shooter::render::HitMarkerKind::Kill,
                               0.32);
    playClipAt("sfx_kill", hit.hit_point, 1.0);
    if (hit.xp_awarded > 0u) {
      awardFighterXp(hit.xp_awarded,
                     std::string("WILDLIFE KILL: ") +
                         shooter::gameplay::wildlifeKindName(hit.kind));
    }
    if (!hit.feedback_message.empty()) {
      hud_state.pushKillFeed("[HUNT] " + hit.feedback_message);
    }
    if (hit.vital_hit) {
      hud_state.pushKillFeed("[HUNT] VITAL SHOT - TROPHY GRADE IMPROVED");
    }
    if (hit.midair_kill) {
      hud_state.pushKillFeed("[HUNT] MID-AIR BIRD KILL");
    }
    addReplayMarker("wildlife",
                    std::string("WILDLIFE KILL: ") +
                        shooter::gameplay::wildlifeKindName(hit.kind),
                    2);
  }

  /** Step 18: routes one grenade / C4 / barrel blast into the wildlife field. */
  void applyWildlifeExplosionAt(const shooter::Vec3& center,
                                double radius_m,
                                double max_damage) {
    if (wildlife_sys.animals().empty()) {
      return;
    }
    const std::uint32_t kills =
        wildlife_sys.applyExplosion(center, radius_m, max_damage);
    if (kills > 0u) {
      hud_state.pushKillFeed("[HUNT] BLAST CAUGHT " + std::to_string(kills) +
                             " ANIMAL" + (kills == 1u ? "" : "S") +
                             " - PELTS DAMAGED");
      playClipAt("sfx_kill", center, 0.70);
    }
  }

  /**
   * Step 18: tags wildlife through the Binoculars / FPV drone / Optiwand cone.
   * A newly discovered species raises a codex toast and the rangefinder label.
   */
  void scanWildlifeWithOpticalDevices() {
    if (wildlife_sys.animals().empty()) {
      return;
    }
    struct OpticProbe {
      shooter::Vec3 eye{};
      shooter::Vec3 dir{};
      double range_m = 120.0;
    };
    std::vector<OpticProbe> probes;

    const shooter::Vec3 local_pos = currentLocalPlayerPos();
    const shooter::Vec3 eye{local_pos.x, local_pos.y + 1.62, local_pos.z};
    const shooter::Vec3 aim = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    if (gadgets.binoculars().active) {
      probes.push_back(OpticProbe{
          eye, aim, 150.0 * std::max(1.0, gadgets.binoculars().zoom_level)});
    }
    if (gadgets.drone().active) {
      const auto& drone = gadgets.drone();
      probes.push_back(OpticProbe{drone.position,
                                  shooter::lookDirection(drone.yaw_rad,
                                                         drone.pitch_rad),
                                  95.0});
    }
    const auto& vst = vertical_ctrl.state();
    if (vst.optiwand.mode != shooter::gameplay::OptiwandMode::Inactive) {
      probes.push_back(OpticProbe{
          vst.optiwand.camera_eye,
          shooter::lookDirection(vst.optiwand.camera_yaw_rad,
                                 vst.optiwand.camera_pitch_rad),
          38.0});
    }
    if (probes.empty()) {
      return;
    }

    // Only a species that flips to spotted this frame raises the toast, so a held
    // scanner never spams the kill feed for an already catalogued animal.
    std::array<bool, shooter::gameplay::kWildlifeKindCount> known_before{};
    for (std::size_t i = 0; i < known_before.size(); ++i) {
      known_before[i] = wildlife_sys.codex()[i].spotted;
    }

    std::string newest_label;
    for (const auto& probe : probes) {
      std::string label;
      (void)wildlife_sys.spotWildlifeWithOptics(probe.eye,
                                                probe.dir,
                                                probe.range_m,
                                                kWildlifeOpticHalfAngleRad,
                                                &label);
      if (newest_label.empty() && !label.empty()) {
        newest_label = label;
      }
    }

    if (!newest_label.empty()) {
      wildlife_rangefinder_tag = "WILDLIFE: " + newest_label;
      wildlife_rangefinder_tag_s = 6.0;
    }

    const auto& entries = wildlife_sys.codex();
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (!entries[i].spotted || known_before[i]) {
        continue;
      }
      wildlife_codex_toast = std::string("WILDLIFE LOGGED: ") + entries[i].name +
                             " | " + entries[i].hunting_hint;
      wildlife_codex_toast_s = 5.0;
      hud_state.pushKillFeed("[WILDLIFE] " + wildlife_codex_toast);
      playSfxTone("ui_click");
      break;
    }
  }

  /**
   * Step 18: one fixed-tick wildlife update. Steps the ecology brain with the live
   * season and biome sample, applies the encumbrance / knockback / damage results
   * to the local operator, and re-syncs the 3D rigs, decals and carcass beacons.
   */
  void stepStep18Wildlife(const shooter::Vec3& player_pos, bool ws_live, double dt_s) {
    if (wildlife_codex_toast_s > 0.0) {
      wildlife_codex_toast_s = std::max(0.0, wildlife_codex_toast_s - dt_s);
    }
    if (wildlife_rangefinder_tag_s > 0.0) {
      wildlife_rangefinder_tag_s = std::max(0.0, wildlife_rangefinder_tag_s - dt_s);
      if (wildlife_rangefinder_tag_s <= 0.0) {
        wildlife_rangefinder_tag.clear();
      }
    }

    const shooter::CharacterProxyState local_ch = currentCharacterCopy();
    const shooter::Vec3 look_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    const shooter::Vec3 forward_xz{
        -std::sin(static_cast<double>(yaw_rad)), 0.0,
        -std::cos(static_cast<double>(yaw_rad))};
    const bool crouched = (local_ch.stance == shooter::Stance::Crouching) ||
                          (local_ch.stance == shooter::Stance::Prone);
    // Noise: sprinting boots and a fired round carry, a crouch walk barely does.
    double noise = crouched ? 0.18 : 0.45;
    if (action_map.isDown("sprint") && !crouched) {
      noise = 0.95;
    }
    if (recent_shot_timer_s > 0.0) {
      noise = std::max(noise, has_suppressor ? 0.55 : 1.25);
    }

    const shooter::gameplay::BiomeSample* biome_ptr =
        is_biome_world_map ? &last_biome_tick.player_sample : nullptr;

    last_wildlife_tick = wildlife_sys.step(dt_s,
                                           player_pos,
                                           forward_xz,
                                           local_ch.alive,
                                           crouched,
                                           noise,
                                           biome_world.season(),
                                           biome_ptr);

    for (const auto& msg : last_wildlife_tick.log_messages) {
      hud_state.pushKillFeed(msg);
    }

    // Bag weight: a heavy haul visibly slows the operator down.
    wildlife_speed_scale =
        std::clamp(last_wildlife_tick.encumbrance_speed_scale, 0.55, 1.0);

    // 3D rigs (eight species), seasonal ground sign and carcass harvest beacons.
    wildlife_renderer.sync(wildlife_sys, thermalActive(), sim_time_s, dt_s);

    const bool in_safe = director.isInsideAnySafeZone(player_pos) ||
                         isInsideWildlifeSafeZone(player_pos);
    if (in_safe || dev_state.god_mode || !local_ch.alive) {
      return;
    }

    // Animal strikes push the operator; venom and mauls share the damage channel.
    if (shooter::lengthSq(last_wildlife_tick.knockback_impulse) > 1e-6) {
      if (auto* slot = findLocalServerSlotMut()) {
        slot->character.velocity.x +=
            last_wildlife_tick.knockback_impulse.x * kWildlifeKnockbackScale;
        slot->character.velocity.z +=
            last_wildlife_tick.knockback_impulse.z * kWildlifeKnockbackScale;
      }
    }

    const double total_damage =
        last_wildlife_tick.player_damage + last_wildlife_tick.venom_damage;
    if (total_damage > 0.0) {
      const float dmg = static_cast<float>(total_damage);
      if (ws_live) {
        ws_hazard_health_debt = std::min(120.0f, ws_hazard_health_debt + dmg);
        ws_consumable_state.health =
            std::max(0.1f, ws_consumable_state.health - dmg);
        if (ws_consumable_state.health <= 0.15f) {
          ws_consumable_state.alive = false;
        }
      } else if (auto* slot = findLocalServerSlotMut()) {
        slot->character.health = std::max(0.0f, slot->character.health - dmg);
        if (slot->character.health <= 0.0f) {
          slot->character.alive = false;
        }
      }

      // Damage arc points at the animal that actually reached the operator.
      double rel_angle = 0.0;
      double nearest_sq = std::numeric_limits<double>::infinity();
      for (const auto& animal : wildlife_sys.animals()) {
        if (!animal.alive) {
          continue;
        }
        const shooter::Vec3 to_animal = animal.position - player_pos;
        const double d_sq = shooter::lengthSq(to_animal);
        if (d_sq >= nearest_sq) {
          continue;
        }
        nearest_sq = d_sq;
        const shooter::Vec3 fwd_axis =
            shooter::normalized(shooter::Vec3{look_dir.x, 0.0, look_dir.z},
                                {0.0, 0.0, -1.0});
        const shooter::Vec3 right_axis{std::cos(static_cast<double>(yaw_rad)),
                                       0.0,
                                       -std::sin(static_cast<double>(yaw_rad))};
        rel_angle = std::atan2(shooter::dot(to_animal, right_axis),
                               shooter::dot(to_animal, fwd_axis));
      }
      hud_state.addDamageDirection(
          rel_angle, std::clamp(total_damage / 26.0, 0.30, 1.0));
      if (total_damage > 0.5) {
        playSfxTone("hit_body");
      }
    }
  }

  // -------------------------------------------------------------------------
  // Step 19: Multi-Level Subterranean Dungeon Framework & Tactical Building
  // -------------------------------------------------------------------------

  void loadExtendedDungeonProps() {
    if (dungeon_extra_props_requested) {
      return;
    }
    dungeon_extra_props_requested = true;
    static const char* kExtraProps[] = {
        "ammo_box",
        "barrel_01",
        "barrel_02",
        "barrel_03",
        "caged_hanging_light",
        "concrete_road_barrier_02",
        "hanging_industrial_lamp",
        "industrial_caged_sconce",
        "medical_box",
        "metal_detector",
        "metal_jerrycan",
        "modular_airduct_circular_01",
        "modular_airduct_rectangular_01",
        "modular_electric_cables",
        "modular_industrial_pipes_01",
        "moon_rock_01",
        "moon_rock_02",
        "moon_rock_03",
        "moon_rock_04",
        "moon_rock_05",
        "moon_rock_06",
        "moon_rock_07",
        "mountainside",
        "old_gas_mask",
        "overhead_crane",
        "propane_tank",
        "rock_07",
        "rock_09",
        "rock_face_02",
        "utility_box_01",
        "utility_box_02",
        "vintage_pocket_watch",
        "vintage_radio_transceiver",
        "wooden_ladder",
        "worn_metal_rack",
    };
    for (const char* key : kExtraProps) {
      loadGlbAssetCoroutine(
          std::string("assets/models/dungeon_props/") + key + ".glb", 5, key)
          .detach();
    }
  }

  shooter::ArenaGeometrySpec setupDungeonMap(
      const std::string& dungeon_id_param,
      std::uint32_t start_floor,
      shooter::gameplay::DungeonDifficultyTier tier) {
    const std::string key = toLowerAscii(dungeon_id_param);
    shooter::gameplay::DungeonDefinition def =
        (key == "proving" || key == "step19" || key == "step19_proving_shaft")
            ? shooter::gameplay::makeStep19ProvingDungeon()
            : ((key == "cryo_vault" || key == "cryo" || key == "step21" ||
                key == "underground_cryo_vault")
                   ? shooter::gameplay::makeCryoVaultDungeon()
                   : shooter::gameplay::makeWaldauDeepRiftRaidDungeon());
    dungeon_sys.loadDungeon(std::move(def), tier, start_floor);
    dungeon_sys.setResources(28u, 14u);

    const shooter::ArenaGeometrySpec spec =
        shooter::render::buildDungeonFloorArena(dungeon_sys, bvh, &pe_scene);
    if (const auto* fl = dungeon_sys.currentFloor()) {
      server.setGravityScale(fl->gravity_scale);
      client.setGravityScale(fl->gravity_scale);
    }
    is_dungeon_map = true;
    is_biome_world_map = false;
    is_parkhaus_map = false;
    is_baunatal_map = false;
    alife.clear();
    alife_initialized = false;
    alife_enabled = false;
    npc_registry.clear();
    director.clear();
    dungeon_bvh_dirty = false;
    dungeon_last_floor_num = dungeon_sys.currentFloorNumber();
    dungeon_last_built_count = dungeon_sys.builtStructures().size();
    dungeon_last_open_airlocks = 0u;
    dungeon_last_broken_ice = 0u;
    map_label = dungeon_sys.definition().title;

    loadExtendedDungeonProps();
    fs::plat::log("[shooter_web] Step-19 dungeon ready: floor=" +
                  std::to_string(dungeon_sys.currentFloorNumber()) +
                  " bvh_tris=" + std::to_string(spec.bvh_triangle_count) +
                  " meshes=" + std::to_string(spec.pe_static_mesh_count));
    return spec;
  }

  void rebuildActiveDungeonSceneAndTeleport() {
    const shooter::ArenaGeometrySpec spec =
        shooter::render::buildDungeonFloorArena(dungeon_sys, bvh, &pe_scene);
    server.setWorldBvh(&bvh);
    for (const auto& kv : cached_world_textures) {
      if (kv.second.img) {
        pe_scene.registerWorldTexture(
            kv.first, kv.second.img, kv.second.repeat_u, kv.second.repeat_v);
      }
    }
    weapon_viewmodel.init(pe_scene.scene);
    if (!cached_bolt_glb_bytes.empty()) {
      std::string why;
      if (!weapon_viewmodel.loadBoltRifleGlbBytes(cached_bolt_glb_bytes, &why)) {
        fs::plat::warn("[shooter_web] dungeon rebuild bolt reload failed: " + why);
      }
    }
    flashlight.attachToScene(pe_scene.scene);
    flashlight.setEnabled(flashlight_on);
    player_spawn_pos = spec.player_spawn_pos;
    if (const auto* fl = dungeon_sys.currentFloor()) {
      yaw_rad = static_cast<float>(fl->spawn_yaw_rad);
      server.setGravityScale(fl->gravity_scale);
      client.setGravityScale(fl->gravity_scale);
    }
    teleportLocalPlayer(spec.player_spawn_pos, true);
    dungeon_last_floor_num = dungeon_sys.currentFloorNumber();
    dungeon_last_built_count = dungeon_sys.builtStructures().size();
    dungeon_bvh_dirty = false;
  }

  int enterOrDescendDungeon(int requested_floor = 0) {
    if (!is_dungeon_map) {
      const std::uint32_t target =
          (requested_floor >= 1) ? static_cast<std::uint32_t>(requested_floor) : 1u;
      (void)setupDungeonMap("deep_rift", target, shooter::gameplay::DungeonDifficultyTier::Normal);
      rebuildActiveDungeonSceneAndTeleport();
      hud_state.pushKillFeed("[DUNGEON] ENTERED " + dungeon_sys.definition().title +
                             " - FLOOR " + std::to_string(dungeon_sys.currentFloorNumber()));
      playSfxTone("ui_click");
      return static_cast<int>(dungeon_sys.currentFloorNumber());
    }
    const std::size_t total_floors = dungeon_sys.definition().floors.size();
    if (total_floors == 0u) {
      return 0;
    }
    std::uint32_t next_fl = 1u;
    if (requested_floor >= 1 && static_cast<std::size_t>(requested_floor) <= total_floors) {
      next_fl = static_cast<std::uint32_t>(requested_floor);
    } else {
      next_fl = (dungeon_sys.currentFloorNumber() % static_cast<std::uint32_t>(total_floors)) + 1u;
    }
    shooter::Vec3 dest{};
    if (dungeon_sys.transitionToFloor(next_fl, &dest)) {
      rebuildActiveDungeonSceneAndTeleport();
      hud_state.pushKillFeed("[DUNGEON] FLOOR " + std::to_string(next_fl) + " LOADED");
      playSfxTone("ui_click");
    }
    return static_cast<int>(dungeon_sys.currentFloorNumber());
  }

  void cycleDungeonDifficultyTier() {
    if (!is_dungeon_map || !dungeon_sys.isActive()) {
      return;
    }
    const auto cur = dungeon_sys.difficultyTier();
    const auto next =
        (cur == shooter::gameplay::DungeonDifficultyTier::Normal)
            ? shooter::gameplay::DungeonDifficultyTier::Hard
            : ((cur == shooter::gameplay::DungeonDifficultyTier::Hard)
                   ? shooter::gameplay::DungeonDifficultyTier::AnomalySurge
                   : shooter::gameplay::DungeonDifficultyTier::Normal);
    const std::string id = dungeon_sys.definition().dungeon_id;
    const std::uint32_t fl = dungeon_sys.currentFloorNumber();
    (void)setupDungeonMap(id, fl, next);
    rebuildActiveDungeonSceneAndTeleport();
    hud_state.pushKillFeed(
        "[TIER] " + std::string(shooter::gameplay::dungeonDifficultyName(next)) +
        ": " + shooter::gameplay::formatActiveMutatorsLabel(dungeon_sys.activeMutators()));
    playSfxTone("ui_click");
  }

  bool toggleDungeonBuildMode() {
    if (!is_dungeon_map) {
      (void)enterOrDescendDungeon(1);
    }
    const bool next = !dungeon_sys.buildModeActive();
    dungeon_sys.setBuildMode(next);
    if (next) {
      (void)dungeon_sys.updateGhostPreview(
          currentLocalPlayerPos(), static_cast<double>(yaw_rad), 4.4);
      const auto& sp = shooter::gameplay::buildableSpec(dungeon_sys.selectedBuildable());
      hud_state.pushKillFeed(std::string("[BUILD] MODE ON: ") + sp.display_name +
                             " ([PgUp/PgDn] Cycle | [Enter] Place)");
    } else {
      hud_state.pushKillFeed("[BUILD] MODE OFF");
    }
    playSfxTone("ui_click");
    return next;
  }

  void cycleDungeonBuildable(int delta) {
    if (!is_dungeon_map) {
      return;
    }
    dungeon_sys.cycleBuildable(delta);
    (void)dungeon_sys.updateGhostPreview(
        currentLocalPlayerPos(), static_cast<double>(yaw_rad), 4.4);
    const auto& sp = shooter::gameplay::buildableSpec(dungeon_sys.selectedBuildable());
    hud_state.pushKillFeed(std::string("[BUILD] ") + sp.display_name + ": " + sp.counter_hint);
    playSfxTone("ui_click");
  }

  std::uint32_t placeDungeonSelectedStructure() {
    if (!is_dungeon_map || !dungeon_sys.isActive()) {
      return 0u;
    }
    if (!dungeon_sys.buildModeActive()) {
      dungeon_sys.setBuildMode(true);
    }
    (void)dungeon_sys.updateGhostPreview(
        currentLocalPlayerPos(), static_cast<double>(yaw_rad), 4.4);
    std::string reason;
    const std::uint32_t id = dungeon_sys.tryPlaceSelected(&reason);
    if (id != 0u) {
      const auto& sp = shooter::gameplay::buildableSpec(dungeon_sys.selectedBuildable());
      hud_state.pushKillFeed(std::string("[BUILD] PLACED ") + sp.display_name +
                             " #" + std::to_string(id));
      dungeon_bvh_dirty = true;
      playSfxTone("ui_click");
    } else if (!reason.empty()) {
      hud_state.pushKillFeed("[BUILD] BLOCKED: " + reason);
    }
    return id;
  }

  void applyDungeonBulletDamage(const shooter::Vec3& muzzle,
                                const shooter::Vec3& dir,
                                std::uint16_t weapon_id) {
    if (!is_dungeon_map || !dungeon_sys.isActive()) {
      return;
    }
    const shooter::weapons::WeaponSpec& spec = weaponSpecForId(weapon_id);
    const float dmg = static_cast<float>(std::clamp(spec.base_damage, 10.0, 220.0));
    const bool ap = (ammo_type == shooter::gameplay::AmmoType::AP);
    const shooter::gameplay::DungeonShotResult hit =
        dungeon_sys.fireShot(muzzle, dir, 140.0, dmg, ap);
    if (!hit.hit) {
      return;
    }
    if (hit.hit_barricade) {
      pe_scene.vfx.spawnImpact(hit.hit_point, {0.0, 1.0, 0.0},
                               shooter::MaterialSurfaceId::Concrete);
      dungeon_bvh_dirty = true;
      return;
    }
    if (hit.hit_enemy) {
      pe_scene.vfx.spawnImpact(hit.hit_point, {0.0, 1.0, 0.0},
                               shooter::MaterialSurfaceId::SoftTissue);
      hud_state.triggerHitMarker(
          hit.killed ? shooter::render::HitMarkerKind::Kill
                     : shooter::render::HitMarkerKind::Body);
      playSfxTone(hit.killed ? "hit_head" : "hit_body");
      if (hit.credits_awarded > 0u) {
        wallet_credits += hit.credits_awarded;
        saveWalletPersistence();
      }
      if (hit.boss_phase_changed) {
        pushRaidBanner("[BOSS] PHASE " + std::to_string(hit.new_boss_phase) +
                           " ENGAGED - ADAPT TACTICAL BUILDS!",
                       4.5);
      }
      if (!hit.trophy_dropped.empty()) {
        pushRaidBanner("[RAID TROPHY] " + hit.trophy_dropped +
                           " - EXTRACTION LIFT UNLOCKED!",
                       6.0);
      }
      if (!hit.message.empty()) {
        hud_state.pushKillFeed(hit.message);
      }
    }
  }

  void stepStep19Dungeon(const shooter::Vec3& player_pos, bool ws_live, double dt_s) {
    if (!is_dungeon_map || !dungeon_sys.isActive()) {
      hud_state.dungeon_hud_active = false;
      hud_state.dungeon_build_mode = false;
      hud_state.dungeon_cryo_vignette = 0.0;
      hud_state.dungeon_radar_online = true;
      return;
    }

    if (dungeon_sys.buildModeActive()) {
      (void)dungeon_sys.updateGhostPreview(player_pos, static_cast<double>(yaw_rad), 4.4);
    }

    shooter::gameplay::DungeonTickInput in{};
    in.player_pos = player_pos;
    in.player_yaw_rad = static_cast<double>(yaw_rad);
    in.gas_mask_equipped = gas_mask.equipped;
    in.gas_mask_filter_ratio = gas_mask.filter_ratio;
    in.player_grounded = currentCharacterCopy().grounded;
    in.interact_pressed = dungeon_interact_latch;
    in.dt_s = dt_s;
    dungeon_interact_latch = false;

    last_dungeon_tick = dungeon_sys.step(in);

    for (const auto& msg : last_dungeon_tick.log_messages) {
      hud_state.pushKillFeed(msg);
    }

    if (last_dungeon_tick.extracted_success) {
      dungeon_codex.recordCompletedRun(dungeon_sys);
      hud_state.pushKillFeed("[CODEX] " +
                             dungeon_codex.formatHudSummary(dungeon_sys.definition().dungeon_id));
    }

    if (last_dungeon_tick.floor_changed) {
      rebuildActiveDungeonSceneAndTeleport();
    } else if (last_dungeon_tick.teleport_player) {
      teleportLocalPlayer(last_dungeon_tick.respawn_or_teleport_pos);
    }

    // Track dynamic topology changes (built bridges/barricades, opened airlocks, broken thin ice).
    std::size_t open_airlocks = 0u;
    std::size_t broken_ice = 0u;
    if (const auto* fl = dungeon_sys.currentFloor()) {
      for (const auto& d : fl->airlocks) {
        if (d.is_open || d.open_progress > 0.78) {
          ++open_airlocks;
        }
      }
      for (const auto& hz : fl->hazards) {
        if (hz.kind == shooter::gameplay::DungeonHazardKind::ThinIce && hz.ice_broken) {
          ++broken_ice;
        }
      }
    }
    const std::size_t built_now = dungeon_sys.builtStructures().size();
    if (dungeon_bvh_dirty ||
        built_now != dungeon_last_built_count ||
        open_airlocks != dungeon_last_open_airlocks ||
        broken_ice != dungeon_last_broken_ice) {
      (void)shooter::render::rebuildDungeonCollisionBvh(dungeon_sys, bvh);
      server.setWorldBvh(&bvh);
      dungeon_last_built_count = built_now;
      dungeon_last_open_airlocks = open_airlocks;
      dungeon_last_broken_ice = broken_ice;
      dungeon_bvh_dirty = false;
    }

    // Sync 3D subterranean architecture, Poly Haven CC0 props, ghost & 5 buildables.
    pe_scene.syncDungeon(dungeon_sys, sim_time_s);

    // Sync active dungeon hero enemies, bosses, and allied Union Mechs into HeroEntity3DRenderer.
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
                     : ((en.is_boss && en.hero_kind == shooter::render::HeroEntityKind::Yeti)
                            ? 1.34
                            : (en.is_boss ? 1.18 : 0.96));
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
        hv.hit_flash = false;
        d_heroes.push_back(hv);
      }
    }
    pe_scene.syncHeroEntities(d_heroes, hud_state.thermal_active, sim_time_s, dt_s);

    // Sync active non-hero Step-16 sculpted mobs (Kinetic, VoltPack, AegisBreacher,
    // GravBehemoth, PsyWeaver, AcidHusk, Phantom) & boss seismic shockwave rings.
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
      m.state = (en.attack_telegraph > 0.35) ? shooter::gameplay::MobBehaviorState::Attack
                                             : shooter::gameplay::MobBehaviorState::Pursue;
      d_mobs.push_back(m);
    }
    mobs_sys.setVisualMobsForRender(std::move(d_mobs));
    for (const auto& sw_orig : last_dungeon_tick.seismic_wave_origins) {
      pe_scene.mob_renderer.spawnShockwaveRing(sw_orig, 14.0, 0xe879f9u, 1.25);
    }
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s, dt_s);

    // Apply dungeon environmental/enemy damage & safe-room healing to local operator.
    const shooter::CharacterProxyState local_ch = currentCharacterCopy();
    if (local_ch.alive && !dev_state.god_mode) {
      if (last_dungeon_tick.player_damage > 0.0) {
        const float dmg = static_cast<float>(last_dungeon_tick.player_damage);
        if (ws_live) {
          ws_consumable_state.health = std::max(0.1f, ws_consumable_state.health - dmg);
        } else if (auto* slot = findLocalServerSlotMut()) {
          slot->character.health = std::max(0.0f, slot->character.health - dmg);
          if (slot->character.health <= 0.0f) {
            slot->character.alive = false;
          }
        }
      }
      if (last_dungeon_tick.heal_amount > 0.0) {
        const float heal = static_cast<float>(last_dungeon_tick.heal_amount);
        if (!ws_live) {
          if (auto* slot = findLocalServerSlotMut()) {
            slot->character.health = std::min(100.0f, slot->character.health + heal);
          }
        }
      }
    }

    // Update Step-19 HUD telemetry fields.
    hud_state.dungeon_hud_active = true;
    hud_state.dungeon_title = dungeon_sys.definition().title;
    if (const auto* fl = dungeon_sys.currentFloor()) {
      hud_state.dungeon_floor_label =
          "F" + std::to_string(fl->floor_number) + " " + fl->name;
    }
    if (hud_canvas) {
      const auto hud_el = hud_canvas.el();
      hud_el.setAttribute("data-dungeon-id", dungeon_sys.definition().dungeon_id);
      hud_el.setAttribute("data-dungeon-floor",
                          std::to_string(dungeon_sys.currentFloorNumber()));
      hud_el.setAttribute("data-dungeon-radar",
                          last_dungeon_tick.radar_online ? "1" : "0");
      hud_el.setAttribute("data-dungeon-built",
                          std::to_string(dungeon_sys.structuresBuiltCount()));
      hud_el.setAttribute(
          "data-dungeon-temp",
          std::to_string(static_cast<int>(std::lround(last_dungeon_tick.local_temp_c))));
      hud_el.setAttribute("data-dungeon-build-mode",
                          dungeon_sys.buildModeActive() ? "1" : "0");
      hud_el.setAttribute(
          "data-dungeon-boss-phase",
          last_dungeon_tick.boss_active ? std::to_string(last_dungeon_tick.boss_phase) : "0");
      const std::size_t ally_cnt =
          (dungeon_sys.currentFloor() != nullptr) ? dungeon_sys.currentFloor()->allies.size() : 0u;
      hud_el.setAttribute("data-dungeon-allies", std::to_string(ally_cnt));
      hud_el.setAttribute("data-dungeon-trophies",
                          std::to_string(dungeon_sys.raidTrophies().size()));
      hud_el.setAttribute("data-dungeon-tier",
                          shooter::gameplay::dungeonDifficultyName(dungeon_sys.difficultyTier()));
      hud_el.setAttribute("data-dungeon-mutators",
                          shooter::gameplay::formatActiveMutatorsLabel(dungeon_sys.activeMutators()));
      hud_el.setAttribute("data-dungeon-codex-runs",
                          std::to_string(dungeon_codex.totalRunsCompleted()));
      const auto* codex_rec = dungeon_codex.findRecord(dungeon_sys.definition().dungeon_id);
      hud_el.setAttribute(
          "data-dungeon-best-time",
          codex_rec != nullptr ? std::to_string(static_cast<int>(std::lround(codex_rec->best_clear_time_s)))
                               : "0");
      hud_el.setAttribute("data-dungeon-artifacts",
                          std::to_string(dungeon_sys.collectedBlueprints().size()));
    }
    hud_state.dungeon_difficulty_label =
        shooter::gameplay::dungeonDifficultyName(dungeon_sys.difficultyTier());
    hud_state.dungeon_temp_c = last_dungeon_tick.local_temp_c;
    hud_state.dungeon_core_temp_c = last_dungeon_tick.core_body_temp_c;
    hud_state.dungeon_suit_battery = last_dungeon_tick.suit_battery_ratio;
    hud_state.dungeon_cryo_vignette = last_dungeon_tick.cryo_vignette_alpha;
    hud_state.dungeon_radar_signal = last_dungeon_tick.radar_signal_strength;
    hud_state.dungeon_radar_online = last_dungeon_tick.radar_online;
    hud_state.dungeon_warmed_by_stove = last_dungeon_tick.warmed_by_stove;
    hud_state.dungeon_build_mode = dungeon_sys.buildModeActive();
    const auto& sel_spec = shooter::gameplay::buildableSpec(dungeon_sys.selectedBuildable());
    hud_state.dungeon_selected_buildable = sel_spec.display_name;
    hud_state.dungeon_build_hint = sel_spec.counter_hint;
    hud_state.dungeon_ghost_valid = dungeon_sys.ghostPreview().valid;
    hud_state.dungeon_ghost_reason = dungeon_sys.ghostPreview().reason;
    hud_state.dungeon_scrap_parts = dungeon_sys.scrapParts();
    hud_state.dungeon_electronics_parts = dungeon_sys.electronicsParts();
    hud_state.dungeon_built_count = dungeon_sys.structuresBuiltCount();
    hud_state.dungeon_run_timer_s = dungeon_sys.runElapsedSec();

    hud_state.emp_disrupt_alpha = std::max(hud_state.emp_disrupt_alpha,
                                           last_dungeon_tick.emp_disrupt_alpha);
    hud_state.acid_pool_intensity = std::max(hud_state.acid_pool_intensity,
                                             last_dungeon_tick.acid_vignette_alpha);
    if (last_dungeon_tick.boss_active) {
      hud_state.mob_boss_active = true;
      hud_state.mob_boss_name = last_dungeon_tick.boss_name;
      hud_state.mob_boss_hp_ratio = last_dungeon_tick.boss_hp_ratio;
      hud_state.mob_boss_phase = last_dungeon_tick.boss_phase;
    } else {
      hud_state.mob_boss_active = false;
    }
    if (!last_dungeon_tick.warning_banner.empty()) {
      hud_state.mob_warning_banner = last_dungeon_tick.warning_banner;
    }
  }

  /**
   * Step 16: scans mobs through every optical device - Binoculars (`9`), the FPV
   * drone downlink (`0`) and the Optiwand snake cam (`U`) - unlocking Bestiary
   * Codex entries with a discovery toast.
   */
  void scanMobsWithOpticalDevices() {
    // Step 18: the wildlife optics tag runs first and independently of the mob
    // field, so a hunt on a mob-free biome map still logs species into the codex.
    scanWildlifeWithOpticalDevices();

    struct ScanProbe {
      bool active = false;
      shooter::Vec3 eye{};
      shooter::Vec3 dir{};
      double range_m = 120.0;
    };
    std::vector<ScanProbe> probes;

    const shooter::Vec3 local_pos = currentLocalPlayerPos();
    const shooter::Vec3 eye{local_pos.x, local_pos.y + 1.62, local_pos.z};
    const shooter::Vec3 aim = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    if (gadgets.binoculars().active) {
      probes.push_back(ScanProbe{true, eye, aim,
                                 140.0 * std::max(1.0, gadgets.binoculars().zoom_level)});
    }
    if (gadgets.drone().active) {
      const auto& drone = gadgets.drone();
      probes.push_back(ScanProbe{
          true,
          drone.position,
          shooter::lookDirection(drone.yaw_rad, drone.pitch_rad),
          90.0});
    }
    const auto& vst = vertical_ctrl.state();
    if (vst.optiwand.mode != shooter::gameplay::OptiwandMode::Inactive) {
      probes.push_back(ScanProbe{true,
                                 vst.optiwand.camera_eye,
                                 shooter::lookDirection(vst.optiwand.camera_yaw_rad,
                                                        vst.optiwand.camera_pitch_rad),
                                 35.0});
    }
    if (probes.empty()) {
      return;
    }

    // Only a *newly* unlocked entry raises the Codex toast, so a held scanner does
    // not spam the kill-feed once the mob is already catalogued.
    std::array<bool, shooter::gameplay::kMobKindCount> known_before{};
    for (std::size_t i = 0; i < known_before.size(); ++i) {
      known_before[i] = mobs_sys.bestiary()[i].scanned;
    }

    for (const auto& probe : probes) {
      (void)mobs_sys.scanMobWithOpticalDevice(
          probe.eye, probe.dir, probe.range_m, bvh);
    }

    const auto& entries = mobs_sys.bestiary();
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (!entries[i].scanned || known_before[i]) {
        continue;
      }
      step16_codex_toast = std::string("CODEX UNLOCKED: ") + entries[i].name + " | " +
                           entries[i].weakpoint_hint;
      step16_codex_toast_s = 5.0;
      hud_state.pushKillFeed("[BESTIARY] " + step16_codex_toast);
      playSfxTone("ui_click");
      break;
    }
  }

  /** Step 16: spawns one of the 7 mob kinds 16 m ahead, outside the Safe Zone. */
  std::string spawnNextMobAhead() {
    static const shooter::gameplay::MobKind kCycle[7] = {
        shooter::gameplay::MobKind::Phantom,
        shooter::gameplay::MobKind::Kinetic,
        shooter::gameplay::MobKind::PsyWeaver,
        shooter::gameplay::MobKind::VoltPack,
        shooter::gameplay::MobKind::AcidHusk,
        shooter::gameplay::MobKind::AegisBreacher,
        shooter::gameplay::MobKind::GravBehemoth,
    };
    const shooter::gameplay::MobKind kind =
        kCycle[static_cast<std::size_t>(web_mob_cycle_idx % 7)];
    web_mob_cycle_idx = (web_mob_cycle_idx + 1) % 7;

    const shooter::Vec3 pos = currentLocalPlayerPos();
    const shooter::Vec3 look = shooter::lookDirection(static_cast<double>(yaw_rad), 0.0);
    const shooter::Vec3 flat =
        shooter::normalized(shooter::Vec3{look.x, 0.0, look.z}, {0.0, 0.0, -1.0});
    // 16 m ahead, and pushed out of the 10.5 m Safe Zone guard if it still reaches.
    shooter::Vec3 spawn_pos = pos + flat * 16.0;
    const shooter::Vec3 from_guard = spawn_pos - player_spawn_pos;
    const double guard_dist = shooter::length(shooter::Vec3{from_guard.x, 0.0, from_guard.z});
    if (guard_dist < 13.0 && guard_dist > 1e-3) {
      const double scale = 13.0 / guard_dist;
      spawn_pos = shooter::Vec3{player_spawn_pos.x + from_guard.x * scale,
                                spawn_pos.y,
                                player_spawn_pos.z + from_guard.z * scale};
    }
    if (kind == shooter::gameplay::MobKind::VoltPack) {
      mobs_sys.spawnVoltPack(spawn_pos);
    } else {
      (void)mobs_sys.spawnMob(kind, spawn_pos);
    }
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
    const std::string msg = std::string("[MOBS] SPAWNED ") +
                            shooter::gameplay::mobKindName(kind) + " - " +
                            shooter::gameplay::mobKindRoleTag(kind);
    hud_state.pushKillFeed(msg);
    pushRaidBanner(msg, 3.5);
    playSfxTone("ui_click");
    return msg;
  }

  /** Step 16: spawns the GRAV-BEHEMOTH apex boss 22 m ahead of the operator. */
  std::string spawnBehemothBossAhead() {
    const shooter::Vec3 pos = currentLocalPlayerPos();
    const shooter::Vec3 look = shooter::lookDirection(static_cast<double>(yaw_rad), 0.0);
    const shooter::Vec3 flat =
        shooter::normalized(shooter::Vec3{look.x, 0.0, look.z}, {0.0, 0.0, -1.0});
    (void)mobs_sys.spawnMob(shooter::gameplay::MobKind::GravBehemoth,
                            pos + flat * 22.0);
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
    hud_state.pushKillFeed("[MOBS] GRAV-BEHEMOTH DEPLOYED - 3 PHASES, JUMP SHOCKWAVES");
    pushRaidBanner("[MOBS] GRAV-BEHEMOTH APEX THREAT", 5.5);
    addReplayMarker("boss", "GRAV-BEHEMOTH DEPLOYED", 3);
    playRadioClick(false);
    playRadioClick(true);
    return std::string("GRAV-BEHEMOTH");
  }

  /** Step 16: opens the modal directly on the 8th BESTIARY codex tab. */
  void openBestiaryTab() {
    setInventoryOpen(true);
    hud_state.inventory_tab = 7;
    refreshStep16BestiaryRows();
    hud_state.pushKillFeed("[BESTIARY] MOB CODEX & TROPHY VAULT");
  }

  /** Step 16: pushes all 7 mob codex rows + trophy stock into the HUD state. */
  void refreshStep16BestiaryRows() {
    hud_state.bestiary_rows.clear();
    const auto& entries = mobs_sys.bestiary();
    const auto& trophies = mobs_sys.trophies();
    for (std::size_t i = 0; i < entries.size(); ++i) {
      const auto& e = entries[i];
      hud_state.bestiary_rows.push_back(shooter::render::HudBestiaryRow{
          e.name.empty() ? std::string(shooter::gameplay::mobKindName(e.kind)) : e.name,
          e.ability_summary,
          e.weakpoint_hint,
          e.counterplay_hint,
          e.trophy_name,
          e.trophy_credits,
          e.kills,
          trophies[i],
          e.discovered,
          e.scanned});
    }
    hud_state.alive_mob_count = mobs_sys.aliveMobCount();
    hud_state.active_lair_count = mobs_sys.activeLairCount();
    hud_state.total_mob_trophies = mobs_sys.totalTrophyCount();
    hud_state.psy_blocker_s = mobs_sys.psyBlockerRemainingSec();
    hud_state.anti_shock_s = mobs_sys.antiShockRemainingSec();
  }

  /** Step 16: sells the whole trophy bag for credits and reports the payout. */
  void sellAllMobTrophies() {
    const std::uint32_t before = wallet_credits;
    std::uint32_t wallet = wallet_credits;
    const std::uint32_t earned = mobs_sys.sellAllTrophies(wallet);
    wallet_credits = wallet;
    saveWalletPersistence();
    refreshStep16BestiaryRows();
    if (earned == 0u) {
      hud_state.pushKillFeed("[BESTIARY] NO TROPHIES TO SELL");
      playSfxTone("ui_click");
      return;
    }
    char buf[128];
    std::snprintf(buf,
                  sizeof(buf),
                  "[BESTIARY] SOLD ALL TROPHIES +%u CR (WALLET %u)",
                  static_cast<unsigned>(earned),
                  static_cast<unsigned>(wallet_credits));
    hud_state.pushKillFeed(buf);
    pushRaidBanner(buf, 4.0);
    if (wallet_credits > before) {
      awardFighterXp(std::max<std::uint32_t>(20u, earned / 8u), "TROPHY SALE");
    }
    playSfxTone("kill");
  }

  /**
   * Step 16: advances mob AI/abilities, applies inbound damage (honoring God Mode,
   * the Safe Zone and spawn grace), feeds the Grav-Behemoth gravity pull, the
   * AegisBreacher strobe, the seismic shockwave rings, and syncs the 3D rigs.
   */
  void stepStep16Mobs(const shooter::Vec3& player_pos, bool ws_live, double dt_s) {
    if (step16_strobe_alpha > 0.0) {
      step16_strobe_alpha = std::max(0.0, step16_strobe_alpha - dt_s * 2.4);
    }
    if (step16_codex_toast_s > 0.0) {
      step16_codex_toast_s = std::max(0.0, step16_codex_toast_s - dt_s);
    }
    if (step16_pull_timer_s > 0.0) {
      step16_pull_timer_s = std::max(0.0, step16_pull_timer_s - dt_s);
    }
    if (is_dungeon_map) {
      return;
    }

    const shooter::CharacterProxyState local_ch = currentCharacterCopy();
    const shooter::Vec3 look_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    const bool in_safe = director.isInsideAnySafeZone(player_pos);
    const bool gas_mask_active = (gas_mask.equipped && gas_mask.filter_ratio > 0.02);
    const bool grace = respawn.isInSpawnGrace(local_player_id);

    const shooter::gameplay::MobSystemTickOutput out = mobs_sys.step(
        dt_s,
        player_pos,
        look_dir,
        local_ch.alive,
        in_safe,
        flashlight_on,
        gas_mask_active,
        std::clamp(pe_scene.wetness_system.wetness(), 0.0, 1.0),
        bvh,
        ws_live ? nullptr : &server,
        local_player_id);

    for (const auto& msg : out.log_messages) {
      hud_state.pushKillFeed(msg);
    }

    // Inbound mob ability damage (bullet, acid, chain lightning, psy-lock).
    if (out.player_damage > 0.0 && local_ch.alive && !dev_state.god_mode &&
        !in_safe && !grace) {
      const float dmg = static_cast<float>(out.player_damage);
      if (ws_live) {
        ws_hazard_health_debt = std::min(199.0f, ws_hazard_health_debt + dmg);
        ws_consumable_state.health = std::max(0.1f, ws_consumable_state.health - dmg);
        if (ws_consumable_state.health <= 0.15f) {
          ws_consumable_state.alive = false;
        }
      } else if (auto* slot = findLocalServerSlotMut()) {
        slot->character.health = std::max(0.0f, slot->character.health - dmg);
        if (slot->character.health <= 0.0f) {
          slot->character.alive = false;
        }
      }
      // Point the damage arc at the nearest hostile mob instead of a fixed heading.
      double rel_angle = 0.0;
      double nearest_sq = std::numeric_limits<double>::infinity();
      for (const auto& mob : mobs_sys.mobs()) {
        if (!mob.alive) {
          continue;
        }
        const shooter::Vec3 to_mob = mob.position - player_pos;
        const double d_sq = shooter::lengthSq(to_mob);
        if (d_sq >= nearest_sq) {
          continue;
        }
        nearest_sq = d_sq;
        const shooter::Vec3 fwd_axis =
            shooter::normalized(shooter::Vec3{look_dir.x, 0.0, look_dir.z},
                                {0.0, 0.0, -1.0});
        const shooter::Vec3 right_axis{std::cos(static_cast<double>(yaw_rad)),
                                       0.0,
                                       -std::sin(static_cast<double>(yaw_rad))};
        rel_angle = std::atan2(shooter::dot(to_mob, right_axis),
                               shooter::dot(to_mob, fwd_axis));
      }
      hud_state.addDamageDirection(
          rel_angle, std::clamp(out.player_damage / 30.0, 0.35, 1.0));
      if (out.player_damage > 0.5) {
        playSfxTone("hit_body");
      }
    }

    // Grav-Behemoth Phase-II telekinetic pull: the operator is dragged toward the
    // boss, integrated into an explicit pull velocity that decays once released.
    if (!ws_live && !dev_state.god_mode && !in_safe &&
        local_ch.alive && shooter::lengthSq(out.gravity_pull_accel) > 1e-6) {
      const double pull_dt = std::min(dt_s, shooter::kFixedDt);
      step16_pull_vel += out.gravity_pull_accel * pull_dt;
      step16_pull_timer_s = 0.25;
    } else if (step16_pull_timer_s > 0.0) {
      step16_pull_vel = step16_pull_vel * std::max(0.0, 1.0 - dt_s * 6.0);
    } else {
      step16_pull_vel = shooter::Vec3{};
    }
    {
      const double pull_speed = shooter::length(
          shooter::Vec3{step16_pull_vel.x, 0.0, step16_pull_vel.z});
      if (pull_speed > 9.5) {
        const double k = 9.5 / pull_speed;
        step16_pull_vel.x *= k;
        step16_pull_vel.z *= k;
      }
      if (pull_speed > 0.05 && !ws_live) {
        if (auto* slot = findLocalServerSlotMut()) {
          const shooter::Vec3 dragged = slot->character.position +
                                        step16_pull_vel * std::min(dt_s, shooter::kFixedDt);
          // Never let the pull drag the operator through static world geometry.
          shooter::RayQuery q{};
          q.origin = shooter::Vec3{slot->character.position.x,
                                   slot->character.position.y + 0.90,
                                   slot->character.position.z};
          const shooter::Vec3 delta{dragged.x - slot->character.position.x,
                                    0.0,
                                    dragged.z - slot->character.position.z};
          const double drag_len = shooter::length(delta);
          bool blocked = false;
          if (drag_len > 1e-4) {
            q.dir = delta * (1.0 / drag_len);
            q.t_min = 0.02;
            q.t_max = drag_len + 0.30;
            q.layer_mask = shooter::CollisionLayer::kWorldStatic;
            blocked = bvh.raycast(q).hit;
          }
          if (!blocked) {
            // The authoritative slot is the single source of truth: the next
            // snapshot carries the drag into the predicted client camera.
            slot->character.position.x = dragged.x;
            slot->character.position.z = dragged.z;
            slot->character.grounded = true;
          } else {
            step16_pull_vel = shooter::Vec3{};
          }
        }
      }
    }

    // AegisBreacher point-blank strobe blind.
    if (out.strobe_flash_alpha > 0.02) {
      step16_strobe_alpha = std::max(step16_strobe_alpha,
                                     std::clamp(out.strobe_flash_alpha, 0.0, 1.0));
      if (step16_strobe_alpha > 0.92) {
        playSfxTone("thunder_boom");
      }
    }

    // Seismic shockwave rings are pure 3D VFX (jump to clear them).
    for (const auto& wave_pos : out.shockwave_spawn_points) {
      pe_scene.mob_renderer.spawnShockwaveRing(wave_pos, 15.0, 0xf2a44cu, 1.15);
      playClipAt("sfx_barrel_boom", wave_pos, 0.55);
    }
    for (const auto& spore_pos : out.spore_explosion_points) {
      pe_scene.vfx.spawnExplosion(spore_pos, 3.1);
      playClipAt("sfx_barrel_boom", spore_pos, 0.45);
    }

    // Optical codex scanning through Binoculars / FPV drone / Optiwand.
    scanMobsWithOpticalDevices();

    // 3D rig / lair / projectile / beam synchronization.
    pe_scene.syncMobsAndLairs(
        mobs_sys, hud_state.thermal_active, sim_time_s, dt_s);

    // Phase 2: Render Union Mech sentinel, hovering FPV fiber drone & Expedition hero staging
    // on non-dungeon maps (dungeon floors drive HeroEntity3DRenderer directly from active waves).
    if (!is_dungeon_map && pe_scene.hero_renderer.loadedHeroGlbCount() > 0u) {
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
      // Baunatal Safe-Zone gate Union Mech sentinel & hovering scout FPV fiber drone.
      add_hero(9001u, shooter::render::HeroEntityKind::UnionMech,
               {player_spawn_pos.x + 5.4, player_spawn_pos.y, player_spawn_pos.z - 9.2},
               -0.45, 1.0, 0.12, 1u);
      add_hero(9002u, shooter::render::HeroEntityKind::FpvFiberDrone,
               {player_spawn_pos.x + 2.6 + std::cos(sim_time_s * 0.9) * 1.2,
                player_spawn_pos.y + 2.45,
                player_spawn_pos.z - 6.6 + std::sin(sim_time_s * 0.9) * 0.9},
               sim_time_s * 0.7, 1.25, 0.0, 1u);
      // Expedition zone bosses, Cryo elites & corrupted industrial bot in outer sectors.
      add_hero(9003u, shooter::render::HeroEntityKind::CorruptedFactoryBot,
               {player_spawn_pos.x - 14.0, player_spawn_pos.y, player_spawn_pos.z - 22.0},
               0.42, 1.0, 0.25, 1u);
      add_hero(9004u, shooter::render::HeroEntityKind::SlagGolem,
               {player_spawn_pos.x + 18.0, player_spawn_pos.y, player_spawn_pos.z - 34.0},
               -0.35, 1.0, 0.30, 1u);
      add_hero(9005u, shooter::render::HeroEntityKind::PolarBear,
               {player_spawn_pos.x - 24.0, player_spawn_pos.y, player_spawn_pos.z - 28.0},
               0.85, 1.0, 0.10, 1u);
      add_hero(9006u, shooter::render::HeroEntityKind::Yeti,
               {player_spawn_pos.x - 29.0, player_spawn_pos.y, player_spawn_pos.z - 34.0},
               0.50, 1.0, 0.20, 1u);
      add_hero(9007u, shooter::render::HeroEntityKind::RiftLeviathan,
               {player_spawn_pos.x + 2.0, player_spawn_pos.y, player_spawn_pos.z - 52.0},
               0.0, 1.0, 0.35 + 0.25 * std::sin(sim_time_s * 1.2), 2u);
      pe_scene.syncHeroEntities(hero_preview, hud_state.thermal_active, sim_time_s, dt_s);
    }
    if (!is_dungeon_map) {
      pe_scene.syncExpeditionStagingProps(player_spawn_pos);
    }

    // Live Step-16 HUD telemetry.
    hud_state.psy_lock_progress = std::clamp(out.psy_lock_progress, 0.0, 1.0);
    hud_state.psy_disorient_alpha = std::clamp(out.psy_disorient_alpha, 0.0, 1.0);
    hud_state.emp_disrupt_alpha = std::clamp(out.emp_disrupt_alpha, 0.0, 1.0);
    hud_state.acid_pool_intensity = std::clamp(out.acid_pool_intensity, 0.0, 1.0);
    hud_state.mob_boss_active = out.boss_active;
    hud_state.mob_boss_name = out.boss_name.empty()
                                  ? std::string("GRAV-BEHEMOTH")
                                  : out.boss_name;
    hud_state.mob_boss_hp_ratio = std::clamp(out.boss_hp_ratio, 0.0f, 1.0f);
    hud_state.mob_boss_phase = static_cast<std::uint8_t>(
        std::clamp<int>(static_cast<int>(out.boss_phase), 1, 3));
    hud_state.mob_warning_banner = out.active_warning_banner;
    if (hud_state.mob_warning_banner.empty()) {
      // Fallback telegraphs: only used when the mob system has no banner queued,
      // so the four actionable warnings always reach the player.
      bool debris_charging = false;
      for (const auto& debris : mobs_sys.kineticDebris()) {
        if (debris.active && !debris.launched && debris.charge_progress > 0.15) {
          debris_charging = true;
          break;
        }
      }
      if (hud_state.psy_lock_progress > 0.02) {
        hud_state.mob_warning_banner = "[! PSY-LOCK ! BREAK LOS]";
      } else if (!out.shockwave_spawn_points.empty()) {
        hud_state.mob_warning_banner = "[! SEISMIC WAVE ! JUMP (SPACE)]";
      } else if (debris_charging) {
        hud_state.mob_warning_banner = "[! KINETIC DEBRIS ! SHOOT OR DUCK]";
      } else if (hud_state.acid_pool_intensity > 0.02) {
        hud_state.mob_warning_banner = "[! ACID POOL ! USE GAS MASK (F7)]";
      }
    }
    hud_state.alive_mob_count = mobs_sys.aliveMobCount();
    hud_state.active_lair_count = mobs_sys.activeLairCount();
    hud_state.total_mob_trophies = mobs_sys.totalTrophyCount();
    hud_state.psy_blocker_s = mobs_sys.psyBlockerRemainingSec();
    hud_state.anti_shock_s = mobs_sys.antiShockRemainingSec();
  }

  /** Advances Step-14 cover probing, context auto-peek, bore clearance & blind-fire. */
  void stepStep14Cover(double dt_s, bool ws_live) {
    (void)ws_live;
    shooter::CharacterProxyState ch = currentCharacterCopy();
    const shooter::weapons::WeaponState ws = activeLocalWeaponState();
    const double stance_eye_h =
        (ch.stance == shooter::Stance::Crouching)
            ? 1.15
            : ((ch.stance == shooter::Stance::Prone) ? 0.45 : 1.62);
    const shooter::Vec3 base_eye_pos{
        ch.position.x, ch.position.y + stance_eye_h, ch.position.z};
    const shooter::Vec3 aim_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    const bool ads_held = action_map.isDown("ads");
    const bool lmb_down = action_map.isDown("fire");
    const bool blind_fire_held =
        alt_key_down && lmb_down && cover_ctrl.state().in_cover;
    cover_ctrl.step(dt_s,
                    ch,
                    base_eye_pos,
                    aim_dir,
                    ws.weapon_id,
                    ads_held,
                    blind_fire_held,
                    bvh);
    if (cover_ctrl.state().blind_fire_active) {
      alt_blind_fire_used = true;
    }
    cover_ctrl.syncWindowGlassState(director);
  }

  /** Toggles the Step-15 Squad Lobby & Live Scoreboard overlay (`Quote` or DOM pill). */
  void toggleLobbyScoreboard() {
    online_ux.toggleOverlay();
    const bool open = online_ux.lobby().overlay_open;
    hud_state.pushKillFeed(open ? "[LOBBY] SQUAD LOBBY & SCOREBOARD OPEN"
                                : "[LOBBY] SCOREBOARD CLOSED");
    if (open) {
      rmb_down = false;
      action_map.clearHeldState();
      if (fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
    }
    playSfxTone("ui_click");
  }

  /** Selects the live online match mode (`0..4`) in the Squad Lobby. */
  void selectLobbyMode(int mode_index) {
    const int clamped = std::clamp(mode_index, 0, 4);
    const auto mode = static_cast<shooter::gameplay::OnlineMatchMode>(clamped);
    const std::string label = online_ux.selectMatchMode(mode);
    hud_state.pushKillFeed("[LOBBY] MODE: " + label);
    if (mode == shooter::gameplay::OnlineMatchMode::LairPurge) {
      startLairPurge();
    }
    playSfxTone("ui_click");
  }

  /**
   * Step 16 Lair Purge: re-seeds the arena with the Lair-Purge lair chain and drops
   * the GRAV-BEHEMOTH apex boss outside the Safe Zone so the 5th lobby mode is live.
   */
  void startLairPurge() {
    mobs_sys.clear();
    mobs_sys.setSafeZoneGuard(player_spawn_pos, 10.5);
    // `initForArena(..., true)` seeds the 3-nest chain plus the GRAV-BEHEMOTH boss
    // 27 m behind the spawn, so the purge starts with the apex threat already live.
    mobs_sys.initForArena(player_spawn_pos, arena_floor_ys, true);
    pe_scene.syncMobsAndLairs(mobs_sys, hud_state.thermal_active, sim_time_s);
    hud_state.pushKillFeed("[LAIR PURGE] DESTROY ALL LAIRS - GRAV-BEHEMOTH DEPLOYED");
    pushRaidBanner("[LAIR PURGE] GRAV-BEHEMOTH APEX THREAT INBOUND", 6.5);
    addReplayMarker("lair_purge", "LAIR PURGE STARTED", 3);
    playRadioClick(false);
    playRadioClick(true);
    ensureExtendedCombatAudio();
  }

  /** Emits a 3D tactical radio ping (`0..4`) at the local operator aim point. */
  void sendTacticalRadioPing(int kind_index) {
    const int clamped = std::clamp(kind_index, 0, 4);
    const auto kind = static_cast<shooter::gameplay::TacticalRadioPingKind>(clamped);
    const shooter::Vec3 pos = localAimPoint();
    const auto ping = online_ux.addRadioPing(
        kind, local_player_id, player_callsign, pos);
    hud_state.pushKillFeed(std::string("[RADIO] ") +
                           shooter::gameplay::tacticalRadioPingLabel(ping.kind) +
                           " PING SENT");
    ensureExtendedCombatAudio();
    playRadioClick(false);
    playRadioClick(true);
    playSfxTone("ui_click");
  }

  /** `U`: toggles Optiwand / snake-cam peeking under doors or around cover. */
  void toggleOptiwandMode() {
    const shooter::Vec3 pos = currentLocalPlayerPos();
    const shooter::Vec3 eye{pos.x, pos.y + 1.62, pos.z};
    std::string log_msg;
    const bool ok = vertical_ctrl.toggleOptiwand(
        pos,
        eye,
        static_cast<double>(yaw_rad),
        cover_ctrl.state(),
        &interactive_world,
        bvh,
        &log_msg);
    if (!log_msg.empty()) {
      hud_state.pushKillFeed(std::string("[OPTIWAND] ") + log_msg);
    }
    if (ok) {
      playSfxTone("ui_click");
    } else {
      hud_state.pushKillFeed("[OPTIWAND] MOVE NEAR A CLOSED DOOR OR COVER CORNER");
    }
  }

  /** `Shift + E`: boots the nearest closed door off its hinges and staggers hostiles. */
  void executeDoorKickBreach() {
    const shooter::Vec3 pos = currentLocalPlayerPos();
    const auto outcome = vertical_ctrl.executeDoorBreach(
        pos,
        static_cast<double>(yaw_rad),
        interactive_world,
        isWsLive() ? nullptr : &server,
        local_player_id);
    if (!outcome.breached) {
      hud_state.pushKillFeed("[BREACH] " + outcome.log_message);
      return;
    }
    for (const shooter::EntityId id : outcome.staggered_entities) {
      squad_ai2.staggerEntity(id, 2.6);
    }
    squad_ai2.pushStimulus(shooter::ai::AiSensoryStimulusKind::DoorBreach,
                           outcome.door_pos, 24.0);
    online_ux.addRadioPing(shooter::gameplay::TacticalRadioPingKind::Breach,
                           local_player_id, player_callsign, outcome.door_pos);
    hud_state.pushKillFeed("[BREACH] " + outcome.log_message);
    pushRaidBanner("[BREACH] DOOR KICKED - FLASH AND CLEAR", 4.0);
    addReplayMarker("breach", "DOOR KICKED", 2);
    playSfxTone("barrel_boom");
  }

  /** `E`: attaches to or dismounts from a nearby ladder or zipline. */
  bool tryVerticalTraversalInteract(const shooter::Vec3& player_pos) {
    const shooter::weapons::WeaponState ws = activeLocalWeaponState();
    std::string log_msg;
    if (!vertical_ctrl.tryAttachOrDismount(player_pos, ws.weapon_id, &log_msg)) {
      return false;
    }
    if (!log_msg.empty()) {
      hud_state.pushKillFeed("[TRAVERSAL] " + log_msg);
    }
    playSfxTone("ui_click");
    return true;
  }

  /** Advances Step-15 Optics 2.0, verticality, Optiwand, Squad AI 2.0 & Online Raid UX. */
  void stepStep15Systems(const shooter::Vec3& player_pos,
                         bool ws_live,
                         double dt_s = shooter::kFixedDt) {
    const shooter::weapons::WeaponState ws = activeLocalWeaponState();
    const shooter::weapons::WeaponSpec& raw_spec = weaponSpecForId(ws.weapon_id);
    const bool ads_held = action_map.isDown("ads");
    const double ads_alpha = std::clamp(ws.ads_alpha, 0.0, 1.0);
    const bool magnified = has_scope_4x &&
                           (ws.weapon_id == 1u || ws.weapon_id == 3u ||
                            ws.weapon_id == 4u || primary_weapon_id == 4u);
    optics_ctrl.step(dt_s,
                     raw_spec,
                     ammo_type,
                     hud_state.zeroing_m,
                     magnified,
                     ads_held);

    const shooter::CharacterProxyState local_ch = currentCharacterCopy();
    const double move_fwd = action_map.axis("move_forward");
    const bool jump_pressed = action_map.wasPressed("jump");
    const double stance_eye_h =
        (local_ch.stance == shooter::Stance::Crouching)
            ? 1.15
            : ((local_ch.stance == shooter::Stance::Prone) ? 0.45 : 1.62);
    const shooter::Vec3 player_eye{player_pos.x, player_pos.y + stance_eye_h, player_pos.z};
    vertical_ctrl.step(dt_s,
                       player_pos,
                       static_cast<double>(yaw_rad),
                       static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad,
                       move_fwd,
                       jump_pressed,
                       ws.weapon_id,
                       cover_ctrl.state(),
                       bvh,
                       &interactive_world,
                       ws_live ? nullptr : &server,
                       &security_events,
                       &gadgets,
                       local_player_id);

    // Override local position/velocity while climbing a ladder or riding a zipline.
    if (vertical_ctrl.state().mode != shooter::gameplay::VerticalMoveMode::None) {
      const shooter::Vec3 ov_pos = vertical_ctrl.state().override_position;
      const shooter::Vec3 ov_vel = vertical_ctrl.state().override_velocity;
      if (!ws_live) {
        if (auto* slot = findLocalServerSlotMut()) {
          slot->character.position = ov_pos;
          slot->character.velocity = ov_vel;
          slot->character.grounded = true;
        }
      }
      applyLocalPredictedPosition(ov_pos);
    }

    // Build combatant list for Squad AI 2.0.
    std::vector<shooter::CharacterProxyState> combatants;
    if (ws_live && ws_client) {
      combatants.push_back(local_ch);
      for (const auto& re : ws_client->predicted().remoteEntities()) {
        if (!re.alive) {
          continue;
        }
        shooter::CharacterProxyState cs{};
        cs.entity_id = re.entity_id;
        cs.position = re.position;
        cs.yaw_rad = re.yaw_rad;
        cs.pitch_rad = re.pitch_rad;
        cs.health = re.health;
        cs.armor = re.armor;
        cs.alive = re.alive;
        cs.team_id = re.team_id;
        combatants.push_back(cs);
      }
    } else {
      for (const auto& slot : server.players()) {
        combatants.push_back(slot.character);
      }
    }

    const shooter::Vec3 look_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad),
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
    const bool dark_env =
        std::clamp(day_night.darkness() +
                       interactive_world.floorPowerDarknessBonus(player_pos),
                   0.0,
                   1.0) > 0.52;
    const bool in_safe = director.isInsideAnySafeZone(player_pos);
    squad_ai2.step(dt_s,
                   player_pos,
                   look_dir,
                   local_ch.alive,
                   cover_ctrl.state().in_cover,
                   in_safe,
                   flashlight_on,
                   laser_enabled,
                   dark_env,
                   combatants,
                   bvh,
                   local_player_id);

    // Evaluate 3D sniper scope glints from scoping hostile bots.
    active_glints.clear();
    if (!ws_live) {
      for (const auto& dir : squad_ai2.directives()) {
        if (!dir.scoping_glint) {
          continue;
        }
        const auto* slot = server.findPlayer(dir.entity_id);
        if (slot == nullptr || !slot->character.alive) {
          continue;
        }
        shooter::gameplay::ScopeGlintSource glint{};
        glint.owner_id = dir.entity_id;
        glint.eye_pos = slot->character.position + shooter::Vec3{0.0, 1.55, 0.0};
        glint.aim_dir = shooter::normalized(dir.look_target - glint.eye_pos, look_dir);
        glint.magnification = 4.0;
        glint.hostile = true;
        active_glints.push_back(glint);
      }
    }
    optics_ctrl.updateScopeGlints(active_glints, player_eye, bvh, 0.92);

    // Replicate local tactical flags into the authoritative world.
    {
      std::uint16_t flags = shooter::net::TacticalNetFlag::kNone;
      if (ads_alpha > 0.30) {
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
      if (optics_ctrl.state().canted_alpha > 0.50) {
        flags |= shooter::net::TacticalNetFlag::kCantedSight;
      }
      if (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder) {
        flags |= shooter::net::TacticalNetFlag::kOnLadder;
      }
      if (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::RidingZipline) {
        flags |= shooter::net::TacticalNetFlag::kOnZipline;
      }
      if (optics_ctrl.shouldShowScopeOverlay(ads_alpha, magnified)) {
        flags |= shooter::net::TacticalNetFlag::kScopingGlint;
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
      const std::int8_t lean_q = static_cast<std::int8_t>(std::clamp(
          static_cast<int>(std::lround(tactical_move.state().lean_amount * 100.0)),
          -100,
          100));
      const std::uint8_t peek_y_q = static_cast<std::uint8_t>(std::clamp(
          static_cast<int>(std::lround(
              (cover_ctrl.state().peek_eye_offset.y / 0.60) * 255.0)),
          0,
          255));
      server.setPlayerTacticalState(local_player_id, flags, lean_q, peek_y_q);
    }

    // Step 15 3D scene synchronization.
    pe_scene.syncScopeGlints(active_glints, player_eye, sim_time_s);
    pe_scene.syncBotFlashlights(squad_ai2.directives(), combatants);
    pe_scene.syncOptiwandAndRadioPings(vertical_ctrl.state().optiwand.marked_targets,
                                       online_ux.radioPings(),
                                       sim_time_s);

    // Advance Online Raid UX (radio ping lifetimes) and update scoreboard rows.
    online_ux.step(dt_s);
    {
      shooter::gameplay::ScoreboardRow local_row{};
      local_row.entity_id = local_player_id;
      local_row.callsign = player_callsign;
      local_row.team_id = 0;
      local_row.role_tag = "LEADER";
      local_row.kills = local_kills;
      local_row.deaths = local_deaths;
      local_row.headshots = local_headshots;
      local_row.assists = 0u;
      local_row.ping_ms = ws_live ? static_cast<int>(std::lround(ws_client->measuredRttMs()))
                                  : static_cast<int>(emulated_rtt_ms);
      local_row.alive = local_ch.alive;
      local_row.is_local = true;
      online_ux.upsertScoreboardRow(local_row);

      const auto& ally = squad_contracts.squadmate();
      if (ally.active) {
        shooter::gameplay::ScoreboardRow ally_row{};
        ally_row.entity_id = ally.entity_id;
        ally_row.callsign = ally.callsign;
        ally_row.team_id = 0;
        ally_row.role_tag = "ALLY";
        ally_row.kills = 1u;
        ally_row.deaths = 0u;
        ally_row.ping_ms = 12;
        ally_row.alive = ally.alive;
        ally_row.is_local = false;
        online_ux.upsertScoreboardRow(ally_row);
      }

      if (!ws_live) {
        for (const auto& slot : server.players()) {
          if (slot.character.entity_id == local_player_id) {
            continue;
          }
          shooter::gameplay::ScoreboardRow bot_row{};
          bot_row.entity_id = slot.character.entity_id;
          if (slot.is_bot) {
            bot_row.callsign = "BOT-" + std::to_string(slot.character.entity_id % 100u);
            bot_row.team_id = 1;
            bot_row.role_tag = "HOSTILE";
            bot_row.kills = 0u;
            bot_row.deaths = slot.character.alive ? 0u : 1u;
            bot_row.headshots = 0u;
            bot_row.assists = 0u;
            bot_row.ping_ms = 0;
            bot_row.alive = slot.character.alive;
            bot_row.is_local = false;
            online_ux.upsertScoreboardRow(bot_row);
          }
        }
      }
      online_ux.sortScoreboard();
    }
  }

  /** Pushes the live hideout / craft / market rows into the 7-tab modal grid. */
  void refreshStep13UiLists() {
    const shooter::gameplay::FighterProfile& prof = hideout_econ.profile();
    hud_state.fighter_level = prof.level;
    hud_state.fighter_xp_ratio = prof.levelProgressRatio();
    hud_state.clan_tag = prof.clan_tag;
    hud_state.scrap_parts = prof.scrap_parts;
    hud_state.electronics_parts = prof.electronics_parts;
    hud_state.lod_loaded_chunks = lod_loaded_chunks;
    hud_state.lod_visible_chunks = lod_visible_chunks;

    hud_state.hideout_offers.clear();
    for (const auto& mod : hideout_econ.modules()) {
      if (hud_state.hideout_offers.size() >= 20u) {
        break;
      }
      char cost[64];
      if (mod.level >= mod.max_level) {
        std::snprintf(cost, sizeof(cost), "MAX LEVEL");
      } else {
        std::snprintf(cost, sizeof(cost), "UPGRADE %u CR",
                      static_cast<unsigned>(mod.next_credits_cost));
      }
      hud_state.hideout_offers.push_back(shooter::render::HudTraderOffer{
          (static_cast<std::uint32_t>(mod.kind) << 8) |
              static_cast<std::uint32_t>(mod.level),
          mod.name,
          hideoutModuleIconKey(mod.kind),
          mod.next_credits_cost,
          std::string(cost) + " | " + mod.bonus_summary});
    }

    hud_state.craft_market_offers.clear();
    for (const auto& recipe : hideout_econ.recipes()) {
      if (hud_state.craft_market_offers.size() >= 10u) {
        break;
      }
      char desc[96];
      std::snprintf(desc,
                    sizeof(desc),
                    "%u SCRAP + %u ELEC | WB LV%u | x%u",
                    static_cast<unsigned>(recipe.scrap_cost),
                    static_cast<unsigned>(recipe.electronics_cost),
                    static_cast<unsigned>(recipe.min_workbench_level),
                    static_cast<unsigned>(recipe.output_qty));
      hud_state.craft_market_offers.push_back(shooter::render::HudTraderOffer{
          recipe.recipe_id, recipe.label, recipe.icon_key, recipe.credits_fee, desc});
    }
    for (const auto& listing : hideout_econ.market()) {
      if (hud_state.craft_market_offers.size() >= 20u) {
        break;
      }
      char desc[96];
      std::snprintf(desc,
                    sizeof(desc),
                    "%s | STOCK %u | %.2fx",
                    listing.seller_clan.c_str(),
                    static_cast<unsigned>(listing.stock),
                    listing.demand_index);
      hud_state.craft_market_offers.push_back(shooter::render::HudTraderOffer{
          100u + listing.listing_id,
          listing.item_name,
          listing.icon_key,
          listing.current_price,
          desc});
    }
  }

  /** Mirrors the Step-13 pill states inside the collapsible web menu. */
  void syncStep13Buttons() {
    if (auto btn = fs::dom::getElementById("step13-replay")) {
      btn.toggleClass("active", replay_open);
    }
    if (auto btn = fs::dom::getElementById("step13-drone")) {
      btn.toggleClass("active", gadgets.drone().active);
    }
    if (auto btn = fs::dom::getElementById("step13-thermal")) {
      btn.toggleClass("active", gadgets.binoculars().thermal_active);
    }
    if (auto btn = fs::dom::getElementById("step13-contract")) {
      btn.toggleClass("active",
                      squad_contracts.contract().stage !=
                          shooter::gameplay::RaidContractStage::Inactive);
    }
    if (auto btn = fs::dom::getElementById("step13-killhouse")) {
      btn.toggleClass("active", squad_contracts.killhouse().active);
    }
    if (auto btn = fs::dom::getElementById("step13-commo")) {
      btn.toggleClass("active", commo_rose_open);
    }
  }

  /** `F10`: opens / closes the 3D replay & killcam viewer. */
  void toggleReplayViewer() {
    if (replay_open) {
      replay_open = false;
      replay_playback.unbind();
      replay_playback.snapFreeCamToSubject(4.0, 2.2);
      hud_state.pushKillFeed("[REPLAY] CLOSED - BACK TO THE RAID");
      playSfxTone("ui_click");
      syncStep13Buttons();
      return;
    }
    if (replay_timeline.frameCount() < 2u) {
      hud_state.pushKillFeed("[REPLAY] NO FOOTAGE YET - FIRE A SHOT FIRST");
      return;
    }
    replay_open = true;
    replay_playback.bind(&replay_timeline);
    replay_playback.startKillcamTail(8.0, 0.5);
    replay_playback.snapFreeCamToSubject(5.0, 2.6);
    hud_state.pushKillFeed("[REPLAY] 3D KILLCAM - SPACE PLAY | [ ] SCRUB | V CAM | B SPEED");
    playSfxTone("ui_click");
    syncStep13Buttons();
  }

  /** `Digit0`: launches or recalls the FPV recon drone. */
  void toggleDrone() {
    const shooter::Vec3 pos = currentLocalPlayerPos();
    const bool launched = gadgets.toggleDrone(pos, static_cast<double>(yaw_rad));
    if (launched) {
      hud_state.pushKillFeed("[DRONE] FPV RECON AIRBORNE - WASD / SPACE / CTRL TO FLY");
      playRadioClick(false);
    } else if (gadgets.drone().active) {
      hud_state.pushKillFeed("[DRONE] STILL AIRBORNE");
    } else {
      hud_state.pushKillFeed("[DRONE] RECALLED - BATTERY RECHARGING");
    }
    // Any recall (manual, battery, or binos taking over) restores eye optics.
    if (!gadgets.drone().active && pe_scene.camera &&
        std::abs(pe_scene.camera->fov - 75.0) > 1e-4 &&
        !gadgets.binoculars().active) {
      pe_scene.camera->fov = 75.0;
      pe_scene.camera->updateProjectionMatrix();
    }
    playSfxTone("ui_click");
    syncStep13Buttons();
  }

  /** `LMB` while piloting the drone: drops a live 3D squad ping at the crosshair. */
  void placeDroneSquadPing() {
    const auto& drone = gadgets.drone();
    const shooter::Vec3 eye{drone.position.x, drone.position.y, drone.position.z};
    const shooter::Vec3 dir = shooter::lookDirection(drone.yaw_rad, drone.pitch_rad);
    const shooter::gameplay::SquadPing ping = squad.placePingRaycast(
        local_player_id,
        0,
        shooter::gameplay::PingKind::Enemy,
        eye,
        dir,
        bvh,
        180.0);
    const double dist = shooter::distance(eye, ping.position);
    hud_state.pushKillFeed("[DRONE] 3D SQUAD PING MARKED " +
                           std::to_string(static_cast<int>(std::lround(dist))) + "M");
    ensureExtendedCombatAudio();
    playRadioClick(false);
    playRadioClick(true);
  }

  /** `Digit9`: laser rangefinder binoculars (`Shift+Digit9` cycles 2x/4x/8x). */
  void toggleBinoculars(bool cycle_zoom) {
    if (cycle_zoom && gadgets.binoculars().active) {
      gadgets.cycleBinocularsZoom();
      hud_state.pushKillFeed("[BINOS] ZOOM " +
                             std::to_string(static_cast<int>(
                                 std::lround(gadgets.binoculars().zoom_level))) +
                             "x");
      playSfxTone("ui_click");
      return;
    }
    gadgets.toggleBinoculars();
    hud_state.pushKillFeed(gadgets.binoculars().active
                               ? "[BINOS] RANGEFINDER UP - SHIFT+9 ZOOM"
                               : "[BINOS] RANGEFINDER DOWN");
    playSfxTone("ui_click");
    syncStep13Buttons();
  }

  /** `F9`: thermal vision overlay. */
  void toggleThermalVision() {
    gadgets.toggleThermal();
    hud_state.pushKillFeed(gadgets.binoculars().thermal_active
                               ? "[THERMAL] WHITE-HOT VISION ONLINE"
                               : "[THERMAL] VISIBLE LIGHT RESTORED");
    playSfxTone("ui_click");
    syncStep13Buttons();
  }

  /** `Minus`: places a laser tripwire mine ahead of the operator. */
  void placeTripwireMine() {
    std::string log;
    const std::uint32_t mine_id =
        gadgets.placeTripwireMine(currentLocalPlayerPos(),
                                  static_cast<double>(yaw_rad),
                                  bvh,
                                  0,
                                  &log);
    hud_state.pushKillFeed(log.empty()
                               ? ("[TRIPWIRE] MINE #" + std::to_string(mine_id) + " ARMED")
                               : log);
    if (mine_id != 0u) {
      playSfxTone("ui_click");
    }
  }

  /** `Equal`: plants a remote C4 charge, or detonates every armed charge. */
  void plantOrDetonateC4() {
    if (gadgets.hasArmedC4()) {
      const shooter::gameplay::GadgetTickOutput out = gadgets.detonateArmedC4(
          bvh, &interactive_world, &security_events, isWsLive() ? nullptr : &server);
      for (const auto& det : out.detonations) {
        pe_scene.vfx.spawnExplosion(det.position, det.radius_m);
        addReplayMarker("c4", det.summary.empty() ? std::string("[C4] BLAST") : det.summary, 3);
        // Step 16: C4 / tripwire blasts also shred mobs and mob lairs.
        applyMobExplosionAt(det.position, det.radius_m, det.is_c4 ? 165.0 : 115.0);
        // Step 18: the same blast pulverises any wildlife in the radius.
        applyWildlifeExplosionAt(det.position, det.radius_m, det.is_c4 ? 165.0 : 115.0);
      }
      for (const auto& msg : out.log_messages) {
        hud_state.pushKillFeed(msg);
      }
      if (!out.detonations.empty()) {
        playSfxTone("barrel_boom");
        pushRaidBanner("[C4] STRUCTURE BREACHED - DOORS + TURRETS DOWN", 4.0);
      }
      syncStep13Buttons();
      return;
    }
    std::string log;
    const std::uint32_t charge_id = gadgets.plantC4Charge(
        localEyePos(),
        shooter::lookDirection(static_cast<double>(yaw_rad),
                               static_cast<double>(pitch_rad) +
                                   zeroing_pitch_offset_rad),
        bvh,
        &interactive_world,
        0,
        &log);
    hud_state.pushKillFeed(log.empty()
                               ? ("[C4] CHARGE #" + std::to_string(charge_id) + " PLANTED")
                               : log);
    if (charge_id != 0u) {
      playSfxTone("ui_click");
    }
    syncStep13Buttons();
  }

  /** `F11`: start the 3-stage Raid Contract (keycard -> terminal -> rooftop). */
  void startRaidContract() {
    const std::string msg = squad_contracts.startRaidContract();
    hud_state.pushKillFeed(msg);
    pushRaidBanner(msg, 6.0);
    addReplayMarker("contract", "CONTRACT STARTED", 2);
    playRadioClick(false);
    playRadioClick(true);
    syncStep13Buttons();
  }

  /** `Shift+F11`: start the Killhouse time trial in front of the operator. */
  void startKillhouseTrial() {
    const std::string msg =
        squad_contracts.startKillhouseTrial(currentLocalPlayerPos(),
                                            static_cast<double>(yaw_rad));
    killhouse_recorded = false;
    killhouse_was_active = true;
    hud_state.pushKillFeed(msg);
    pushRaidBanner("[KILLHOUSE] 4 HOSTILE / 2 NO-SHOOT - CLEAR IT FAST", 6.0);
    addReplayMarker("killhouse", "KILLHOUSE TRIAL STARTED", 2);
    playSfxTone("ui_click");
    syncStep13Buttons();
  }

  /** `Backslash` / `Slash`: opens or closes the 6-sector Commo-Rose wheel. */
  void toggleCommoRose() {
    commo_rose_open = !commo_rose_open;
    hud_state.pushKillFeed(commo_rose_open
                               ? "[SQUAD] COMMO-ROSE OPEN - 1..6 ORDERS TO ALPHA-2"
                               : "[SQUAD] COMMO-ROSE CLOSED");
    if (commo_rose_open) {
      playRadioClick(false);
    } else {
      playRadioClick(true);
    }
    syncStep13Buttons();
  }

  /** Issues order `index` (0..5) of the Commo-Rose to ALPHA-2 with a radio click. */
  void issueSquadOrder(int index) {
    static const shooter::gameplay::SquadOrderKind kOrders[6] = {
        shooter::gameplay::SquadOrderKind::Follow,
        shooter::gameplay::SquadOrderKind::HoldPosition,
        shooter::gameplay::SquadOrderKind::Assault,
        shooter::gameplay::SquadOrderKind::CoverSector,
        shooter::gameplay::SquadOrderKind::RevivePlayer,
        shooter::gameplay::SquadOrderKind::BreachAndFlash,
    };
    if (index < 0 || index > 5) {
      return;
    }
    const std::string reply = squad_contracts.issueSquadOrder(
        kOrders[index], currentLocalPlayerPos(), localAimPoint());
    hud_state.pushKillFeed("[SQUAD] " + reply);
    ensureExtendedCombatAudio();
    playRadioClick(false);
    playRadioClick(true);
    commo_rose_open = false;
    syncStep13Buttons();
  }

  /** Records `ReplayMarker`s (kills, deaths, C4 blasts, airdrops) on the timeline. */
  void addReplayMarker(const std::string& category,
                       const std::string& label,
                       int severity) {
    fs::replay::ReplayMarker marker{};
    marker.t = sim_time_s;
    marker.category = category;
    marker.label = label;
    marker.severity = severity;
    replay_timeline.addMarker(std::move(marker));
  }

  /** Captures one 10 Hz replay keyframe (subject pose, entities and tracers). */
  void captureReplayFrame() {
    const bool ws_live = isWsLive();
    const shooter::CharacterProxyState local_ch = currentCharacterCopy();

    fs::replay::ReplayKeyFrame frame{};
    frame.t = sim_time_s;
    frame.subject_pose = pose7FromCharacter(local_ch);

    if (ws_live && ws_client) {
      const auto& pred = ws_client->predicted();
      for (const auto& re : pred.remoteEntities()) {
        fs::replay::ReplayEntitySample sample{};
        sample.entity_id = re.entity_id;
        sample.kind = 1;
        sample.team_id = re.team_id;
        sample.pose = fs::replay::Pose7{static_cast<float>(re.position.x),
                                        static_cast<float>(re.position.y),
                                        static_cast<float>(re.position.z),
                                        0.0f, 0.0f, 0.0f, 1.0f};
        fs::Euler euler{};
        euler.order = fs::Euler::YXZ;
        euler.x = static_cast<double>(re.pitch_rad);
        euler.y = static_cast<double>(re.yaw_rad);
        fs::Quaternion q{};
        q.setFromEuler(euler);
        sample.pose[3] = static_cast<float>(q.x);
        sample.pose[4] = static_cast<float>(q.y);
        sample.pose[5] = static_cast<float>(q.z);
        sample.pose[6] = static_cast<float>(q.w);
        sample.yaw_rad = re.yaw_rad;
        sample.pitch_rad = re.pitch_rad;
        sample.health = re.health;
        sample.armor = re.armor;
        sample.alive = re.alive;
        frame.entities.push_back(sample);
      }
    } else {
      for (const auto& slot : server.players()) {
        const shooter::CharacterProxyState& ch = slot.character;
        fs::replay::ReplayEntitySample sample{};
        sample.entity_id = ch.entity_id;
        sample.kind = slot.is_bot ? 2 : 1;
        sample.team_id = ch.team_id;
        sample.pose = pose7FromCharacter(ch);
        sample.yaw_rad = ch.yaw_rad;
        sample.pitch_rad = ch.pitch_rad;
        sample.health = ch.health;
        sample.armor = ch.armor;
        sample.stance = static_cast<std::uint8_t>(ch.stance);
        sample.alive = ch.alive;
        frame.entities.push_back(sample);
      }
    }

    // Rolling tracers captured from the authoritative tick (local world only).
    if (!ws_live) {
      for (const auto& tr : server.lastTickTracers()) {
        fs::replay::ReplayTracerSample tracer{};
        tracer.x0 = static_cast<float>(tr.start.x);
        tracer.y0 = static_cast<float>(tr.start.y);
        tracer.z0 = static_cast<float>(tr.start.z);
        tracer.x1 = static_cast<float>(tr.end.x);
        tracer.y1 = static_cast<float>(tr.end.y);
        tracer.z1 = static_cast<float>(tr.end.z);
        frame.tracers.push_back(tracer);
      }
    }

    replay_timeline.pushFrame(std::move(frame));
  }

  /** Local bullet forwarded into gadgets (lights / tripwires) and the Killhouse. */
  void forwardLocalShotToStep13(const shooter::Vec3& muzzle,
                                const shooter::Vec3& dir) {
    if (shooter::lengthSq(dir) <= 1e-12) {
      return;
    }

    // 1) Security hardware takes the bullet straight off the muzzle: one clean
    // rifle round (45 dmg) shatters a 35 HP CCTV camera, three wreck a turret.
    // The hardware is ray-tested on the shot itself (never from a delayed wall
    // impact), but a static wall in front of it still stops the round.
    if (const shooter::Vec3 hardware = hardwareHitPoint(muzzle, dir, 140.0);
        !hardwareOccluded(muzzle, hardware)) {
      std::string sec_log;
      if (security_events.applyBulletHit(muzzle, dir, 140.0, 45.0, &sec_log)) {
        const shooter::Vec3 hit_point = hardware;
        pe_scene.vfx.spawnImpact(hit_point,
                                 shooter::Vec3{-dir.x, -dir.y, -dir.z},
                                 shooter::MaterialSurfaceId::SteelRha);
        pe_scene.vfx.spawnImpact(hit_point,
                                 shooter::Vec3{-dir.x, -dir.y, -dir.z},
                                 shooter::MaterialSurfaceId::GlassSodaLime);
        playClipAt("sfx_hit_armor", hit_point, 0.85);
        hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Armor);
        if (!sec_log.empty()) {
          hud_state.pushKillFeed("[SECURITY] " + sec_log);
        }
        addReplayMarker("security",
                        sec_log.empty() ? std::string("SECURITY HARDWARE DOWN")
                                        : sec_log,
                        3);
      }
    }

    // 2) Ceiling lights, armed tripwires and sticky C4 packs.
    shooter::gameplay::GadgetTickOutput gout{};
    if (gadgets.applyBulletHit(muzzle,
                               dir,
                               120.0,
                               26.0,
                               bvh,
                               isWsLive() ? nullptr : &server,
                               &gout)) {
      for (const auto& msg : gout.log_messages) {
        hud_state.pushKillFeed(msg);
      }
      if (gout.light_shattered) {
        // Crisp glass burst + tumbling armor-panel ring so the shatter never
        // reads as a frozen frame, and the hit marker confirms the connect.
        const shooter::Vec3 shatter_normal{0.0, -1.0, 0.0};
        pe_scene.vfx.spawnImpact(gout.shattered_light_pos,
                                 shatter_normal,
                                 shooter::MaterialSurfaceId::GlassSodaLime);
        pe_scene.vfx.spawnImpact(gout.shattered_light_pos,
                                 shatter_normal,
                                 shooter::MaterialSurfaceId::SteelRha);
        playClipAt("sfx_impact_glass", gout.shattered_light_pos, 0.80);
        playClipAt("sfx_hit_armor", gout.shattered_light_pos, 0.55);
        hud_state.triggerHitMarker(shooter::render::HitMarkerKind::Body);
        addReplayMarker("light", "CEILING LIGHT SHATTERED", 1);
      }
      for (const auto& det : gout.detonations) {
        pe_scene.vfx.spawnExplosion(det.position, det.radius_m);
        addReplayMarker("tripwire", det.summary, 2);
      }
    }

    // 3) Killhouse plate course.
    std::string killhouse_log;
    if (squad_contracts.recordKillhouseShot(muzzle, dir, 90.0, &killhouse_log) &&
        !killhouse_log.empty()) {
      hud_state.pushKillFeed(killhouse_log);
    }

    // 4) Step 16: mob field, hovering debris, lairs and Aegis front shields.
    applyMobBulletDamage(muzzle, dir, activeLocalWeaponState().weapon_id);
    // 5) Step 17: EMP transformers and toxic SporePods in the open biome world.
    applyBiomeBulletDamage(muzzle, dir, activeLocalWeaponState().weapon_id);
    // 6) Step 18: the acoustic spook, then the round itself through the wildlife.
    notifyWildlifeGunshot(muzzle);
    applyWildlifeBulletDamage(muzzle, dir, activeLocalWeaponState().weapon_id);
    // 7) Step 19: subterranean dungeon encounters & destructible barricades.
    applyDungeonBulletDamage(muzzle, dir, activeLocalWeaponState().weapon_id);
  }

  /** True when static world geometry stops the muzzle -> hardware segment. */
  bool hardwareOccluded(const shooter::Vec3& muzzle,
                        const shooter::Vec3& point) const {
    const shooter::Vec3 delta = point - muzzle;
    const double dist = shooter::length(delta);
    if (bvh.empty() || dist <= 0.5) {
      return false;
    }
    shooter::RayQuery q{};
    q.origin = muzzle;
    q.dir = delta * (1.0 / dist);
    q.t_min = 0.05;
    q.t_max = std::max(0.10, dist - 0.45);
    q.layer_mask = shooter::CollisionLayer::kWorldStatic;
    return bvh.raycast(q).hit;
  }

  /** Nearest live camera / turret pivot along `dir`, else the BVH stop point. */
  shooter::Vec3 hardwareHitPoint(const shooter::Vec3& muzzle,
                                 const shooter::Vec3& dir,
                                 double max_t) const {
    const shooter::Vec3 d = shooter::normalized(dir, {0.0, 0.0, -1.0});
    double best_t = std::numeric_limits<double>::infinity();
    bool found = false;
    auto consider = [&](const shooter::Vec3& center, double radius_m) {
      const shooter::Vec3 to_center = center - muzzle;
      const double proj = shooter::dot(to_center, d);
      if (proj <= 0.0 || proj > max_t) {
        return;
      }
      const double perp_sq = shooter::lengthSq(to_center) - proj * proj;
      if (perp_sq > radius_m * radius_m) {
        return;
      }
      const double back = std::sqrt(std::max(0.0, radius_m * radius_m - perp_sq));
      const double t = std::max(0.0, proj - back);
      if (t < best_t) {
        best_t = t;
        found = true;
      }
    };
    for (const auto& cam : security_events.cameras()) {
      if (!cam.destroyed) {
        consider(cam.mount_pos, 0.42);
      }
    }
    for (const auto& tur : security_events.turrets()) {
      if (!tur.destroyed) {
        consider(shooter::Vec3{tur.base_pos.x, tur.base_pos.y + 0.72, tur.base_pos.z},
                 0.58);
      }
    }
    if (found && std::isfinite(best_t)) {
      return muzzle + d * best_t;
    }
    shooter::RayQuery q{};
    q.origin = muzzle;
    q.dir = d;
    q.t_min = 0.0;
    q.t_max = max_t;
    if (const shooter::RayHit hit = bvh.raycast(q); hit.hit) {
      return hit.point;
    }
    return muzzle + d * std::min(max_t, 12.0);
  }

  /** Steps every Step-13 system once per authoritative fixed tick. */
  void stepStep13Systems(const shooter::Vec3& player_pos, double dt_s) {
    const bool ws_live = isWsLive();
    const bool player_alive = !hud_state.player_dead;
    const bool player_downed = hud_state.player_downed || awaiting_ally_revive;

    // Step 13: ALPHA-2 gets a bounded window to reach a downed operator; if it
    // expires the normal redeploy flow takes over so the player is never stuck.
    if (awaiting_ally_revive) {
      ally_revive_window_s = std::max(0.0, ally_revive_window_s - dt_s);
      if (ally_revive_window_s <= 0.0) {
        awaiting_ally_revive = false;
        hud_state.pushKillFeed(
            "[ALPHA-2] REVIVE WINDOW LOST - REDEPLOY TO CONTINUE");
      }
    }

    // 1) Gadget world tick: tripwire triggers, drone recharge.
    const shooter::gameplay::GadgetTickOutput gadget_out =
        gadgets.stepWorld(dt_s, bvh, ws_live ? nullptr : &server);
    for (const auto& det : gadget_out.detonations) {
      pe_scene.vfx.spawnExplosion(det.position, det.radius_m);
      addReplayMarker("tripwire", det.summary, 2);
    }
    for (const auto& msg : gadget_out.log_messages) {
      hud_state.pushKillFeed(msg);
    }

    // 2) FPV drone flight from the live movement/look input.
    if (gadgets.drone().active) {
      const std::pair<double, double> look = tick_look_delta_;
      // `Shift` turbo: stepDrone clamps the stick axes to [-1, 1], so the boost is
      // applied to the integration step instead (1.8x airspeed, 1.8x battery draw).
      const bool turbo = action_map.isDown("sprint");
      const double drone_dt = turbo ? dt_s * 1.8 : dt_s;
      const double move_fwd = action_map.axis("move_forward");
      const double move_right = action_map.axis("move_right");
      const double move_up = (action_map.isDown("jump") ? 1.0 : 0.0) -
                             (action_map.isDown("crouch") ? 1.0 : 0.0);
      // Crisp agile steering: yaw / pitch are applied straight from the mouse
      // delta, so the 2.2x gain gives the pilot a snappy action-cam feel.
      gadgets.stepDrone(drone_dt,
                        player_pos,
                        move_fwd,
                        move_right,
                        move_up,
                        look.first * 2.2,
                        look.second * 2.2,
                        bvh,
                        ws_live ? nullptr : &server);
    }

    // 3) Binoculars laser rangefinder against the BVH and live characters.
    if (gadgets.binoculars().active) {
      gadgets.updateBinocularsRangefinder(
          localEyePos(),
          shooter::lookDirection(static_cast<double>(yaw_rad),
                                 static_cast<double>(pitch_rad)),
          bvh,
          ws_live ? nullptr : &server);
    }

    // 4) ALPHA-2 squadmate, Raid Contract stages and the Killhouse timer.
    // While the operator stands inside the permanent Safe Zone the squad holds its
    // fire (no live world is handed over), so ALPHA-2 never opens a loud firefight
    // inside camp the moment the operator spawns. Movement, revive and the contract
    // stages keep running; combat support resumes one step out of the Safe Zone.
    const bool operator_in_camp = director.isInsideAnySafeZone(player_pos);
    const shooter::gameplay::SquadContractTickOutput squad_out = squad_contracts.step(
        dt_s,
        player_pos,
        player_alive,
        player_downed,
        bvh,
        &interactive_world,
        (ws_live || operator_in_camp) ? nullptr : &server);
    if (squad_out.squadmate_fired) {
      pe_scene.vfx.spawnMuzzleFlash(
          squad_out.squadmate_muzzle,
          shooter::normalized(squad_out.squadmate_target - squad_out.squadmate_muzzle,
                              {0.0, 0.0, -1.0}));
      pe_scene.vfx.addTracer(squad_out.squadmate_muzzle,
                             squad_out.squadmate_target,
                             0x88ddffu);
      addReplayMarker("ally", "ALPHA-2 ENGAGED", 1);
    }
    if (squad_out.squadmate_threw_flash) {
      pe_scene.vfx.spawnExplosion(squad_out.flash_target_pos, 3.2);
      squad_ai2.pushStimulus(shooter::ai::AiSensoryStimulusKind::Gunshot,
                             squad_out.flash_target_pos, 18.0);
      if (!ws_live) {
        for (const auto& slot : server.players()) {
          if (!slot.character.alive || slot.character.team_id == 0 ||
              slot.character.entity_id == local_player_id) {
            continue;
          }
          if (shooter::distance(slot.character.position, squad_out.flash_target_pos) <= 7.5) {
            squad_ai2.staggerEntity(slot.character.entity_id, 2.2);
          }
        }
      }
      addReplayMarker("ally", "ALPHA-2 BREACH & FLASH", 2);
    }
    if (squad_out.player_revived_by_ally) {
      awaiting_ally_revive = false;
      ally_revive_window_s = 0.0;
      hud_state.player_downed = false;
      shooter::gameplay::PlayerLifeState& pstate =
          respawn.playerState(local_player_id);
      pstate.phase = shooter::gameplay::PlayerLifePhase::Alive;
      pstate.bleedout_remaining_s = 0.0;
      pstate.revive_progress = 0.0;
      pstate.spawn_grace_remaining_s = 1.5;
      if (!ws_live) {
        if (auto* slot = findLocalServerSlotMut()) {
          slot->character.alive = true;
          slot->character.health = std::max(45.0f, slot->character.health);
          slot->character.velocity = {};
          slot->character.grounded = true;
        }
      }
      hud_state.pushKillFeed("[ALPHA-2] OPERATOR REVIVED - 45 HP");
      addReplayMarker("ally", "ALPHA-2 REVIVED THE OPERATOR", 3);
      playRadioClick(false);
      playRadioClick(true);
    }
    if (squad_out.spawn_defense_wave_now) {
      if (!ws_live) {
        const shooter::Vec3 base = squad_out.defense_wave_pos;
        for (int i = 0; i < 2; ++i) {
          const double off = (i == 0) ? -3.2 : 3.2;
          const shooter::EntityId bot_id =
              server.spawnPatrolBot({base.x + off, base.y, base.z - 5.0},
                                    {base.x - off, base.y, base.z - 1.0},
                                    3.6,
                                    1);
          if (bot_id != shooter::kInvalidEntityId) {
            director.registerTacticalBot(bot_id, base);
          }
        }
      }
      pushRaidBanner("[CONTRACT] DEFENSE WAVE INBOUND", 4.0);
    }
    if (squad_out.contract_stage_advanced) {
      const int stage = static_cast<int>(squad_contracts.contract().stage);
      if (stage != last_contract_stage) {
        last_contract_stage = stage;
        addReplayMarker("contract", squad_contracts.contractObjectiveLabel(), 2);
      }
    }
    if (squad_out.contract_completed_now) {
      const auto& contract = squad_contracts.contract();
      wallet_credits += contract.reward_credits;
      stash_credits += contract.reward_credits;
      saveWalletPersistence();
      saveStashPersistence();
      hideout_econ.profileMut().raids_extracted += 1u;
      awardFighterXp(contract.reward_xp, "RAID CONTRACT COMPLETE");
      pushRaidBanner("[CONTRACT COMPLETE] +" +
                         std::to_string(contract.reward_credits) + " CR",
                     6.0);
      addReplayMarker("contract", "CONTRACT COMPLETE", 3);
    }
    for (const auto& msg : squad_out.log_messages) {
      if (msg.rfind("[CONTRACT COMPLETE]", 0) != 0) {
        hud_state.pushKillFeed(msg);
      }
    }

    // 5) Killhouse finish detection: best time, XP and a fresh profile save.
    const auto& killhouse = squad_contracts.killhouse();
    if (killhouse.finished && !killhouse_recorded) {
      killhouse_recorded = true;
      killhouse_was_active = false;
      const double final_s = killhouse.elapsed_s + killhouse.penalty_s;
      auto& prof = hideout_econ.profileMut();
      const bool is_record =
          (prof.best_killhouse_s <= 0.0) || (final_s < prof.best_killhouse_s);
      if (is_record) {
        prof.best_killhouse_s = final_s;
        prof.best_moa = killhouse.computed_moa;
      }
      char buf[192];
      std::snprintf(buf,
                    sizeof(buf),
                    "[KILLHOUSE] FINAL %.2fS (+%.1fS PENALTY) | %.1f MOA | %s",
                    final_s,
                    killhouse.penalty_s,
                    killhouse.computed_moa,
                    is_record ? "NEW RECORD" : "NO RECORD");
      hud_state.pushKillFeed(buf);
      pushRaidBanner(buf, 6.0);
      awardFighterXp(is_record ? 260u : 140u, "KILLHOUSE TRIAL");
      addReplayMarker("killhouse", "KILLHOUSE FINISHED", 3);
      playSfxTone("kill");
    }

    // 6) Flea Market demand drift and the hideout bonus cache.
    market_elapsed_s += dt_s;
    hideout_econ.stepMarketPrices(market_elapsed_s);
    hideout_bonuses = hideout_econ.computeBonuses();

    // 7) 10 Hz replay capture plus a throttled HUD list refresh.
    if (!replay_open) {
      if (replay_cadence.due(sim_time_s).has_value()) {
        captureReplayFrame();
      }
    }
    step13_list_refresh_s += dt_s;
    if (step13_list_refresh_s >= 0.5) {
      step13_list_refresh_s = 0.0;
      refreshStep13UiLists();
      syncStep13Buttons();
    }
  }

  /** Numeric Post-FX preset (0=CLASSIC, 1=GI+BLOOM, 2=ULTRA+FXAA) for the web panel. */
  int postFxPresetIndex() const noexcept {
    return static_cast<int>(postfx_ctrl.preset());
  }

  // --- Step-13 accessors used by the C exports and the web pills ---

  [[nodiscard]] bool replayViewerOpen() const noexcept { return replay_open; }
  [[nodiscard]] bool droneActive() const noexcept { return gadgets.drone().active; }
  [[nodiscard]] bool thermalActive() const noexcept {
    return gadgets.binoculars().thermal_active;
  }
  [[nodiscard]] bool commoRoseOpen() const noexcept { return commo_rose_open; }
  [[nodiscard]] bool lobbyScoreboardOpen() const noexcept {
    return online_ux.lobby().overlay_open;
  }
  [[nodiscard]] bool killhouseActive() const noexcept {
    return squad_contracts.killhouse().active;
  }
  [[nodiscard]] int contractStageIndex() const noexcept {
    return static_cast<int>(squad_contracts.contract().stage);
  }
  /** Compact Fighter Profile JSON shared with `window.shSaveFighterProfile`. */
  [[nodiscard]] std::string fighterProfileJson() const {
    return hideout_econ.saveProfileJson(stash_credits);
  }

  // --- Step-16 accessors used by the WASM exports and the web pills ---

  [[nodiscard]] std::size_t aliveMobCount() const noexcept {
    return mobs_sys.aliveMobCount();
  }
  [[nodiscard]] std::size_t activeLairCount() const noexcept {
    return mobs_sys.activeLairCount();
  }
  [[nodiscard]] std::uint32_t totalMobTrophies() const noexcept {
    return mobs_sys.totalTrophyCount();
  }
  [[nodiscard]] int inventoryTabIndex() const noexcept {
    return hud_state.inventory_tab;
  }

  // --- Step-18 accessors used by the WASM exports and the web pills ---

  [[nodiscard]] std::size_t aliveWildlifeCount() const noexcept {
    return wildlife_sys.aliveCount();
  }
  [[nodiscard]] std::size_t harvestableCarcassCount() const noexcept {
    return wildlife_sys.harvestableCarcassCount();
  }
  [[nodiscard]] std::uint32_t huntingBagValueCredits() const noexcept {
    return wildlife_sys.bag().total_value_credits;
  }
  [[nodiscard]] std::size_t wildlifeRigCount() const noexcept {
    return wildlife_renderer.activeAnimalRigCount();
  }

  /** `F4`: cycles CLASSIC -> GI+BLOOM -> ULTRA+FXAA post-processing tiers. */
  void cyclePostFx() {
    postfx_ctrl.cyclePreset();
    hud_state.pushKillFeed(std::string("[POSTFX] PRESET: ") + postfx_ctrl.presetName());
    playSfxTone("ui_click");
    syncStep12Buttons();
  }

  /** `F8`: cycles the dynamic raid events (rooftop airdrop crate then boss squad). */
  void triggerRaidEvent() {
    const bool airdrop_first = ((raid_event_cycle++ % 2) == 0);
    if (airdrop_first) {
      security_events.triggerAirdrop(airdrop_pad_pos, 26.0);
      pushRaidBanner("[RAID] AIRDROP INBOUND - ORANGE SMOKE ON THE ROOF");
      hud_state.pushKillFeed("[RAID] AIRDROP CRATE DEPLOYING (KEYCARD + CREDITS + 40MM)");
      addReplayMarker("airdrop", "[RAID] AIRDROP INBOUND", 2);
    } else {
      security_events.triggerBossPatrol(airdrop_pad_pos, isWsLive() ? nullptr : &server);
      pushRaidBanner("[RAID] WARDEN HEAVY-01 ELITE SQUAD DEPLOYED");
      hud_state.pushKillFeed("[RAID] BOSS SQUAD WARDEN HEAVY-01 ON THE MOVE");
      addReplayMarker("boss", "[RAID] WARDEN HEAVY-01 DEPLOYED", 3);
    }
    playRadioClick(false);
    playRadioClick(true);
    playSfxTone("ui_click");
    syncStep12Buttons();
  }

  /** Builds door acoustic obstacles from the live interactive doors for reverb occlusion. */
  std::vector<fs::audio::AcousticDoorObstacle> buildDoorObstacles() const {
    std::vector<fs::audio::AcousticDoorObstacle> obstacles;
    const auto& doors = interactive_world.doors();
    obstacles.reserve(doors.size());
    for (const auto& door : doors) {
      fs::audio::AcousticDoorObstacle ob{};
      ob.hinge_pos.set(door.hinge_pos.x, door.hinge_pos.y, door.hinge_pos.z);
      ob.half_extents.set(door.half_extents.x, door.half_extents.y, door.half_extents.z);
      ob.yaw_rad = door.base_yaw_rad;
      ob.open_ratio = std::clamp(door.open_angle_rad / 1.62, 0.0, 1.0);
      obstacles.push_back(ob);
    }
    return obstacles;
  }

  /** Current effective indoor-reverb factor of the classified acoustic zone. */
  double acousticIndoorFactor() const noexcept { return acoustic_zone.indoor_factor; }

  /**
   * Classifies `CONCRETE GARAGE` vs `OPEN ROOFTOP` (or `STEEL CORRIDOR` / `TIGHT
   * ROOM`) by casting a ceiling ray and four lateral wall rays through the world
   * BVH, then retunes the shared reverb bus of the spatial audio engine.
   */
  void updateAcousticZone(const shooter::Vec3& eye) {
    bool has_roof = false;
    double roof_clearance = 12.0;
    if (!bvh.empty()) {
      shooter::RayQuery up{};
      up.origin = eye;
      up.dir = {0.0, 1.0, 0.0};
      up.t_min = 0.15;
      up.t_max = 14.0;
      const shooter::RayHit hit = bvh.raycast(up);
      if (hit.hit) {
        has_roof = true;
        roof_clearance = std::clamp(hit.t, 0.0, 14.0);
      }
    }
    int nearby_walls = 0;
    static const double kWallDirs[4][2] = {
        {1.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {0.0, -1.0}};
    if (!bvh.empty()) {
      for (const auto& d : kWallDirs) {
        shooter::RayQuery q{};
        q.origin = eye;
        q.dir = {d[0], 0.0, d[1]};
        q.t_min = 0.15;
        q.t_max = 3.2;
        if (bvh.raycast(q).hit) {
          ++nearby_walls;
        }
      }
    }
    const fs::audio::AcousticZoneProfile profile =
        fs::audio::classifyAcousticEnvironment(has_roof, roof_clearance, nearby_walls);
    const bool changed = (profile.kind != acoustic_zone.kind);
    acoustic_zone = profile;
    if (changed && audio && audio->initialized()) {
      ensureExtendedCombatAudio();
      fs::audio::applyAcousticZoneToEngine(*audio, acoustic_zone);
    }
  }

  /** Surface-aware footstep cadence: concrete, metal, glass, wood or wet puddle. */
  void stepFootstepAudio(const shooter::CharacterProxyState& ch, double dt_s) {
    if (!ch.grounded || !ch.alive) {
      return;
    }
    const double hspeed = std::hypot(ch.velocity.x, ch.velocity.z);
    if (hspeed < 0.6) {
      return;
    }
    footstep_travel_m += hspeed * dt_s;
    const double stride = (ch.stance == shooter::Stance::Prone) ? 1.35 : 1.95;
    if (footstep_travel_m < stride) {
      return;
    }
    footstep_travel_m = 0.0;

    fs::audio::FootstepSurface surface = fs::audio::FootstepSurface::Concrete;
    if (!bvh.empty()) {
      shooter::RayQuery down{};
      down.origin = {ch.position.x, ch.position.y + 0.25, ch.position.z};
      down.dir = {0.0, -1.0, 0.0};
      down.t_min = 0.02;
      down.t_max = 1.6;
      const shooter::RayHit hit = bvh.raycast(down);
      if (hit.hit) {
        switch (hit.material) {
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
    }
    if (pe_scene.wetness_system.wetness() > 0.45 &&
        surface == fs::audio::FootstepSurface::Concrete) {
      surface = fs::audio::FootstepSurface::WetPuddle;
    }
    if (!audio || !audio->initialized()) {
      return;
    }
    const char* clip = fs::audio::footstepClipName(surface);
    if (!audio->hasClip(clip)) {
      return;
    }
    fs::audio::SpatialSourceParams params{};
    params.position = fs::Vector3(ch.position.x, ch.position.y + 0.06, ch.position.z);
    params.gain = 0.34;
    params.refDistance = 1.2;
    params.maxDistance = 18.0;
    params.enableDoppler = false;
    params.indoorFactor = acoustic_zone.indoor_factor;
    audio->playClip3D(clip, params);
  }

  /** Applies bullet impact rays against live cameras/turrets (destructible hardware). */
  void applySecurityHardwareHits(
      const std::vector<shooter::combat::ProjectileImpactEvent>& impacts,
      const shooter::Vec3& eye_pos) {
    for (const auto& imp : impacts) {
      const shooter::Vec3 to_point{imp.point.x - eye_pos.x,
                                   imp.point.y - eye_pos.y,
                                   imp.point.z - eye_pos.z};
      const double reach = std::sqrt(to_point.x * to_point.x +
                                     to_point.y * to_point.y +
                                     to_point.z * to_point.z);
      if (reach < 0.05) {
        continue;
      }
      const shooter::Vec3 dir{to_point.x / reach, to_point.y / reach, to_point.z / reach};
      std::string log_line;
      const double damage = 18.0 + 0.02 * std::max(0.0, imp.impact_speed_mps);
      if (security_events.applyBulletHit(eye_pos, dir, reach + 0.35, damage, &log_line) &&
          !log_line.empty()) {
        hud_state.pushKillFeed("[SECURITY] " + log_line);
        playSfxTone("hit_armor");
      }
    }
  }

  /**
   * Advances Step-12 tactical movement (lean, prone, sprint-slide, weapon mount and
   * tactile magazine check) against the authoritative character proxy for this tick.
   */
  void stepTacticalMovement(double dt_s, bool ws_live) {
    shooter::CharacterProxyState ch = currentCharacterCopy();

    double lean_target = 0.0;
    if (lean_left_key) {
      lean_target -= 1.0;
    }
    if (e_key_down && e_lean_hold_s > 0.16) {
      lean_target += 1.0;
    }
    tactical_move.setLeanTarget(std::clamp(lean_target, -1.0, 1.0));

    // Shift + Ctrl while moving forward kicks off a momentum sprint-slide.
    const double fwd_axis = action_map.axis("move_forward");
    if (action_map.isDown("sprint") && action_map.isDown("crouch") && fwd_axis > 0.2) {
      (void)tactical_move.tryStartSprintSlide(ch, static_cast<double>(yaw_rad), fwd_axis, true);
    }

    tactical_move.step(dt_s, ch, bvh);
    if (!ws_live) {
      if (auto* slot = findLocalServerSlotMut()) {
        slot->character.stance = ch.stance;
      }
    }
  }

  /**
   * Steps power-linked cameras, auto turrets, airdrop descent and boss patrol,
   * applies turret damage to the local operator, and mirrors results into 3D.
   */
  void stepSecurityAndEvents(double dt_s) {
    if (security_events.cameras().empty() && security_events.turrets().empty()) {
      return;
    }
    const shooter::Vec3 player_pos = currentLocalPlayerPos();
    const bool alive = !hud_state.player_dead;
    const bool in_safe_zone = director.isInsideAnySafeZone(player_pos);
    const double stealth = std::clamp(1.0 - 0.55 * day_night.darkness(), 0.25, 1.0);

    const shooter::gameplay::SecurityEventTickOutput out = security_events.step(
        dt_s,
        player_pos,
        alive,
        in_safe_zone,
        stealth,
        bvh,
        interactive_world,
        isWsLive() ? nullptr : &server);

    if (out.camera_alarm_triggered) {
      playRadioClick(false);
      if (audio && audio->initialized() && audio->hasClip("camera_alert")) {
        fs::audio::SpatialSourceParams params{};
        params.position = fs::Vector3(out.alarm_pos.x, out.alarm_pos.y, out.alarm_pos.z);
        params.gain = 0.55;
        params.refDistance = 3.0;
        params.maxDistance = 60.0;
        params.enableDoppler = false;
        params.indoorFactor = acoustic_zone.indoor_factor;
        audio->playClip3D("camera_alert", params);
      }
      hud_state.pushKillFeed("[SECURITY] CCTV ALARM - CAMERA HAS EYES ON YOU");
    }
    if (out.turret_fired) {
      if (audio && audio->initialized() && audio->hasClip("turret_fire")) {
        fs::audio::SpatialSourceParams params{};
        params.position =
            fs::Vector3(out.turret_muzzle.x, out.turret_muzzle.y, out.turret_muzzle.z);
        params.gain = 0.70;
        params.refDistance = 4.0;
        params.maxDistance = 120.0;
        params.enableSpeedOfSoundDelay = true;
        params.indoorFactor = acoustic_zone.indoor_factor;
        audio->playClip3D("turret_fire", params);
      }
      pe_scene.vfx.spawnMuzzleFlash(
          out.turret_muzzle,
          shooter::normalized(out.turret_target - out.turret_muzzle, {0.0, 0.0, -1.0}));
    }
    if (out.player_damage_taken > 0.0 && !dev_state.god_mode && alive &&
        !in_safe_zone && !respawn.isInSpawnGrace(local_player_id)) {
      const float dmg = static_cast<float>(out.player_damage_taken);
      if (isWsLive()) {
        ws_hazard_health_debt = std::min(99.0f, ws_hazard_health_debt + dmg);
        ws_consumable_state.health = std::max(0.0f, ws_consumable_state.health - dmg);
        if (ws_consumable_state.health <= 0.15f) {
          ws_consumable_state.alive = false;
        }
      } else if (auto* slot = findLocalServerSlotMut()) {
        slot->character.health = std::max(0.0f, slot->character.health - dmg);
        if (slot->character.health <= 0.0f) {
          slot->character.alive = false;
        }
      }
      hud_state.addDamageDirection(std::atan2(out.turret_muzzle.x - player_pos.x,
                                              out.turret_muzzle.z - player_pos.z),
                                   0.85);
    }
    if (out.airdrop_landed_now) {
      pushRaidBanner("[RAID] AIRDROP LANDED - PRESS [E] TO LOOT");
      hud_state.pushKillFeed("[RAID] AIRDROP CRATE TOUCHED DOWN");
    }
    if (out.boss_defeated_now) {
      pushRaidBanner("[RAID] WARDEN HEAVY-01 ELIMINATED");
      hud_state.pushKillFeed("[RAID] BOSS SQUAD CLEARED - BOUNTY PAID");
    }
    for (const auto& msg : out.log_messages) {
      hud_state.pushKillFeed(msg);
    }

    hud_state.active_cameras = security_events.activeCameraCount();
    hud_state.active_turrets = security_events.activeTurretCount();
    pe_scene.syncSecurityAndEvents(security_events, sim_time_s);
  }

  void applyFloorPowerLighting() {
    if (!pe_scene.scene) {
      return;
    }
    for (const auto& child : pe_scene.scene->children) {
      if (!child || child->type != fs::ObjectType::Light) {
        continue;
      }
      auto* light = dynamic_cast<fs::Light*>(child.get());
      if (!light || light->lightType != fs::LightType::Point) {
        continue;
      }
      if (light->name == "vfx_dynamic_flash_light") {
        continue;
      }
      auto it = point_light_base_intensity.find(light);
      double base = light->intensity;
      if (it != point_light_base_intensity.end()) {
        base = it->second;
      } else {
        point_light_base_intensity.emplace(light, base);
      }
      const bool power_on = interactive_world.isFloorPowered(light->position.y);
      light->intensity = base * (power_on ? 1.0 : 0.08);
    }
  }

  void setupStep10DevArena(const shooter::Vec3& spawn_pos) {
    mount_loadout.initDefault();
    action_anim.reset();
    vault_override_active = false;
    fp_cam_dip_m = 0.0;
    fp_cam_roll_rad = 0.0;

    // Step 11: clear legacy vault fence triangles (both dev and editor) cleanly before appending fresh ones.
    std::vector<shooter::spatial::Triangle> tris;
    tris.reserve(bvh.triangles().size() + 32u);
    for (const auto& tri : bvh.triangles()) {
      if (!isVaultFenceObjectId(tri.object_id)) {
        tris.push_back(tri);
      }
    }

    vault_fences.clear();
    if (!is_dungeon_map) {
      shooter::gameplay::VaultableFence f1{};
      f1.fence_id = 9101u;
      f1.center = spawn_pos + shooter::Vec3{0.0, 0.52, -5.0};
      f1.half_extents = shooter::Vec3{2.2, 0.52, 0.14};
      vault_fences.push_back(f1);

      shooter::gameplay::VaultableFence f2{};
      f2.fence_id = 9102u;
      f2.center = spawn_pos + shooter::Vec3{4.8, 0.52, -3.5};
      f2.half_extents = shooter::Vec3{2.2, 0.52, 0.14};
      vault_fences.push_back(f2);

      for (const auto& fence : vault_fences) {
        shooter::gameplay::appendVaultableFenceTriangles(
            tris, fence, fence.fence_id == 9101u ? kDevFenceObjectIdA : kDevFenceObjectIdB);
      }
      bvh.build(std::move(tris));
      ground_weapons.spawnDefaultTestWeapons(spawn_pos);
    } else {
      ground_weapons.clear();
    }

    if (pe_scene.scene) {
      third_person_rig.init(pe_scene.scene);
      third_person_rig.syncVaultFences(vault_fences);
      third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
      debug_drawer.attachToScene(pe_scene.scene);
      debug_drawer.beginFrame();
      debug_drawer.setEnabled(false);
      debug_drawer.flush();
    }
  }

  shooter::Vec3 currentLocalPlayerPos() const {
    if (vault_override_active) {
      return vault_override_pos;
    }
    if (isWsLive() && ws_client) {
      return ws_client->predicted().localPredictedState().position;
    }
    if (const auto* sslot = server.findPlayer(local_player_id)) {
      return sslot->character.position;
    }
    return client.localPredictedState().position;
  }

  void dropDevGroundWeaponAhead() {
    static const std::uint16_t kDropCycle[] = {5u, 1u, 6u, 7u, 2u, 3u};
    static std::size_t kDropIdx = 0;
    const std::uint16_t wid = kDropCycle[kDropIdx % 6u];
    ++kDropIdx;
    const shooter::Vec3 ppos = currentLocalPlayerPos();
    const shooter::Vec3 fwd = shooter::lookDirection(static_cast<double>(yaw_rad), 0.0);
    const shooter::Vec3 fwd_flat =
        shooter::normalized(shooter::Vec3{fwd.x, 0.0, fwd.z}, {0.0, 0.0, -1.0});
    const shooter::Vec3 drop_pos = ppos + fwd_flat * 1.5;
    (void)ground_weapons.spawnGroundWeapon(wid, drop_pos, static_cast<double>(yaw_rad) + 0.4);
    third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
    hud_state.pushKillFeed(std::string("[DEV] DROPPED ") + weaponDisplayName(wid) +
                           " AHEAD (PRESS F TO PICK UP)");
    playSfxTone("ui_click");
  }

  int devMountSlotIndex() const {
    switch (mount_loadout.preferredHolsterSlot()) {
      case shooter::gameplay::WeaponMountSlot::BackRight:
        return 2;
      case shooter::gameplay::WeaponMountSlot::BackpackSide:
        return 3;
      case shooter::gameplay::WeaponMountSlot::ChestRig:
        return 4;
      case shooter::gameplay::WeaponMountSlot::BackLeft:
      case shooter::gameplay::WeaponMountSlot::ActiveHands:
      default:
        return 1;
    }
  }

  /** God Mode: pins the local operator to full health/armor/stamina and keeps it alive. */
  void applyGodModeClamp() {
    if (!dev_state.god_mode) {
      return;
    }
    stamina = 100.0;
    ws_consumable_state.health = 100.0f;
    ws_consumable_state.armor = 50.0f;
    ws_consumable_state.alive = true;
    was_local_alive = true;
    hud_state.player_dead = false;
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id != local_player_id) {
        continue;
      }
      slot.character.alive = true;
      slot.character.health = 100.0f;
      slot.character.armor = 50.0f;
    }
  }

  /** Pushes a vaulting position override into the local predicted client state. */
  void applyLocalPredictedPosition(const shooter::Vec3& pos) {
    if (isWsLive() || !pe_scene.camera) {
      return;
    }
    const shooter::CharacterProxyState& cur = client.localPredictedState();
    const shooter::weapons::WeaponState& cur_weapon = client.localWeaponState();
    shooter::net::WorldSnapshotPacket snap{};
    snap.server_tick = sim_tick;
    snap.server_time_s = sim_time_s;
    snap.last_processed_input_seq = 0xFFFFFFFFu;
    shooter::net::ReplicatedEntityState le{};
    le.entity_id = local_player_id;
    le.position = pos;
    le.velocity = {};
    le.yaw_rad = yaw_rad;
    le.pitch_rad = pitch_rad;
    le.stance = cur.stance;
    le.health = cur.health;
    le.armor = cur.armor;
    le.alive = cur.alive;
    le.team_id = cur.team_id;
    le.ammo_in_mag = cur_weapon.ammo_in_mag;
    le.round_in_chamber = cur_weapon.round_in_chamber;
    le.weapon_phase = cur_weapon.phase;
    snap.entities.push_back(le);
    for (const auto& remote : client.remoteEntities()) {
      snap.entities.push_back(remote);
    }
    client.applyServerSnapshot(snap, bvh);
  }

  /** Steps the Step-10 action animation and applies its gameplay side effects. */
  void stepDevActionAnimation(double scaled_dt) {
    const shooter::gameplay::ActionAnimStepOutput out = action_anim.step(scaled_dt);
    fp_cam_dip_m = out.fp_camera_dip_m;
    fp_cam_roll_rad = out.fp_camera_roll_rad;

    if (out.position_override) {
      vault_override_active = true;
      vault_override_pos = out.new_pos;
      if (auto* slot = findLocalServerSlotMut()) {
        slot->character.position = out.new_pos;
        slot->character.velocity = {};
      }
      applyLocalPredictedPosition(out.new_pos);
    } else if (!action_anim.state().isActive()) {
      vault_override_active = false;
    }

    if (out.pickup_grab_now && out.grabbed_weapon_id != 0u) {
      if (out.grabbed_ground_id != 0u) {
        (void)ground_weapons.markPickedUp(out.grabbed_ground_id);
      }
      const std::uint16_t wid = out.grabbed_weapon_id;
      mount_loadout.equipPickedUpWeapon(wid);
      equipPrimaryWeapon(wid);
      hud_state.pushKillFeed(std::string("[ANIM] PICKED UP ") + weaponDisplayName(wid));
      third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
      playSfxTone("ui_click");
    }
  }

  /** Gentle arrow-key driven orbit spin while the 360 inspection camera is active. */
  void stepOrbitKeys(double dt_s) {
    if (!dev_state.third_person || !dev_state.free_orbit_cam) {
      return;
    }
    const double dir = (orbit_key_left ? 1.0 : 0.0) - (orbit_key_right ? 1.0 : 0.0);
    if (std::abs(dir) < 0.5) {
      return;
    }
    dev_state.orbit_yaw_offset_rad = std::remainder(
        dev_state.orbit_yaw_offset_rad + dir * 1.55 * dt_s, 2.0 * kPi);
  }

  /** Projects a world point into HUD pixels; false when behind the camera. */
  bool projectWorldToHud(const shooter::Vec3& world, double& out_x, double& out_y) const {
    if (!pe_scene.camera) {
      return false;
    }
    fs::Vector3 view(world.x, world.y, world.z);
    view.applyMatrix4(pe_scene.camera->matrixWorldInverse);
    if (view.z > -0.06) {
      return false;
    }
    fs::Vector3 ndc = view;
    ndc.applyMatrix4(pe_scene.camera->projectionMatrix);
    out_x = (ndc.x * 0.5 + 0.5) * static_cast<double>(hud_css_w);
    out_y = (-ndc.y * 0.5 + 0.5) * static_cast<double>(hud_css_h);
    return true;
  }

  /** Collects enemy transforms for the ESP overlay and X-ray debug capsules. */
  void collectEnemyTargets(std::vector<shooter::CharacterProxyState>& out) const {
    out.clear();
    if (isWsLive() && ws_client) {
      for (const auto& re : ws_client->predicted().remoteEntities()) {
        if (!re.alive) {
          continue;
        }
        shooter::CharacterProxyState cs{};
        cs.entity_id = re.entity_id;
        cs.position = re.position;
        cs.yaw_rad = re.yaw_rad;
        cs.health = re.health;
        cs.armor = re.armor;
        cs.alive = re.alive;
        cs.team_id = re.team_id;
        out.push_back(cs);
      }
      return;
    }
    for (const auto& slot : server.players()) {
      const auto& ch = slot.character;
      if (ch.entity_id == local_player_id || !ch.alive) {
        continue;
      }
      if (!slot.is_bot && ch.team_id == 0) {
        continue;
      }
      out.push_back(ch);
    }
  }

  /** Enemy ESP: 3D X-ray crimson capsules plus 2D projected ESP markers. */
  void updateDevEnemyEsp() {
    hud_state.esp_markers.clear();
    if (!dev_state.enemy_esp || !pe_scene.scene || !pe_scene.camera) {
      debug_drawer.setEnabled(false);
      return;
    }

    std::vector<shooter::CharacterProxyState> targets;
    collectEnemyTargets(targets);
    const shooter::Vec3 eye{
        pe_scene.camera->position.x, pe_scene.camera->position.y, pe_scene.camera->position.z};

    debug_drawer.setEnabled(true);
    debug_drawer.beginFrame();

    for (const auto& target : targets) {
      const shooter::Vec3 feet{target.position.x, target.position.y + 0.10, target.position.z};
      const shooter::Vec3 head{target.position.x, target.position.y + 1.72, target.position.z};
      debug_drawer.addCapsule(fs::Vector3(feet.x, feet.y, feet.z),
                              fs::Vector3(head.x, head.y, head.z),
                              0.38,
                              fs::Color(0xFF3838),
                              10,
                              true);

      double fx = 0.0;
      double fy = 0.0;
      double hx = 0.0;
      double hy = 0.0;
      if (!projectWorldToHud(feet, fx, fy) || !projectWorldToHud(head, hx, hy)) {
        continue;
      }
      const double dist_m = shooter::distance(eye, head);
      const double box_h = std::clamp(std::abs(fy - hy), 14.0, 900.0);
      const double box_w = std::clamp(box_h * 0.46, 8.0, 420.0);

      bool occluded = false;
      if (!bvh.empty() && dist_m > 0.4) {
        shooter::RayQuery q{};
        q.origin = eye;
        q.dir = shooter::normalized(head - eye, {0.0, 0.0, -1.0});
        q.t_min = 0.05;
        q.t_max = std::max(0.1, dist_m - 0.25);
        q.layer_mask = shooter::CollisionLayer::kWorldStatic;
        occluded = bvh.raycast(q).hit;
      }

      shooter::render::HudEspMarker marker{};
      marker.screen_x = hx;
      marker.screen_y = hy;
      marker.box_w = box_w;
      marker.box_h = box_h;
      marker.health_ratio = std::clamp(target.health / 100.0f, 0.0f, 1.0f);
      marker.distance_m = dist_m;
      marker.label = occluded ? "[WALL] BOT" : "[LOS] BOT";
      marker.occluded = occluded;
      marker.hostile = true;
      hud_state.esp_markers.push_back(marker);
    }

    debug_drawer.flush();
  }

  void handleDevPanelPointerDown(const fs::dom::Event& ev) {
    const double px = ev.clientX;
    const double py = ev.clientY;
    const shooter::render::DevPanelLayout layout =
        shooter::render::computeDevPanelLayout(hud_css_w, hud_css_h);

    if (layout.btn_close.contains(px, py)) {
      setDevPanelOpen(false);
      return;
    }
    if (layout.btn_god_mode.contains(px, py)) {
      dev_state.god_mode = !dev_state.god_mode;
      hud_state.pushKillFeed(dev_state.god_mode ? "[DEV] GOD MODE: ON" : "[DEV] GOD MODE: OFF");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_enemy_esp.contains(px, py)) {
      dev_state.enemy_esp = !dev_state.enemy_esp;
      hud_state.pushKillFeed(dev_state.enemy_esp ? "[DEV] ENEMY ESP: ON" : "[DEV] ENEMY ESP: OFF");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_third_person.contains(px, py)) {
      dev_state.third_person = !dev_state.third_person;
      hud_state.pushKillFeed(dev_state.third_person ? "[DEV] CAMERA: 3RD PERSON"
                                                    : "[DEV] CAMERA: 1ST PERSON");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_orbit_cam.contains(px, py)) {
      dev_state.free_orbit_cam = !dev_state.free_orbit_cam;
      if (dev_state.free_orbit_cam && !dev_state.third_person) {
        dev_state.third_person = true;
      }
      hud_state.pushKillFeed(dev_state.free_orbit_cam ? "[DEV] 360 FREE-ORBIT: ON"
                                                      : "[DEV] 360 FREE-ORBIT: OFF");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_test_pickup.contains(px, py)) {
      static const std::uint16_t kPreviewIds[] = {6u, 5u, 1u, 7u};
      static std::size_t kPreviewIdx = 0;
      const std::uint16_t wid = kPreviewIds[kPreviewIdx % 4u];
      ++kPreviewIdx;
      (void)action_anim.startSyntheticPickupPreview(
          currentLocalPlayerPos(), static_cast<double>(yaw_rad), wid);
      hud_state.pushKillFeed(std::string("[ANIM] PICKUP PREVIEW: ") + weaponDisplayName(wid));
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_test_vault.contains(px, py)) {
      (void)action_anim.startSyntheticVaultPreview(
          currentLocalPlayerPos(), static_cast<double>(yaw_rad));
      hud_state.pushKillFeed("[ANIM] SYNTHETIC VAULT PREVIEW");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_spawn_weapon.contains(px, py)) {
      dropDevGroundWeaponAhead();
      return;
    }
    if (layout.btn_slow_mo.contains(px, py)) {
      if (dev_state.time_scale > 0.75) {
        dev_state.time_scale = 0.5;
      } else if (dev_state.time_scale > 0.35) {
        dev_state.time_scale = 0.25;
      } else {
        dev_state.time_scale = 1.0;
      }
      char buf[48];
      std::snprintf(buf, sizeof(buf), "[DEV] TIME SCALE: %.2fx", dev_state.time_scale);
      hud_state.pushKillFeed(buf);
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_mount_back_left.contains(px, py)) {
      dev_state.third_person = true;
      mount_loadout.setPrimaryHolsterSlot(shooter::gameplay::WeaponMountSlot::BackLeft);
      hud_state.pushKillFeed("[DEV] HOLSTER MOUNT: BACK LEFT (3P)");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_mount_back_right.contains(px, py)) {
      dev_state.third_person = true;
      mount_loadout.setPrimaryHolsterSlot(shooter::gameplay::WeaponMountSlot::BackRight);
      hud_state.pushKillFeed("[DEV] HOLSTER MOUNT: BACK RIGHT (3P)");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_mount_pack_side.contains(px, py)) {
      dev_state.third_person = true;
      mount_loadout.setPrimaryHolsterSlot(shooter::gameplay::WeaponMountSlot::BackpackSide);
      hud_state.pushKillFeed("[DEV] HOLSTER MOUNT: PACK SIDE (3P)");
      playSfxTone("ui_click");
      return;
    }
    if (layout.btn_mount_chest.contains(px, py)) {
      dev_state.third_person = true;
      mount_loadout.setPrimaryHolsterSlot(shooter::gameplay::WeaponMountSlot::ChestRig);
      hud_state.pushKillFeed("[DEV] HOLSTER MOUNT: CHEST RIG (3P)");
      playSfxTone("ui_click");
      return;
    }
    // Clicking outside the docked panel closes it and resumes play with a fresh pointer lock.
    if (!layout.panel.contains(px, py)) {
      setDevPanelOpen(false);
      if (fs::dom::pointerLockElement() != canvas) {
        canvas.requestPointerLock();
      }
    }
  }

  void triggerPlayerRespawn(std::uint32_t beacon_id = 0) {
    if (!hud_state.player_dead) {
      return;
    }
    if (!isWsLive()) {
      if (auto* slot = findLocalServerSlotMut()) {
        slot->character.alive = true;
        slot->character.health = 100.0f;
        slot->character.armor = 50.0f;
        slot->character.velocity = {};
        slot->character.grounded = true;
        std::string msg;
        const std::uint32_t target_beacon =
            (beacon_id != 0u) ? beacon_id : safe_camp_beacon_id;
        (void)respawn.respawnAtBeacon(local_player_id, target_beacon, server,
                                      &wallet_credits, 3.0, &msg);
        saveWalletPersistence();
        const auto* respawned = server.findPlayer(local_player_id);
        if (respawned != nullptr) {
          const shooter::Vec3 p = respawned->character.position;
          player_spawn_pos = p;
          yaw_rad = respawned->character.yaw_rad;
          pitch_rad = 0.0f;
          client.init(local_player_id, p);
          client.applyServerSnapshot(server.buildSnapshotFor(local_player_id), bvh);
        }
      }
    } else if (ws_client) {
      ws_consumable_initialized = false;
      ws_hazard_health_debt = 0.0f;
    }
    respawn_timer_s = 0.0;
    hud_state.player_dead = false;
    awaiting_ally_revive = false;
    ally_revive_window_s = 0.0;
    was_local_alive = true;
    syncStep8UiLists();
    hud_state.pushKillFeed("[SAFE ZONE] RESPAWNED (3S SPAWN GRACE)");
    playSfxTone("ui_click");
  }

  /**
   * Step 16: modal geometry owned here, because the 8-tab strip (7 Step-13 tabs
   * plus [BESTIARY]) is re-tiled with one extra chip and the codex page adds its
   * own seven mob rows and the SELL ALL TROPHIES action.
   */
  struct Step16ModalRects {
    std::array<shooter::render::HudRect, 8> tabs{};
    std::array<shooter::render::HudRect, 7> rows{};
    shooter::render::HudRect sell_trophies{};
    // Step 18: the codex paints two lanes - ANOMALOUS MOBS and NATURAL WILDLIFE.
    shooter::render::HudRect mob_section{};
    shooter::render::HudRect wildlife_section{};
    std::vector<shooter::render::HudRect> mob_rows;
    std::vector<shooter::render::HudRect> wildlife_rows;
    std::size_t mob_row_count = 7u;
    std::size_t wildlife_row_count = 8u;
    double section_header_h = 12.0;
  };

  Step16ModalRects step16ModalRects(
      const shooter::render::InventoryModalLayout& layout) const {
    Step16ModalRects out{};
    const double strip_x = layout.tab_backpack.x;
    const double strip_right = layout.tab_market.x + layout.tab_market.w;
    const double strip_w = std::max(80.0, strip_right - strip_x);
    const double tab_y = layout.tab_backpack.y;
    const double tab_h = layout.tab_backpack.h;
    const double gap = std::clamp((strip_w / 7.0) * 0.010, 3.0, 5.0);
    const double tab_w = std::max(1.0, (strip_w - gap * 7.0) / 8.0);
    for (int i = 0; i < 8; ++i) {
      out.tabs[static_cast<std::size_t>(i)] = shooter::render::HudRect{
          strip_x + static_cast<double>(i) * (tab_w + gap), tab_y, tab_w, tab_h};
    }

    const shooter::render::HudRect& g0 = layout.grid_cells[0];
    const shooter::render::HudRect& g19 = layout.grid_cells[19];
    const double left = g0.x;
    const double width = std::max(60.0, (g19.x + g19.w) - g0.x);
    const double top = g0.y;
    const double bottom = g19.y + g19.h;
    const double sell_h = std::clamp((bottom - top) * 0.10, 20.0, 28.0);
    const double row_gap = 3.0;
    const double section_header_h = 12.0;
    const double col_gap = 10.0;

    // Step 18: the codex now carries BOTH lanes. Above 430 px the two sections sit
    // side by side (7 anomalous mobs | 8 forest species); below that they stack, so
    // all 15 rows stay legible without ever truncating a name or a counter.
    const bool two_columns = width >= 430.0;
    if (two_columns) {
      const double lane_w = std::max(60.0, (width - col_gap) * 0.5);
      const double lane_h = std::max(40.0, (bottom - top) - sell_h - 8.0);
      out.mob_section = shooter::render::HudRect{left, top, lane_w, lane_h};
      out.wildlife_section =
          shooter::render::HudRect{left + lane_w + col_gap, top, lane_w, lane_h};
    } else {
      const double stacked_h = std::max(40.0, (bottom - top) - sell_h - 8.0);
      const double half_h = std::max(34.0, (stacked_h - 6.0) * 0.5);
      out.mob_section = shooter::render::HudRect{left, top, width, half_h};
      out.wildlife_section =
          shooter::render::HudRect{left, top + half_h + 6.0, width, half_h};
    }
    out.section_header_h = section_header_h;

    auto tileRows = [&](const shooter::render::HudRect& section,
                        std::size_t count,
                        std::size_t max_slots) {
      std::vector<shooter::render::HudRect> rows;
      if (count == 0u) {
        return rows;
      }
      const std::size_t slots = std::min<std::size_t>(count, max_slots);
      const double rows_top = section.y + section_header_h + 3.0;
      const double avail = std::max(20.0, (section.y + section.h) - rows_top);
      const double usable = avail - row_gap * static_cast<double>(slots > 0u ? slots - 1u : 0u);
      const double row_h = std::max(11.0, std::min(24.0, usable / static_cast<double>(slots)));
      for (std::size_t i = 0; i < slots; ++i) {
        rows.push_back(shooter::render::HudRect{
            section.x, rows_top + static_cast<double>(i) * (row_h + row_gap),
            section.w, row_h});
      }
      return rows;
    };
    out.mob_rows = tileRows(out.mob_section, out.mob_row_count, 7u);
    out.wildlife_rows = tileRows(out.wildlife_section, out.wildlife_row_count, 8u);

    // Legacy `rows` view stays populated so every pre-Step-18 hit-test still works.
    for (std::size_t i = 0; i < out.mob_rows.size() && i < 7u; ++i) {
      out.rows[i] = out.mob_rows[i];
    }
    out.sell_trophies = shooter::render::HudRect{
        left, bottom - sell_h, width, sell_h};
    return out;
  }

  /**
   * Step 16: the Squad Lobby mode strip grows from four chips to five so the new
   * LAIR PURGE mode is clickable. Re-tiles the strip horizontally so the hit rects
   * always match what `drawStep15Hud` paints.
   */
  struct Step16LobbyModeRects {
    std::array<shooter::render::HudRect, 5> buttons{};
  };

  Step16LobbyModeRects step16LobbyModeRects(
      const shooter::render::LobbyScoreboardLayout& layout) const {
    Step16LobbyModeRects out{};
    const shooter::render::HudRect& first = layout.btn_mode[0];
    const shooter::render::HudRect& last = layout.btn_mode[3];
    const double strip_w = std::max(80.0, (last.x + last.w) - first.x);
    const double gap = std::clamp(strip_w * 0.008, 3.0, 7.0);
    const double btn_w = std::max(1.0, (strip_w - gap * 4.0) / 5.0);
    for (int i = 0; i < 5; ++i) {
      out.buttons[static_cast<std::size_t>(i)] = shooter::render::HudRect{
          first.x + static_cast<double>(i) * (btn_w + gap), first.y, btn_w, first.h};
    }
    return out;
  }

  /**
   * Step 17/18: right-column instrument stack.
   *
   * The Step-17 biome pill and the Step-18 wind/hunting strip are docked directly
   * beneath the `TACTICAL RADAR` box, and the ALPHA-2 squad card is pushed below
   * both of them. Every frame resolves the same top-to-bottom lane so nothing ever
   * overlaps regardless of how many of the optional rows are live.
   */
  struct RightColumnLane {
    double radar_top = 0.0;
    double radar_bottom = 0.0;
    double biome_top = 0.0;
    double biome_h = 0.0;
    double wildlife_top = 0.0;
    double wildlife_h = 0.0;
    double dungeon_top = 0.0;
    double dungeon_h = 0.0;
    double squad_top = 0.0;
    double width = 164.0;
    double x = 0.0;
  };

  [[nodiscard]] RightColumnLane resolveRightColumnLane(int w, int h) const {
    RightColumnLane lane{};
    const bool narrow = (w < 920);
    const bool compact = (narrow || h < 520);
    const double rw = compact ? 132.0 : 164.0;
    const double rx = std::max(8.0, static_cast<double>(w) - rw - 14.0);
    // Identical geometry to `drawTacticalRadar`, so the lanes cannot drift apart.
    const double ry = narrow ? 94.0 : 58.0;
    const double map_size = rw - 16.0;
    const double radar_h = 22.0 + map_size + 22.0;

    lane.x = rx;
    lane.width = rw;
    lane.radar_top = ry;
    lane.radar_bottom = ry + radar_h;

    constexpr double kPillGap = 4.0;
    double cursor = lane.radar_bottom + kPillGap;
    lane.biome_top = cursor;
    lane.biome_h = hud_state.biome_hud_active ? 34.0 : 0.0;
    if (lane.biome_h > 0.0) {
      cursor += lane.biome_h + kPillGap;
    }
    lane.wildlife_top = cursor;
    lane.wildlife_h = hud_state.wildlife_hud_active ? wildlifeStripHeight() : 0.0;
    if (lane.wildlife_h > 0.0) {
      cursor += lane.wildlife_h + kPillGap;
    }
    lane.dungeon_top = cursor;
    lane.dungeon_h = hud_state.dungeon_hud_active ? 50.0 : 0.0;
    if (lane.dungeon_h > 0.0) {
      cursor += lane.dungeon_h + kPillGap;
    }
    lane.squad_top = cursor;
    return lane;
  }

  /**
   * Step 18: the wind/hunting strip grows one 10 px row per live summary (the bag
   * weight / value line and the ghillie timer), so no row is ever squeezed against
   * another and the ALPHA-2 card below always slides clear.
   */
  [[nodiscard]] double wildlifeStripHeight() const {
    double h = 30.0;
    if (hud_state.hunting_trophies_carried > 0u) {
      h += 10.0;
    }
    if (hud_state.ghillie_buff_s > 0.0) {
      h += 10.0;
    }
    return h;
  }

  /**
   * Step 16 BESTIARY page: all 7 mob archetypes with discovery/scanned state, kill
   * count, trophy stock and value, weakpoint and counterplay, plus the clickable
   * SELL ALL TROPHIES action and the mode/status footer. Step 18 extends the page to
   * a second NATURAL WILDLIFE lane so all 7 anomalous mobs and all 8 forest species
   * are readable at once.
   */
  void drawStep16BestiaryPage(fs::Ctx2D& g,
                              const shooter::render::InventoryModalLayout& layout) {
    // Self-sufficient: the codex rows are rebuilt on the frame they are painted.
    refreshStep16BestiaryRows();
    const Step16ModalRects rects = step16ModalRects(layout);
    const double fw = static_cast<double>(hud_css_w);
    const double left = rects.sell_trophies.x;
    const double width = rects.sell_trophies.w;
    const double top = rects.mob_section.y;

    g.textAlign("left");
    g.textBaseline("middle");
    g.font("700 9.5px ui-monospace, monospace");
    g.fillStyle("rgba(232, 176, 244, 0.96)");
    g.fillText("CODEX // MOBS + WILDLIFE", left, top - 6.0, width * 0.44);
    g.textAlign("right");
    g.fillStyle("rgba(196, 208, 188, 0.92)");
    char status[128];
    std::snprintf(status,
                  sizeof(status),
                  "MOBS %u | WILDLIFE %u | LIVE %zu/%zu | TROPHIES %u",
                  static_cast<unsigned>(rects.mob_rows.size()),
                  static_cast<unsigned>(rects.wildlife_rows.size()),
                  hud_state.alive_mob_count,
                  hud_state.alive_wildlife_count,
                  static_cast<unsigned>(hud_state.total_mob_trophies));
    g.fillText(status, left + width, top - 6.0, width * 0.54);
    g.textAlign("left");

    // One shared lane painter: header chip plus one row per species. The mob lane
    // keeps the Step-16 magenta identity, the wildlife lane the Step-18 green so the
    // two codex sections are instantly tellable apart.
    auto drawSection = [&](const shooter::render::HudRect& section,
                           const std::vector<shooter::render::HudRect>& row_rects,
                           const std::vector<shooter::render::HudBestiaryRow>& rows,
                           const std::string& header,
                           bool wildlife_lane) {
      if (section.w <= 0.0 || section.h <= 0.0) {
        return;
      }
      const int hr = wildlife_lane ? 132 : 206;
      const int hg = wildlife_lane ? 204 : 150;
      const int hb = wildlife_lane ? 128 : 246;

      g.fillStyle(rgbaCss(hr, hg, hb, 0.16));
      g.beginPath();
      g.roundRect(section.x, section.y, section.w, rects.section_header_h, 3.0);
      g.fill();
      g.strokeStyle(rgbaCss(hr, hg, hb, 0.66));
      g.lineWidth(0.9);
      g.beginPath();
      g.roundRect(section.x, section.y, section.w, rects.section_header_h, 3.0);
      g.stroke();
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(hr, hg, hb, 0.99));
      g.fillText(header, section.x + section.w * 0.5,
                 section.y + rects.section_header_h * 0.5 + 0.5,
                 section.w - 8.0);
      g.textAlign("left");

      for (std::size_t i = 0; i < row_rects.size() && i < rows.size(); ++i) {
        const shooter::render::HudBestiaryRow& row = rows[i];
        const shooter::render::HudRect& r = row_rects[i];
        const bool known = row.discovered || row.scanned;
        int cr = wildlife_lane ? 132 : 236;
        int cg = wildlife_lane ? 204 : 132;
        int cb = wildlife_lane ? 128 : 244;
        if (!known) {
          cr = 118;
          cg = 126;
          cb = 118;
        } else if (row.scanned) {
          cr = 98;
          cg = 226;
          cb = 138;
        }

        g.fillStyle(rgbaCss(cr, cg, cb, known ? 0.15 : 0.05));
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 3.5);
        g.fill();
        g.strokeStyle(rgbaCss(cr, cg, cb, known ? 0.82 : 0.30));
        g.lineWidth(known ? 1.2 : 0.9);
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 3.5);
        g.stroke();

        // Species name (or the untracked placeholder) on the left.
        g.font(r.h >= 16.0 ? "700 8.5px ui-monospace, monospace"
                           : "700 7.5px ui-monospace, monospace");
        g.fillStyle(rgbaCss(std::min(255, cr + 22),
                            std::min(255, cg + 22),
                            std::min(255, cb + 16),
                            0.98));
        const std::string name_lbl =
            row.name.empty()
                ? ((wildlife_lane ? "UNTRACKED SPECIES" : "UNKNOWN SPECIMEN"))
                : (known ? row.name
                         : (wildlife_lane ? "UNTRACKED SPECIES" : "UNKNOWN SPECIMEN"));
        g.fillText(fitTextLabel(name_lbl, 22u), r.x + 6.0,
                   r.y + r.h * 0.5 + 0.5, r.w * 0.56);

        // Kills / harvests / trophy value tail on the right.
        char stat_buf[64];
        std::snprintf(stat_buf,
                      sizeof(stat_buf),
                      "K%u x%u %ucr",
                      static_cast<unsigned>(row.kills),
                      static_cast<unsigned>(row.trophy_count),
                      static_cast<unsigned>(row.trophy_credits));
        g.font("700 7px ui-monospace, monospace");
        g.textAlign("right");
        g.fillStyle(rgbaCss(cr, cg, cb, 0.96));
        g.fillText(stat_buf, r.x + r.w - 6.0, r.y + r.h * 0.5 + 0.5, r.w * 0.40);
        g.textAlign("left");
      }

      if (row_rects.empty()) {
        g.font("700 8px ui-monospace, monospace");
        g.textAlign("center");
        g.fillStyle(rgbaCss(hr, hg, hb, 0.84));
        g.fillText(wildlife_lane ? "NO SPECIES LOGGED - OPEN THE WORLD BIOME MAP"
                                 : "NO SPECIMENS LOGGED - HUNT A MOB LAIR",
                   section.x + section.w * 0.5,
                   section.y + section.h * 0.5 + 6.0,
                   section.w - 10.0);
        g.textAlign("left");
      }
    };

    char mob_header[48];
    std::snprintf(mob_header, sizeof(mob_header), "ANOMALOUS MOBS (%u)",
                  static_cast<unsigned>(rects.mob_rows.size()));
    char wild_header[48];
    std::snprintf(wild_header, sizeof(wild_header), "NATURAL WILDLIFE (%u)",
                  static_cast<unsigned>(rects.wildlife_rows.size()));

    drawSection(rects.mob_section, rects.mob_rows, hud_state.bestiary_rows,
                mob_header, false);
    drawSection(rects.wildlife_section, rects.wildlife_rows,
                hud_state.wildlife_codex_rows, wild_header, true);

    // Clickable SELL ALL TROPHIES action.
    const shooter::render::HudRect& sell = rects.sell_trophies;
    const bool has_stock = (hud_state.total_mob_trophies > 0u);
    g.fillStyle(has_stock ? "rgba(72, 44, 96, 0.90)" : "rgba(28, 30, 28, 0.72)");
    g.beginPath();
    g.roundRect(sell.x, sell.y, sell.w, sell.h, 4.0);
    g.fill();
    g.strokeStyle(has_stock ? "rgba(228, 150, 244, 0.94)"
                            : "rgba(104, 112, 100, 0.40)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(sell.x, sell.y, sell.w, sell.h, 4.0);
    g.stroke();
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle(has_stock ? "rgba(250, 224, 252, 0.99)"
                          : "rgba(150, 158, 148, 0.82)");
    // Bag value covers the mob trophy vault only; the wildlife haul is traded at the
    // Village butcher through the `[E]` hunting prompt instead.
    std::uint32_t bag_value = 0u;
    for (const auto& row : hud_state.bestiary_rows) {
      bag_value += static_cast<std::uint32_t>(row.trophy_count) * row.trophy_credits;
    }
    g.fillText("SELL ALL TROPHIES [" + std::to_string(hud_state.total_mob_trophies) +
                   "]  +" + std::to_string(bag_value) + " CR",
               sell.x + sell.w * 0.5, sell.y + sell.h * 0.5 + 0.5, sell.w - 10.0);
    g.textAlign("left");

    // Codex footer hint.
    g.font("600 9px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(166, 180, 154, 0.92)");
    const std::string footer =
        "9 BINOS / 0 DRONE SCAN MOBS + WILDLIFE  |  [E] FIELD-DRESS  |  "
        "PSY-BLOCKER " + std::to_string(static_cast<int>(std::lround(hud_state.psy_blocker_s))) +
        "S  ANTI-SHOCK " +
        std::to_string(static_cast<int>(std::lround(hud_state.anti_shock_s))) + "S";
    g.fillText(footer,
               left + width * 0.5,
               layout.modal.y + layout.modal.h - 14.0,
               std::max(120.0, std::min(width, fw - 40.0)));
    g.textAlign("left");
  }

  void handleInventoryPointerDown(const fs::dom::Event& ev) {
    if (!hud_state.inventory_open) {
      return;
    }
    const double px = ev.clientX;
    const double py = ev.clientY;
    const shooter::render::InventoryModalLayout layout =
        shooter::render::computeInventoryModalLayout(hud_css_w, hud_css_h);

    if (layout.close_button.contains(px, py)) {
      setInventoryOpen(false);
      return;
    }
    // Step 16: the header strip is re-tiled into 8 chips, so hit-testing walks the
    // same 8 rects that `drawInventoryOverlay` fills (BACKPACK..CRAFT/MKT, BESTIARY).
    const Step16ModalRects step16_layout = step16ModalRects(layout);
    for (int i = 0; i < 8; ++i) {
      if (!step16_layout.tabs[static_cast<std::size_t>(i)].contains(px, py)) {
        continue;
      }
      hud_state.inventory_tab = i;
      if (i == 5 || i == 6) {
        refreshStep13UiLists();
      }
      if (i == 7) {
        refreshStep16BestiaryRows();
        hud_state.pushKillFeed("[BESTIARY] MOB CODEX & TROPHY VAULT");
      }
      playSfxTone("ui_click");
      return;
    }
    if (hud_state.inventory_tab == 7) {
      if (step16_layout.sell_trophies.contains(px, py)) {
        sellAllMobTrophies();
        return;
      }
      // Step 18: both codex lanes are clickable. A wildlife row reports its harvest
      // count and trophy value, a mob row its kill count and weakpoint hint.
      for (std::size_t i = 0; i < step16_layout.wildlife_rows.size(); ++i) {
        if (!step16_layout.wildlife_rows[i].contains(px, py)) {
          continue;
        }
        refreshStep16BestiaryRows();
        if (i < hud_state.wildlife_codex_rows.size()) {
          const auto& row = hud_state.wildlife_codex_rows[i];
          hud_state.pushKillFeed("[WILDLIFE] " + row.name + " (" +
                                 std::to_string(row.trophy_count) + " HARVEST / " +
                                 std::to_string(row.kills) + "K) " +
                                 row.counterplay_hint);
        }
        playSfxTone("ui_click");
        return;
      }
      for (std::size_t i = 0; i < step16_layout.mob_rows.size(); ++i) {
        if (!step16_layout.mob_rows[i].contains(px, py)) {
          continue;
        }
        refreshStep16BestiaryRows();
        if (i < hud_state.bestiary_rows.size()) {
          const auto& row = hud_state.bestiary_rows[i];
          hud_state.pushKillFeed("[BESTIARY] " + row.name + " (" +
                                 std::to_string(row.kills) + "K) WEAK: " +
                                 row.weakpoint_hint);
        }
        playSfxTone("ui_click");
        return;
      }
      // The codex page paints no grid, footer or utility buttons, so nothing else on
      // this tab may activate a hidden Step-8 action underneath.
      return;
    }
    if (layout.btn_clean_weapon.contains(px, py)) {
      if (auto* slot = findLocalServerSlotMut()) {
        shooter::weapons::WeaponState& wp =
            (slot->active_slot == 0) ? slot->primary_weapon : slot->secondary_weapon;
        const auto res = gunsmith.fieldCleanWeapon(wp, wallet_credits);
        saveWalletPersistence();
        syncStep8UiLists();
        hud_state.pushKillFeed(res.ok ? ("[GUNSMITH] " + res.message)
                                      : "[GUNSMITH] FIELD CLEAN FAILED");
        playSfxTone("ui_click");
      }
      return;
    }
    if (layout.btn_repair_weapon.contains(px, py)) {
      if (auto* slot = findLocalServerSlotMut()) {
        shooter::weapons::WeaponState& wp =
            (slot->active_slot == 0) ? slot->primary_weapon : slot->secondary_weapon;
        const auto res = gunsmith.fullRepairAtBench(wp, hud_state.in_safe_zone, wallet_credits);
        saveWalletPersistence();
        syncStep8UiLists();
        hud_state.pushKillFeed(res.ok ? ("[GUNSMITH] " + res.message)
                                      : "[GUNSMITH] REPAIR REQUIRES SAFE ZONE & CREDITS");
        playSfxTone("ui_click");
      }
      return;
    }
    if (layout.btn_insure_gear.contains(px, py)) {
      std::uint32_t cost = 0;
      const std::uint32_t val = std::max<std::uint32_t>(100u, player_inventory.backpackValue());
      if (respawn.purchaseGearInsurance(local_player_id, val, wallet_credits, &cost)) {
        saveWalletPersistence();
        syncStep8UiLists();
        hud_state.pushKillFeed("[MAIL] GEAR INSURED (" + std::to_string(cost) + " CR)");
        playSfxTone("ui_click");
      } else {
        hud_state.pushKillFeed("[MAIL] INSURANCE FAILED (NEED CREDITS)");
      }
      return;
    }
    if (layout.btn_send_parcel.contains(px, py)) {
      std::vector<shooter::gameplay::LootItem> items;
      if (!player_inventory.backpack.empty()) {
        items.push_back(player_inventory.backpack.back());
        player_inventory.backpack.pop_back();
      } else {
        shooter::gameplay::LootItem ration{};
        ration.item_id = 900;
        ration.kind = shooter::gameplay::LootItemKind::Medkit;
        ration.quantity = 1;
        ration.value_credits = 50;
        ration.label = "FIELD RATION";
        items.push_back(ration);
      }
      std::string err;
      const std::uint32_t pid = mail_box.sendParcel(
          player_callsign, player_callsign, "FIELD PARCEL",
          std::move(items), 0u, 0u, wallet_credits, sim_time_s, 3600.0, &err);
      if (pid != 0u) {
        saveWalletPersistence();
        syncStep8UiLists();
        hud_state.pushKillFeed("[MAIL] SENT PARCEL #" + std::to_string(pid) +
                               " (-" + std::to_string(shooter::gameplay::ParcelMailBox::kBasePostageCredits +
                                                    shooter::gameplay::ParcelMailBox::kPerItemPostageCredits) +
                               " CR POSTAGE)");
        playSfxTone("ui_click");
      } else {
        hud_state.pushKillFeed(err.empty() ? "[MAIL] SEND FAILED" : ("[MAIL] " + err));
      }
      return;
    }
    for (int i = 0; i < 20; ++i) {
      if (layout.grid_cells[i].contains(px, py)) {
        if (ev.button == 0) {
          activateInventoryCell(static_cast<std::size_t>(i));
        } else if (ev.button == 2) {
          if (hud_state.inventory_tab == 0) {
            dropBackpackCellToWorld(static_cast<std::size_t>(i));
          } else if (hud_state.inventory_tab == 1) {
            dropStashCellToWorld(static_cast<std::size_t>(i));
          } else if (hud_state.inventory_tab == 6) {
            sellPartsOnFleaMarket();
          }
        }
        return;
      }
    }
  }

  void attachInputHandlers() {
    auto on_keydown = [this](fs::dom::Event& ev) {
      if (isTextInputFocused()) {
        return;
      }
      unlockAudio();
      action_map.feedKey(ev.code, true);
      if (!ev.repeat) {
        // Step 10 dev hotkeys: F1 / Backquote dev panel, F5 third person, KeyF pickup, Space vault.
        if (ev.code == "F1" || ev.code == "Backquote") {
          setDevPanelOpen(!dev_state.panel_open);
          ev.preventDefault();
          return;
        }
        if (ev.code == "F2") {
          setGunsmithOpen(!gunsmith_inspect.active);
          ev.preventDefault();
          return;
        }
        if (ev.code == "F3") {
          setMapEditorOpen(!map_editor.isEnabled());
          ev.preventDefault();
          return;
        }
        if (ev.code == "F5") {
          dev_state.third_person = !dev_state.third_person;
          hud_state.pushKillFeed(dev_state.third_person ? "[DEV] CAMERA: 3RD PERSON"
                                                        : "[DEV] CAMERA: 1ST PERSON");
          ev.preventDefault();
          return;
        }
        if (ev.code == "F6") {
          toggleWeather();
          ev.preventDefault();
          return;
        }
        if (ev.code == "F7") {
          toggleGasMask();
          ev.preventDefault();
          return;
        }
        // Step 12: F4 cycles Post-FX tiers, F8 triggers a dynamic raid event.
        if (ev.code == "F4") {
          cyclePostFx();
          ev.preventDefault();
          return;
        }
        if (ev.code == "F8") {
          triggerRaidEvent();
          ev.preventDefault();
          return;
        }
        // Step 13: F9 Thermal Vision, F10 3D Replay/Killcam viewer,
        // F11 Raid Contract (Shift+F11 Killhouse time trial).
        if (ev.code == "F9") {
          toggleThermalVision();
          ev.preventDefault();
          return;
        }
        if (ev.code == "F10") {
          toggleReplayViewer();
          ev.preventDefault();
          return;
        }
        if (ev.code == "F11") {
          if (ev.shiftKey) {
            startKillhouseTrial();
          } else {
            startRaidContract();
          }
          ev.preventDefault();
          return;
        }
        // Step 17: F1..F12 are all taken, so `Home` cycles the four seasons on the
        // open-world biome map (spring -> summer -> autumn -> winter -> spring).
        if (ev.code == "Home") {
          if (is_biome_world_map) {
            cycleBiomeSeason();
          } else if (is_dungeon_map && dungeon_sys.isActive()) {
            cycleDungeonDifficultyTier();
          } else {
            hud_state.pushKillFeed("[MODE] OPEN ?map=world (SEASONS) OR ?map=dungeon (MUTATOR TIER)");
          }
          ev.preventDefault();
          return;
        }
        // Step 19: End enters/descends the Subterranean Dungeon; Insert toggles
        // Tactical Build Mode; PageUp/PageDown cycles the 5 buildables; Enter places.
        if (ev.code == "End") {
          (void)enterOrDescendDungeon();
          ev.preventDefault();
          return;
        }
        if (ev.code == "Insert") {
          (void)toggleDungeonBuildMode();
          ev.preventDefault();
          return;
        }
        if (!replay_open && is_dungeon_map && dungeon_sys.buildModeActive()) {
          if (ev.code == "PageUp") {
            cycleDungeonBuildable(1);
            ev.preventDefault();
            return;
          }
          if (ev.code == "PageDown") {
            cycleDungeonBuildable(-1);
            ev.preventDefault();
            return;
          }
          if (ev.code == "Enter" || ev.code == "NumpadEnter") {
            (void)placeDungeonSelectedStructure();
            ev.preventDefault();
            return;
          }
        }
        // Step 13: Backslash / Slash raises the Commo-Rose radial squad orders.
        if (ev.code == "Backslash" || ev.code == "Slash" || ev.code == "NumpadDivide") {
          toggleCommoRose();
          ev.preventDefault();
          return;
        }
        // Step 13: Minus places a laser tripwire mine, Equal plants or fires C4.
        if (ev.code == "Minus" || ev.code == "NumpadSubtract") {
          placeTripwireMine();
          ev.preventDefault();
          return;
        }
        if (ev.code == "Equal" || ev.code == "NumpadAdd") {
          plantOrDetonateC4();
          ev.preventDefault();
          return;
        }
        // Step 13: an open replay session owns Space / braces / V / B.
        if (replay_open) {
          if (ev.code == "Space") {
            replay_playback.togglePlaying();
            playSfxTone("ui_click");
            ev.preventDefault();
            return;
          }
          if (ev.code == "BracketLeft" || ev.code == "PageDown") {
            replay_playback.stepSeconds(-3.0);
            playSfxTone("ui_click");
            ev.preventDefault();
            return;
          }
          if (ev.code == "BracketRight" || ev.code == "PageUp") {
            replay_playback.stepSeconds(3.0);
            playSfxTone("ui_click");
            ev.preventDefault();
            return;
          }
          if (ev.code == "KeyV") {
            replay_playback.cycleCameraMode();
            if (replay_playback.cameraMode() == fs::replay::ReplayCameraMode::FreeCam) {
              replay_playback.snapFreeCamToSubject(6.0, 3.0);
            }
            hud_state.pushKillFeed(std::string("[REPLAY] CAMERA: ") +
                                   fs::replay::replayCameraModeName(
                                       replay_playback.cameraMode()));
            playSfxTone("ui_click");
            ev.preventDefault();
            return;
          }
          if (ev.code == "KeyB") {
            replay_playback.cycleSpeed();
            char speed_buf[48];
            std::snprintf(speed_buf, sizeof(speed_buf), "[REPLAY] SPEED: %.2fx",
                          replay_playback.speed());
            hud_state.pushKillFeed(speed_buf);
            playSfxTone("ui_click");
            ev.preventDefault();
            return;
          }
        }
        // Step 13 + Step 15: the Commo-Rose owns 1..6 for instant ALPHA-2 orders.
        if (commo_rose_open) {
          const bool digit_code = (ev.code.size() == 6u &&
                                   ev.code.rfind("Digit", 0) == 0);
          const bool numpad_code = (ev.code.size() == 7u &&
                                    ev.code.rfind("Numpad", 0) == 0);
          if (digit_code || numpad_code) {
            const int order_index = ev.code.back() - '1';
            if (order_index >= 0 && order_index <= 5) {
              issueSquadOrder(order_index);
              ev.preventDefault();
              return;
            }
          }
        }
        // Step 15: Quote (`'`) toggles the Squad Lobby & Live Scoreboard overlay.
        if (ev.code == "Quote" || ev.code == "IntlBackslash") {
          toggleLobbyScoreboard();
          ev.preventDefault();
          return;
        }
        // Step 12: Q holds Lean Left; E tap interacts, E hold (>0.16 s) leans right.
        if (ev.code == "KeyQ") {
          lean_left_key = true;
          ev.preventDefault();
          return;
        }
        if (ev.code == "KeyE") {
          // Step 15: Shift+E executes a violent Door Kick Breach.
          if (ev.shiftKey) {
            executeDoorKickBreach();
            ev.preventDefault();
            return;
          }
          e_key_down = true;
          e_key_down_time_s = sim_time_s;
          e_lean_hold_s = 0.0;
          ev.preventDefault();
          return;
        }
        // Step 12: Period toggles Prone; a second Control tap within 0.32 s does too.
        if (ev.code == "Period" || ev.code == "NumpadDecimal") {
          shooter::CharacterProxyState ch = currentCharacterCopy();
          if (tactical_move.toggleProne(ch, bvh)) {
            const bool prone_now = tactical_move.state().prone_active;
            hud_state.pushKillFeed(prone_now ? "[MOVE] PRONE" : "[MOVE] STOOD UP");
            if (auto* slot = findLocalServerSlotMut()) {
              slot->character.stance = ch.stance;
            }
            playSfxTone("ui_click");
          } else {
            hud_state.pushKillFeed("[MOVE] NOT ENOUGH HEADROOM TO PRONE");
          }
          ev.preventDefault();
          return;
        }
        if (ev.code == "ControlLeft" || ev.code == "ControlRight") {
          if ((sim_time_s - ctrl_tap_time_s) < 0.32) {
            shooter::CharacterProxyState ch = currentCharacterCopy();
            if (tactical_move.toggleProne(ch, bvh)) {
              const bool prone_now = tactical_move.state().prone_active;
              hud_state.pushKillFeed(prone_now ? "[MOVE] PRONE" : "[MOVE] STOOD UP");
              if (auto* slot = findLocalServerSlotMut()) {
                slot->character.stance = ch.stance;
              }
            }
            ctrl_tap_time_s = -10.0;
            ev.preventDefault();
            return;
          }
          ctrl_tap_time_s = sim_time_s;
        }
        // Step 14 + Step 12: AltLeft tracks blind-fire hold; short release toggles bipod mount.
        // AltRight / Semicolon still toggle weapon mount immediately.
        if (ev.code == "AltRight" || ev.code == "Semicolon") {
          const shooter::CharacterProxyState ch = currentCharacterCopy();
          if (tactical_move.toggleWeaponMount(ch, bvh)) {
            hud_state.pushKillFeed(tactical_move.state().weapon_mounted
                                       ? "[MOUNT] WEAPON BRACED - RECOIL -65%"
                                       : "[MOUNT] WEAPON LOWERED");
            playSfxTone("ui_click");
          } else {
            hud_state.pushKillFeed("[MOUNT] NO LEDGE OR PARAPET IN REACH");
          }
          ev.preventDefault();
          return;
        }
        if (ev.code == "AltLeft") {
          alt_key_down = true;
          alt_blind_fire_used = false;
          ev.preventDefault();
          return;
        }
        // Step 12: Comma runs the tactile magazine check with a qualitative readout.
        if (ev.code == "Comma") {
          const shooter::weapons::WeaponState ws_now = activeLocalWeaponState();
          const shooter::weapons::WeaponSpec& sp = weaponSpecForId(ws_now.weapon_id);
          tactical_move.startCheckMag(
              ws_now.ammo_in_mag, sp.mag_capacity, ws_now.round_in_chamber);
          mag_check_hold_s = 1.35;
          hud_state.pushKillFeed("[MAG] CHECKING MAGAZINE...");
          ev.preventDefault();
          return;
        }
        if (ev.code == "KeyF") {
          if (const auto* gw = ground_weapons.findNearest(currentLocalPlayerPos(), 2.6)) {
            if (action_anim.startPickupFloorWeapon(*gw)) {
              hud_state.pushKillFeed("[ANIM] PICKING UP " + gw->label);
              suppress_attach_cycle = true;
              ev.preventDefault();
              return;
            }
          }
        }
        if (ev.code == "Space") {
          if (!action_anim.state().isActive()) {
            const shooter::gameplay::VaultProbeResult probe =
                shooter::gameplay::probeVaultAhead(currentLocalPlayerPos(),
                                                   static_cast<double>(yaw_rad),
                                                   bvh);
            if (probe.can_vault && action_anim.startVault(probe)) {
              space_vault_suppress = true;
              hud_state.pushKillFeed("[ANIM] VAULTING FENCE");
              ev.preventDefault();
              return;
            }
          }
        }
        if (ev.code == "ArrowLeft") {
          orbit_key_left = true;
          ev.preventDefault();
          return;
        }
        if (ev.code == "ArrowRight") {
          orbit_key_right = true;
          ev.preventDefault();
          return;
        }
        if (hud_state.player_dead) {
          if (ev.code == "Space" || ev.code == "KeyR") {
            triggerPlayerRespawn(safe_camp_beacon_id);
            ev.preventDefault();
            return;
          }
          if (ev.code == "Digit1") {
            triggerPlayerRespawn(safe_camp_beacon_id);
            ev.preventDefault();
            return;
          }
          if (ev.code == "Digit2") {
            triggerPlayerRespawn(clinic_beacon_id);
            ev.preventDefault();
            return;
          }
          if (ev.code == "Digit3") {
            triggerPlayerRespawn(rally_beacon_id);
            ev.preventDefault();
            return;
          }
        }
        if (ev.code == "KeyR") {
          pending_tap_buttons |= shooter::InputButton::kReload;
        } else if (ev.code == "KeyG") {
          pending_tap_buttons |= shooter::InputButton::kThrowGrenade;
        } else if (ev.code == "KeyB") {
          pending_tap_buttons |= shooter::InputButton::kToggleFireMode;
        } else if (ev.code == "KeyO") {
          applyTimePreset(nextTimePreset(current_time_preset));
        } else if (ev.code == "KeyK") {
          toggleFlashlight();
        } else if (ev.code == "KeyN") {
          // Step 13: Shift+N sits right on the NVG key and toggles FLIR thermal too.
          if (ev.shiftKey) {
            toggleThermalVision();
            ev.preventDefault();
            return;
          }
          toggleNvg();
        } else if (ev.code == "KeyY") {
          cycleAmmoType();
        } else if (ev.code == "KeyU") {
          toggleOptiwandMode();
        } else if (ev.code == "PageDown") {
          const double z = optics_ctrl.adjustZoom(-1);
          char zb[48];
          std::snprintf(zb, sizeof(zb), "[OPTIC] LPVO %.1fx", z);
          hud_state.pushKillFeed(zb);
          playSfxTone("ui_click");
        } else if (ev.code == "PageUp") {
          const double z = optics_ctrl.adjustZoom(+1);
          char zb[48];
          std::snprintf(zb, sizeof(zb), "[OPTIC] LPVO %.1fx", z);
          hud_state.pushKillFeed(zb);
          playSfxTone("ui_click");
        } else if (ev.code == "BracketLeft") {
          cycleZeroing(-1);
        } else if (ev.code == "BracketRight") {
          cycleZeroing(1);
        } else if (ev.code == "KeyJ") {
          toggleLaser();
        } else if (ev.code == "KeyV") {
          const shooter::CharacterProxyState& lstate =
              isWsLive() ? ws_client->predicted().localPredictedState()
                         : client.localPredictedState();
          deployRallyBeaconAt(lstate.position);
        } else if (ev.code == "Digit1") {
          equipPrimaryWeapon(4u);  // Bolt-Action 7.62x54R
          pending_tap_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit2") {
          equipPrimaryWeapon(1u);  // Carbine 5.56
          pending_tap_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit3") {
          equipPrimaryWeapon(2u);  // Pistol 9mm
          pending_tap_buttons |= shooter::InputButton::kSwitchSecondary;
        } else if (ev.code == "Digit4") {
          pending_tap_buttons |= shooter::InputButton::kNone;
        } else if (ev.code == "Digit5") {
          pending_tap_buttons |= shooter::InputButton::kNone;
        } else if (ev.code == "Digit6") {
          equipPrimaryWeapon(5u);  // Shotgun 12G
          pending_tap_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit7") {
          equipPrimaryWeapon(6u);  // SMG 9mm
          pending_tap_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit8") {
          equipPrimaryWeapon(7u);  // 40mm HE Launcher
          pending_tap_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit9") {
          // Step 13: Digit9 raises the laser rangefinder binoculars.
          toggleBinoculars(ev.shiftKey);
        } else if (ev.code == "Digit0") {
          // Step 13: Digit0 launches / recalls the FPV recon drone.
          toggleDrone();
        } else if (ev.code == "KeyP") {
          const std::uint16_t next_rtt =
              (emulated_rtt_ms == 0) ? 50 : (emulated_rtt_ms == 50 ? 150 : 0);
          configureNetworkLatency(next_rtt);
          hud_state.pushKillFeed("[ALL] LOOPBACK RTT: " + std::to_string(next_rtt) + " ms");
        } else if (ev.code == "KeyH") {
          // Step 18: the venom warning banner advertises `[H] MEDKIT`, so `H` now
          // starts the medkit when the operator actually needs one (venom load or
          // missing health) and keeps its developer hitbox role otherwise.
          const bool venom_load = wildlife_sys.venomIntensity() > 0.01;
          const shooter::CharacterProxyState h_state = currentCharacterCopy();
          const bool needs_heal = h_state.health < 99.5f;
          if ((venom_load || needs_heal) &&
              player_inventory.startUseMedkit(h_state)) {
            hud_state.pushKillFeed(venom_load ? "[HUNT] MEDKIT IN USE - VENOM FLUSH IN 2.5s"
                                              : "[ALL] USING MEDKIT...");
          } else if (venom_load && player_inventory.medkits == 0 &&
                     !player_inventory.using_medkit) {
            hud_state.pushKillFeed("[HUNT] NO MEDKITS - CRAFT A VENOM ANTIDOTE");
          } else {
            show_hitboxes = !show_hitboxes;
            hud_state.pushKillFeed(show_hitboxes ? "[ALL] HITBOXES: ON"
                                                 : "[ALL] HITBOXES: OFF");
          }
        } else if (ev.code == "KeyT") {
          // Step 15: T while ADS toggles the 45-degree canted backup red-dot.
          if (rmb_down || action_map.isDown("ads")) {
            const bool canted = optics_ctrl.toggleCantedSight();
            hud_state.pushKillFeed(canted ? "[OPTIC] 45 DEG CANTED RDS ON"
                                          : "[OPTIC] CANTED RDS STOWED");
            playSfxTone("ui_click");
            ev.preventDefault();
            return;
          }
          if (alife_initialized) {
            alife_enabled = true;
            const std::uint32_t target_node =
                alife.nodes().empty() ? 1u : alife.nodes()[0].id;
            alife.spawnSquad(shooter::ai::FactionId::Raider,
                             target_node,
                             3,
                             shooter::ai::SquadGoal::AssaultNode);
            hud_state.pushKillFeed("[ALL] A-LIFE: Raider assault squad triggered");
          }
        } else if (ev.code == "KeyL") {
          if (alife_initialized) {
            alife_enabled = !alife_enabled;
            hud_state.pushKillFeed(alife_enabled ? "[ALL] A-LIFE: SIMULATION ON"
                                                 : "[ALL] A-LIFE: SIMULATION PAUSED");
          }
        } else if (ev.code == "Escape") {
          if (replay_open) {
            toggleReplayViewer();
          } else if (online_ux.lobby().overlay_open) {
            online_ux.setOverlayOpen(false);
          } else if (commo_rose_open) {
            toggleCommoRose();
          } else if (hud_state.inventory_open) {
            setInventoryOpen(false);
          } else if (dev_state.panel_open) {
            setDevPanelOpen(false);
          } else if (gunsmith_inspect.active) {
            setGunsmithOpen(false);
          } else if (map_editor.isEnabled()) {
            setMapEditorOpen(false);
          } else if (fs::dom::pointerLockElement() == canvas) {
            fs::dom::exitPointerLock();
          }
        }
      }
      if (ev.code == "Space" || ev.code == "Tab") {
        ev.preventDefault();
      }
    };

    auto on_keyup = [this](fs::dom::Event& ev) {
      action_map.feedKey(ev.code, false);
      // Text inputs swallow their own keys, so never arm the tactical E tap there.
      if (isTextInputFocused()) {
        e_key_down = false;
        e_lean_hold_s = 0.0;
        alt_key_down = false;
        alt_blind_fire_used = false;
        return;
      }
      if (ev.code == "AltLeft") {
        alt_key_down = false;
        if (!alt_blind_fire_used) {
          const shooter::CharacterProxyState ch = currentCharacterCopy();
          if (tactical_move.toggleWeaponMount(ch, bvh)) {
            hud_state.pushKillFeed(tactical_move.state().weapon_mounted
                                       ? "[MOUNT] WEAPON BRACED - RECOIL -65%"
                                       : "[MOUNT] WEAPON LOWERED");
            playSfxTone("ui_click");
          } else {
            hud_state.pushKillFeed("[MOUNT] NO LEDGE OR PARAPET IN REACH");
          }
        }
        alt_blind_fire_used = false;
      } else if (ev.code == "Space") {
        space_vault_suppress = false;
      } else if (ev.code == "ArrowLeft") {
        orbit_key_left = false;
      } else if (ev.code == "ArrowRight") {
        orbit_key_right = false;
      } else if (ev.code == "KeyQ") {
        lean_left_key = false;
      } else if (ev.code == "KeyE") {
        // Step 12: a short `E` tap stays Interact; a >0.16 s hold was Lean Right.
        const double held_s = std::max(0.0, sim_time_s - e_key_down_time_s);
        e_key_down = false;
        e_lean_hold_s = 0.0;
        if (held_s < 0.20) {
          e_tap_interact_pending = true;
        }
      }
    };

    auto on_pointer_down = [this](fs::dom::Event& ev) {
      unlockAudio();
      if (online_ux.lobby().overlay_open) {
        handleLobbyScoreboardPointerDown(ev);
        ev.preventDefault();
        return;
      }
      if (hud_state.inventory_open) {
        handleInventoryPointerDown(ev);
        ev.preventDefault();
        return;
      }
      if (dev_state.panel_open) {
        handleDevPanelPointerDown(ev);
        ev.preventDefault();
        return;
      }
      if (gunsmith_inspect.active) {
        handleGunsmithPointerDown(ev);
        ev.preventDefault();
        return;
      }
      if (map_editor.isEnabled()) {
        handleMapEditorPointerDown(ev);
        ev.preventDefault();
        return;
      }
      // Step 19: allow clicking directly on the 5 Tactical Build Bar chips.
      if (is_dungeon_map && hud_state.dungeon_build_mode && ev.button == 0) {
        const double fw = static_cast<double>(hud_css_w);
        const double fh = static_cast<double>(hud_css_h);
        const double bw = std::min(fw - 28.0, 540.0);
        const double bx = fw * 0.5 - bw * 0.5;
        const double chat_clearance = (hud_css_w < 980) ? 242.0 : 178.0;
        const double by = std::max(80.0, fh - chat_clearance);
        const double cy = by + 24.0;
        const double pad = 10.0;
        const double gap = 5.0;
        const double cw = (bw - pad * 2.0 - gap * 4.0) / 5.0;
        const double mx = static_cast<double>(ev.clientX);
        const double my = static_cast<double>(ev.clientY);
        if (my >= cy && my <= cy + 22.0 && mx >= bx + pad && mx <= bx + bw - pad) {
          for (int i = 0; i < 5; ++i) {
            const double rx = bx + pad + static_cast<double>(i) * (cw + gap);
            if (mx >= rx && mx <= rx + cw) {
              dungeon_sys.selectBuildable(static_cast<shooter::gameplay::BuildableKind>(i));
              (void)dungeon_sys.updateGhostPreview(
                  currentLocalPlayerPos(), static_cast<double>(yaw_rad), 4.4);
              const auto& sp = shooter::gameplay::buildableSpec(dungeon_sys.selectedBuildable());
              hud_state.pushKillFeed(std::string("[BUILD] SELECTED: ") + sp.display_name);
              playSfxTone("ui_click");
              ev.preventDefault();
              return;
            }
          }
        }
      }
      // Step 13: a replay session only captures the mouse (FreeCam look) and the
      // Commo-Rose closes on any click, so neither leaks a shot into the raid.
      if (replay_open) {
        if (fs::dom::pointerLockElement() != canvas) {
          canvas.requestPointerLock();
        }
        ev.preventDefault();
        return;
      }
      if (commo_rose_open) {
        toggleCommoRose();
        ev.preventDefault();
        return;
      }
      // Step 13: while the FPV drone feeds the camera, `LMB` drops a live 3D squad
      // ping at the BVH crosshair instead of pulling the operator's trigger.
      if (gadgets.drone().active && ev.button == 0) {
        if (fs::dom::pointerLockElement() != canvas) {
          canvas.requestPointerLock();
        }
        placeDroneSquadPing();
        ev.preventDefault();
        return;
      }
      // Step 10: in 3P free-orbit, a mouse drag (or captured movement) spins the camera.
      if (dev_state.third_person && dev_state.free_orbit_cam && ev.button == 0) {
        orbit_drag_active = true;
        orbit_drag_last_x = ev.clientX;
        if (fs::dom::pointerLockElement() != canvas) {
          canvas.requestPointerLock();
        }
        action_map.feedMouseButton(ev.button, true);
        ev.preventDefault();
        return;
      }
      if (fs::dom::pointerLockElement() != canvas) {
        canvas.requestPointerLock();
      }
      if (ev.button == 2) {
        rmb_down = true;
      }
      action_map.feedMouseButton(ev.button, true);
      ev.preventDefault();
    };

    auto on_pointer_up = [this](fs::dom::Event& ev) {
      orbit_drag_active = false;
      gunsmith_drag_active = false;
      map_editor_drag_active = false;
      if (ev.button == 2) {
        rmb_down = false;
      }
      action_map.feedMouseButton(ev.button, false);
    };

    auto on_wheel = [this](fs::dom::Event& ev) {
      if (isTextInputFocused() || online_ux.lobby().overlay_open) {
        return;
      }
      if (fs::dom::pointerLockElement() == canvas &&
          (rmb_down || action_map.isDown("ads"))) {
        const int steps = (ev.deltaY < 0.0) ? 1 : -1;
        const double z = optics_ctrl.adjustZoom(steps);
        char zb[48];
        std::snprintf(zb, sizeof(zb), "[OPTIC] LPVO %.1fx", z);
        hud_state.pushKillFeed(zb);
        ev.preventDefault();
      }
    };

    auto on_pointer_move = [this](fs::dom::Event& ev) {
      if (online_ux.lobby().overlay_open) {
        return;
      }
      if (hud_state.inventory_open) {
        const shooter::render::InventoryModalLayout layout =
            shooter::render::computeInventoryModalLayout(hud_css_w, hud_css_h);
        int hovered = -1;
        // Step 16: the BESTIARY page paints its own rows instead of the 5x4 grid.
        if (hud_state.inventory_tab != 7) {
          for (int i = 0; i < 20; ++i) {
            if (layout.grid_cells[i].contains(ev.clientX, ev.clientY)) {
              hovered = i;
              break;
            }
          }
        }
        hud_state.hovered_grid_slot = hovered;
        return;
      }
      // Step 10: 360-degree free-orbit inspection camera mouse drag.
      if (gunsmith_inspect.active) {
        if (gunsmith_drag_active) {
          double dx = ev.movementX;
          double dy = ev.movementY;
          if (std::abs(dx) < 1e-6 && std::abs(dy) < 1e-6) {
            dx = ev.clientX - gunsmith_drag_last_x;
            dy = ev.clientY - gunsmith_drag_last_y;
          }
          gunsmith_drag_last_x = ev.clientX;
          gunsmith_drag_last_y = ev.clientY;
          if (std::abs(dx) > 1e-6 || std::abs(dy) > 1e-6) {
            gunsmith_inspect.dragRotate(dx * 0.0085, dy * 0.0065);
          }
          ev.preventDefault();
        }
        return;
      }
      if (map_editor.isEnabled()) {
        if (map_editor_drag_active) {
          double dx = ev.movementX;
          double dy = ev.movementY;
          if (std::abs(dx) < 1e-6 && std::abs(dy) < 1e-6) {
            dx = ev.clientX - map_editor_drag_last_x;
            dy = ev.clientY - map_editor_drag_last_y;
          }
          map_editor_drag_last_x = ev.clientX;
          map_editor_drag_last_y = ev.clientY;
          if (std::abs(dx) > 1e-6 || std::abs(dy) > 1e-6) {
            action_map.feedMouseDelta(dx * 1.4, dy * 1.4);
          }
          ev.preventDefault();
        }
        return;
      }
      if (dev_state.third_person && dev_state.free_orbit_cam &&
          (fs::dom::pointerLockElement() == canvas || orbit_drag_active)) {
        double dx = ev.movementX;
        if (std::abs(dx) < 1e-6 && orbit_drag_active) {
          dx = ev.clientX - orbit_drag_last_x;
        }
        orbit_drag_last_x = ev.clientX;
        if (std::abs(dx) > 1e-6) {
          dev_state.orbit_yaw_offset_rad = std::remainder(
              dev_state.orbit_yaw_offset_rad - dx * 0.0052, 2.0 * kPi);
        }
        if (std::abs(ev.movementY) > 1e-6) {
          dev_state.orbit_pitch_offset_rad = std::clamp(
              dev_state.orbit_pitch_offset_rad + ev.movementY * 0.0038, -0.72, 1.02);
        }
        ev.preventDefault();
        return;
      }
      // Step 13: an open replay FreeCam accumulates its own mouse delta, whether
      // it arrives through pointer lock or a plain captured drag.
      if (replay_open) {
        if (ev.movementX != 0.0 || ev.movementY != 0.0) {
          replay_look_dx += ev.movementX;
          replay_look_dy += ev.movementY;
        }
        ev.preventDefault();
        return;
      }
      if (fs::dom::pointerLockElement() != canvas) {
        return;
      }
      if (ev.movementX == 0.0 && ev.movementY == 0.0) {
        return;
      }
      action_map.feedMouseDelta(ev.movementX, ev.movementY);
      ev.preventDefault();
    };

    auto on_context_menu = [this](fs::dom::Event& ev) {
      if (hud_state.inventory_open) {
        handleInventoryPointerDown(ev);
      }
      ev.preventDefault();
    };

    fs::dom::window().on("keydown", on_keydown);
    fs::dom::window().on("keyup", on_keyup);
    fs::dom::window().on("pointerup", on_pointer_up);
    fs::dom::window().on("pointermove", on_pointer_move);
    fs::dom::window().on("wheel", on_wheel, fs::dom::El::Options{});
    fs::dom::window().on("blur", [this](fs::dom::Event&) {
      action_map.clearHeldState();
      // Step 12: release lean holds so the camera never stays rolled after tabbing away.
      lean_left_key = false;
      e_key_down = false;
      e_lean_hold_s = 0.0;
      alt_key_down = false;
      alt_blind_fire_used = false;
      rmb_down = false;
      tactical_move.setLeanTarget(0.0);
    });
    fs::dom::document().on("pointerlockchange", [this](fs::dom::Event&) {
      if (fs::dom::pointerLockElement() != canvas) {
        action_map.clearHeldState();
        lean_left_key = false;
        e_key_down = false;
        e_lean_hold_s = 0.0;
        alt_key_down = false;
        alt_blind_fire_used = false;
        rmb_down = false;
        tactical_move.setLeanTarget(0.0);
      }
    });
    canvas.on("pointerdown", on_pointer_down);
    canvas.on("contextmenu", on_context_menu);
    fs::dom::window().on("resize", [this](fs::dom::Event&) { resizeRenderer(); });

    // Step 10: one-click DOM Dev Mode button beside the Controls legend.
    if (auto dev_btn = fs::dom::getElementById("dev-mode-btn")) {
      dev_btn.onclick([this]() {
        unlockAudio();
        setDevPanelOpen(!dev_state.panel_open);
      });
    }
    // Step 11: compact toolbar pills for Gunsmith, Map Editor, Weather, and Gas Mask.
    if (auto btn = fs::dom::getElementById("gunsmith-btn")) {
      btn.onclick([this]() {
        unlockAudio();
        setGunsmithOpen(!gunsmith_inspect.active);
      });
    }
    if (auto btn = fs::dom::getElementById("map-editor-btn")) {
      btn.onclick([this]() {
        unlockAudio();
        setMapEditorOpen(!map_editor.isEnabled());
      });
    }
    if (auto btn = fs::dom::getElementById("weather-btn")) {
      btn.onclick([this]() {
        unlockAudio();
        toggleWeather();
      });
    }
    if (auto btn = fs::dom::getElementById("gas-mask-btn")) {
      btn.onclick([this]() {
        unlockAudio();
        toggleGasMask();
      });
    }
    // Step 13 quick-action pills are bound ONCE, by `web/index.html`, which calls
    // the `SH_WASM_EXPORT` bridge functions below (`sh_toggle_thermal`, ...).
    // Binding them here as well toggled every pill ON and immediately OFF.
    // Step 11: live chat input + channel selector (ALL / SQUAD / TRADE).
    if (auto ch_sel = fs::dom::getElementById("chat-channel")) {
      ch_sel.onchange([this, ch_sel]() {
        const std::string val = toLowerAscii(ch_sel.value());
        if (val == "squad") {
          chat_channel = 1;
        } else if (val == "trade") {
          chat_channel = 2;
        } else {
          chat_channel = 0;
        }
      });
    }
    if (auto chat_in = fs::dom::getElementById("chat-input")) {
      chat_in.onkeydown([this, chat_in](fs::dom::Event& ev) {
        if (ev.code == "Enter" || ev.key == "Enter") {
          unlockAudio();
          const std::string txt = chat_in.value();
          chat_in.value("");
          chat_in.blur();
          sendOrEchoChatMessage(txt);
          ev.preventDefault();
          ev.stopPropagation();
        } else if (ev.code == "Escape") {
          chat_in.value("");
          chat_in.blur();
          ev.preventDefault();
          ev.stopPropagation();
        }
      });
    }
  }

  shooter::InputCmd buildInputCommand() {
    shooter::InputCmd cmd{};
    cmd.tick = sim_tick;
    // Step 13: while the FPV drone is airborne the operator stands still and the
    // flight sticks (WASD / Space / Ctrl) belong to the drone instead.
    const bool piloting_drone = gadgets.drone().active || replay_open;
    cmd.move_forward =
        piloting_drone ? 0.0f : static_cast<float>(action_map.axis("move_forward"));
    cmd.move_right =
        piloting_drone ? 0.0f : static_cast<float>(action_map.axis("move_right"));
    // Step 18: a heavy hunting bag scales the whole wish vector, so both the local
    // prediction and the authoritative server solve the same reduced top speed.
    if (wildlife_speed_scale < 0.999) {
      const float carry = static_cast<float>(wildlife_speed_scale);
      cmd.move_forward *= carry;
      cmd.move_right *= carry;
    }
    cmd.yaw_rad = yaw_rad;
    cmd.pitch_rad = static_cast<float>(std::clamp(
        static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad, -1.45, 1.45));
    cmd.client_rtt_ms = emulated_rtt_ms;

    std::uint16_t buttons = pending_tap_buttons;
    pending_tap_buttons = shooter::InputButton::kNone;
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
    if (action_map.wasPressed("slot_2")) {
      buttons |= shooter::InputButton::kSwitchSecondary;
    }
    if (action_map.isDown("fire")) {
      buttons |= shooter::InputButton::kFire;
    }
    if (action_map.isDown("ads")) {
      buttons |= shooter::InputButton::kAds;
    }
    if (piloting_drone) {
      // Step 13: a replay spectator or drone pilot neither fires nor aims, so the
      // flight sticks never double as a trigger.
      buttons &= static_cast<std::uint16_t>(~shooter::InputButton::kFire);
      buttons &= static_cast<std::uint16_t>(~shooter::InputButton::kAds);
      buttons &= static_cast<std::uint16_t>(~shooter::InputButton::kThrowGrenade);
      buttons &= static_cast<std::uint16_t>(~shooter::InputButton::kJump);
      buttons &= static_cast<std::uint16_t>(~shooter::InputButton::kCrouch);
    }
    const bool vaulting_now =
        action_anim.state().action == shooter::gameplay::CharacterAnimAction::VaultFence;
    if (action_map.isDown("jump") && !space_vault_suppress && !vaulting_now) {
      buttons |= shooter::InputButton::kJump;
    }
    if (action_map.isDown("sprint")) {
      buttons |= shooter::InputButton::kSprint;
    }
    if (action_map.isDown("crouch")) {
      buttons |= shooter::InputButton::kCrouch;
    }
    cmd.buttons = buttons;
    return cmd;
  }

  void initALife(const shooter::ArenaGeometrySpec& spec) {
    alife.clear();
    if (is_dungeon_map) {
      // Subterranean dungeons run their own EncounterWaves; keep outdoor A-Life raiders out.
      alife_initialized = false;
      alife_enabled = false;
      return;
    }
    const std::uint32_t n_south = alife.addNode(
        "arena_south", {0.0, 0.0, 12.0}, 10.0, shooter::ai::FactionId::Neutral);
    const std::uint32_t n_west = alife.addNode(
        "arena_west_cover", {-10.0, 0.0, -6.0}, 10.0, shooter::ai::FactionId::Duty);
    const std::uint32_t n_east = alife.addNode(
        "arena_east_cover", {10.0, 0.0, -6.0}, 10.0, shooter::ai::FactionId::Stalker);
    const std::uint32_t n_north = alife.addNode(
        "arena_north_lane", {0.0, 0.0, -22.0}, 10.0, shooter::ai::FactionId::Neutral);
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

    alife.spawnSquad(shooter::ai::FactionId::Stalker,
                     n_east,
                     2,
                     shooter::ai::SquadGoal::HoldNode);
    alife.spawnSquad(shooter::ai::FactionId::Duty,
                     n_west,
                     2,
                     shooter::ai::SquadGoal::AssaultNode);
    alife.spawnSquad(shooter::ai::FactionId::Raider,
                     n_outer_n,
                     3,
                     shooter::ai::SquadGoal::PatrolRoute);
    alife.spawnSquad(shooter::ai::FactionId::Duty,
                     n_outer_e,
                     3,
                     shooter::ai::SquadGoal::PatrolRoute);

    alife.setOnlineSwitchDistances(48.0, 72.0);
    (void)spec;
    alife_initialized = true;
    alife_enabled = true;
    last_alife_event_count = 0;
    hud_state.pushKillFeed("A-LIFE: 2 online / 2 offline squads initialized");
  }

  void spawnLootDrops(const std::vector<shooter::Vec3>& preferred_positions,
                      const shooter::Vec3& spawn_pos) {
    const shooter::Vec3 fallback_offsets[6] = {
        {1.8, 0.0, -2.0},
        {-4.5, 0.0, -4.0},
        {4.5, 0.0, -4.0},
        {-8.0, 0.0, -1.0},
        {8.0, 0.0, -1.0},
        {0.0, 0.0, 4.0},
    };
    for (int i = 0; i < 6; ++i) {
      shooter::Vec3 pos = spawn_pos + fallback_offsets[i];
      if (static_cast<std::size_t>(i) < preferred_positions.size()) {
        pos = preferred_positions[static_cast<std::size_t>(i)];
      }
      shooter::gameplay::LootItem item{};
      item.item_id = static_cast<std::uint32_t>(i + 1);
      switch (i) {
        case 0:
          item.kind = shooter::gameplay::LootItemKind::AmmoBox;
          item.subtype = 1;
          item.quantity = 60;
          item.value_credits = 50;
          item.label = "5.56 AMMO BOX";
          break;
        case 1:
          item.kind = shooter::gameplay::LootItemKind::ArmorPlate;
          item.quantity = 1;
          item.value_credits = 150;
          item.label = "ARMOR PLATE";
          break;
        case 2:
          item.kind = shooter::gameplay::LootItemKind::Medkit;
          item.quantity = 1;
          item.value_credits = 200;
          item.label = "FIELD MEDKIT";
          break;
        case 3:
          item.kind = shooter::gameplay::LootItemKind::ValuableIntel;
          item.quantity = 1;
          item.value_credits = 900;
          item.label = "INTEL CACHE A";
          break;
        case 4:
          item.kind = shooter::gameplay::LootItemKind::ValuableIntel;
          item.quantity = 1;
          item.value_credits = 1200;
          item.label = "INTEL CACHE B";
          break;
        case 5:
        default:
          item.kind = shooter::gameplay::LootItemKind::ValuableIntel;
          item.quantity = 1;
          item.value_credits = 1500;
          item.label = "ENCRYPTED DRIVE";
          break;
      }
      loot_registry.spawnDrop(pos, std::move(item));
    }
  }

  // -----------------------------------------------------------------
  // Step 17: open-world biomes, seasons and the playable Deep Rift Chasm.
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
    fs::plat::log(std::string("[shooter_web] ") + msg);
    playSfxTone("ui_click");
  }

  /** Applies a `?season=` token (or the default Spring) to the biome world. */
  void applyInitialBiomeSeason(const std::string& season_param) {
    shooter::gameplay::SeasonKind season = shooter::gameplay::SeasonKind::Spring;
    if (parseSeasonParam(season_param, &season)) {
      biome_world.setSeason(season);
      fs::plat::log(std::string("[shooter_web] [SEASON] Started in ") +
                    shooter::gameplay::seasonKindName(season));
    }
  }

  /**
   * Step 17: builds the 240x240 m biome world. Registers the Oakridge Village
   * safe zone, spawns every biome-native mob/lair/hazard, primes the biome
   * atmosphere and syncs the Rift Chasm ladders/ziplines onto the scene.
   */
  void setupBiomeWorldMap() {
    const shooter::ArenaGeometrySpec spec =
        shooter::buildBiomeWorldArena(bvh, &pe_scene, &biome_world, &vertical_ctrl);
    biome_world_populated = false;
    is_biome_world_map = true;
    is_parkhaus_map = false;
    is_baunatal_map = false;
    map_label = "WORLD BIOMES & RIFT";
    pe_scene.initBiomeAtmosphere(biome_world);
    pe_scene.syncVerticalRig(vertical_ctrl.ladders(), vertical_ctrl.ziplines());
    fs::plat::log("[shooter_web] biome world ready: bvh_tris=" +
                  std::to_string(spec.bvh_triangle_count) +
                  " regions=" + std::to_string(biome_world.regions().size()) +
                  " ladders=" + std::to_string(vertical_ctrl.ladders().size()) +
                  " ziplines=" + std::to_string(vertical_ctrl.ziplines().size()));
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
    fs::plat::log("[shooter_web] biome mobs=" +
                  std::to_string(mobs_sys.aliveMobCount()) +
                  " lairs=" + std::to_string(mobs_sys.activeLairCount()) +
                  " rift_lairs=" + std::to_string(biome_world.riftBossLairs().size()));
  }

  /** Step 17: game-mode anchors for the open world (village LZ + 3 uplinks). */
  void populateGameplayForWorld() {
    capture_zone_positions = {
        {-68.0, 0.0, -52.0},
        {74.0, 0.0, 6.0},
        {0.0, 0.0, -82.0},
    };
    extraction_zone_pos = oakridgeVillageCenter();
    const std::vector<shooter::Vec3> world_loot = {
        {4.0, 0.0, 84.0},
        {-32.0, 0.0, 58.0},
        {36.0, 0.0, 64.0},
        {-62.0, 0.0, -50.0},
        {70.0, 0.0, 8.0},
        {8.0, -14.0, 12.0},
    };
    spawnLootDrops(world_loot, oakridgeVillageCenter());
  }

  /** Teleports the local operator cleanly, zeroing velocity on every proxy. */
  void teleportLocalPlayer(const shooter::Vec3& dest, bool silent = false) {
    if (auto* slot = findLocalServerSlotMut()) {
      slot->character.position = dest;
      slot->character.velocity = {};
      slot->character.grounded = false;
    }
    if (vault_override_active) {
      vault_override_active = false;
      vault_override_pos = dest;
    }
    action_anim.reset();
    vertical_ctrl.forceDismount();
    applyLocalPredictedPosition(dest);
    if (isWsLive()) {
      ws_consumable_state.position = dest;
      ws_consumable_state.velocity = {};
    }
    if (!silent) {
      hud_state.pushKillFeed("[ALL] ARCANE PORTAL TRANSFER COMPLETE");
    }
  }

  /**
   * Step 17: one fixed-tick biome update - portal teleports, rift radiation /
   * spore exposure, low-gravity assist and the live biome telemetry sample.
   */
  void stepStep17Biomes(const shooter::Vec3& player_pos, bool ws_live, double dt_s) {
    if (!is_biome_world_map) {
      return;
    }
    const shooter::CharacterProxyState local_ch = currentCharacterCopy();
    const bool interact_pressed = biome_interact_latch;
    biome_interact_latch = false;

    last_biome_tick = biome_world.step(
        dt_s, player_pos, local_ch.alive, interact_pressed, &mobs_sys);

    if (last_biome_tick.teleported_player) {
      teleportLocalPlayer(last_biome_tick.teleport_destination);
    }

    const bool in_safe = director.isInsideAnySafeZone(player_pos);
    const bool grace = respawn.isInSpawnGrace(local_player_id);
    if (last_biome_tick.environmental_damage > 0.0 && local_ch.alive &&
        !dev_state.god_mode && !in_safe && !grace) {
      const float dmg = static_cast<float>(last_biome_tick.environmental_damage);
      if (ws_live) {
        ws_hazard_health_debt = std::min(99.0f, ws_hazard_health_debt + dmg);
        ws_consumable_state.health =
            std::max(0.1f, ws_consumable_state.health - dmg);
        if (ws_consumable_state.health <= 0.15f) {
          ws_consumable_state.alive = false;
        }
      } else if (auto* slot = findLocalServerSlotMut()) {
        slot->character.health = std::max(0.0f, slot->character.health - dmg);
        if (slot->character.health <= 0.0f) {
          slot->character.alive = false;
        }
      }
    }

    // Character gravity is a fixed core constant, so a reduced-gravity biome
    // (Arcane Campus 0.62, Rift Chasm 0.78) is expressed as a clean upward
    // velocity assist while airborne instead of rewriting the shared solver.
    const double gravity_scale = std::clamp(
        last_biome_tick.player_sample.mods.gravity_scale, 0.40, 1.40);
    if (gravity_scale < 0.97 && local_ch.alive && !local_ch.grounded &&
        !dev_state.god_mode) {
      const double assist = (1.0 - gravity_scale) * shooter::kGravityMps2 * dt_s;
      if (auto* slot = findLocalServerSlotMut()) {
        slot->character.velocity.y += assist;
      }
    }

    for (const auto& msg : last_biome_tick.log_messages) {
      hud_state.pushKillFeed(msg);
    }
  }

  /** Step 17: applies one local round to EMP transformers and SporePods. */
  void applyBiomeBulletDamage(const shooter::Vec3& muzzle,
                              const shooter::Vec3& dir,
                              std::uint16_t weapon_id) {
    if (!is_biome_world_map || shooter::lengthSq(dir) <= 1e-12) {
      return;
    }
    const shooter::weapons::WeaponSpec& spec = weaponSpecForId(weapon_id);
    const double base_damage = std::clamp(spec.base_damage, 8.0, 220.0);
    const shooter::gameplay::BiomeShotResult res = biome_world.applyBulletRay(
        muzzle, dir, 220.0, base_damage, &mobs_sys, isWsLive() ? nullptr : &server);
    if (!res.hit) {
      return;
    }
    pe_scene.vfx.spawnImpact(res.impact_pos,
                             shooter::Vec3{-dir.x, -dir.y, -dir.z},
                             shooter::MaterialSurfaceId::SteelRha);
    if (res.emp_triggered) {
      pe_scene.mob_renderer.spawnShockwaveRing(res.impact_pos, 15.0, 0x38bdf8u, 0.9);
      playClipAt("sfx_barrel_boom", res.impact_pos, 0.85);
      addReplayMarker("emp", "EMP TRANSFORMER OVERLOADED", 2);
    } else if (res.spore_burst) {
      pe_scene.vfx.spawnExplosion(res.impact_pos, 3.1);
      playClipAt("sfx_barrel_boom", res.impact_pos, 0.55);
    }
    if (!res.log_message.empty()) {
      hud_state.pushKillFeed(res.log_message);
    }
  }

  /**
   * Step 17: publishes the biome pill, snow/low-G chips, Rift raid counter and
   * the player-relative biome footprints painted on the circular minimap.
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

  /**
   * Step 18: publishes the wind / scent compass, the hunting bag, the venom load,
   * the ghillie badge, the field-dress prompt and all eight wildlife codex rows.
   *
   * `wind_relative_angle_rad` is the yaw the wind blows toward expressed in the
   * operator's look frame, so `0` means a pure tailwind (scent carried away from
   * the game) and `pi` means they are staring straight upwind into their own cone.
   */
  void syncWildlifeHudState() {
    // The wind/hunting strip is always live on the open-world map and appears on an
    // interior arena as soon as an authored brush or a field-dress leaves game in it.
    hud_state.wildlife_hud_active =
        is_biome_world_map || !wildlife_sys.animals().empty();
    hud_state.wildlife_warning_banner = last_wildlife_tick.warning_banner;
    hud_state.alive_wildlife_count = wildlife_sys.aliveCount();
    hud_state.harvestable_carcass_count = wildlife_sys.harvestableCarcassCount();
    hud_state.venom_intensity = std::clamp(wildlife_sys.venomIntensity(), 0.0, 1.0);
    hud_state.ghillie_buff_s = std::max(0.0, wildlife_sys.ghillieRemainingS());

    const shooter::gameplay::HuntingBag& bag = wildlife_sys.bag();
    hud_state.hunting_bag_weight_kg = std::max(0.0, bag.total_weight_kg);
    hud_state.hunting_bag_value_credits = bag.total_value_credits;
    hud_state.hunting_trophies_carried =
        static_cast<std::uint32_t>(bag.items.size());

    // Wind telemetry in the HUD contract: 0 rad means the wind blows with the
    // operator (tailwind, scent carried away from the game) and pi means it blows
    // straight into their face (headwind, the worst possible stalk).
    //
    // `atan2(wind.x, -wind.z)` is the compass bearing the wind blows toward. The
    // project look convention puts yaw 0 along -Z, so `bearing + yaw_rad` is the
    // signed relative angle: yaw 0 facing -Z with wind toward -Z yields exactly 0.
    const shooter::Vec3 wind = wildlife_sys.windDirXZ();
    const double wind_bearing = std::atan2(wind.x, -wind.z);
    hud_state.wind_relative_angle_rad =
        std::remainder(wind_bearing + static_cast<double>(yaw_rad), 2.0 * kPi);
    hud_state.wind_speed_mps = std::max(0.0, wildlife_sys.windSpeedMps());
    hud_state.wind_compass_label = wildlife_sys.windCompassLabel();
    hud_state.wind_favorable_upwind = last_wildlife_tick.wind_favorable_upwind;

    // `[E]` prompt: the Village trade always outranks a field-dress next to it.
    const bool in_village = is_biome_world_map &&
                            (last_biome_tick.player_sample.in_village_safe_zone ||
                             isInsideWildlifeSafeZone(currentLocalPlayerPos()));
    if (in_village && bag.total_value_credits > 0u) {
      hud_state.hunting_prompt = "[E] SELL HUNTING HAUL (+" +
                                 std::to_string(bag.total_value_credits) + "cr)";
    } else {
      // The ecology owns the wording; only the bound key is normalized to the
      // `[E]` interact tap that actually field-dresses the carcass.
      hud_state.hunting_prompt = last_wildlife_tick.field_dress_prompt;
      if (hud_state.hunting_prompt.rfind("PRESS [F] ", 0) == 0u) {
        hud_state.hunting_prompt.replace(0u, 10u, "[E] ");
      }
    }

    // Wildlife codex rows share the Step-16 Bestiary row type.
    hud_state.wildlife_codex_rows.clear();
    const auto& entries = wildlife_sys.codex();
    for (const auto& e : entries) {
      hud_state.wildlife_codex_rows.push_back(shooter::render::HudBestiaryRow{
          e.name.empty() ? std::string(shooter::gameplay::wildlifeKindName(e.kind))
                         : e.name,
          e.behavior_summary,
          e.habitat_hint,
          e.hunting_hint,
          e.trophy_name,
          e.base_credits,
          e.kills,
          static_cast<std::uint16_t>(std::min<std::uint32_t>(e.harvests, 65535u)),
          e.discovered,
          e.spotted});
    }
  }

  void populateGameplayForRange() {
    capture_zone_positions = {
        {-14.0, 0.0, -6.0},
        {0.0, 0.0, -20.0},
        {14.0, 0.0, -6.0},
    };
    extraction_zone_pos = {0.0, 0.0, -22.0};
    const std::vector<shooter::Vec3> range_loot = {
        {1.5, 0.0, 15.5},
        {-6.0, 0.0, 8.0},
        {6.0, 0.0, 8.0},
        {-4.0, 0.0, -9.5},
        {4.0, 0.0, -18.0},
        {0.0, 4.0, -23.5},
    };
    spawnLootDrops(range_loot, {0.0, 0.0, 18.0});
  }

  void populateGameplayForParkhaus(const shooter::spatial::ParkhausArenaInfo& info) {
    capture_zone_positions.clear();
    for (std::size_t i = 0; i < info.domination_zones.size() && i < 3; ++i) {
      capture_zone_positions.push_back(info.domination_zones[i]);
    }
    while (capture_zone_positions.size() < 3) {
      const double y = (capture_zone_positions.size() == 1 && !info.floor_y_m.empty())
                           ? info.floor_y_m.front()
                           : 0.0;
      capture_zone_positions.push_back(shooter::Vec3{0.0, y, -4.0});
    }
    extraction_zone_pos = info.extraction_zone;
    spawnLootDrops(info.loot_spawns, info.player_spawn);
  }

  void configureGameMode(bool extraction) {
    if (extraction) {
      game_modes.initExtraction();
      game_modes.addExtractionZone("LZ", extraction_zone_pos, 5.0, 5.0);
    } else {
      game_modes.initDomination(100.0);
      if (capture_zone_positions.size() >= 3) {
        game_modes.addCaptureZone("A", capture_zone_positions[0], 5.5);
        game_modes.addCaptureZone("B", capture_zone_positions[1], 5.5);
        game_modes.addCaptureZone("C", capture_zone_positions[2], 5.5);
      }
    }
  }

  void switchGameMode() {
    const bool next_extraction =
        (game_modes.mode() != shooter::gameplay::GameModeKind::Extraction);
    configureGameMode(next_extraction);
    hud_state.pushKillFeed(next_extraction ? "[ALL] MODE: EXTRACTION RAID"
                                           : "[ALL] MODE: DOMINATION");
  }

  void setupStep7Director(const shooter::Vec3& spawn_pos) {
    director.clear();
    match_stats = shooter::gameplay::PlayerMatchStats{};
    pending_barrel_blasts.clear();
    if (is_dungeon_map) {
      // Subterranean dungeon floors own their own safe rooms, checkpoints & hazards.
      return;
    }

    // Permanent spawn Safe Zone around spawn_pos, generous enough that nothing
    // hostile can reach the operator before they step out of camp.
    shooter::gameplay::SafeZoneVolume sz{};
    sz.id = 1u;
    sz.center = spawn_pos;
    sz.radius_m = 8.5;
    sz.min_y = spawn_pos.y - 2.0;
    sz.max_y = spawn_pos.y + 8.0;
    sz.stash_access = true;
    director.addSafeZone(sz);

    // Step 17: the open-world biome map also protects the whole Oakridge Village
    // hub, so no biome mob or hazard can ever strike the operator at spawn.
    if (is_biome_world_map) {
      shooter::gameplay::SafeZoneVolume village{};
      village.id = 2u;
      village.center = oakridgeVillageCenter();
      village.radius_m = 24.0;
      village.min_y = -4.0;
      village.max_y = 24.0;
      village.stash_access = true;
      director.addSafeZone(village);
      alife.setSafeZoneGuard(oakridgeVillageCenter(), 26.0);
    }

    // Online A-Life squads may neither materialize inside nor shoot into the
    // safe zone, so no Raider patrol can open fire on a spawning operator.
    alife.setSafeZoneGuard(spawn_pos, 10.5);

    if (is_parkhaus_map) {
      // 5 explosive red barrels distributed across ground floor & mid deck.
      director.addExplosiveBarrel(spawn_pos + shooter::Vec3{0.0, 0.0, -11.0}, 35.0f);
      director.addExplosiveBarrel(spawn_pos + shooter::Vec3{-9.5, 0.0, -14.0}, 35.0f);
      director.addExplosiveBarrel(spawn_pos + shooter::Vec3{9.5, 0.0, -14.0}, 35.0f);
      director.addExplosiveBarrel(spawn_pos + shooter::Vec3{-6.5, 3.2, -8.0}, 35.0f);
      director.addExplosiveBarrel(spawn_pos + shooter::Vec3{6.5, 3.2, -8.0}, 35.0f);
      // Breakable glass partitions.
      director.addBreakableGlass(spawn_pos + shooter::Vec3{0.0, 1.2, -13.5},
                                 shooter::Vec3{0.12, 1.2, 2.0});
      director.addBreakableGlass(spawn_pos + shooter::Vec3{-7.0, 1.2, -11.0},
                                 shooter::Vec3{2.0, 1.2, 0.12});
      director.addBreakableGlass(spawn_pos + shooter::Vec3{7.0, 1.2, -11.0},
                                 shooter::Vec3{2.0, 1.2, 0.12});
      director.setCoverPoints({
          spawn_pos + shooter::Vec3{-6.0, 0.0, -7.0},
          spawn_pos + shooter::Vec3{6.0, 0.0, -7.0},
          spawn_pos + shooter::Vec3{-3.0, 0.0, -14.0},
          spawn_pos + shooter::Vec3{3.0, 0.0, -14.0},
      });
    } else {
      // Range: 5 explosive red barrels across lanes and upper deck.
      director.addExplosiveBarrel({0.0, 0.0, -5.0}, 35.0f);
      director.addExplosiveBarrel({-9.5, 0.0, -8.5}, 35.0f);
      director.addExplosiveBarrel({9.5, 0.0, -8.5}, 35.0f);
      director.addExplosiveBarrel({-4.5, 0.0, -18.5}, 35.0f);
      director.addExplosiveBarrel({4.5, 4.0, -17.5}, 35.0f);
      // Breakable glass panels.
      director.addBreakableGlass({0.0, 1.2, -11.0}, shooter::Vec3{0.12, 1.2, 2.2});
      director.addBreakableGlass({-12.0, 1.2, -10.0}, shooter::Vec3{2.0, 1.2, 0.12});
      director.addBreakableGlass({12.0, 1.2, -10.0}, shooter::Vec3{2.0, 1.2, 0.12});
      director.setCoverPoints({
          {-7.5, 0.0, -4.0},
          {7.5, 0.0, -4.0},
          {-5.0, 0.0, -16.0},
          {5.0, 0.0, -16.0},
      });
    }

    // Register all non-local patrol bots with live TacticalCombatBrain AI.
    prev_bot_phases.clear();
    for (const auto& slot : server.players()) {
      if (slot.character.entity_id == local_player_id || !slot.is_bot) {
        continue;
      }
      director.registerTacticalBot(slot.character.entity_id, slot.character.position);
      prev_bot_phases.push_back(slot.primary_weapon.phase);
    }

    // No hostile may stand (and therefore shoot) inside the spawn Safe Zone: any
    // enemy that spawned or strayed into camp is pushed back out to its edge.
    evictHostilesFromSpawnSafeZone(spawn_pos, sz.radius_m);
  }

  /**
   * Bug 2 guard: shoves any hostile combatant out of the spawn Safe Zone instead of
   * letting it camp the operator's feet. A-Life squads keep their roster (nothing is
   * deleted), so materialize/dematerialize bookkeeping stays consistent.
   */
  void evictHostilesFromSpawnSafeZone(const shooter::Vec3& safe_center,
                                      double safe_radius_m) {
    if (isWsLive() || safe_radius_m <= 0.0) {
      return;
    }
    const double push_m = safe_radius_m + 3.0;
    for (auto& slot : server.playersMut()) {
      if (slot.character.entity_id == local_player_id) {
        continue;
      }
      if (slot.character.team_id == 0) {
        continue;
      }
      const shooter::Vec3 delta{slot.character.position.x - safe_center.x,
                                0.0,
                                slot.character.position.z - safe_center.z};
      const double dist_h = shooter::length(delta);
      // Only campers are pushed out: a hostile already outside the bubble on any
      // deck is left exactly where it is.
      if (dist_h >= safe_radius_m) {
        continue;
      }
      const shooter::Vec3 dir_h =
          (dist_h > 1e-4) ? delta * (1.0 / dist_h)
                          : shooter::Vec3{0.0, 0.0, 1.0};
      slot.character.position.x = safe_center.x + dir_h.x * push_m;
      slot.character.position.z = safe_center.z + dir_h.z * push_m;
      slot.character.velocity = {};
    }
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
        ++local_kills;
        if (headshot) {
          ++local_headshots;
        }
        match_stats.kills = local_kills;
        match_stats.headshots = local_headshots;
        match_stats.damage_dealt += imp.damage;
        hud_state.triggerHitMarker(kind, 0.34);
        const std::string text =
            headshot ? "[COMBAT] YOU [HEADSHOT] -> TARGET"
                     : "[COMBAT] YOU -> TARGET";
        hud_state.pushKillFeed(text, headshot);
        advanceQuest(shooter::gameplay::QuestObjectiveKind::EliminateHostiles, 1u);
        playSfxTone("kill");
        // Step 13: a kill marks the replay timeline, drives career stats and
        // awards Fighter XP through the persistent profile.
        {
          shooter::gameplay::FighterProfile& prof = hideout_econ.profileMut();
          prof.kills_total += 1u;
          if (headshot) {
            prof.headshots_total += 1u;
          }
          addReplayMarker(headshot ? "headshot" : "kill",
                          headshot ? "[KILL] HEADSHOT" : "[KILL] HOSTILE DOWN",
                          3);
          awardFighterXp(headshot ? 90u : 60u, "COMBAT KILL");
        }
      } else if (headshot) {
        kind = shooter::render::HitMarkerKind::Headshot;
        match_stats.damage_dealt += imp.damage;
        hud_state.triggerHitMarker(kind);
        playSfxTone("hit_head");
      } else if (hit_armor) {
        kind = shooter::render::HitMarkerKind::Armor;
        match_stats.damage_dealt += imp.damage;
        hud_state.triggerHitMarker(kind);
        playSfxTone("hit_armor");
      } else {
        kind = shooter::render::HitMarkerKind::Body;
        match_stats.damage_dealt += imp.damage;
        hud_state.triggerHitMarker(kind);
        playSfxTone("hit_body");
      }
    } else if (imp.hit_entity_id == local_id) {
      shooter::Vec3 src = imp.point;
      if (imp.owner_id != shooter::kInvalidEntityId) {
        if (const auto* attacker = server.findPlayer(imp.owner_id)) {
          src = attacker->character.position;
        } else if (ws_client) {
          for (const auto& remote : ws_client->predicted().remoteEntities()) {
            if (remote.entity_id == imp.owner_id) {
              src = remote.position;
              break;
            }
          }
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
    }
  }

  void updatePrevHealthMaps() {
    prev_entity_health.clear();
    if (isWsLive()) {
      const auto& pred = ws_client->predicted();
      prev_entity_health[pred.localPredictedState().entity_id] =
          EntityHealthSnapshot{pred.localPredictedState().health,
                               pred.localPredictedState().armor,
                               pred.localPredictedState().alive};
      for (const auto& e : pred.remoteEntities()) {
        prev_entity_health[e.entity_id] =
            EntityHealthSnapshot{e.health, e.armor, e.alive};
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

  void dispatchCombatEvents(
      const std::vector<shooter::net::ShotFiredNetEvent>& shots,
      const std::vector<shooter::combat::TracerSegment>& tracers,
      const std::vector<shooter::combat::ProjectileImpactEvent>& impacts,
      const std::vector<shooter::combat::GrenadeDetonationEvent>& detonations,
      const shooter::Vec3& eye_pos,
      const shooter::Vec3& fwd) {
    static const std::vector<shooter::net::ShotFiredNetEvent> kNoShots;
    // Step 12: Combat Audio 2.0 - closed-door acoustic obstacles plus the live indoor
    // factor from the classified CONCRETE GARAGE / OPEN ROOFTOP environment.
    const std::vector<fs::audio::AcousticDoorObstacle> door_obstacles = buildDoorObstacles();
    pe_scene.processCombatEvents(kNoShots,
                                 tracers,
                                 impacts,
                                 detonations,
                                 bvh,
                                 eye_pos,
                                 fwd,
                                 audio.get(),
                                 acousticIndoorFactor(),
                                 door_obstacles.empty() ? nullptr : &door_obstacles);

    // Step 12: player bullets damage and destroy power-linked cameras and turrets.
    applySecurityHardwareHits(impacts, eye_pos);

    // Step 16: every blast (frag grenade / C4 / 40mm HE) also shreds mobs and lairs.
    for (const auto& det : detonations) {
      applyMobExplosionAt(det.position, det.blast_radius_m, det.max_damage);
      // Step 18: the same detonation catches the wildlife field.
      applyWildlifeExplosionAt(det.position, det.blast_radius_m, det.max_damage);
    }

    // Step 16: in networked mode the local shots arrive from the server, so the mob
    // field is resolved here (the offline path already did it per local shot).
    if (isWsLive() && ws_client) {
      for (const auto& shot : shots) {
        if (shot.shooter_id != ws_client->localEntityId()) {
          continue;
        }
        applyMobBulletDamage(shot.muzzle_pos, shot.dir,
                             activeLocalWeaponState().weapon_id);
        // Step 17: the same replicated round sweeps EMP transformers / SporePods.
        applyBiomeBulletDamage(shot.muzzle_pos, shot.dir,
                               activeLocalWeaponState().weapon_id);
        // Step 18: the replicated round also sweeps the wildlife field.
        notifyWildlifeGunshot(shot.muzzle_pos);
        applyWildlifeBulletDamage(shot.muzzle_pos, shot.dir,
                                 activeLocalWeaponState().weapon_id);
      }
    }

    // Register enemy near-miss tracers for tactical suppression feedback.
    // Step 11: tactile tracer rounds render a bright green tracer trail.
    const bool tactile_tracer =
        (ammo_type == shooter::gameplay::AmmoType::Tracer);
    for (const auto& tracer : tracers) {
      if (shooter::distance(tracer.start, eye_pos) > 2.2) {
        tactical.registerNearMiss(tracer.start, tracer.end, eye_pos, 3.0);
      }
      if (tactile_tracer && shooter::distance(tracer.start, eye_pos) <= 2.5) {
        pe_scene.vfx.addTracer(tracer.start, tracer.end, 0x55ff77u);
      }
    }

    const bool audio_ready = (audio && audio->initialized());
    for (const auto& shot : shots) {
      pe_scene.vfx.spawnMuzzleFlash(shot.muzzle_pos, shot.dir);
      if (!audio_ready) {
        continue;
      }
      const bool is_local_shot =
          ws_client ? (shot.shooter_id == ws_client->localEntityId()) : true;
      if (is_local_shot) {
        recent_shot_timer_s = 2.5;
      }
      const double sound_scale =
          is_local_shot ? std::clamp(attachment_mods.sound_range_scale, 0.15, 1.0) : 1.0;
      const bool suppressed = is_local_shot && attachment_mods.suppressed;

      fs::audio::SpatialSourceParams gun{};
      gun.position = fs::Vector3(shot.muzzle_pos.x, shot.muzzle_pos.y, shot.muzzle_pos.z);
      gun.gain = sound_scale;
      gun.refDistance = 3.0 * std::max(0.35, sound_scale);
      gun.maxDistance = 180.0 * sound_scale;
      gun.occlusion = 0.0;
      gun.indoorFactor = 0.45;
      const double dist = shooter::distance(eye_pos, shot.muzzle_pos);
      gun.enableSpeedOfSoundDelay = (dist > 12.0);
      const std::string clip =
          (suppressed && audio->hasClip("gunshot_carbine556_suppressed"))
              ? std::string("gunshot_carbine556_suppressed")
              : std::string(gunshotClipForWeapon(shot.weapon_id));
      audio->playClip3D(clip, gun);

      fs::audio::SpatialSourceParams shell{};
      shell.position = fs::Vector3(shot.muzzle_pos.x + 0.16,
                                   std::max(0.04, shot.muzzle_pos.y - 0.45),
                                   shot.muzzle_pos.z);
      shell.gain = 0.55 * sound_scale;
      shell.refDistance = 1.5;
      shell.maxDistance = 40.0 * sound_scale;
      shell.occlusion = 0.0;
      shell.indoorFactor = 0.45;
      shell.enableDoppler = false;
      audio->playClip3D("shell_casing", shell);
    }
  }

  void tickStep6TacticalSystems(const shooter::Vec3& player_pos, double dt_s) {
    const shooter::Vec3 eye_pos{player_pos.x, player_pos.y + 1.62, player_pos.z};
    const shooter::Vec3 fwd =
        shooter::lookDirection(static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));

    // Tab / KeyI: toggle Grid Inventory & Stash modal.
    if (action_map.wasPressed("inventory")) {
      setInventoryOpen(!hud_state.inventory_open);
    }

    // KeyZ: BVH-raycasted 3D squad ping.
    if (action_map.wasPressed("ping")) {
      const shooter::gameplay::SquadPing ping = squad.placePingRaycast(
          local_player_id,
          0,
          shooter::gameplay::PingKind::Enemy,
          eye_pos,
          fwd,
          bvh,
          180.0);
      const double dist = shooter::distance(eye_pos, ping.position);
      hud_state.pushKillFeed("[SQUAD] PING MARKED " +
                             std::to_string(static_cast<int>(std::lround(dist))) + "M");
      // Step 12: tactical radio PTT click confirms the squad ping went out.
      ensureExtendedCombatAudio();
      playRadioClick(false);
      playRadioClick(true);
    }

    // KeyX / Digit6: deploy smoke cloud ahead of player.
    if (action_map.wasPressed("smoke")) {
      if (smoke_cooldown_s <= 0.0 && smoke_charges > 0) {
        const shooter::Vec3 fwd_flat =
            shooter::normalized(shooter::Vec3{fwd.x, 0.0, fwd.z}, {0.0, 0.0, -1.0});
        const shooter::Vec3 smoke_pos = player_pos + fwd_flat * 6.5;
        (void)tactical.deploySmoke(smoke_pos, 4.5, 14.0);
        --smoke_charges;
        smoke_cooldown_s = kSmokeCooldownS;
        hud_state.pushKillFeed("[TACTICAL] SMOKE SCREEN DEPLOYED (" +
                               std::to_string(smoke_charges) + " LEFT)");
      } else if (smoke_charges <= 0) {
        hud_state.pushKillFeed("[TACTICAL] NO SMOKE CHARGES");
      } else {
        hud_state.pushKillFeed("[TACTICAL] SMOKE RELOADING");
      }
    }

    // KeyC: trigger flashbang forward and evaluate concussion into tactical system.
    if (action_map.wasPressed("flashbang")) {
      if (flash_cooldown_s <= 0.0) {
        const shooter::Vec3 fwd_flat =
            shooter::normalized(shooter::Vec3{fwd.x, 0.0, fwd.z}, {0.0, 0.0, -1.0});
        const shooter::Vec3 flash_pos = player_pos + fwd_flat * 7.0 + shooter::Vec3{0.0, 1.1, 0.0};
        const shooter::gameplay::FlashbangResult flash_res =
            shooter::gameplay::TacticalUtilitySystem::evaluateFlashbang(
                flash_pos, eye_pos, fwd, bvh, 16.0);
        tactical.applyFlash(flash_res);
        flash_cooldown_s = kFlashCooldownS;
        pe_scene.vfx.spawnExplosion(flash_pos, 3.2);
        hud_state.pushKillFeed("[TACTICAL] FLASHBANG DETONATED");
      } else {
        hud_state.pushKillFeed("[TACTICAL] FLASH RELOADING");
      }
    }

    (void)dt_s;
  }

  void tickGameplaySystems(const shooter::Vec3& player_pos, bool ws_live, double dt_s = shooter::kFixedDt) {
    // Step 6 tactical utility & inventory modal keys.
    tickStep6TacticalSystems(player_pos, dt_s);

    // Step 6 utility cooldowns and squad/ping aging.
    if (smoke_cooldown_s > 0.0) {
      smoke_cooldown_s = std::max(0.0, smoke_cooldown_s - dt_s);
    }
    if (flash_cooldown_s > 0.0) {
      flash_cooldown_s = std::max(0.0, flash_cooldown_s - dt_s);
    }
    tactical.step(dt_s);
    squad.step(dt_s);

    // Step 12: advance lean/prone/slide/mount/mag-check and track the E lean hold.
    if (e_key_down) {
      e_lean_hold_s += dt_s;
    }
    stepTacticalMovement(dt_s, ws_live);
    stepStep14Cover(dt_s, ws_live);
    stepStep15Systems(player_pos, ws_live, dt_s);
    // Step 16: unique-ability mobs, lairs, boss phases and the Bestiary codex.
    stepStep16Mobs(player_pos, ws_live, dt_s);
    // Step 17: biome sampling, arcane portal teleports and rift/spore exposure.
    stepStep17Biomes(player_pos, ws_live, dt_s);
    // Step 18: wildlife ecology, wind/scent stealth, venom and 3D rig sync.
    stepStep18Wildlife(player_pos, ws_live, dt_s);
    // Step 19: multi-level dungeon simulation, hazards, encounters & tactical building.
    stepStep19Dungeon(player_pos, ws_live, dt_s);
    stepEditorArcanePortals(player_pos, currentCharacterCopy().alive, dt_s);
    if (mag_check_hold_s > 0.0) {
      mag_check_hold_s = std::max(0.0, mag_check_hold_s - dt_s);
    }

    // Step 6 sprint stamina telemetry (0..100).
    const shooter::CharacterProxyState& local_ch =
        ws_live ? ws_client->predicted().localPredictedState() : client.localPredictedState();
    const bool moving_fwd = (action_map.isDown("move_forward") || action_map.axis("move_forward") > 0.15);
    const bool sprinting =
        local_ch.alive && action_map.isDown("sprint") && moving_fwd && stamina > 1.0;
    if (sprinting) {
      stamina = std::max(0.0, stamina - 18.0 * dt_s);
    } else if (!action_map.isDown("sprint")) {
      stamina = std::min(100.0, stamina + 16.0 * dt_s);
    }

    // KeyE: talk to Safe-Zone NPC if near, else interact with doors/breakers, else crates/loot.
    // Step 12: a quick `E` tap interacts while a hold leans right, so the tap is
    // resolved on key release instead of a raw action binding.
    if (action_map.wasPressed("interact")) {
      e_tap_interact_pending = true;
      // Step 17: an `E` tap next to an Arcane portal pad triggers the transfer
      // on the next biome fixed tick.
      biome_interact_latch = biome_interact_latch || is_biome_world_map;
      dungeon_interact_latch = dungeon_interact_latch || is_dungeon_map;
    }
    if (e_tap_interact_pending) {
      e_tap_interact_pending = false;
      // Step 17: the resolved `E` tap (on key release) also latches a portal
      // transfer, so it works even though `interact` has no raw action binding.
      biome_interact_latch = biome_interact_latch || is_biome_world_map;
      dungeon_interact_latch = dungeon_interact_latch || is_dungeon_map;
      // Step 18: the Village butcher trade owns the `E` tap inside the hub, so the
      // whole hunting loop pays out before any door / crate / NPC target resolves.
      if (trySellHuntingHaulAtVillage(player_pos)) {
        biome_interact_latch = false;
      } else if (const auto* near_npc = npc_registry.findNearest(player_pos, 3.4)) {
        hud_state.inventory_tab = std::clamp(near_npc->modal_tab_index, 0, 4);
        setInventoryOpen(true);
        hud_state.pushKillFeed("[ALL] TALKING TO " + near_npc->name);
      } else {
        const std::string act_msg = interactive_world.interactNearest(player_pos, 2.8, false);
        if (!act_msg.empty()) {
          hud_state.pushKillFeed("[ALL] " + act_msg);
          if (act_msg.find("POWER CUT") != std::string::npos ||
              act_msg.find("POWER RESTORED") != std::string::npos) {
            applyFloorPowerLighting();
          }
          playSfxTone("ui_click");
        } else {
          // Step 12: a landed airdrop crate outranks crates and floor loot.
          std::uint32_t loot_credits = 0u;
          std::uint16_t loot_weapon = 0u;
          const std::string drop_msg = security_events.lootAirdropNearest(
              player_pos, &interactive_world, &loot_credits, &loot_weapon, 3.2);
          if (!drop_msg.empty()) {
            hud_state.pushKillFeed("[RAID] " + drop_msg);
            if (loot_credits > 0u) {
              wallet_credits += loot_credits;
              saveWalletPersistence();
            }
            if (loot_weapon >= 1u && loot_weapon <= 7u) {
              (void)ground_weapons.spawnGroundWeapon(
                  loot_weapon, player_pos + shooter::Vec3{0.9, 0.0, 0.0}, 0.0);
              third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
            }
            pushRaidBanner("[RAID] AIRDROP LOOTED");
            playSfxTone("ui_click");
          } else {
            // Step 15: check ladder / zipline traversal before crates and floor loot.
            if (!tryVerticalTraversalInteract(player_pos)) {
              // Step 18: the Village hunter trade pays out first, then a carcass at
              // the operator's feet, then the normal crate / floor loot pass. Both
              // helpers self-gate so a nearby door / pickup keeps its priority.
              if (!trySellHuntingHaulAtVillage(player_pos) &&
                  !tryFieldDressWildlife(player_pos)) {
                searchNearestCrateOrPickupLoot(player_pos);
              }
            }
          }
        }
      }
    }

    // Step 8: tick multi-beacon respawn system, spawn grace protection, and stealth params.
    respawn.step(dt_s, server, &player_inventory, &mail_box, sim_time_s);
    if (respawn.isInSpawnGrace(local_player_id)) {
      if (auto* slot = findLocalServerSlotMut()) {
        slot->character.health = std::max(slot->character.health, 100.0f);
        slot->character.armor = std::max(slot->character.armor, 50.0f);
        slot->character.alive = true;
      }
    }
    if (recent_shot_timer_s > 0.0) {
      recent_shot_timer_s = std::max(0.0, recent_shot_timer_s - dt_s);
    }

    shooter::gameplay::StealthEnvironmentParams stealth{};
    stealth.ambient_darkness = std::clamp(
        day_night.darkness() + interactive_world.floorPowerDarknessBonus(player_pos), 0.0, 1.0);
    stealth.target_flashlight_on = flashlight_on;
    stealth.target_crouching = (local_ch.stance == shooter::Stance::Crouching);
    stealth.target_suppressed = attachment_mods.suppressed;
    stealth.target_firing_recently = (recent_shot_timer_s > 0.0);
    const double vis_pen = std::clamp(weather.visibilityPenalty(), 0.0, 0.6);
    stealth.base_vision_range_m = 48.0 * (1.0 - 0.75 * vis_pen);
    stealth.base_hearing_range_m = 42.0 * (1.0 - 0.65 * vis_pen);
    // Step 17: the live biome modulates how easy the operator is to spot and how
    // loud their footsteps read (Summer bushes hide, Winter snow / steel ring out).
    if (is_biome_world_map) {
      const shooter::gameplay::BiomeCombatModifiers& bm =
          biome_world.sampleAt(player_pos).mods;
      const double vis_scale = std::clamp(bm.stealth_visibility_scale, 0.35, 1.65);
      const double step_scale = std::clamp(bm.footstep_noise_scale, 0.45, 1.85);
      stealth.base_vision_range_m *= vis_scale;
      stealth.base_hearing_range_m *= step_scale;
    }
    director.setStealthEnvironment(stealth);

    // Step 11: sample hazard zones every tick, Geiger FX, gas mask protection, and damage.
    last_hazard_sample = interactive_world.sampleHazards(player_pos, dt_s, gas_mask);
    if (last_hazard_sample.geiger_click_now) {
      playSfxTone("geiger_click");
    }
    if (last_hazard_sample.in_hazard && !was_in_hazard) {
      was_in_hazard = true;
      hud_state.pushKillFeed("[HAZARD] ENTERED " + last_hazard_sample.label);
    } else if (!last_hazard_sample.in_hazard && was_in_hazard) {
      was_in_hazard = false;
      hud_state.pushKillFeed("[HAZARD] CLEAR OF " + last_hazard_sample.label);
    }
    if (gas_mask.equipped && gas_mask.filter_ratio <= 0.02 && !mask_filter_warned) {
      mask_filter_warned = true;
      hud_state.pushKillFeed("[MASK] FILTER DEPLETED");
    } else if (gas_mask.filter_ratio > 0.25) {
      mask_filter_warned = false;
    }
    if (last_hazard_sample.damage_this_tick > 0.0 &&
        !dev_state.god_mode &&
        !director.isInsideAnySafeZone(player_pos) &&
        !respawn.isInSpawnGrace(local_player_id) &&
        local_ch.alive) {
      const float dmg = static_cast<float>(last_hazard_sample.damage_this_tick);
      if (ws_live) {
        ws_hazard_health_debt = std::min(99.0f, ws_hazard_health_debt + dmg);
        ws_consumable_state.health = std::max(0.1f, ws_consumable_state.health - dmg);
        if (ws_consumable_state.health <= 0.15f) {
          ws_consumable_state.alive = false;
        }
      } else if (auto* slot = findLocalServerSlotMut()) {
        slot->character.health = std::max(0.0f, slot->character.health - dmg);
        if (slot->character.health <= 0.0f) {
          slot->character.alive = false;
        }
      }
    }

    // Step 13: the Med Station module accelerates Safe-Zone wound recovery, so a
    // Hideout upgrade is felt as faster healing between raids.
    if (hud_state.in_safe_zone && hideout_bonuses.heal_speed_scale > 1.001) {
      if (!ws_live) {
        if (auto* slot = findLocalServerSlotMut()) {
          if (slot->character.alive && slot->character.health < 100.0f) {
            slot->character.health = std::min(
                100.0f,
                slot->character.health +
                    static_cast<float>(4.0 * hideout_bonuses.heal_speed_scale * dt_s));
          }
        }
      } else {
        ws_hazard_health_debt =
            std::max(0.0f,
                     ws_hazard_health_debt -
                         static_cast<float>(4.0 * hideout_bonuses.heal_speed_scale * dt_s));
      }
    }

    // Update nearby interact prompt (Safe-Zone NPC, interactive doors/breakers, crate, loot drop).
    {
      if (const auto* near_npc = npc_registry.findNearest(player_pos, 3.4)) {
        hud_state.interact_prompt =
            "[E] TALK TO " + near_npc->name + " (" + near_npc->title + ")";
      } else {
        const std::string iw_prompt = interactive_world.nearestInteractPrompt(player_pos, 2.8);
        if (!iw_prompt.empty()) {
          hud_state.interact_prompt = iw_prompt;
        } else {
          const std::uint32_t near_crate = crate_registry.findNearestUnsearched(player_pos, 3.2);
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
              if (!d.picked_up && shooter::distance(player_pos, d.position) <= 3.0) {
                near_drop = true;
                drop_lbl = d.item.label;
                break;
              }
            }
            hud_state.interact_prompt = near_drop ? ("[E] PICKUP " + drop_lbl) : "";
          }
        }
      }
      // Step 10 context prompts take priority: floor weapon pickup and fence vaulting.
      if (const auto* gw = ground_weapons.findNearest(player_pos, 2.6)) {
        hud_state.interact_prompt = "[F] PICK UP " + gw->label;
      } else if (!action_anim.state().isActive() &&
                 shooter::gameplay::probeVaultAhead(
                     player_pos, static_cast<double>(yaw_rad), bvh)
                     .can_vault) {
        hud_state.interact_prompt = "[SPACE] VAULT FENCE";
      }
      // Step 12: a landed airdrop crate outranks every other interact prompt.
      const std::string drop_prompt = security_events.nearestAirdropPrompt(player_pos, 3.2);
      if (!drop_prompt.empty()) {
        hud_state.interact_prompt = drop_prompt;
      }
    }

    // Auto-advance VisitUpperDeck contract once the player ascends above deck 0.
    if (!visit_upper_deck_recorded &&
        ((is_parkhaus_map && player_pos.y >= 3.0) ||
         (!is_parkhaus_map && player_pos.y >= 3.5))) {
      visit_upper_deck_recorded = true;
      advanceQuest(shooter::gameplay::QuestObjectiveKind::VisitUpperDeck, 1u);
    }

    // KeyF: floor weapon pickup takes priority (handled in the key handler),
    // otherwise cycle attachment loadouts.
    if (action_map.wasPressed("cycle_attachment")) {
      const bool near_ground_weapon =
          ground_weapons.findNearest(currentLocalPlayerPos(), 2.6) != nullptr;
      if (suppress_attach_cycle || near_ground_weapon) {
        suppress_attach_cycle = false;
      } else {
        cycleAttachmentLoadout();
      }
    }

    // KeyM: live toggle between Domination and Extraction modes.
    if (action_map.wasPressed("toggle_mode")) {
      switchGameMode();
    }

    // Character state for timed consumables (plate / medkit).
    shooter::CharacterProxyState consumable_ch{};
    if (ws_live) {
      const auto& pred_ch = ws_client->predicted().localPredictedState();
      if (!ws_consumable_initialized || !pred_ch.alive || pred_ch.health < 25.0f) {
        ws_consumable_state = pred_ch;
        ws_hazard_health_debt = 0.0f;
        ws_consumable_initialized = true;
      } else {
        ws_consumable_state.entity_id = pred_ch.entity_id;
        ws_consumable_state.position = pred_ch.position;
        ws_consumable_state.alive = pred_ch.alive;
        ws_consumable_state.health =
            std::max(0.5f, pred_ch.health - ws_hazard_health_debt);
        ws_consumable_state.armor = std::max(ws_consumable_state.armor, pred_ch.armor);
      }
      consumable_ch = ws_consumable_state;
    } else {
      if (auto* slot = findLocalServerSlotMut()) {
        consumable_ch = slot->character;
      } else {
        consumable_ch = client.localPredictedState();
      }
    }

    // Digit4: start inserting armor plate.
    if (action_map.wasPressed("use_plate")) {
      if (player_inventory.startInsertArmorPlate(consumable_ch)) {
        hud_state.pushKillFeed("[ALL] APPLYING ARMOR PLATE...");
      } else if (player_inventory.using_plate) {
        hud_state.pushKillFeed("[ALL] ALREADY APPLYING PLATE");
      } else if (player_inventory.armor_plates == 0) {
        hud_state.pushKillFeed("[ALL] NO ARMOR PLATES");
      } else if (consumable_ch.armor >= 99.5f) {
        hud_state.pushKillFeed("[ALL] ARMOR ALREADY FULL");
      } else if (player_inventory.using_medkit) {
        hud_state.pushKillFeed("[ALL] BUSY USING MEDKIT");
      }
    }

    // Digit5: start using medkit.
    if (action_map.wasPressed("use_medkit")) {
      if (player_inventory.startUseMedkit(consumable_ch)) {
        hud_state.pushKillFeed("[ALL] USING MEDKIT...");
      } else if (player_inventory.using_medkit) {
        hud_state.pushKillFeed("[ALL] ALREADY USING MEDKIT");
      } else if (player_inventory.medkits == 0) {
        hud_state.pushKillFeed("[ALL] NO MEDKITS");
      } else if (consumable_ch.health >= 99.5f) {
        hud_state.pushKillFeed("[ALL] HEALTH ALREADY FULL");
      } else if (player_inventory.using_plate) {
        hud_state.pushKillFeed("[ALL] BUSY INSERTING PLATE");
      }
    }

    const bool medkit_was_running = player_inventory.using_medkit;
    player_inventory.stepConsumables(consumable_ch, shooter::kFixedDt);
    // Step 18: a completed medkit `[Digit5]` also flushes any spider venom load and
    // grants the same 12 s resistance window the poison warning banner advertises.
    if (medkit_was_running && !player_inventory.using_medkit &&
        wildlife_sys.venomIntensity() > 0.01) {
      wildlife_sys.cureVenom(12.0);
      hud_state.venom_intensity = wildlife_sys.venomIntensity();
      hud_state.pushKillFeed("MEDKIT CURED SPIDER VENOM");
      pushRaidBanner("[HUNT] VENOM FLUSHED - 12s RESISTANCE", 3.0);
    }
    if (ws_live) {
      ws_consumable_state = consumable_ch;
    } else if (auto* slot = findLocalServerSlotMut()) {
      slot->character.health = consumable_ch.health;
      slot->character.armor = consumable_ch.armor;
    }

    // Build character snapshot list and step active game mode.
    std::vector<shooter::CharacterProxyState> chars;
    if (ws_live) {
      const auto& pred = ws_client->predicted();
      if (pred.localPredictedState().entity_id != shooter::kInvalidEntityId) {
        chars.push_back(pred.localPredictedState());
      }
      for (const auto& re : pred.remoteEntities()) {
        shooter::CharacterProxyState cs{};
        cs.entity_id = re.entity_id;
        cs.position = re.position;
        cs.velocity = re.velocity;
        cs.yaw_rad = re.yaw_rad;
        cs.pitch_rad = re.pitch_rad;
        cs.stance = re.stance;
        cs.health = re.health;
        cs.armor = re.armor;
        cs.alive = re.alive;
        cs.team_id = re.team_id;
        chars.push_back(cs);
      }
    } else {
      chars.reserve(server.players().size());
      for (const auto& slot : server.players()) {
        chars.push_back(slot.character);
      }
    }

    if (game_modes.mode() == shooter::gameplay::GameModeKind::Domination) {
      game_modes.stepDomination(chars, shooter::kFixedDt);
    } else {
      std::unordered_map<shooter::EntityId, shooter::gameplay::PlayerInventory> inv_map;
      inv_map[local_player_id] = player_inventory;
      std::vector<shooter::gameplay::ExtractionReceipt> receipts;
      game_modes.stepExtraction(chars, inv_map, shooter::kFixedDt, receipts);
      auto it = inv_map.find(local_player_id);
      if (it != inv_map.end()) {
        player_inventory = it->second;
      }
      for (const auto& receipt : receipts) {
        if (receipt.player_id == local_player_id) {
          hud_state.pushKillFeed(
              "[LOOT] EXTRACTED: " + std::to_string(receipt.credits_extracted) + " CR (" +
              std::to_string(receipt.items_extracted) + " ITEMS)");
          if (receipt.credits_extracted > 0u) {
            advanceQuest(shooter::gameplay::QuestObjectiveKind::ExtractCredits,
                         receipt.credits_extracted);
          }
        }
      }
    }
  }

  void stepFixedTick() {
    applyGodModeClamp();
    action_map.beginTick();
    const bool ads_active = action_map.isDown("ads");
    const std::pair<double, double> look_delta = action_map.consumeLookDelta(ads_active);
    // Step 13: an airborne FPV drone owns the look stick, and the replay FreeCam
    // steers from its own accumulated mouse delta instead of the operator view.
    tick_look_delta_ = look_delta;
    const bool piloting_drone = gadgets.drone().active;
    if (replay_open) {
      replay_playback.rotateFreeCam(-replay_look_dx * 0.0042, -replay_look_dy * 0.0035);
      replay_look_dx = 0.0;
      replay_look_dy = 0.0;
      tick_look_delta_ = {0.0, 0.0};
    } else if (!piloting_drone) {
      yaw_rad = static_cast<float>(
          std::remainder(static_cast<double>(yaw_rad) + look_delta.first, 2.0 * kPi));
      pitch_rad = static_cast<float>(std::clamp(
          static_cast<double>(pitch_rad) + look_delta.second, -1.45, 1.45));
    }

    const shooter::InputCmd raw_cmd = buildInputCommand();
    if (isWsLive()) {
      (void)ws_client->sendInputTick(raw_cmd, bvh, shooter::kFixedDt, sim_time_s);
      const std::size_t before = pending_combat_events.size();
      ws_client->poll(sim_time_s, bvh, pending_combat_events);
      const shooter::EntityId local_id = ws_client->localEntityId();
      const shooter::CharacterProxyState& local_state =
          ws_client->predicted().localPredictedState();
      {
        shooter::net::WorldSnapshotPacket ws_snap{};
        ws_snap.server_tick = sim_tick;
        ws_snap.server_time_s = sim_time_s;
        if (local_state.entity_id != shooter::kInvalidEntityId) {
          shooter::net::ReplicatedEntityState le{};
          le.entity_id = local_state.entity_id;
          le.position = local_state.position;
          le.velocity = local_state.velocity;
          le.yaw_rad = local_state.yaw_rad;
          le.pitch_rad = local_state.pitch_rad;
          le.stance = local_state.stance;
          le.health = local_state.health;
          le.armor = local_state.armor;
          le.alive = local_state.alive;
          le.team_id = local_state.team_id;
          ws_snap.entities.push_back(le);
        }
        for (const auto& re : ws_client->predicted().remoteEntities()) {
          ws_snap.entities.push_back(re);
        }
        interpolator.pushSnapshot(ws_snap, sim_time_s);
      }
      for (std::size_t ei = before; ei < pending_combat_events.size(); ++ei) {
        const auto& ev = pending_combat_events[ei];
        total_impacts += ev.impacts.size();
        total_detonations += ev.detonations.size();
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
      tickGameplaySystems(local_state.position, true, shooter::kFixedDt);
      stepStep13Systems(local_state.position, shooter::kFixedDt);
      updatePrevHealthMaps();
      applyGodModeClamp();
      ++sim_tick;
      sim_time_s += shooter::kFixedDt;
      return;
    }

    // Step 7: snapshot Safe Zone state before stepping bots/world.
    director.snapshotPreTickSafePlayers(server);
    director.stepTacticalBots(server, bvh, &tactical, shooter::kFixedDt);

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

    if (!is_dungeon_map && alife_initialized && alife_enabled) {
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

    const auto& local_state = client.localPredictedState();
    server.stepTick();
    director.enforcePostTickSafeZoneProtection(server);

    // Detect bot bolting / jamming sounds and local player death / bolting / jamming.
    {
      std::size_t bot_idx = 0;
      for (const auto& slot : server.players()) {
        if (slot.character.entity_id == local_player_id || !slot.is_bot) {
          continue;
        }
        if (bot_idx < prev_bot_phases.size()) {
          const auto new_phase = slot.primary_weapon.phase;
          const auto old_phase = prev_bot_phases[bot_idx];
          if (new_phase != old_phase) {
            if (new_phase == shooter::weapons::WeaponPhase::BoltCycling) {
              playSfxTone("bolt_cycle");
            } else if (new_phase == shooter::weapons::WeaponPhase::Jammed) {
              playSfxTone("jam");
            }
          }
          prev_bot_phases[bot_idx] = new_phase;
        }
        ++bot_idx;
      }
    }
    if (const auto* local_slot_now = server.findPlayer(local_player_id)) {
      const auto cur_phase = local_slot_now->primary_weapon.phase;
      if (cur_phase != prev_local_weapon_phase) {
        if (cur_phase == shooter::weapons::WeaponPhase::BoltCycling) {
          playSfxTone("bolt_cycle");
        } else if (cur_phase == shooter::weapons::WeaponPhase::Jammed) {
          playSfxTone("jam");
          hud_state.pushKillFeed("[WEAPON] JAMMED - PRESS R TO CLEAR");
        } else if (cur_phase == shooter::weapons::WeaponPhase::ClearingJam) {
          playSfxTone("bolt_cycle");
        }
      }
      prev_local_weapon_phase = cur_phase;

      if (was_local_alive && !local_slot_now->character.alive) {
        ++local_deaths;
        match_stats.deaths = local_deaths;
        addReplayMarker("death", "OPERATOR ELIMINATED", 3);
        // Step 13: ALPHA-2 sprints over to revive the downed operator.
        awaiting_ally_revive = true;
        respawn_timer_s = 0.0;
        hud_state.player_dead = true;
        hud_state.inventory_open = false;
        const bool was_insured = respawn.playerState(local_player_id).gear_insured;
        respawn.confirmDeath(local_player_id, &player_inventory, &mail_box, sim_time_s, 2.0);
        syncStep8UiLists();
        if (was_insured) {
          hud_state.pushKillFeed("[COMBAT] ELIMINATED - INSURED GEAR SHIPPED TO MAIL");
        } else {
          hud_state.pushKillFeed("[COMBAT] ELIMINATED - PRESS [1/2/3] OR [SPACE] TO REDEPLOY");
        }
        if (fs::dom::pointerLockElement() == canvas) {
          fs::dom::exitPointerLock();
        }
      }
      was_local_alive = local_slot_now->character.alive;
    }

    // Step 7: barrel detonations and breakable glass combat effects.
    pending_barrel_blasts.clear();
    director.processCombatEffects(server,
                                  bvh,
                                  loot_registry,
                                  match_stats,
                                  local_player_id,
                                  pending_barrel_blasts);
    for (const auto& blast : pending_barrel_blasts) {
      pe_scene.vfx.spawnExplosion(blast.position, blast.blast_radius_m);
      playSfxTone("barrel_boom");
      // Step 16: barrel blasts chain into mobs and lairs as well.
      applyMobExplosionAt(blast.position, blast.blast_radius_m, 120.0);
      // Step 18: and into the wildlife field.
      applyWildlifeExplosionAt(blast.position, blast.blast_radius_m, 120.0);
      advanceQuest(shooter::gameplay::QuestObjectiveKind::DetonateBarrels, 1u);
      if (ws_client && ws_client->isConnected()) {
        shooter::net::WorldSyncEvent ev{};
        ev.kind = shooter::net::WorldSyncEventKind::BarrelDetonated;
        ev.target_id = blast.barrel_id;
        ev.actor_id = local_player_id;
        ev.position = blast.position;
        ev.team_id = 0;
        ws_client->sendWorldAction(ev);
      }
    }
    if (const auto* local_slot_now = server.findPlayer(local_player_id)) {
      respawn_timer_s = local_slot_now->character.alive ? 0.0 : (respawn_timer_s + shooter::kFixedDt);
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
    total_detonations += server.lastTickDetonations().size();

    // Step gameplay systems (loot, attachments, consumables, modes) before snapshot.
    const auto* local_slot = server.findPlayer(local_player_id);
    const shooter::Vec3 local_pos =
        (local_slot != nullptr) ? local_slot->character.position : local_state.position;
    tickGameplaySystems(local_pos, false, shooter::kFixedDt);
    // Step 13: gadgets, ALPHA-2, Raid Contract, Killhouse, market and 10 Hz replay.
    stepStep13Systems(local_pos, shooter::kFixedDt);

    // Feed local authoritative combat events into 3D VFX and spatial audio.
    {
      const shooter::Vec3 eye_pos{
          local_pos.x,
          local_pos.y + 1.62,
          local_pos.z};
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      const shooter::Vec3 aim_dir = shooter::lookDirection(
          static_cast<double>(yaw_rad),
          static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad);
      const shooter::Vec3 right_dir{std::cos(static_cast<double>(yaw_rad)),
                                    0.0,
                                    -std::sin(static_cast<double>(yaw_rad))};
      const shooter::gameplay::CoverApertureCombatState& cst = cover_ctrl.state();
      const double eff_recoil = std::min(tactical_move.state().mount_recoil_mult,
                                         cst.recoil_mult);
      std::vector<shooter::net::ShotFiredNetEvent> local_shots;
      local_shots.reserve(server.lastTickShots().size());
      std::vector<shooter::combat::TracerSegment> local_tracers = server.lastTickTracers();
      for (const auto& s : server.lastTickShots()) {
        shooter::Vec3 muzzle_vis = s.muzzle_pos;
        if (s.shooter_id == local_player_id) {
          const bool is_blind = cst.blind_fire_active;
          weapon_viewmodel.triggerShot(true);
          // Step 15: barrel and suppressor thermal heat buildup + mirage sway.
          optics_ctrl.onShotFired(s.weapon_id, has_suppressor);
          if (is_blind) {
            muzzle_vis = cover_ctrl.effectiveMuzzleOrigin(eye_pos, aim_dir, right_dir);
            blind_fire_kick_rad_ =
                std::min(0.13, blind_fire_kick_rad_ + 0.048);
          } else {
            blind_fire_kick_rad_ =
                std::min(0.09, blind_fire_kick_rad_ + 0.014 * eff_recoil);
          }
          // Step 13: every operator round sweeps the ceiling lights, armed
          // tripwire mines and the Killhouse plate course.
          forwardLocalShotToStep13(muzzle_vis, s.dir);
        }
        local_shots.push_back(shooter::net::ShotFiredNetEvent{
            .shooter_id = s.shooter_id,
            .weapon_id = s.weapon_id,
            .muzzle_pos = muzzle_vis,
            .dir = s.dir,
        });
      }
      if (cst.blind_fire_active) {
        const shooter::Vec3 blind_muzzle =
            cover_ctrl.effectiveMuzzleOrigin(eye_pos, aim_dir, right_dir);
        for (auto& tr : local_tracers) {
          if (shooter::distance(tr.start, eye_pos) < 1.6) {
            tr.start = blind_muzzle;
          }
        }
      }
      dispatchCombatEvents(local_shots,
                           local_tracers,
                           server.lastTickImpacts(),
                           server.lastTickDetonations(),
                           eye_pos,
                           fwd);
    }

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
          client.applyServerSnapshot(decoded, bvh);
          interpolator.pushSnapshot(decoded, sim_time_s);
        }
      }
    }

    updatePrevHealthMaps();
    applyGodModeClamp();
    ++sim_tick;
    sim_time_s += shooter::kFixedDt;
  }

  void drawScreenOverlays(fs::Ctx2D& g, int w, int h) {
    const double sw = static_cast<double>(w);
    const double sh = static_cast<double>(h);
    const double supp = std::clamp(hud_state.suppression_alpha, 0.0, 1.0);
    if (supp > 0.01) {
      const double cx = sw * 0.5;
      const double cy = sh * 0.5;
      const double inner_r = std::min(sw, sh) * 0.24;
      const double outer_r = std::hypot(cx, cy);
      const fs::CanvasGradient grad =
          g.createRadialGradient(cx, cy, inner_r, cx, cy, outer_r);
      grad.addColorStop(0.0, "rgba(8, 10, 9, 0.0)");
      grad.addColorStop(0.65, rgbaCss(8, 10, 9, 0.38 * supp));
      grad.addColorStop(1.0, rgbaCss(4, 6, 5, 0.86 * supp));
      g.fillStyle(grad);
      g.fillRect(0.0, 0.0, sw, sh);
    }

    const double flash = std::clamp(hud_state.flash_blind_alpha, 0.0, 1.0);
    if (flash > 0.01) {
      const double cx = sw * 0.5;
      const double cy = sh * 0.5;
      const double outer_r = std::hypot(cx, cy);
      const fs::CanvasGradient grad =
          g.createRadialGradient(cx, cy, outer_r * 0.08, cx, cy, outer_r);
      grad.addColorStop(0.0, rgbaCss(255, 255, 250, 0.96 * flash));
      grad.addColorStop(0.55, rgbaCss(248, 246, 236, 0.82 * flash));
      grad.addColorStop(1.0, rgbaCss(230, 226, 210, 0.58 * flash));
      g.fillStyle(grad);
      g.fillRect(0.0, 0.0, sw, sh);
    }

    if (hud_state.nvg_enabled) {
      g.fillStyle("rgba(34, 232, 92, 0.16)");
      g.fillRect(0.0, 0.0, sw, sh);
      const double cx = sw * 0.5;
      const double cy = sh * 0.5;
      const double outer_r = std::hypot(cx, cy);
      const fs::CanvasGradient nvg_vig =
          g.createRadialGradient(cx, cy, outer_r * 0.42, cx, cy, outer_r);
      nvg_vig.addColorStop(0.0, "rgba(20, 80, 32, 0.0)");
      nvg_vig.addColorStop(1.0, "rgba(4, 24, 8, 0.58)");
      g.fillStyle(nvg_vig);
      g.fillRect(0.0, 0.0, sw, sh);
    }

    // Step 11: storm lightning subtle full-screen flash overlay.
    const double bolt_alpha = std::clamp(weather.lightningFlashAlpha(), 0.0, 1.0);
    if (bolt_alpha > 0.02) {
      g.fillStyle(rgbaCss(210, 226, 250, 0.28 * bolt_alpha));
      g.fillRect(0.0, 0.0, sw, sh);
    }

    // Step 11: wearable gas mask rubber respirator vignette + dual optical ports.
    if (gas_mask.equipped) {
      const double cx = sw * 0.5;
      const double cy = sh * 0.5;
      const double outer_r = std::hypot(cx, cy);
      const fs::CanvasGradient rubber =
          g.createRadialGradient(cx, cy, std::min(sw, sh) * 0.34, cx, cy, outer_r);
      rubber.addColorStop(0.0, "rgba(10, 13, 11, 0.0)");
      rubber.addColorStop(0.68, "rgba(8, 11, 9, 0.28)");
      rubber.addColorStop(1.0, "rgba(3, 5, 4, 0.78)");
      g.fillStyle(rubber);
      g.fillRect(0.0, 0.0, sw, sh);

      const double lens_dx = sw * 0.20;
      const double lens_rx = sw * 0.23;
      const double lens_ry = sh * 0.30;
      for (int side = -1; side <= 1; side += 2) {
        const double lx = cx + static_cast<double>(side) * lens_dx;
        g.strokeStyle("rgba(4, 6, 6, 0.78)");
        g.lineWidth(std::max(3.0, sh * 0.014));
        g.beginPath();
        g.ellipse(lx, cy, lens_rx, lens_ry, 0.0, 0.0, kPi * 2.0, false);
        g.stroke();
        g.strokeStyle("rgba(60, 82, 66, 0.50)");
        g.lineWidth(1.2);
        g.beginPath();
        g.ellipse(lx, cy, lens_rx + 2.5, lens_ry + 2.5, 0.0, 0.0, kPi * 2.0, false);
        g.stroke();
      }
      const fs::CanvasGradient bridge =
          g.createLinearGradient(cx - sw * 0.05, cy, cx + sw * 0.05, cy);
      bridge.addColorStop(0.0, "rgba(6, 8, 7, 0.0)");
      bridge.addColorStop(0.5, "rgba(6, 8, 7, 0.40)");
      bridge.addColorStop(1.0, "rgba(6, 8, 7, 0.0)");
      g.fillStyle(bridge);
      g.fillRect(cx - sw * 0.05, cy - lens_ry * 0.55, sw * 0.10, lens_ry * 1.10);
    }
  }

  void drawCrosshair(fs::Ctx2D& g, int w, int h) {
    const double cx = static_cast<double>(w) * 0.5;
    const double cy = static_cast<double>(h) * 0.5;
    const double ads = std::clamp(hud_state.ads_alpha, 0.0, 1.0);
    const double gap =
        std::max(3.0, hud_state.effective_spread_rad * 700.0 * (1.0 - 0.55 * ads));
    const double arm =
        std::max(5.0, std::min(static_cast<double>(w), static_cast<double>(h)) * 0.018);

    const double x0 = cx - gap;
    const double x1 = cx - gap - arm;
    const double x2 = cx + gap;
    const double x3 = cx + gap + arm;
    const double y0 = cy - gap;
    const double y1 = cy - gap - arm;
    const double y2 = cy + gap;
    const double y3 = cy + gap + arm;

    g.lineCap("round");

    g.strokeStyle("rgba(6, 10, 8, 0.65)");
    g.lineWidth(3.4);
    g.beginPath();
    g.moveTo(cx, y0);
    g.lineTo(cx, y1);
    g.moveTo(cx, y2);
    g.lineTo(cx, y3);
    g.moveTo(x0, cy);
    g.lineTo(x1, cy);
    g.moveTo(x2, cy);
    g.lineTo(x3, cy);
    g.stroke();

    g.strokeStyle("rgba(232, 238, 224, 0.92)");
    g.lineWidth(1.6);
    g.beginPath();
    g.moveTo(cx, y0);
    g.lineTo(cx, y1);
    g.moveTo(cx, y2);
    g.lineTo(cx, y3);
    g.moveTo(x0, cy);
    g.lineTo(x1, cy);
    g.moveTo(x2, cy);
    g.lineTo(x3, cy);
    g.stroke();

    if (ads > 0.5) {
      g.fillStyle(rgbaCss(216, 169, 72, 0.96));
      g.beginPath();
      g.arc(cx, cy, 1.8, 0.0, kPi * 2.0, false);
      g.fill();
    }
  }

  void drawHitMarker(fs::Ctx2D& g, int w, int h) {
    if (hud_state.hit_marker == shooter::render::HitMarkerKind::None ||
        hud_state.hit_marker_timer_s <= 0.0) {
      return;
    }
    const double cx = static_cast<double>(w) * 0.5;
    const double cy = static_cast<double>(h) * 0.5;
    const double ads = std::clamp(hud_state.ads_alpha, 0.0, 1.0);
    const double gap =
        std::max(3.0, hud_state.effective_spread_rad * 700.0 * (1.0 - 0.55 * ads));
    const double inner = std::max(10.0, gap + 3.0);
    const double outer = inner + 9.0;
    const double fade = std::clamp(hud_state.hit_marker_timer_s / 0.22, 0.35, 1.0);

    int r = 245;
    int gr = 248;
    int b = 238;
    double alpha = fade * 0.95;
    double line_width = 2.6;

    switch (hud_state.hit_marker) {
      case shooter::render::HitMarkerKind::Body:
        break;
      case shooter::render::HitMarkerKind::Armor:
        r = 216;
        gr = 169;
        b = 72;
        break;
      case shooter::render::HitMarkerKind::Headshot:
      case shooter::render::HitMarkerKind::Kill:
        r = 255;
        gr = 56;
        b = 60;
        alpha = fade;
        line_width = 3.0;
        break;
      case shooter::render::HitMarkerKind::None:
        return;
    }

    const double diag = 0.70710678118654752440;
    const double d0 = inner * diag;
    const double d1 = outer * diag;

    g.strokeStyle(rgbaCss(r, gr, b, alpha));
    g.lineWidth(line_width);
    g.lineCap("round");
    g.beginPath();
    g.moveTo(cx - d0, cy - d0);
    g.lineTo(cx - d1, cy - d1);
    g.moveTo(cx + d0, cy - d0);
    g.lineTo(cx + d1, cy - d1);
    g.moveTo(cx - d0, cy + d0);
    g.lineTo(cx - d1, cy + d1);
    g.moveTo(cx + d0, cy + d0);
    g.lineTo(cx + d1, cy + d1);
    g.stroke();
  }

  void drawDamageIndicators(fs::Ctx2D& g, int w, int h) {
    const double cx = static_cast<double>(w) * 0.5;
    const double cy = static_cast<double>(h) * 0.5;
    const double radius = static_cast<double>(std::min(w, h)) * 0.18;
    const double half_sweep = 0.34;

    for (const auto& ind : hud_state.damage_indicators) {
      if (ind.lifetime_s <= 0.0 || ind.age_s >= ind.lifetime_s) {
        continue;
      }
      const double remaining = std::clamp(1.0 - (ind.age_s / ind.lifetime_s), 0.0, 1.0);
      const double intensity = std::clamp(ind.intensity, 0.0, 1.0);
      const double alpha = remaining * intensity;
      if (alpha <= 0.01) {
        continue;
      }
      const double center_angle = ind.relative_angle_rad - kPi * 0.5;
      const double start_angle = center_angle - half_sweep;
      const double end_angle = center_angle + half_sweep;

      g.strokeStyle(rgbaCss(235, 52, 48, alpha * 0.72));
      g.lineWidth(11.0);
      g.lineCap("round");
      g.beginPath();
      g.arc(cx, cy, radius, start_angle, end_angle, false);
      g.stroke();

      g.strokeStyle(rgbaCss(255, 116, 108, alpha * 0.95));
      g.lineWidth(3.2);
      g.beginPath();
      g.arc(cx, cy, radius, start_angle, end_angle, false);
      g.stroke();
    }
  }

  void drawCompassStrip(fs::Ctx2D& g, int w) {
    const double cw = std::max(260.0, std::min(540.0, static_cast<double>(w) - 36.0));
    const double ch = 32.0;
    const double cx = static_cast<double>(w) * 0.5;
    const double x = cx - cw * 0.5;
    const double y = 8.0;
    const double half_span_deg = 75.0;
    const double px_per_deg = (cw * 0.5) / half_span_deg;
    const double heading = wrapHeadingDeg(hud_state.heading_deg);

    g.fillStyle("rgba(15, 20, 18, 0.78)");
    g.beginPath();
    g.roundRect(x, y, cw, ch, 5.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.55)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(x, y, cw, ch, 5.0);
    g.stroke();

    // Clip compass tape content cleanly inside the strip.
    g.save();
    g.beginPath();
    g.rect(x + 1.0, y + 1.0, cw - 2.0, ch - 2.0);
    g.clip();

    g.textBaseline("middle");
    const int base_deg = static_cast<int>(std::floor(heading / 5.0)) * 5;
    for (int offset = -90; offset <= 90; offset += 5) {
      const int deg = ((base_deg + offset) % 360 + 360) % 360;
      const double diff = angleDiffDeg(static_cast<double>(deg), heading);
      if (std::abs(diff) > half_span_deg + 5.0) {
        continue;
      }
      const double tx = cx + diff * px_per_deg;
      const double edge_fade =
          std::clamp(1.0 - std::abs(diff) / (half_span_deg * 0.96), 0.15, 1.0);
      const bool major = (deg % 15 == 0);
      const char* card = compassCardinalLabel(deg);

      if (card[0] != '\0') {
        const bool is_north = (deg == 0);
        g.font("700 11px ui-monospace, monospace");
        g.textAlign("center");
        g.fillStyle(is_north ? rgbaCss(216, 169, 72, edge_fade)
                             : rgbaCss(218, 226, 208, edge_fade));
        g.fillText(card, tx, y + 10.5);
      } else if (deg % 30 == 0) {
        g.font("600 9px ui-monospace, monospace");
        g.textAlign("center");
        g.fillStyle(rgbaCss(154, 168, 146, edge_fade * 0.9));
        g.fillText(std::to_string(deg), tx, y + 10.5);
      }

      const double tick_top = major ? (y + 20.0) : (y + 23.0);
      g.strokeStyle(major ? rgbaCss(196, 208, 184, edge_fade * 0.85)
                          : rgbaCss(126, 142, 114, edge_fade * 0.55));
      g.lineWidth(major ? 1.3 : 1.0);
      g.beginPath();
      g.moveTo(tx, tick_top);
      g.lineTo(tx, y + ch - 3.0);
      g.stroke();
    }

    // Projected zone objective blips along compass strip.
    for (const auto& zone : game_modes.captureZones()) {
      const double bearing = wrapHeadingDeg(
          std::atan2(zone.position.x, -zone.position.z) * 180.0 / kPi);
      const double diff = angleDiffDeg(bearing, heading);
      if (std::abs(diff) > half_span_deg) {
        continue;
      }
      const double bx = cx + diff * px_per_deg;
      const std::string lbl = zone.label.empty() ? "Z" : zone.label;
      g.fillStyle((zone.owner_team == 0)
                      ? "rgba(72, 188, 248, 0.92)"
                      : (zone.owner_team == 1 ? "rgba(242, 86, 78, 0.92)"
                                              : "rgba(216, 169, 72, 0.92)"));
      g.beginPath();
      g.roundRect(bx - 7.0, y + 2.0, 14.0, 11.0, 2.0);
      g.fill();
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("#0b0f0d");
      g.fillText(lbl, bx, y + 8.0);
    }

    // Projected squad ping blips along compass strip.
    for (const auto& ping : squad.pings()) {
      const double bearing = wrapHeadingDeg(
          std::atan2(ping.position.x, -ping.position.z) * 180.0 / kPi);
      const double diff = angleDiffDeg(bearing, heading);
      if (std::abs(diff) > half_span_deg) {
        continue;
      }
      const double bx = cx + diff * px_per_deg;
      g.fillStyle("rgba(255, 198, 72, 0.98)");
      g.beginPath();
      g.arc(bx, y + 22.0, 3.5, 0.0, kPi * 2.0, false);
      g.fill();
      g.strokeStyle("rgba(255, 198, 72, 0.55)");
      g.lineWidth(1.2);
      g.beginPath();
      g.arc(bx, y + 22.0, 6.0, 0.0, kPi * 2.0, false);
      g.stroke();
    }

    g.restore();

    // Center notch and numeric bearing readout.
    g.fillStyle("rgba(216, 169, 72, 0.98)");
    g.beginPath();
    g.moveTo(cx, y + ch - 1.0);
    g.lineTo(cx - 5.0, y + ch - 7.0);
    g.lineTo(cx + 5.0, y + ch - 7.0);
    g.closePath();
    g.fill();

    const std::string bearing_txt =
        std::to_string(static_cast<int>(std::lround(heading)) % 360) + " DEG";
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(15, 20, 18, 0.88)");
    g.beginPath();
    g.roundRect(cx - 28.0, y + ch - 17.0, 56.0, 13.0, 2.5);
    g.fill();
    g.strokeStyle("rgba(216, 169, 72, 0.85)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(cx - 28.0, y + ch - 17.0, 56.0, 13.0, 2.5);
    g.stroke();
    g.fillStyle("rgba(242, 214, 138, 0.98)");
    g.fillText(bearing_txt, cx, y + ch - 10.2);
    g.textAlign("left");
  }

  void drawSquadFrame(fs::Ctx2D& g, int w, int h) {
    (void)h;
    const bool narrow = (w < 920);
    const double px = 12.0;
    const double py = narrow ? 94.0 : 10.0;
    const double pw = narrow ? 186.0 : 204.0;
    const std::size_t member_count =
        std::min<std::size_t>(hud_state.squad_members.size(), 3u);
    const double row_h = 28.0;
    const double ph = 22.0 + static_cast<double>(member_count) * row_h + 4.0;
    g.fillStyle("rgba(15, 20, 18, 0.80)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 6.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.55)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 6.0);
    g.stroke();

    g.font("700 10px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.fillText("SQUAD // ALPHA-1", px + 9.0, py + 11.0);

    g.textAlign("right");
    g.fillStyle("rgba(154, 168, 146, 0.85)");
    g.fillText(hud_state.cluster_cell_label, px + pw - 9.0, py + 11.0);

    double ry = py + 22.0;
    for (std::size_t i = 0; i < member_count; ++i) {
      const auto& m = hud_state.squad_members[i];
      const bool is_op = (i == 0u);
      const double hp_frac = std::clamp(static_cast<double>(m.health_ratio), 0.0, 1.0);
      const double ar_frac = std::clamp(static_cast<double>(m.armor_ratio), 0.0, 1.0);

      if (is_op) {
        g.fillStyle("rgba(216, 169, 72, 0.12)");
        g.beginPath();
        g.roundRect(px + 4.0, ry, pw - 8.0, row_h - 2.0, 4.0);
        g.fill();
      }

      g.font("700 10px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle(m.alive ? (is_op ? "rgba(242, 214, 138, 0.98)"
                                   : "rgba(224, 232, 214, 0.96)")
                          : "rgba(168, 96, 96, 0.80)");
      const std::string tag =
          (m.is_leader ? "*" : "") + fitTextLabel(m.callsign, 11u);
      g.fillText(tag, px + 9.0, ry + 9.0);

      g.textAlign("right");
      g.font("600 9px ui-monospace, monospace");
      g.fillStyle("rgba(154, 168, 146, 0.90)");
      const std::string dist_txt =
          is_op ? "YOU" : (std::to_string(static_cast<int>(std::lround(m.distance_m))) + "M");
      g.fillText(dist_txt, px + pw - 9.0, ry + 9.0);

      // HP micro-bar
      const double bar_x = px + 9.0;
      const double bar_w = pw - 18.0;
      const double hp_y = ry + 16.5;
      g.fillStyle("rgba(255, 255, 255, 0.12)");
      g.beginPath();
      g.roundRect(bar_x, hp_y, bar_w, 4.0, 2.0);
      g.fill();
      if (hp_frac > 0.0) {
        const int hr = hp_frac <= 0.30 ? 240 : 98;
        const int hg = hp_frac <= 0.30 ? 74 : 206;
        const int hb = hp_frac <= 0.30 ? 74 : 122;
        g.fillStyle(rgbaCss(hr, hg, hb, 0.95));
        g.beginPath();
        g.roundRect(bar_x, hp_y, std::max(2.0, bar_w * hp_frac), 4.0, 2.0);
        g.fill();
      }

      // Armor micro-bar
      const double ar_y = ry + 22.0;
      g.fillStyle("rgba(255, 255, 255, 0.10)");
      g.beginPath();
      g.roundRect(bar_x, ar_y, bar_w, 2.5, 1.25);
      g.fill();
      if (ar_frac > 0.0) {
        g.fillStyle("rgba(94, 176, 206, 0.92)");
        g.beginPath();
        g.roundRect(bar_x, ar_y, std::max(2.0, bar_w * ar_frac), 2.5, 1.25);
        g.fill();
      }

      ry += row_h;
    }
  }

  void drawTacticalRadar(fs::Ctx2D& g, int w, int h) {
    const bool narrow = (w < 920);
    const bool compact = (narrow || h < 520);
    const double rw = compact ? 132.0 : 164.0;
    const double rx = std::max(8.0, static_cast<double>(w) - rw - 14.0);
    const double ry = narrow ? 94.0 : 58.0;  // Cleanly below Menu/Server pill (and objective bar on narrow viewports).
    const double map_size = rw - 16.0;
    const double mx = rx + 8.0;
    const double my = ry + 22.0;
    const double rh = 22.0 + map_size + 22.0;
    const double mcx = mx + map_size * 0.5;
    const double mcy = my + map_size * 0.5;
    const double max_r = map_size * 0.5 - 4.0;
    const double range_m = std::max(10.0, hud_state.radar_range_m);

    g.fillStyle("rgba(15, 20, 18, 0.82)");
    g.beginPath();
    g.roundRect(rx, ry, rw, rh, 6.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.55)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(rx, ry, rw, rh, 6.0);
    g.stroke();

    // Header
    g.font("700 9px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.fillText("TACTICAL RADAR", rx + 8.0, ry + 11.0);
    g.textAlign("right");
    g.fillStyle("rgba(154, 168, 146, 0.88)");
    g.fillText(std::to_string(static_cast<int>(std::lround(range_m))) + "M", rx + rw - 8.0, ry + 11.0);

    // Map backdrop
    g.fillStyle("rgba(9, 13, 11, 0.92)");
    g.beginPath();
    g.roundRect(mx, my, map_size, map_size, 4.0);
    g.fill();
    g.strokeStyle("rgba(116, 134, 102, 0.40)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(mx, my, map_size, map_size, 4.0);
    g.stroke();

    // Grid lines
    g.strokeStyle("rgba(116, 134, 102, 0.16)");
    g.lineWidth(1.0);
    for (int i = 1; i <= 3; ++i) {
      const double frac = static_cast<double>(i) * 0.25;
      const double gx = mx + map_size * frac;
      const double gy = my + map_size * frac;
      g.beginPath();
      g.moveTo(gx, my);
      g.lineTo(gx, my + map_size);
      g.moveTo(mx, gy);
      g.lineTo(mx + map_size, gy);
      g.stroke();
    }
    // Range rings
    g.strokeStyle("rgba(116, 134, 102, 0.22)");
    g.beginPath();
    g.arc(mcx, mcy, max_r * 0.5, 0.0, kPi * 2.0, false);
    g.stroke();
    g.beginPath();
    g.arc(mcx, mcy, max_r, 0.0, kPi * 2.0, false);
    g.stroke();

    // Player FOV cone pointing up (radar rotates with player yaw)
    const double fov_half = 0.62;
    g.fillStyle("rgba(216, 169, 72, 0.14)");
    g.beginPath();
    g.moveTo(mcx, mcy);
    g.lineTo(mcx - std::sin(fov_half) * max_r, mcy - std::cos(fov_half) * max_r);
    g.arc(mcx, mcy, max_r, -kPi * 0.5 - fov_half, -kPi * 0.5 + fov_half, false);
    g.closePath();
    g.fill();

    // North indicator tick along radar ring
    const double north_rad = -wrapHeadingDeg(hud_state.heading_deg) * kPi / 180.0;
    const double nx = mcx + std::sin(north_rad) * max_r;
    const double ny = mcy - std::cos(north_rad) * max_r;
    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.beginPath();
    g.arc(nx, ny, 2.4, 0.0, kPi * 2.0, false);
    g.fill();

    // Radar blips
    for (const auto& blip : hud_state.radar_blips) {
      const double scale = max_r / range_m;
      double bx = mcx + blip.rel_right_m * scale;
      double by = mcy - blip.rel_forward_m * scale;
      // Clamp out-of-range blips to edge of radar circle.
      const double dx = bx - mcx;
      const double dy = by - mcy;
      const double dist = std::hypot(dx, dy);
      if (dist > max_r) {
        bx = mcx + dx * (max_r / dist);
        by = mcy + dy * (max_r / dist);
      }

      switch (blip.kind) {
        case shooter::render::RadarBlipKind::Objective:
          g.fillStyle("rgba(72, 188, 248, 0.95)");
          g.beginPath();
          g.roundRect(bx - 4.0, by - 4.0, 8.0, 8.0, 1.5);
          g.fill();
          break;
        case shooter::render::RadarBlipKind::Extraction:
          g.fillStyle("rgba(88, 224, 152, 0.95)");
          g.beginPath();
          g.moveTo(bx, by - 5.0);
          g.lineTo(bx + 5.0, by + 4.0);
          g.lineTo(bx - 5.0, by + 4.0);
          g.closePath();
          g.fill();
          break;
        case shooter::render::RadarBlipKind::Hostile:
          g.fillStyle("rgba(245, 72, 72, 0.98)");
          g.beginPath();
          g.arc(bx, by, 3.4, 0.0, kPi * 2.0, false);
          g.fill();
          break;
        case shooter::render::RadarBlipKind::Friendly:
          g.fillStyle("rgba(110, 228, 162, 0.95)");
          g.beginPath();
          g.arc(bx, by, 3.0, 0.0, kPi * 2.0, false);
          g.fill();
          break;
        case shooter::render::RadarBlipKind::Loot:
          g.fillStyle("rgba(216, 169, 72, 0.95)");
          g.fillRect(bx - 2.5, by - 2.5, 5.0, 5.0);
          break;
        case shooter::render::RadarBlipKind::Ping:
          g.strokeStyle("rgba(255, 208, 80, 0.98)");
          g.lineWidth(1.5);
          g.beginPath();
          g.arc(bx, by, 4.5, 0.0, kPi * 2.0, false);
          g.stroke();
          g.fillStyle("rgba(255, 208, 80, 0.98)");
          g.beginPath();
          g.arc(bx, by, 1.8, 0.0, kPi * 2.0, false);
          g.fill();
          break;
        case shooter::render::RadarBlipKind::Wildlife:
          // Step 18: live game reads as a soft green diamond.
          g.fillStyle("rgba(132, 204, 128, 0.96)");
          g.beginPath();
          g.moveTo(bx, by - 4.2);
          g.lineTo(bx + 3.6, by);
          g.lineTo(bx, by + 4.2);
          g.lineTo(bx - 3.6, by);
          g.closePath();
          g.fill();
          break;
        case shooter::render::RadarBlipKind::Carcass:
          // Step 18: a harvestable body reads as a hollow amber cross.
          g.strokeStyle("rgba(216, 169, 72, 0.96)");
          g.lineWidth(1.4);
          g.beginPath();
          g.moveTo(bx - 3.4, by);
          g.lineTo(bx + 3.4, by);
          g.moveTo(bx, by - 3.4);
          g.lineTo(bx, by + 3.4);
          g.stroke();
          break;
      }
    }

    // Center player chevron
    g.fillStyle("rgba(242, 214, 138, 0.98)");
    g.beginPath();
    g.moveTo(mcx, mcy - 5.0);
    g.lineTo(mcx + 3.6, mcy + 4.0);
    g.lineTo(mcx, mcy + 2.0);
    g.lineTo(mcx - 3.6, mcy + 4.0);
    g.closePath();
    g.fill();

    // Step 19: subterranean depth jams radar until the squad builds a BaunaMesh Relay.
    if (hud_state.dungeon_hud_active && !hud_state.dungeon_radar_online) {
      g.fillStyle("rgba(10, 14, 18, 0.78)");
      g.beginPath();
      g.arc(mcx, mcy, max_r + 2.0, 0.0, kPi * 2.0, false);
      g.fill();
      g.fillStyle("rgba(248, 113, 113, 0.16)");
      for (double sy = mcy - max_r; sy < mcy + max_r; sy += 5.0) {
        g.fillRect(mcx - max_r * 0.85, sy, max_r * 1.7, 1.5);
      }
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(252, 165, 165, 0.98)");
      g.fillText("RADAR JAMMED", mcx, mcy - 6.0);
      g.font("600 7px ui-monospace, monospace");
      g.fillStyle("rgba(186, 230, 253, 0.95)");
      g.fillText("BUILD MESH RELAY", mcx, mcy + 7.0);
      g.textAlign("left");
    }

    // Footer: CELL 0 | RTT | FPS
    const std::string footer =
        hud_state.cluster_cell_label + " | " +
        std::to_string(static_cast<int>(std::lround(hud_state.rtt_ms))) + "ms | " +
        std::to_string(static_cast<int>(std::lround(fps_ema))) + "FPS";
    g.font("600 9px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(176, 190, 166, 0.90)");
    g.fillText(footer, rx + rw * 0.5, ry + rh - 10.0);
    g.textAlign("left");
  }

  /**
   * Step 17: compact biome / season pill docked directly under `TACTICAL RADAR`.
   *
   * Carries the biome accent stripe, region label, biome name, the current season
   * (`[Home]` cycles it) and, inside the Rift Chasm, the live raid-lair counter.
   * Draws nothing at all when the biome layer is inactive, so a pre-Step-17 map is
   * byte-identical to before.
   */
  void drawBiomePill(fs::Ctx2D& g, const RightColumnLane& lane) {
    if (!hud_state.biome_hud_active || lane.biome_h <= 0.0) {
      return;
    }
    const double px = lane.x;
    const double py = lane.biome_top;
    const double pw = lane.width;
    const double ph = lane.biome_h;
    const int ar = static_cast<int>((hud_state.biome_accent_hex >> 16) & 0xFFu);
    const int ag = static_cast<int>((hud_state.biome_accent_hex >> 8) & 0xFFu);
    const int ab = static_cast<int>(hud_state.biome_accent_hex & 0xFFu);

    g.fillStyle("rgba(12, 20, 16, 0.88)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(ar, ag, ab, 0.70));
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.stroke();

    // Accent stripe on the leading edge keys the pill to `biome_accent_hex`.
    g.fillStyle(rgbaCss(ar, ag, ab, 0.96));
    g.beginPath();
    g.roundRect(px + 2.0, py + 3.0, 3.0, ph - 6.0, 1.5);
    g.fill();

    const double text_x = px + 10.0;
    const double left_top_w = std::max(36.0, pw * 0.50 - 8.0);
    const double left_bot_w = std::max(36.0, pw * 0.44 - 6.0);
    g.textBaseline("middle");
    g.textAlign("left");
    g.font("700 8.5px ui-monospace, monospace");
    g.fillStyle(rgbaCss(std::min(255, ar + 40),
                        std::min(255, ag + 40),
                        std::min(255, ab + 28),
                        0.99));
    g.fillText(fitTextLabel(hud_state.biome_region_label.empty()
                                ? std::string("REGION")
                                : hud_state.biome_region_label,
                            22u),
               text_x, py + 9.0, left_top_w);

    g.font("600 7.5px ui-monospace, monospace");
    g.fillStyle("rgba(214, 226, 206, 0.94)");
    g.fillText(fitTextLabel(hud_state.biome_name, 20u), text_x, py + 19.0, left_bot_w);

    g.font("700 7.5px ui-monospace, monospace");
    g.textAlign("right");
    g.fillStyle(rgbaCss(ar, ag, ab, 0.96));
    const std::string season = hud_state.biome_season_name.empty()
                                   ? std::string("SPRING")
                                   : hud_state.biome_season_name;
    g.fillText(season, px + pw - 7.0, py + 9.0, pw * 0.42);

    g.font("600 7.5px ui-monospace, monospace");
    if (hud_state.biome_in_rift_chasm) {
      g.fillStyle("rgba(248, 168, 108, 0.98)");
      g.fillText("RIFT " + std::to_string(hud_state.biome_rift_lairs_cleared) + "/" +
                     std::to_string(hud_state.biome_rift_lairs_total) + " LAIRS",
                 px + pw - 7.0, py + 19.0, pw * 0.52);
    } else if (hud_state.biome_snow_cover > 0.02) {
      g.fillStyle("rgba(196, 226, 246, 0.94)");
      g.fillText("SNOW " +
                     std::to_string(static_cast<int>(
                         std::lround(std::clamp(hud_state.biome_snow_cover, 0.0, 1.0) *
                                     100.0))) +
                     "%",
                 px + pw - 7.0, py + 19.0, pw * 0.42);
    } else {
      g.fillStyle("rgba(154, 168, 146, 0.88)");
      g.fillText("[HOME] SEASON", px + pw - 7.0, py + 19.0, pw * 0.52);
    }
    g.textAlign("left");
  }

  /**
   * Step 18: compact wind and hunting strip docked directly under the biome pill.
   *
   * The header row carries a real vector wind arrow rotated by
   * `wind_relative_angle_rad` (0 = wind blows with the operator, pi = straight into
   * their face), the authored compass label with the live speed and a green UPWIND
   * or amber DOWNWIND scent badge. The status row counts live game and harvestable
   * carcasses and appends the bag weight / value and the ghillie timer when live.
   */
  void drawWildlifeStrip(fs::Ctx2D& g, const RightColumnLane& lane) {
    if (!hud_state.wildlife_hud_active || lane.wildlife_h <= 0.0) {
      return;
    }
    const double px = lane.x;
    const double py = lane.wildlife_top;
    const double pw = lane.width;
    const double ph = lane.wildlife_h;

    // Favorable upwind hunting is the whole point of the scent compass, so the tag
    // reads green when the wind carries the operator's scent away from the game.
    const bool upwind = hud_state.wind_favorable_upwind;
    const int ar = upwind ? 128 : 216;
    const int ag = upwind ? 204 : 169;
    const int ab = upwind ? 128 : 72;

    g.fillStyle("rgba(10, 16, 12, 0.90)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(ar, ag, ab, 0.66));
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.stroke();

    // Vector wind arrow inside a small dial. Screen-up is the operator's forward,
    // so the arrow is rotated by `angle - pi/2` to map 0 rad (tailwind) to down.
    const double dial_cx = px + 12.0;
    const double dial_cy = py + 13.0;
    const double dial_r = 7.5;
    g.strokeStyle("rgba(116, 134, 102, 0.52)");
    g.lineWidth(1.0);
    g.beginPath();
    g.arc(dial_cx, dial_cy, dial_r, 0.0, kPi * 2.0, false);
    g.stroke();
    double wind_angle = hud_state.wind_relative_angle_rad;
    if (!std::isfinite(wind_angle)) {
      wind_angle = 0.0;
    }
    g.save();
    g.translate(dial_cx, dial_cy);
    g.rotate(wind_angle - kPi * 0.5);
    g.fillStyle(rgbaCss(ar, ag, ab, 0.96));
    g.beginPath();
    g.moveTo(0.0, -dial_r + 1.5);
    g.lineTo(3.2, 1.4);
    g.lineTo(0.0, -0.4);
    g.lineTo(-3.2, 1.4);
    g.closePath();
    g.fill();
    g.restore();

    const double text_x = px + 25.0;
    const double text_w = std::max(32.0, pw - 25.0 - pw * 0.44 - 10.0);
    g.textBaseline("middle");
    g.textAlign("left");
    g.font("700 8px ui-monospace, monospace");
    g.fillStyle(rgbaCss(232, 244, 230, 0.98));
    char wind_buf[48];
    const double wind_speed = std::clamp(hud_state.wind_speed_mps, 0.0, 60.0);
    std::snprintf(wind_buf,
                  sizeof(wind_buf),
                  "%s %.1fm/s",
                  hud_state.wind_compass_label.empty()
                      ? "WIND"
                      : hud_state.wind_compass_label.c_str(),
                  wind_speed);
    g.fillText(wind_buf, text_x, py + 9.0, text_w);

    g.font("700 7px ui-monospace, monospace");
    g.textAlign("right");
    g.fillStyle(rgbaCss(ar, ag, ab, 0.98));
    g.fillText(upwind ? "UPWIND" : "DOWNWIND", px + pw - 7.0, py + 9.0, pw * 0.44);
    g.textAlign("left");

    // Stacked summary rows: live counts first, then the hunting bag and the ghillie
    // timer. `wildlifeStripHeight()` reserved exactly these rows, so nothing collides.
    double row_y = py + 22.0;
    g.font("600 7.5px ui-monospace, monospace");
    g.fillStyle("rgba(196, 212, 190, 0.94)");
    const std::string status = "WILDLIFE " + std::to_string(hud_state.alive_wildlife_count) +
                               " | CARCASS " +
                               std::to_string(hud_state.harvestable_carcass_count);
    g.fillText(fitTextLabel(status, 26u), px + 7.0, row_y, pw - 14.0);

    if (hud_state.hunting_trophies_carried > 0u) {
      row_y += 10.0;
      g.font("700 7px ui-monospace, monospace");
      g.fillStyle("rgba(216, 180, 96, 0.98)");
      char bag_buf[72];
      std::snprintf(bag_buf,
                    sizeof(bag_buf),
                    "BAG %.1fkg | %u | %ucr",
                    std::clamp(hud_state.hunting_bag_weight_kg, 0.0, 999.0),
                    static_cast<unsigned>(hud_state.hunting_trophies_carried),
                    static_cast<unsigned>(hud_state.hunting_bag_value_credits));
      g.fillText(bag_buf, px + 7.0, row_y, pw - 14.0);
    }

    if (hud_state.ghillie_buff_s > 0.0) {
      row_y += 10.0;
      g.font("700 7px ui-monospace, monospace");
      g.fillStyle("rgba(132, 224, 160, 0.98)");
      g.fillText("GHILLIE STEALTH " +
                     std::to_string(static_cast<int>(std::lround(hud_state.ghillie_buff_s))) +
                     "s",
                 px + 7.0, row_y, pw - 14.0);
    }
  }

  /** Step 19: right-column subterranean dungeon status card docked cleanly under radar. */
  void drawDungeonStrip(fs::Ctx2D& g, const RightColumnLane& lane) {
    if (!hud_state.dungeon_hud_active || lane.dungeon_h <= 0.0) {
      return;
    }
    const double px = lane.x;
    const double py = lane.dungeon_top;
    const double pw = lane.width;
    const double ph = lane.dungeon_h;
    const bool cold = (hud_state.dungeon_temp_c <= -15.0 && !hud_state.dungeon_warmed_by_stove);
    const int ar = cold ? 125 : (hud_state.dungeon_radar_online ? 84 : 216);
    const int ag = cold ? 211 : (hud_state.dungeon_radar_online ? 214 : 169);
    const int ab = cold ? 252 : (hud_state.dungeon_radar_online ? 132 : 72);

    g.fillStyle("rgba(10, 14, 18, 0.90)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(ar, ag, ab, 0.72));
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.stroke();

    g.fillStyle(rgbaCss(ar, ag, ab, 0.96));
    g.beginPath();
    g.roundRect(px + 3.0, py + 5.0, 3.0, ph - 10.0, 1.5);
    g.fill();

    g.textAlign("left");
    g.textBaseline("middle");
    g.font("700 8px ui-monospace, monospace");
    g.fillStyle("rgba(236, 244, 250, 0.98)");
    g.fillText(fitTextLabel(hud_state.dungeon_floor_label, 22u), px + 10.0, py + 11.0, pw - 14.0);

    char env_buf[64];
    std::snprintf(env_buf, sizeof(env_buf), "T %.0fC | BAT %d%% | %s",
                  hud_state.dungeon_temp_c,
                  static_cast<int>(std::lround(std::clamp(hud_state.dungeon_suit_battery, 0.0, 1.0) * 100.0)),
                  hud_state.dungeon_radar_online ? "MESH OK" : "RADAR JAM");
    g.font("600 7.2px ui-monospace, monospace");
    g.fillStyle(cold ? "rgba(186, 230, 253, 0.98)" : "rgba(196, 212, 198, 0.94)");
    g.fillText(env_buf, px + 10.0, py + 24.5, pw - 14.0);

    char bld_buf[72];
    const std::size_t trophies = dungeon_sys.raidTrophies().size();
    const std::size_t blueprints = dungeon_sys.collectedBlueprints().size();
    const std::uint32_t codex_runs = dungeon_codex.totalRunsCompleted();
    if (codex_runs > 0u) {
      std::snprintf(bld_buf, sizeof(bld_buf), "S:%u E:%u B:%u CDX:%u",
                    static_cast<unsigned>(hud_state.dungeon_scrap_parts),
                    static_cast<unsigned>(hud_state.dungeon_electronics_parts),
                    static_cast<unsigned>(hud_state.dungeon_built_count),
                    static_cast<unsigned>(codex_runs));
    } else if (trophies > 0u || blueprints > 0u) {
      std::snprintf(bld_buf, sizeof(bld_buf), "S:%u E:%u B:%u T:%zu BP:%zu",
                    static_cast<unsigned>(hud_state.dungeon_scrap_parts),
                    static_cast<unsigned>(hud_state.dungeon_electronics_parts),
                    static_cast<unsigned>(hud_state.dungeon_built_count),
                    trophies, blueprints);
    } else {
      std::snprintf(bld_buf, sizeof(bld_buf), "S:%u E:%u B:%u | [HOME] TIER",
                    static_cast<unsigned>(hud_state.dungeon_scrap_parts),
                    static_cast<unsigned>(hud_state.dungeon_electronics_parts),
                    static_cast<unsigned>(hud_state.dungeon_built_count));
    }
    g.fillStyle("rgba(236, 196, 108, 0.96)");
    g.fillText(bld_buf, px + 10.0, py + 38.0, pw - 14.0);
  }

  void drawChatLogBox(fs::Ctx2D& g, int w, int h) {
    const bool compact = (w < 1020 || h < 560);
    const bool stacked_bottom = (w < 980);
    const double cw = compact ? 214.0 : 286.0;
    const double ch = compact ? 74.0 : 92.0;
    const double vitals_ph = compact ? 68.0 : 74.0;
    const double quickbar_clearance = stacked_bottom ? 78.0 : 0.0;
    const double cx = 14.0;
    const double cy = std::max(
        44.0,
        static_cast<double>(h) - vitals_ph - 12.0 - quickbar_clearance - ch - 6.0);

    g.fillStyle("rgba(15, 20, 18, 0.76)");
    g.beginPath();
    g.roundRect(cx, cy, cw, ch, 6.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.45)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(cx, cy, cw, ch, 6.0);
    g.stroke();

    // Channel tabs
    g.font("700 9px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    const char* tabs[4] = {"[ALL]", "[SQUAD]", "[COMBAT]", "[LOOT]"};
    double tx = cx + 8.0;
    for (int i = 0; i < 4; ++i) {
      g.fillStyle(i == 0 ? "rgba(216, 169, 72, 0.95)" : "rgba(154, 168, 146, 0.75)");
      g.fillText(tabs[i], tx, cy + 11.0);
      tx += (i == 1 || i == 2) ? 48.0 : 36.0;
    }

    g.strokeStyle("rgba(116, 134, 102, 0.22)");
    g.lineWidth(1.0);
    g.beginPath();
    g.moveTo(cx + 6.0, cy + 21.0);
    g.lineTo(cx + cw - 6.0, cy + 21.0);
    g.stroke();

    // Recent log lines (newest at bottom)
    const double line_h = compact ? 13.0 : 14.5;
    const int max_lines = compact ? 4 : 4;
    double ly = cy + ch - 10.0;
    int drawn = 0;
    g.font("600 9.5px ui-monospace, monospace");
    for (auto it = hud_state.kill_feed.rbegin();
         it != hud_state.kill_feed.rend() && drawn < max_lines;
         ++it, ++drawn) {
      const auto& entry = *it;
      if (entry.lifetime_s <= 0.0 || entry.age_s >= entry.lifetime_s) {
        continue;
      }
      const double rem = std::clamp(1.0 - (entry.age_s / entry.lifetime_s), 0.0, 1.0);
      const double alpha = std::clamp(rem * 1.4, 0.22, 1.0);
      const bool is_squad = entry.text.rfind("[SQUAD]", 0) == 0;
      const bool is_loot = entry.text.rfind("[LOOT]", 0) == 0;
      const bool is_tac = entry.text.rfind("[TACTICAL]", 0) == 0;
      if (is_squad) {
        g.fillStyle(rgbaCss(242, 204, 92, alpha));
      } else if (is_loot) {
        g.fillStyle(rgbaCss(112, 226, 164, alpha));
      } else if (is_tac) {
        g.fillStyle(rgbaCss(108, 198, 242, alpha));
      } else if (entry.is_headshot) {
        g.fillStyle(rgbaCss(255, 112, 108, alpha));
      } else {
        g.fillStyle(rgbaCss(212, 222, 202, alpha));
      }
      const std::size_t max_ch = compact ? 31u : 44u;
      g.fillText(fitTextLabel(entry.text, max_ch), cx + 8.0, ly);
      ly -= line_h;
    }
    g.textAlign("left");
  }

  void drawVitalsPanel(fs::Ctx2D& g, int w, int h) {
    (void)w;
    const bool compact = (w < 1020 || h < 560);
    const double px = 14.0;
    const double pw = compact ? 190.0 : 236.0;
    const double ph = compact ? 68.0 : 74.0;
    const double py = std::max(12.0, static_cast<double>(h) - ph - 12.0);

    g.fillStyle("rgba(15, 20, 18, 0.82)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 6.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.55)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 6.0);
    g.stroke();

    const double hp = std::max(0.0, static_cast<double>(hud_state.health));
    const double max_hp = std::max(0.0, static_cast<double>(hud_state.max_health));
    const double hp_frac = max_hp > 0.0 ? std::clamp(hp / max_hp, 0.0, 1.0) : 0.0;

    int hp_r = 98;
    int hp_g = 206;
    int hp_b = 122;
    if (hp_frac <= 0.25) {
      hp_r = 242;
      hp_g = 68;
      hp_b = 68;
    } else if (hp_frac <= 0.50) {
      hp_r = 224;
      hp_g = 172;
      hp_b = 68;
    }

    const double ar = std::max(0.0, static_cast<double>(hud_state.armor));
    const double max_ar = std::max(0.0, static_cast<double>(hud_state.max_armor));
    const double ar_frac = max_ar > 0.0 ? std::clamp(ar / max_ar, 0.0, 1.0) : 0.0;

    const double st = std::max(0.0, static_cast<double>(hud_state.stamina));
    const double max_st = std::max(1.0, static_cast<double>(hud_state.max_stamina));
    const double st_frac = std::clamp(st / max_st, 0.0, 1.0);

    const double bar_x = px + (compact ? 48.0 : 56.0);
    const double bar_w = pw - (compact ? 86.0 : 98.0);
    const double bar_h = 8.0;

    g.font("700 10px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");

    const double row_gap = compact ? 19.0 : 21.0;
    const double hp_row_y = py + 14.0;
    g.fillStyle("rgba(218, 226, 208, 0.92)");
    g.fillText("HP", px + 9.0, hp_row_y);
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(bar_x, hp_row_y - bar_h * 0.5, bar_w, bar_h, 2.5);
    g.fill();
    if (hp_frac > 0.0) {
      g.fillStyle(rgbaCss(hp_r, hp_g, hp_b, 0.95));
      g.beginPath();
      g.roundRect(bar_x, hp_row_y - bar_h * 0.5, std::max(2.0, bar_w * hp_frac), bar_h, 2.5);
      g.fill();
    }
    g.textAlign("right");
    g.fillStyle(rgbaCss(hp_r, hp_g, hp_b, 0.98));
    g.fillText(std::to_string(static_cast<int>(std::lround(hp))), px + pw - 8.0, hp_row_y);

    const double ar_row_y = hp_row_y + row_gap;
    g.textAlign("left");
    g.fillStyle("rgba(218, 226, 208, 0.92)");
    g.fillText("ARMOR", px + 9.0, ar_row_y);
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(bar_x, ar_row_y - bar_h * 0.5, bar_w, bar_h, 2.5);
    g.fill();
    if (ar_frac > 0.0) {
      g.fillStyle("rgba(92, 178, 212, 0.95)");
      g.beginPath();
      g.roundRect(bar_x, ar_row_y - bar_h * 0.5, std::max(2.0, bar_w * ar_frac), bar_h, 2.5);
      g.fill();
    }
    g.textAlign("right");
    g.fillStyle("rgba(126, 210, 242, 0.98)");
    g.fillText(std::to_string(static_cast<int>(std::lround(ar))), px + pw - 8.0, ar_row_y);

    const double st_row_y = ar_row_y + row_gap;
    g.textAlign("left");
    g.fillStyle("rgba(218, 226, 208, 0.92)");
    g.fillText("STAM", px + 9.0, st_row_y);
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(bar_x, st_row_y - bar_h * 0.5, bar_w, bar_h, 2.5);
    g.fill();
    if (st_frac > 0.0) {
      g.fillStyle("rgba(216, 169, 72, 0.95)");
      g.beginPath();
      g.roundRect(bar_x, st_row_y - bar_h * 0.5, std::max(2.0, bar_w * st_frac), bar_h, 2.5);
      g.fill();
    }
    g.textAlign("right");
    g.fillStyle("rgba(232, 192, 98, 0.98)");
    g.fillText(std::to_string(static_cast<int>(std::lround(st))), px + pw - 8.0, st_row_y);
    g.textAlign("left");
  }

  void drawWeaponPanel(fs::Ctx2D& g, int w, int h) {
    const bool compact = (w < 1020 || h < 560);
    const double pw = compact ? 240.0 : 276.0;
    const double ph = compact ? 82.0 : 94.0;
    const double px = std::max(8.0, static_cast<double>(w) - pw - 14.0);
    const double py = std::max(12.0, static_cast<double>(h) - ph - 12.0);

    g.fillStyle("rgba(15, 20, 18, 0.82)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 6.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.55)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 6.0);
    g.stroke();

    g.font("700 12px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(228, 234, 218, 0.96)");
    g.fillText(fitTextLabel(hud_state.weapon_name + " [" + hud_state.ammo_type_label + "]", compact ? 21u : 26u),
               px + 10.0, py + 14.0);

    const std::string mode_text = fireModeLabel(hud_state.fire_mode);
    const double badge_w = 48.0;
    const double badge_h = 16.0;
    const double badge_x = px + pw - badge_w - 10.0;
    const double badge_y = py + 6.0;
    g.fillStyle("rgba(216, 169, 72, 0.22)");
    g.beginPath();
    g.roundRect(badge_x, badge_y, badge_w, badge_h, 3.5);
    g.fill();
    g.strokeStyle("rgba(216, 169, 72, 0.82)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(badge_x, badge_y, badge_w, badge_h, 3.5);
    g.stroke();
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(244, 218, 148, 0.98)");
    g.fillText(mode_text, badge_x + badge_w * 0.5, badge_y + badge_h * 0.5 + 0.5);

    // Caliber & attachment summary strip
    const double att_w = pw - 20.0;
    const double att_h = 16.0;
    const double att_x = px + 10.0;
    const double att_y = py + 26.0;
    g.fillStyle("rgba(28, 36, 30, 0.90)");
    g.beginPath();
    g.roundRect(att_x, att_y, att_w, att_h, 3.5);
    g.fill();
    g.strokeStyle("rgba(116, 134, 102, 0.42)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(att_x, att_y, att_w, att_h, 3.5);
    g.stroke();
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.fillText(hud_state.caliber_label + " Z" +
                   std::to_string(static_cast<int>(std::lround(hud_state.zeroing_m))) + "M",
               att_x + 6.0, att_y + att_h * 0.5 + 0.5);
    g.textAlign("right");
    g.fillStyle("rgba(188, 204, 178, 0.92)");
    g.fillText(fitTextLabel(hud_state.attachment_summary, compact ? 15u : 18u),
               att_x + att_w - 6.0, att_y + att_h * 0.5 + 0.5);

    const bool low_ammo = (hud_state.ammo_in_mag <= 5);
    const bool empty_ammo = (hud_state.ammo_in_mag == 0 && !hud_state.round_in_chamber);
    const int ammo_r = empty_ammo ? 242 : (low_ammo ? 236 : 240);
    const int ammo_g = empty_ammo ? 68 : (low_ammo ? 180 : 238);
    const int ammo_b = empty_ammo ? 70 : (low_ammo ? 68 : 216);

    std::string mag_text = std::to_string(hud_state.ammo_in_mag);
    if (hud_state.round_in_chamber) {
      mag_text += "+1";
    }

    g.font("700 26px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(ammo_r, ammo_g, ammo_b, 0.98));
    g.fillText(mag_text, px + 10.0, py + 58.0);

    const double mag_w = g.measureText(mag_text).width;
    const std::string reserve_text = "/ " + std::to_string(hud_state.reserve_ammo);
    g.font("600 14px ui-monospace, monospace");
    g.fillStyle("rgba(176, 192, 166, 0.92)");
    g.fillText(reserve_text, px + 10.0 + mag_w + 8.0, py + 61.0);

    if (isReloadingPhase(hud_state.weapon_phase, hud_state.reload_progress)) {
      const double progress = std::clamp(hud_state.reload_progress, 0.0, 1.0);
      const double rx = px + 10.0;
      const double rw = pw - 20.0;
      const double ry = py + ph - 9.0;
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(rx, ry, rw, 4.5, 2.0);
      g.fill();
      if (progress > 0.0) {
        g.fillStyle("rgba(216, 169, 72, 0.96)");
        g.beginPath();
        g.roundRect(rx, ry, std::max(2.0, rw * progress), 4.5, 2.0);
        g.fill();
      }
    } else {
      // Step 7: Weapon condition bar and jammed warning.
      const double cond = std::clamp(hud_state.weapon_condition, 0.0, 1.0);
      const double rx = px + 10.0;
      const double rw = pw - 20.0;
      const double ry = py + ph - 8.5;
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(rx, ry, rw, 3.5, 1.5);
      g.fill();
      if (cond > 0.0) {
        const bool low_c = cond < 0.35;
        g.fillStyle(low_c ? "rgba(240, 84, 72, 0.96)" : "rgba(120, 198, 152, 0.92)");
        g.beginPath();
        g.roundRect(rx, ry, std::max(2.0, rw * cond), 3.5, 1.5);
        g.fill();
      }
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("right");
      g.fillStyle(cond < 0.35 ? "rgba(240, 108, 92, 0.96)" : "rgba(168, 198, 174, 0.88)");
      const int cond_pct = static_cast<int>(std::lround(cond * 100.0));
      g.fillText("COND " + std::to_string(cond_pct) + "%", px + pw - 10.0, py + 61.0);
      g.textAlign("left");
      if (hud_state.weapon_jammed) {
        g.font("700 9px ui-monospace, monospace");
        g.textAlign("right");
        g.fillStyle("rgba(255, 94, 86, 0.99)");
        g.fillText("WEAPON JAMMED [R]", px + pw - 10.0, py + 58.0);
      }
    }
    g.textAlign("left");
  }

  void drawObjectiveBar(fs::Ctx2D& g, int w) {
    if (is_dungeon_map && dungeon_sys.isActive()) {
      const auto* fl = dungeon_sys.currentFloor();
      const double bw = 388.0;
      const double bh = 44.0;
      const double by = 44.0;
      const double bx = std::max(10.0, (static_cast<double>(w) - bw) * 0.5);

      g.fillStyle("rgba(11, 18, 25, 0.86)");
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 6.0);
      g.fill();
      g.strokeStyle("rgba(56, 189, 248, 0.72)");
      g.lineWidth(1.15);
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 6.0);
      g.stroke();

      const std::size_t total_floors =
          std::max<std::size_t>(1u, dungeon_sys.definition().floors.size());
      const std::uint32_t floor_num = (fl != nullptr) ? fl->floor_number : 1u;
      const int sec_total = static_cast<int>(std::max(0.0, dungeon_sys.runElapsedSec()));
      char time_buf[32];
      std::snprintf(time_buf, sizeof(time_buf), "%02d:%02d", sec_total / 60, sec_total % 60);

      g.font("700 10px ui-monospace, monospace");
      g.textBaseline("middle");
      g.textAlign("left");
      g.fillStyle("rgba(224, 242, 254, 0.98)");
      g.fillText(dungeon_sys.definition().title + " | CO-OP RAID", bx + 10.0, by + 12.0);

      g.textAlign("right");
      g.fillStyle("rgba(250, 204, 21, 0.98)");
      g.fillText("FLOOR " + std::to_string(floor_num) + "/" + std::to_string(total_floors) +
                     " | " + time_buf,
                 bx + bw - 10.0, by + 12.0);

      // Three live co-op subterranean objective badges replacing PvP Domination A/B/C.
      std::size_t alive_hostiles = 0u;
      for (const auto& en : dungeon_sys.activeEnemies()) {
        if (en.alive) {
          ++alive_hostiles;
        }
      }
      const bool has_switch = (fl != nullptr && !fl->switches.empty());
      bool all_switches_on = has_switch;
      if (fl != nullptr) {
        for (const auto& sw : fl->switches) {
          if (!sw.activated) {
            all_switches_on = false;
          }
        }
      }
      std::string mid_label = "BREAKER: OFF";
      bool mid_ok = false;
      const bool has_low_g = (fl != nullptr && std::abs(fl->gravity_scale - 1.0) > 0.05);
      if (has_switch && has_low_g) {
        char gbuf[36];
        std::snprintf(gbuf, sizeof(gbuf), "%.2fG | %s", fl->gravity_scale,
                      all_switches_on ? "SW ON" : "SW OFF");
        mid_label = gbuf;
        mid_ok = all_switches_on;
      } else if (has_switch) {
        mid_label = all_switches_on ? "AIRLOCK OPEN" : "BREAKER: OFF";
        mid_ok = all_switches_on;
      } else if (has_low_g) {
        char gbuf[32];
        std::snprintf(gbuf, sizeof(gbuf), "GRAV: %.2fG", fl->gravity_scale);
        mid_label = gbuf;
        mid_ok = true;
      } else if (fl != nullptr) {
        mid_label = "TEMP: " + std::to_string(static_cast<int>(std::lround(last_dungeon_tick.local_temp_c))) + "C";
        mid_ok = (last_dungeon_tick.local_temp_c > -15.0);
      }

      std::string tr_label = "LIFT LOCKED";
      bool tr_ok = false;
      bool tr_boss = false;
      if (fl != nullptr && !fl->transitions.empty()) {
        const auto& tr = fl->transitions.front();
        const bool is_ext = (tr.kind == shooter::gameplay::DungeonTransitionKind::ExtractionLift);
        if (!tr.unlocked) {
          tr_label = is_ext ? "EXTRACT LOCKED" : "LIFT LOCKED";
        } else if (tr.requires_boss_defeated && !dungeon_sys.isFloorBossDefeated()) {
          tr_label = "DEFEAT BOSS";
          tr_boss = true;
        } else {
          tr_label = is_ext ? "EXTRACT READY" : "LIFT READY";
          tr_ok = true;
        }
      }

      struct ObjPill {
        std::string text;
        const char* fill;
        const char* stroke;
        const char* fg;
      };
      const ObjPill pills[3] = {
          {alive_hostiles > 0u ? ("HOSTILES: " + std::to_string(alive_hostiles)) : "SECTOR CLEAR",
           alive_hostiles > 0u ? "rgba(127, 29, 29, 0.72)" : "rgba(20, 83, 45, 0.76)",
           alive_hostiles > 0u ? "rgba(248, 113, 113, 0.90)" : "rgba(74, 222, 128, 0.92)",
           alive_hostiles > 0u ? "rgba(254, 202, 202, 0.98)" : "rgba(187, 247, 208, 0.98)"},
          {mid_label,
           mid_ok ? "rgba(14, 74, 96, 0.74)" : "rgba(113, 63, 18, 0.74)",
           mid_ok ? "rgba(56, 189, 248, 0.90)" : "rgba(250, 204, 21, 0.90)",
           mid_ok ? "rgba(186, 230, 253, 0.98)" : "rgba(254, 240, 138, 0.98)"},
          {tr_label,
           tr_ok ? "rgba(20, 83, 45, 0.78)"
                 : (tr_boss ? "rgba(112, 26, 117, 0.78)" : "rgba(30, 41, 59, 0.78)"),
           tr_ok ? "rgba(74, 222, 128, 0.94)"
                 : (tr_boss ? "rgba(232, 121, 249, 0.92)" : "rgba(148, 163, 184, 0.78)"),
           tr_ok ? "rgba(187, 247, 208, 0.98)"
                 : (tr_boss ? "rgba(245, 208, 254, 0.98)" : "rgba(226, 232, 240, 0.94)")},
      };

      const double pad = 8.0;
      const double gap = 6.0;
      const double slot_w = (bw - 2.0 * pad - gap * 2.0) / 3.0;
      const double badge_y = by + 22.0;
      const double badge_h = 17.0;
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      for (int i = 0; i < 3; ++i) {
        const double zx = bx + pad + static_cast<double>(i) * (slot_w + gap);
        g.fillStyle(pills[i].fill);
        g.beginPath();
        g.roundRect(zx, badge_y, slot_w, badge_h, 4.0);
        g.fill();
        g.strokeStyle(pills[i].stroke);
        g.lineWidth(1.0);
        g.beginPath();
        g.roundRect(zx, badge_y, slot_w, badge_h, 4.0);
        g.stroke();
        g.fillStyle(pills[i].fg);
        g.fillText(pills[i].text, zx + slot_w * 0.5, badge_y + badge_h * 0.5 + 0.5);
      }
      g.textAlign("left");
      return;
    }

    const bool is_dom = (game_modes.mode() == shooter::gameplay::GameModeKind::Domination);
    const double bw = 360.0;
    const double bh = is_dom ? 44.0 : 42.0;
    const double by = 44.0;  // Positioned cleanly below the 360-deg Bearing Compass Strip.
    const double bx = std::max(10.0, (static_cast<double>(w) - bw) * 0.5);

    g.fillStyle("rgba(15, 20, 18, 0.80)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.fill();

    g.strokeStyle(is_dom ? "rgba(116, 134, 102, 0.62)" : "rgba(88, 196, 142, 0.62)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.stroke();

    g.font("700 10px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(228, 234, 218, 0.96)");
    const std::string header_left = hud_state.map_label + " | " + hud_state.mode_label;
    g.fillText(header_left, bx + 10.0, by + 12.0);

    g.textAlign("right");
    if (is_dom) {
      const std::string score_txt =
          "BLU " + std::to_string(static_cast<int>(std::lround(hud_state.team0_score))) +
          " : " + std::to_string(static_cast<int>(std::lround(hud_state.team1_score))) +
          " RED";
      g.fillStyle("rgba(242, 212, 134, 0.98)");
      g.fillText(score_txt, bx + bw - 10.0, by + 12.0);
    } else {
      const std::string cred_txt =
          "BAG " + std::to_string(hud_state.backpack_credits) +
          " CR | BANK " + std::to_string(hud_state.extracted_credits) + " CR";
      g.fillStyle("rgba(136, 232, 184, 0.98)");
      g.fillText(cred_txt, bx + bw - 10.0, by + 12.0);
    }

    if (is_dom) {
      const double pad = 8.0;
      const double gap = 6.0;
      const std::size_t count = std::min<std::size_t>(hud_state.zones.size(), 3u);
      const double slot_w = (bw - 2.0 * pad - gap * 2.0) / 3.0;
      const double badge_y = by + 22.0;
      const double badge_h = 17.0;
      for (std::size_t i = 0; i < 3; ++i) {
        const double zx = bx + pad + static_cast<double>(i) * (slot_w + gap);
        int fill_r = 24;
        int fill_g = 32;
        int fill_b = 26;
        int stroke_r = 116;
        int stroke_g = 134;
        int stroke_b = 102;
        std::string label(1, "ABC"[i]);
        double progress = 0.0;
        bool contested = false;
        const bool has_zone = (i < count);
        if (has_zone) {
          const auto& z = hud_state.zones[i];
          if (!z.label.empty()) {
            label = z.label;
          }
          progress = std::clamp(z.progress, -1.0, 1.0);
          contested = z.contested;
          if (z.owner_team == 0) {
            fill_r = 26;
            fill_g = 86;
            fill_b = 152;
            stroke_r = 88;
            stroke_g = 186;
            stroke_b = 248;
          } else if (z.owner_team == 1) {
            fill_r = 152;
            fill_g = 38;
            fill_b = 42;
            stroke_r = 245;
            stroke_g = 96;
            stroke_b = 94;
          }
          if (contested) {
            stroke_r = 216;
            stroke_g = 169;
            stroke_b = 72;
          }
        }

        g.fillStyle(rgbaCss(fill_r, fill_g, fill_b, has_zone ? 0.78 : 0.35));
        g.beginPath();
        g.roundRect(zx, badge_y, slot_w, badge_h, 4.0);
        g.fill();
        g.strokeStyle(rgbaCss(stroke_r, stroke_g, stroke_b, has_zone ? 0.95 : 0.45));
        g.lineWidth(contested ? 1.5 : 1.0);
        g.beginPath();
        g.roundRect(zx, badge_y, slot_w, badge_h, 4.0);
        g.stroke();

        g.font("700 10px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle("rgba(242, 246, 236, 0.96)");
        g.fillText(label, zx + 6.0, badge_y + 8.5);

        if (contested) {
          g.font("700 8px ui-monospace, monospace");
          g.textAlign("right");
          g.fillStyle("rgba(242, 204, 98, 0.98)");
          g.fillText("CONTESTED", zx + slot_w - 5.0, badge_y + 8.5);
        } else if (has_zone) {
          const int pct = static_cast<int>(std::lround(std::abs(progress) * 100.0));
          g.font("600 8px ui-monospace, monospace");
          g.textAlign("right");
          g.fillStyle("rgba(220, 230, 212, 0.88)");
          g.fillText(std::to_string(pct) + "%", zx + slot_w - 5.0, badge_y + 8.5);
        }

        const double bar_x = zx + 6.0;
        const double bar_y = badge_y + 13.0;
        const double bar_w = slot_w - 12.0;
        const double bar_h = 2.5;
        g.fillStyle("rgba(255, 255, 255, 0.14)");
        g.beginPath();
        g.roundRect(bar_x, bar_y, bar_w, bar_h, 1.25);
        g.fill();
        if (has_zone && std::abs(progress) > 0.01) {
          const double frac = std::clamp(std::abs(progress), 0.0, 1.0);
          const double fill_w = std::max(2.0, bar_w * frac);
          const double fx = (progress >= 0.0) ? bar_x : (bar_x + bar_w - fill_w);
          g.fillStyle(progress >= 0.0 ? rgbaCss(84, 192, 248, 0.96)
                                      : rgbaCss(245, 86, 86, 0.96));
          g.beginPath();
          g.roundRect(fx, bar_y, fill_w, bar_h, 1.25);
          g.fill();
        }
      }
    } else {
      const double rx = bx + 10.0;
      const double rw = bw - 20.0;
      const double ry = by + 24.0;
      const double rh = 6.5;
      g.fillStyle("rgba(255, 255, 255, 0.12)");
      g.beginPath();
      g.roundRect(rx, ry, rw, rh, 3.0);
      g.fill();
      const double prog = std::clamp(hud_state.extraction_progress, 0.0, 1.0);
      if (prog > 0.0) {
        g.fillStyle("rgba(88, 214, 156, 0.96)");
        g.beginPath();
        g.roundRect(rx, ry, std::max(2.0, rw * prog), rh, 3.0);
        g.fill();
      }
      g.font("600 9px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle(prog > 0.0 ? "rgba(148, 240, 200, 0.96)"
                             : "rgba(166, 180, 154, 0.85)");
      const std::string ex_txt =
          (prog > 0.0)
              ? ("EXTRACTING: " +
                 std::to_string(static_cast<int>(std::lround(prog * 100.0))) + "%")
              : "ENTER EXTRACTION ZONE TO BANK LOOT";
      g.fillText(ex_txt, rx, by + 37.0);
    }
    g.textAlign("left");
  }

  void drawQuickBar(fs::Ctx2D& g, int w, int h) {
    const bool compact = (w < 1020 || h < 560);
    const bool stacked_bottom = (w < 980);
    const int num_slots = std::min<int>(6, static_cast<int>(hud_state.quick_slots.size()));
    if (num_slots <= 0) {
      return;
    }
    const double gap = 6.0;
    const double base_slot_w = compact ? 68.0 : 84.0;
    const double max_slot_w =
        (std::max(280.0, static_cast<double>(w) - 24.0) -
         static_cast<double>(num_slots - 1) * gap) /
        static_cast<double>(num_slots);
    const double slot_w = std::max(46.0, std::min(base_slot_w, max_slot_w));
    const double slot_h = compact ? 44.0 : 52.0;
    const double total_w = static_cast<double>(num_slots) * slot_w +
                           static_cast<double>(num_slots - 1) * gap;
    const double start_x = std::max(8.0, (static_cast<double>(w) - total_w) * 0.5);
    const double bottom_offset = stacked_bottom ? 102.0 : 14.0;
    const double y = std::max(12.0, static_cast<double>(h) - slot_h - bottom_offset);

    for (int i = 0; i < num_slots; ++i) {
      const auto& slot = hud_state.quick_slots[static_cast<std::size_t>(i)];
      const double sx = start_x + static_cast<double>(i) * (slot_w + gap);
      const bool active = slot.active;

      g.fillStyle(active ? "rgba(34, 40, 30, 0.90)" : "rgba(15, 20, 18, 0.80)");
      g.beginPath();
      g.roundRect(sx, y, slot_w, slot_h, 5.0);
      g.fill();

      g.strokeStyle(active ? "rgba(216, 169, 72, 0.98)" : "rgba(116, 134, 102, 0.48)");
      g.lineWidth(active ? 1.6 : 1.0);
      g.beginPath();
      g.roundRect(sx, y, slot_w, slot_h, 5.0);
      g.stroke();

      // Consumable progress fill along bottom of active slot
      const double cd = std::clamp(slot.cooldown_ratio, 0.0, 1.0);
      if (cd > 0.01) {
        g.fillStyle("rgba(216, 169, 72, 0.45)");
        g.beginPath();
        g.roundRect(sx + 2.0, y + slot_h - 6.0, std::max(2.0, (slot_w - 4.0) * cd), 4.0, 1.5);
        g.fill();
      }

      // Slot number badge
      g.font("700 9px ui-monospace, monospace");
      g.textBaseline("middle");
      g.textAlign("left");
      g.fillStyle(active ? "rgba(242, 212, 134, 0.98)" : "rgba(154, 168, 146, 0.85)");
      g.fillText("[" + std::to_string(slot.slot_number) + "]", sx + 6.0, y + 11.0);

      // Live count badge
      if (slot.count >= 0) {
        g.textAlign("right");
        g.font("700 10px ui-monospace, monospace");
        g.fillStyle(slot.count > 0 ? "rgba(232, 238, 224, 0.95)" : "rgba(186, 86, 86, 0.85)");
        g.fillText(std::to_string(slot.count), sx + slot_w - 6.0, y + 11.0);
      }

      // Step 7: Baked 3D studio PNG icon inside quickbar slot.
      if (!slot.icon_key.empty()) {
        const auto icon_it = hud_icons.find(slot.icon_key);
        if (icon_it != hud_icons.end() && icon_it->second) {
          const double icon_sz = compact ? 20.0 : 25.0;
          const double ix = sx + (slot_w - icon_sz) * 0.5;
          const double iy = y + 12.0;
          g.save();
          g.globalAlpha(active ? 1.0 : 0.88);
          g.drawImage(icon_it->second, ix, iy, icon_sz, icon_sz);
          g.restore();
        }
      }

      // Slot label
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle(active ? "rgba(244, 230, 190, 0.98)" : "rgba(206, 216, 196, 0.90)");
      g.fillText(fitTextLabel(slot.label, compact ? 7u : 8u), sx + slot_w * 0.5, y + slot_h - 9.0);
    }
    g.textAlign("left");
  }

  void drawConsumableProgress(fs::Ctx2D& g, int w, int h) {
    if (hud_state.consumable_progress <= 0.0 || hud_state.consumable_label.empty()) {
      return;
    }
    const double bw = 250.0;
    const double bh = 36.0;
    const double bx = (static_cast<double>(w) - bw) * 0.5;
    const double by = static_cast<double>(h) * 0.5 + 52.0;

    g.fillStyle("rgba(15, 20, 18, 0.86)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.fill();

    g.strokeStyle("rgba(216, 169, 72, 0.78)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.stroke();

    g.font("700 10px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(242, 232, 204, 0.96)");
    g.fillText(hud_state.consumable_label, bx + bw * 0.5, by + 12.0);

    const double bar_x = bx + 14.0;
    const double bar_y = by + 23.0;
    const double bar_w = bw - 28.0;
    const double bar_h = 6.0;
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(bar_x, bar_y, bar_w, bar_h, 3.0);
    g.fill();
    const double prog = std::clamp(hud_state.consumable_progress, 0.0, 1.0);
    if (prog > 0.0) {
      g.fillStyle("rgba(216, 169, 72, 0.96)");
      g.beginPath();
      g.roundRect(bar_x, bar_y, std::max(2.0, bar_w * prog), bar_h, 3.0);
      g.fill();
    }
    g.textAlign("left");
  }

  void drawScope4xOverlay(fs::Ctx2D& g, int w, int h) {
    if (!hud_state.scope_4x_overlay || hud_state.inventory_open || hud_state.player_dead ||
        vertical_ctrl.state().optiwand.mode != shooter::gameplay::OptiwandMode::Inactive ||
        online_ux.lobby().overlay_open) {
      return;
    }
    const double sw = static_cast<double>(w);
    const double sh = static_cast<double>(h);
    const double cx = sw * 0.5;
    const double cy = sh * 0.5;
    const double lens_r = std::min(sw, sh) * 0.43;
    const auto& ost = optics_ctrl.state();
    const double zoom_val = std::clamp(ost.current_zoom, 1.0, 6.0);

    // Dark vignette outside the circular optical lens (CW rect + CCW inner arc = transparent lens).
    g.save();
    g.fillStyle("rgba(4, 7, 6, 0.94)");
    g.beginPath();
    g.rect(0.0, 0.0, sw, sh);
    g.arc(cx, cy, lens_r, 0.0, kPi * 2.0, true);
    g.fill();

    // Clip reticle lines to the circular optical lens.
    g.beginPath();
    g.arc(cx, cy, lens_r, 0.0, kPi * 2.0, false);
    g.clip();

    // Subtle emerald glass tint gradient.
    const fs::CanvasGradient tint =
        g.createRadialGradient(cx, cy, lens_r * 0.15, cx, cy, lens_r);
    tint.addColorStop(0.0, "rgba(42, 92, 72, 0.04)");
    tint.addColorStop(0.82, "rgba(18, 42, 32, 0.10)");
    tint.addColorStop(1.0, "rgba(2, 6, 4, 0.75)");
    g.fillStyle(tint);
    g.fillRect(0.0, 0.0, sw, sh);

    // Thick outer MIL-DOT stadia posts.
    const double post_gap = lens_r * 0.24;
    g.strokeStyle("rgba(6, 10, 8, 0.94)");
    g.lineWidth(9.0);
    g.beginPath();
    g.moveTo(cx, cy - lens_r);
    g.lineTo(cx, cy - post_gap);
    g.moveTo(cx, cy + post_gap);
    g.lineTo(cx, cy + lens_r);
    g.moveTo(cx - lens_r, cy);
    g.lineTo(cx - post_gap, cy);
    g.moveTo(cx + post_gap, cy);
    g.lineTo(cx + lens_r, cy);
    g.stroke();

    g.strokeStyle("rgba(16, 20, 18, 0.96)");
    g.lineWidth(4.5);
    g.beginPath();
    g.moveTo(cx, cy - lens_r);
    g.lineTo(cx, cy - post_gap);
    g.moveTo(cx, cy + post_gap);
    g.lineTo(cx, cy + lens_r);
    g.moveTo(cx - lens_r, cy);
    g.lineTo(cx - post_gap, cy);
    g.moveTo(cx + post_gap, cy);
    g.lineTo(cx + lens_r, cy);
    g.stroke();

    // Fine crosshair wires and MIL-DOT range ticks.
    g.strokeStyle("rgba(18, 22, 20, 0.88)");
    g.lineWidth(1.4);
    g.beginPath();
    g.moveTo(cx - post_gap, cy);
    g.lineTo(cx + post_gap, cy);
    g.moveTo(cx, cy - post_gap);
    g.lineTo(cx, cy + post_gap);
    g.stroke();

    // Step 15: calibrated ballistic BDC elevation stadia ladder from live quadratic-drag solve.
    const double mrad_to_px = (lens_r * 0.36) / std::max(1.0, 4.5 / std::max(1.0, zoom_val / 4.0));
    if (!ost.reticle_drops.empty()) {
      for (const auto& tick : ost.reticle_drops) {
        const double drop_px = std::clamp(tick.drop_mrad * mrad_to_px, -post_gap * 2.0, post_gap * 2.0);
        const double ty = cy + drop_px;
        const double half_w = tick.is_zero_mark ? 16.0 : 9.0;
        g.strokeStyle(tick.is_zero_mark ? "rgba(248, 76, 64, 0.94)" : "rgba(24, 30, 26, 0.90)");
        g.lineWidth(tick.is_zero_mark ? 1.8 : 1.2);
        g.beginPath();
        g.moveTo(cx - half_w, ty);
        g.lineTo(cx + half_w, ty);
        g.stroke();
        if (tick.is_zero_mark) {
          g.beginPath();
          g.arc(cx, ty, 2.3, 0.0, kPi * 2.0, false);
          g.fillStyle("rgba(248, 68, 58, 0.95)");
          g.fill();
        }
        if (std::abs(tick.drop_mrad) > 0.15) {
          g.font("600 7.5px ui-monospace, monospace");
          g.textAlign("left");
          g.textBaseline("middle");
          g.fillStyle(tick.is_zero_mark ? "rgba(252, 120, 108, 0.92)" : "rgba(24, 30, 26, 0.82)");
          g.fillText(std::to_string(static_cast<int>(std::lround(tick.distance_m))) + "m",
                     cx + half_w + 4.0, ty);
        }
      }
    }

    // Horizontal windage MILDOT ticks.
    g.fillStyle("rgba(16, 20, 18, 0.94)");
    for (int i = 1; i <= 4; ++i) {
      const double d = static_cast<double>(i) * (lens_r * 0.062);
      g.beginPath();
      g.arc(cx - d, cy, 1.8, 0.0, kPi * 2.0, false);
      g.fill();
      g.beginPath();
      g.arc(cx + d, cy, 1.8, 0.0, kPi * 2.0, false);
      g.fill();
    }

    // Illuminated crimson center dot.
    g.fillStyle("rgba(248, 62, 54, 0.98)");
    g.beginPath();
    g.arc(cx, cy, 2.4, 0.0, kPi * 2.0, false);
    g.fill();
    g.restore();

    // Lens bezel ring.
    g.strokeStyle("rgba(10, 14, 12, 0.96)");
    g.lineWidth(8.0);
    g.beginPath();
    g.arc(cx, cy, lens_r, 0.0, kPi * 2.0, false);
    g.stroke();
    g.strokeStyle("rgba(116, 134, 102, 0.72)");
    g.lineWidth(1.6);
    g.beginPath();
    g.arc(cx, cy, lens_r - 4.0, 0.0, kPi * 2.0, false);
    g.stroke();

    // Live LPVO zoom readout + ammo/SUBSONIC badge + thermal barrel heat bar.
    {
      char lpvo_buf[64];
      std::snprintf(lpvo_buf, sizeof(lpvo_buf), "LPVO %.1fx  |  %s Z%dm",
                    zoom_val, hud_state.ammo_type_label.c_str(),
                    static_cast<int>(std::lround(hud_state.zeroing_m)));
      g.font("700 10px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(242, 214, 138, 0.94)");
      g.fillText(lpvo_buf, cx, cy + lens_r + 20.0);

      if (ost.subsonic_active) {
        g.fillStyle("rgba(20, 26, 34, 0.92)");
        g.beginPath();
        g.roundRect(cx - 52.0, cy - lens_r + 14.0, 104.0, 18.0, 4.0);
        g.fill();
        g.strokeStyle("rgba(112, 214, 248, 0.90)");
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(cx - 52.0, cy - lens_r + 14.0, 104.0, 18.0, 4.0);
        g.stroke();
        g.fillStyle("rgba(186, 236, 255, 0.98)");
        g.fillText("SUBSONIC", cx, cy - lens_r + 23.5);
      }

      // Compact thermal barrel heat gauge inside lower-left lens margin.
      const double hx = cx - 92.0;
      const double hy = cy + lens_r - 24.0;
      g.fillStyle("rgba(10, 16, 14, 0.82)");
      g.beginPath();
      g.roundRect(hx, hy, 184.0, 14.0, 3.0);
      g.fill();
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(hx + 52.0, hy + 4.5, 124.0, 5.0, 2.0);
      g.fill();
      const double heat = std::clamp(ost.barrel_heat, 0.0, 1.0);
      if (heat > 0.01) {
        g.fillStyle(heat > 0.72 ? "rgba(248, 86, 58, 0.96)"
                                : (heat > 0.40 ? "rgba(244, 184, 64, 0.96)"
                                               : "rgba(112, 216, 164, 0.92)"));
        g.beginPath();
        g.roundRect(hx + 52.0, hy + 4.5, std::max(2.0, 124.0 * heat), 5.0, 2.0);
        g.fill();
      }
      g.font("700 7.5px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle("rgba(208, 224, 204, 0.94)");
      g.fillText("HEAT", hx + 6.0, hy + 7.5);
      g.textAlign("left");
    }
  }

  void drawSafeZoneBanner(fs::Ctx2D& g, int w, int h) {
    if (hud_state.player_dead) {
      return;
    }
    const double cx = static_cast<double>(w) * 0.5;
    const double by = std::min(static_cast<double>(h) * 0.5 - 62.0, 104.0);
    const double bw = 376.0;
    const double bh = 24.0;
    const double bx = cx - bw * 0.5;

    g.fillStyle(hud_state.in_safe_zone ? "rgba(12, 36, 24, 0.86)" : "rgba(15, 20, 18, 0.78)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 5.0);
    g.fill();
    g.strokeStyle(hud_state.in_safe_zone ? "rgba(86, 226, 152, 0.88)"
                                         : "rgba(116, 134, 102, 0.62)");
    g.lineWidth(1.4);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 5.0);
    g.stroke();

    g.font("700 10.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(hud_state.in_safe_zone ? "rgba(138, 244, 184, 0.99)"
                                       : "rgba(220, 230, 212, 0.95)");
    const std::string banner_txt =
        (hud_state.dungeon_hud_active
             ? ("SUBTERRANEAN | " + hud_state.dungeon_floor_label)
             : hud_state.time_of_day_label) +
        (hud_state.flashlight_on ? " | LIGHT" : "") +
        (hud_state.nvg_enabled ? " | NVG" : "") +
        (hud_state.laser_enabled ? " | LASER" : "") +
        (hud_state.in_safe_zone ? " | SAFE ZONE" : "");
    g.fillText(banner_txt, cx, by + bh * 0.5 + 0.5);
    g.textAlign("left");

    if (hud_state.spawn_grace_s > 0.05) {
      const double gy = by + bh + 4.0;
      g.fillStyle("rgba(28, 52, 76, 0.90)");
      g.beginPath();
      g.roundRect(cx - 118.0, gy, 236.0, 20.0, 4.0);
      g.fill();
      g.strokeStyle("rgba(88, 196, 250, 0.90)");
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(cx - 118.0, gy, 236.0, 20.0, 4.0);
      g.stroke();
      g.font("700 10px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(180, 232, 255, 0.98)");
      char gb[48];
      std::snprintf(gb, sizeof(gb), "SPAWN GRACE: %.1fs", hud_state.spawn_grace_s);
      g.fillText(gb, cx, gy + 10.5);
      g.textAlign("left");
    }

    if (!hud_state.interact_prompt.empty()) {
      const double iy = static_cast<double>(h) * 0.5 + 96.0;
      const double iw = 240.0;
      g.fillStyle("rgba(15, 20, 18, 0.86)");
      g.beginPath();
      g.roundRect(cx - iw * 0.5, iy, iw, 24.0, 5.0);
      g.fill();
      g.strokeStyle("rgba(216, 169, 72, 0.90)");
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(cx - iw * 0.5, iy, iw, 24.0, 5.0);
      g.stroke();
      g.font("700 10.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(246, 228, 170, 0.99)");
      g.fillText(fitTextLabel(hud_state.interact_prompt, 30u), cx, iy + 12.5);
      g.textAlign("left");
    }
  }

  void drawEliminatedOverlay(fs::Ctx2D& g, int w, int h) {
    if (!hud_state.player_dead) {
      return;
    }
    const double sw = static_cast<double>(w);
    const double sh = static_cast<double>(h);
    g.fillStyle("rgba(10, 6, 6, 0.74)");
    g.fillRect(0.0, 0.0, sw, sh);

    const double bw = 420.0;
    const double bh = 214.0;
    const double bx = (sw - bw) * 0.5;
    const double by = (sh - bh) * 0.5;
    g.fillStyle("rgba(20, 16, 16, 0.96)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 8.0);
    g.fill();
    g.strokeStyle("rgba(242, 78, 74, 0.90)");
    g.lineWidth(1.8);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 8.0);
    g.stroke();

    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 24px ui-monospace, monospace");
    g.fillStyle("rgba(250, 92, 86, 0.99)");
    g.fillText("OPERATOR ELIMINATED", bx + bw * 0.5, by + 40.0);

    g.font("600 12px ui-monospace, monospace");
    g.fillStyle("rgba(228, 222, 214, 0.92)");
    const std::string stats =
        "KILLS: " + std::to_string(hud_state.kills) +
        "  |  HEADSHOTS: " + std::to_string(hud_state.headshots) +
        "  |  DEATHS: " + std::to_string(hud_state.deaths);
    g.fillText(stats, bx + bw * 0.5, by + 82.0);

    g.font("700 12px ui-monospace, monospace");
    g.fillStyle("rgba(136, 242, 182, 0.98)");
    g.fillText("PRESS [1/2/3] OR [SPACE] TO REDEPLOY AT BEACON", bx + bw * 0.5, by + 118.0);

    g.font("600 10px ui-monospace, monospace");
    g.fillStyle("rgba(228, 220, 196, 0.92)");
    double ry = by + 140.0;
    if (!hud_state.respawn_options.empty()) {
      for (std::size_t i = 0; i < hud_state.respawn_options.size() && i < 4u; ++i) {
        const auto& opt = hud_state.respawn_options[i];
        const std::string line = "[" + std::to_string(opt.hotkey) + "] " + opt.label +
                                 " (" + std::to_string(opt.fee_credits) + " CR)";
        g.fillText(line, bx + bw * 0.5, ry);
        ry += 15.0;
      }
    } else {
      g.fillText("Safe Camp, Field Clinic, and Squad Rally Beacon available",
                 bx + bw * 0.5, ry);
    }

    g.font("600 9.5px ui-monospace, monospace");
    g.fillStyle(hud_state.gear_insured ? "rgba(132, 236, 180, 0.94)"
                                       : "rgba(174, 186, 166, 0.88)");
    g.fillText(hud_state.gear_insured ? "GEAR INSURED: BACKPACK SENT TO MAIL"
                                      : "Respawn grants 3s spawn grace invulnerability",
               bx + bw * 0.5, by + bh - 14.0);
    g.textAlign("left");
  }

  void drawInventoryOverlay(fs::Ctx2D& g, int w, int h) {
    const double sw = static_cast<double>(w);
    const double sh = static_cast<double>(h);
    // Dimmed backdrop
    g.fillStyle("rgba(6, 9, 8, 0.64)");
    g.fillRect(0.0, 0.0, sw, sh);

    const shooter::render::InventoryModalLayout layout =
        shooter::render::computeInventoryModalLayout(w, h);
    const double mx = layout.modal.x;
    const double my = layout.modal.y;
    const double mw = layout.modal.w;
    const double mh = layout.modal.h;

    g.fillStyle("rgba(15, 20, 18, 0.96)");
    g.beginPath();
    g.roundRect(mx, my, mw, mh, 8.0);
    g.fill();

    g.strokeStyle("rgba(216, 169, 72, 0.76)");
    g.lineWidth(1.4);
    g.beginPath();
    g.roundRect(mx, my, mw, mh, 8.0);
    g.stroke();

    // Modal top header strip (left of [CLOSE], strictly above the 5 header tabs).
    const double header_mid_y = layout.close_button.y + layout.close_button.h * 0.5 + 0.5;
    g.textAlign("left");
    g.textBaseline("middle");
    g.font(mw < 820.0 ? "700 10px ui-monospace, monospace"
                      : "700 11px ui-monospace, monospace");
    g.fillStyle("rgba(244, 214, 130, 0.98)");
    g.fillText(mw < 820.0 ? "TACTICAL INVENTORY" : "TACTICAL INVENTORY / MARKET / CODEX",
               mx + 14.0, header_mid_y);
    if (mw >= 560.0 && !hud_state.faction_summary.empty()) {
      g.font(mw >= 820.0 ? "600 9px ui-monospace, monospace"
                         : "600 8px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(136, 214, 242, 0.96)");
      g.fillText(hud_state.faction_summary, mx + mw * 0.5, header_mid_y);
    }
    if (mw >= 560.0) {
      char hdr_buf[160];
      if (mw >= 1080.0) {
        std::snprintf(hdr_buf,
                      sizeof(hdr_buf),
                      "WALLET %u CR | STASH %u CR | %.1f/%.0fkg | %s | Z%dM | COND %d%%",
                      static_cast<unsigned>(wallet_credits),
                      static_cast<unsigned>(stash_credits),
                      hud_state.carry_weight_kg,
                      hud_state.max_carry_weight_kg,
                      hud_state.ammo_type_label.c_str(),
                      static_cast<int>(std::lround(hud_state.zeroing_m)),
                      static_cast<int>(std::lround(hud_state.weapon_condition * 100.0)));
      } else {
        std::snprintf(hdr_buf,
                      sizeof(hdr_buf),
                      "WALLET %u CR | COND %d%%",
                      static_cast<unsigned>(wallet_credits),
                      static_cast<int>(std::lround(hud_state.weapon_condition * 100.0)));
      }
      g.font("600 9px ui-monospace, monospace");
      g.textAlign("right");
      g.fillStyle(hud_state.in_safe_zone ? "rgba(132, 232, 180, 0.96)"
                                         : "rgba(216, 198, 140, 0.92)");
      g.fillText(hdr_buf, layout.close_button.x - 12.0, header_mid_y);
    }

    // Clickable modal header tabs: the seven Step-13 chips plus the Step-16
    // [BESTIARY] codex, re-tiled across the same inner strip with one gutter per
    // neighbour so no chip overlaps at any viewport width.
    g.font("700 11px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("center");
    {
      const Step16ModalRects tabx = step16ModalRects(layout);
      const std::size_t ready_quests = quest_journal.readyToClaimCount();
      const std::string tab_labels[8] = {
          std::string("[BACKPACK]"),
          std::string("[STASH]"),
          std::string("[TRADER]"),
          "[MAIL " + std::to_string(hud_state.unread_mail_count) + "]",
          "[QUESTS " + std::to_string(ready_quests) + "]",
          std::string("[HIDEOUT]"),
          std::string("[CRAFT/MKT]"),
          std::string("[BESTIARY]")};
      const int tab_rgb[8][3] = {
          {216, 169, 72}, {88, 214, 156}, {216, 169, 72}, {88, 188, 248},
          {188, 146, 96}, {232, 176, 84}, {96, 206, 232}, {224, 128, 236}};
      if (mw < 700.0) {
        g.font("700 8.5px ui-monospace, monospace");
      }
      for (int i = 0; i < 8; ++i) {
        const shooter::render::HudRect& r =
            tabx.tabs[static_cast<std::size_t>(i)];
        const bool act = (hud_state.inventory_tab == i);
        const int cr = tab_rgb[i][0];
        const int cg = tab_rgb[i][1];
        const int cb = tab_rgb[i][2];
        g.fillStyle(act ? rgbaCss(cr, cg, cb, 0.28) : "rgba(26, 34, 28, 0.85)");
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 4.0);
        g.fill();
        g.strokeStyle(act ? rgbaCss(cr, cg, cb, 0.98)
                          : std::string("rgba(116, 134, 102, 0.55)"));
        g.lineWidth(act ? 1.5 : 1.0);
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 4.0);
        g.stroke();
        g.fillStyle(act ? rgbaCss(std::min(255, cr + 36),
                                  std::min(255, cg + 36),
                                  std::min(255, cb + 28),
                                  0.98)
                        : std::string("rgba(176, 192, 166, 0.88)"));
        g.fillText(tab_labels[static_cast<std::size_t>(i)],
                   r.x + r.w * 0.5,
                   r.y + r.h * 0.5 + 0.5,
                   r.w - 4.0);
      }
      g.font("700 10px ui-monospace, monospace");
      g.fillStyle("rgba(142, 38, 38, 0.80)");
      g.beginPath();
      g.roundRect(layout.close_button.x, layout.close_button.y,
                  layout.close_button.w, layout.close_button.h, 4.0);
      g.fill();
      g.strokeStyle("rgba(240, 104, 98, 0.92)");
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(layout.close_button.x, layout.close_button.y,
                  layout.close_button.w, layout.close_button.h, 4.0);
      g.stroke();
      g.fillStyle("rgba(250, 224, 220, 0.98)");
      g.fillText("[CLOSE]", layout.close_button.x + layout.close_button.w * 0.5,
                 layout.close_button.y + layout.close_button.h * 0.5 + 0.5);
    }

    g.strokeStyle("rgba(116, 134, 102, 0.35)");
    g.lineWidth(1.0);
    g.beginPath();
    const double sep_y = layout.tab_backpack.y - 4.0;
    g.moveTo(mx + 12.0, sep_y);
    g.lineTo(mx + mw - 12.0, sep_y);
    g.stroke();

    // Step 16: the 8th [BESTIARY] tab replaces the 5x4 grid with the mob codex.
    if (hud_state.inventory_tab == 7) {
      drawStep16BestiaryPage(g, layout);
      return;
    }

    // Step 8 clickable action buttons in the bottom modal bar.
    auto drawModalBtn = [&](const shooter::render::HudRect& r,
                            const std::string& label,
                            bool enabled) {
      g.fillStyle(enabled ? "rgba(32, 42, 34, 0.92)" : "rgba(24, 28, 24, 0.72)");
      g.beginPath();
      g.roundRect(r.x, r.y, r.w, r.h, 3.0);
      g.fill();
      g.strokeStyle(enabled ? "rgba(188, 208, 166, 0.78)" : "rgba(96, 108, 88, 0.44)");
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(r.x, r.y, r.w, r.h, 3.0);
      g.stroke();
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(enabled ? "rgba(236, 240, 224, 0.96)" : "rgba(140, 148, 132, 0.75)");
      g.fillText(fitTextLabel(label, 24u), r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5);
    };
    drawModalBtn(layout.btn_clean_weapon,
                 "CLEAN " + std::to_string(hud_state.clean_cost_credits) + "CR",
                 wallet_credits >= hud_state.clean_cost_credits);
    drawModalBtn(layout.btn_repair_weapon,
                 "REPAIR " + std::to_string(hud_state.repair_cost_credits) + "CR",
                 hud_state.in_safe_zone && wallet_credits >= hud_state.repair_cost_credits);
    drawModalBtn(layout.btn_insure_gear,
                 hud_state.gear_insured ? "INSURED" : "INSURE GEAR",
                 !hud_state.gear_insured);
    drawModalBtn(layout.btn_send_parcel, "SEND PARCEL", wallet_credits >= 35u);
    g.textAlign("left");

    // Right side grid for active tab (0=BACKPACK, 1=STASH, 2=TRADER, 3=MAIL, 4=QUESTS).
    std::vector<shooter::render::HudInventoryCell> derived_cells;
    const std::vector<shooter::render::HudInventoryCell>* active_cells_ptr = nullptr;
    if (hud_state.inventory_tab == 1) {
      active_cells_ptr = &hud_state.stash_cells;
    } else if (hud_state.inventory_tab == 2) {
      derived_cells.clear();
      for (const auto& off : hud_state.trader_offers) {
        derived_cells.push_back(shooter::render::HudInventoryCell{
            off.label, off.icon_key, 1u, off.price_credits, 0u, 0u, false});
      }
      active_cells_ptr = &derived_cells;
    } else if (hud_state.inventory_tab == 3) {
      derived_cells.clear();
      for (const auto& mail : hud_state.mail_parcels) {
        derived_cells.push_back(shooter::render::HudInventoryCell{
            mail.subject, "medical_box", mail.item_count, mail.attached_credits,
            static_cast<std::uint8_t>(mail.is_insurance ? 3u : 2u), 0u,
            mail.cod_credits > 0u});
      }
      active_cells_ptr = &derived_cells;
    } else if (hud_state.inventory_tab == 4) {
      derived_cells.clear();
      for (const auto& q : hud_state.quests) {
        derived_cells.push_back(shooter::render::HudInventoryCell{
            q.title, "binoculars", static_cast<std::uint16_t>(q.current_count),
            q.reward_credits, static_cast<std::uint8_t>(q.status), 0u, true});
      }
      active_cells_ptr = &derived_cells;
    } else if (hud_state.inventory_tab == 5) {
      // Step 13 HIDEOUT tab: module cards with level pips and upgrade pricing.
      derived_cells.clear();
      std::size_t mod_index = 0u;
      for (const auto& mod : hideout_econ.modules()) {
        const bool maxed = mod.level >= mod.max_level;
        derived_cells.push_back(shooter::render::HudInventoryCell{
            std::string(mod.name) + " LV" + std::to_string(mod.level),
            hideoutModuleIconKey(mod.kind),
            1u,
            maxed ? 0u : mod.next_credits_cost,
            3u,
            static_cast<std::uint16_t>(mod_index),
            maxed});
        ++mod_index;
      }
      active_cells_ptr = &derived_cells;
    } else if (hud_state.inventory_tab == 6) {
      // Step 13 CRAFT/MKT tab: workbench recipes then live Flea Market listings.
      derived_cells.clear();
      for (const auto& recipe : hideout_econ.recipes()) {
        derived_cells.push_back(shooter::render::HudInventoryCell{
            recipe.label,
            recipe.icon_key,
            recipe.output_qty,
            recipe.credits_fee,
            0u,
            static_cast<std::uint16_t>(recipe.recipe_id),
            false});
      }
      for (const auto& listing : hideout_econ.market()) {
        derived_cells.push_back(shooter::render::HudInventoryCell{
            listing.item_name,
            listing.icon_key,
            listing.stock,
            listing.current_price,
            4u,
            static_cast<std::uint16_t>(listing.listing_id),
            listing.stock == 0u});
      }
      active_cells_ptr = &derived_cells;
    } else {
      active_cells_ptr = &hud_state.backpack_cells;
    }
    const auto& active_cells = *active_cells_ptr;

    int hovered_idx = -1;
    std::string hovered_text;
    for (int idx = 0; idx < 20; ++idx) {
      const shooter::render::HudRect& rect = layout.grid_cells[idx];
      const double cx = rect.x;
      const double cy = rect.y;
      const double cell_w = rect.w;
      const double cell_h = rect.h;
      const bool hovered = (hud_state.hovered_grid_slot == idx);

      const bool occupied =
          static_cast<std::size_t>(idx) < active_cells.size();
      if (!occupied) {
        g.fillStyle(hovered ? "rgba(32, 42, 35, 0.88)" : "rgba(22, 29, 24, 0.72)");
        g.beginPath();
        g.roundRect(cx, cy, cell_w, cell_h, 4.0);
        g.fill();
        g.strokeStyle(hovered ? "rgba(216, 169, 72, 0.75)" : "rgba(116, 134, 102, 0.28)");
        g.lineWidth(hovered ? 1.4 : 1.0);
        g.beginPath();
        g.roundRect(cx, cy, cell_w, cell_h, 4.0);
        g.stroke();
        continue;
      }

      const auto& cell = active_cells[static_cast<std::size_t>(idx)];
      int cr = 88;
      int cg = 168;
      int cb = 224;
      switch (cell.category) {
        case 0:  // ammo
          cr = 216;
          cg = 169;
          cb = 72;
          break;
        case 1:  // armor
          cr = 88;
          cg = 172;
          cb = 220;
          break;
        case 2:  // med
          cr = 94;
          cg = 212;
          cb = 132;
          break;
        case 3:  // attachment
          cr = 176;
          cg = 146;
          cb = 98;
          break;
        case 4:  // intel
        default:
          cr = 224;
          cg = 178;
          cb = 78;
          break;
      }

      g.fillStyle(rgbaCss(cr, cg, cb, hovered ? 0.30 : 0.16));
      g.beginPath();
      g.roundRect(cx, cy, cell_w, cell_h, 4.0);
      g.fill();
      g.strokeStyle(hovered ? "rgba(242, 214, 138, 0.98)" : rgbaCss(cr, cg, cb, cell.equipped ? 0.96 : 0.74));
      g.lineWidth(hovered || cell.equipped ? 1.8 : 1.0);
      g.beginPath();
      g.roundRect(cx, cy, cell_w, cell_h, 4.0);
      g.stroke();

      // Baked 3D studio PNG icon inside the occupied grid cell (safely above label rows).
      if (!cell.icon_key.empty()) {
        const auto icon_it = hud_icons.find(cell.icon_key);
        if (icon_it != hud_icons.end() && icon_it->second) {
          const double avail_h = std::max(14.0, cell_h - 26.0);
          const double icon_sz = std::min(cell_w - 8.0, avail_h);
          const double ix = cx + (cell_w - icon_sz) * 0.5;
          const double iy = cy + 3.0 + std::max(0.0, (avail_h - icon_sz) * 0.35);
          g.drawImage(icon_it->second, ix, iy, icon_sz, icon_sz);
        }
      }

      if (cell.equipped) {
        g.font("700 7.5px ui-monospace, monospace");
        g.textAlign("right");
        if (hud_state.inventory_tab == 4) {
          const char* q_tag = "AVAIL";
          g.fillStyle("rgba(188, 214, 242, 0.96)");
          if (cell.category == 1u) {
            q_tag = "ACTIVE";
            g.fillStyle("rgba(246, 214, 112, 0.98)");
          } else if (cell.category == 2u) {
            q_tag = "CLAIM";
            g.fillStyle("rgba(126, 244, 176, 0.99)");
          } else if (cell.category == 3u) {
            q_tag = "DONE";
            g.fillStyle("rgba(154, 168, 146, 0.88)");
          }
          g.fillText(q_tag, cx + cell_w - 4.0, cy + 9.0);
        } else {
          g.fillStyle("rgba(126, 244, 176, 0.98)");
          g.fillText("EQ", cx + cell_w - 4.0, cy + 9.0);
        }
      }

      const std::size_t max_lbl =
          std::max<std::size_t>(5u, static_cast<std::size_t>((cell_w - 8.0) / 5.4));
      const std::size_t max_sub =
          std::max<std::size_t>(6u, static_cast<std::size_t>((cell_w - 8.0) / 5.0));
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(cr, cg, cb, 0.98));
      g.fillText(fitTextLabel(cell.label, max_lbl), cx + 4.0, cy + cell_h - 17.0);

      g.font("600 7.5px ui-monospace, monospace");
      g.fillStyle("rgba(226, 232, 216, 0.90)");
      std::string sub = "x" + std::to_string(cell.quantity);
      if (cell.value_credits > 0) {
        sub += " " + std::to_string(cell.value_credits) + "cr";
      }
      g.fillText(fitTextLabel(sub, max_sub), cx + 4.0, cy + cell_h - 7.0);

      if (hovered) {
        hovered_idx = idx;
        hovered_text = cell.label + " x" + std::to_string(cell.quantity) +
                       (cell.value_credits > 0 ? (" (" + std::to_string(cell.value_credits) + " CR)") : "");
      }
    }

    // Footer hint + hovered item tooltip.
    const double foot_y = my + mh - 14.0;
    g.font("600 9.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(166, 180, 154, 0.92)");
    if (hovered_idx >= 0) {
      g.fillStyle("rgba(246, 224, 166, 0.98)");
      const char* action = (hud_state.inventory_tab == 2)
                               ? "  |  LMB: BUY OFFER"
                               : ((hud_state.inventory_tab == 3)
                                      ? "  |  LMB: CLAIM PARCEL"
                                      : ((hud_state.inventory_tab == 4)
                                             ? "  |  LMB: ACCEPT / CLAIM QUEST"
                                             : ((hud_state.inventory_tab == 5)
                                                    ? "  |  LMB: UPGRADE MODULE"
                                                    : ((hud_state.inventory_tab == 6)
                                                           ? "  |  LMB: CRAFT / BUY"
                                                           : "  |  LMB: USE/EQUIP/BANK  |  RMB: DROP"))));
      g.fillText(hovered_text + action, mx + mw * 0.5, foot_y);
    } else {
      g.fillText("TAB: BACKPACK/STASH/TRADER/MAIL/QUESTS/HIDEOUT/CRAFT-MKT/BESTIARY  |  LMB: USE / BUY / CLAIM  |  ESC: CLOSE",
                 mx + mw * 0.5, foot_y, mw - 20.0);
    }
    g.textAlign("left");
  }

  /** Crisp projected enemy ESP boxes with HP bar, distance and [WALL]/[LOS] tags. */
  void drawDevEspMarkers(fs::Ctx2D& g, int w, int h) {
    (void)w;
    (void)h;
    if (!dev_state.enemy_esp || hud_state.esp_markers.empty()) {
      return;
    }
    for (const auto& m : hud_state.esp_markers) {
      const double bh = std::clamp(m.box_h, 12.0, static_cast<double>(h) * 0.95);
      const double bw = std::clamp(m.box_w, 8.0, 320.0);
      const double bx = m.screen_x - bw * 0.5;
      const double by = m.screen_y;
      if (by > static_cast<double>(h) + 40.0 || by + bh < -40.0) {
        continue;
      }
      const int r = m.occluded ? 232 : 245;
      const int gr = m.occluded ? 168 : 56;
      const int b = m.occluded ? 54 : 60;

      g.fillStyle(rgbaCss(r, gr, b, m.occluded ? 0.07 : 0.11));
      g.fillRect(bx, by, bw, bh);

      g.strokeStyle("rgba(6, 8, 8, 0.78)");
      g.lineWidth(4.0);
      g.beginPath();
      g.rect(bx, by, bw, bh);
      g.stroke();

      g.strokeStyle(rgbaCss(r, gr, b, m.occluded ? 0.86 : 0.95));
      g.lineWidth(1.4);
      if (m.occluded) {
        g.setLineDash({5.0, 4.0});
      }
      g.beginPath();
      g.rect(bx, by, bw, bh);
      g.stroke();
      g.setLineDash({});

      // Corner brackets for crisp readability.
      const double cl = std::clamp(std::min(bw, bh) * 0.24, 4.0, 11.0);
      g.strokeStyle(rgbaCss(r, gr, b, 0.98));
      g.lineWidth(2.2);
      g.beginPath();
      g.moveTo(bx, by + cl);
      g.lineTo(bx, by);
      g.lineTo(bx + cl, by);
      g.moveTo(bx + bw - cl, by);
      g.lineTo(bx + bw, by);
      g.lineTo(bx + bw, by + cl);
      g.moveTo(bx, by + bh - cl);
      g.lineTo(bx, by + bh);
      g.lineTo(bx + cl, by + bh);
      g.moveTo(bx + bw - cl, by + bh);
      g.lineTo(bx + bw, by + bh);
      g.lineTo(bx + bw, by + bh - cl);
      g.stroke();

      // Thin vertical HP bar on the left edge of the box.
      const double hp_x = bx - 5.5;
      const double hp_h = std::max(4.0, bh - 2.0);
      g.fillStyle("rgba(8, 12, 10, 0.88)");
      g.fillRect(hp_x - 0.6, by - 0.6, 4.4, hp_h + 1.2);
      const double hp_frac = std::clamp(static_cast<double>(m.health_ratio), 0.0, 1.0);
      const double fill_h = hp_h * hp_frac;
      if (fill_h > 0.5) {
        g.fillStyle(hp_frac < 0.30 ? "rgba(242, 68, 64, 0.98)"
                                   : (hp_frac < 0.55 ? "rgba(216, 169, 72, 0.98)"
                                                     : "rgba(88, 214, 132, 0.98)"));
        g.fillRect(hp_x, by + hp_h - fill_h, 3.2, fill_h);
      }

      const int dist_m = static_cast<int>(std::lround(std::max(0.0, m.distance_m)));
      const std::string tag = m.label + " " + std::to_string(dist_m) + "m";
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      const double tw = g.measureText(tag).width;
      const double pill_w = std::max(38.0, tw + 10.0);
      const double pill_h = 13.0;
      const double pill_x = m.screen_x - pill_w * 0.5;
      const double pill_y = by - pill_h - 3.0;
      g.fillStyle("rgba(10, 14, 12, 0.88)");
      g.beginPath();
      g.roundRect(pill_x, pill_y, pill_w, pill_h, 2.5);
      g.fill();
      g.strokeStyle(rgbaCss(r, gr, b, 0.92));
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(pill_x, pill_y, pill_w, pill_h, 2.5);
      g.stroke();
      g.fillStyle(m.occluded ? "rgba(252, 224, 146, 0.99)" : "rgba(254, 214, 204, 0.99)");
      g.fillText(tag, m.screen_x, pill_y + pill_h * 0.5 + 0.5, pill_w - 4.0);
    }
    g.textAlign("left");
  }

  void drawPointerLockHint(fs::Ctx2D& g, int w, int h) {
    if (hud_state.inventory_open || hud_state.player_dead ||
        hud_state.scope_4x_overlay || gunsmith_inspect.active ||
        map_editor.isEnabled()) {
      return;
    }
    const bool locked = (fs::dom::pointerLockElement() == canvas);
    std::string hint;
    if (!locked) {
      hint = "CLICK CANVAS TO LOCK MOUSE | F2 GUNSMITH | F3 EDITOR | F6 WEATHER | F7 MASK";
      if (ws_client && !ws_client->isConnected() && !ws_url.empty()) {
        hint = "CONNECTING WS: " + ws_url + "  |  CLICK CANVAS FOR LOOPBACK";
      }
    } else if (ws_client && !ws_client->isConnected() && !ws_url.empty()) {
      hint = "WS CONNECTING: " + ws_url;
    }
    if (hint.empty()) {
      return;
    }

    g.font("700 11px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    const double tw = g.measureText(hint).width;
    const double bw = std::min(static_cast<double>(w) - 24.0, tw + 24.0);
    const double bh = 24.0;
    const double bx = (static_cast<double>(w) - bw) * 0.5;
    const double by = std::max(88.0, static_cast<double>(h) * 0.5 - 96.0);

    g.fillStyle("rgba(15, 20, 18, 0.80)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 5.0);
    g.fill();

    g.strokeStyle("rgba(116, 134, 102, 0.55)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 5.0);
    g.stroke();

    g.fillStyle("rgba(228, 234, 218, 0.95)");
    g.fillText(hint, bx + bw * 0.5, by + bh * 0.5 + 0.5);
  }

  void drawDevSandboxOverlay(fs::Ctx2D& g, int w, int h) {
    // Top telemetry badges (always visible in Dev Mode, panel open or closed).
    if (dev_state.god_mode || dev_state.enemy_esp || dev_state.third_person ||
        dev_state.time_scale < 0.99 || action_anim.state().isActive()) {
      struct Badge {
        std::string text;
        int r;
        int gr;
        int b;
      };
      std::vector<Badge> badges;
      if (dev_state.god_mode) {
        badges.push_back(Badge{"GOD", 58, 214, 132});
      }
      if (dev_state.enemy_esp) {
        badges.push_back(Badge{"ESP", 240, 96, 52});
      }
      if (dev_state.third_person) {
        badges.push_back(Badge{dev_state.free_orbit_cam ? "3P ORBIT" : "3P", 216, 169, 72});
      }
      if (dev_state.time_scale < 0.99) {
        char sb[32];
        std::snprintf(sb, sizeof(sb), "TIME %.2fx", dev_state.time_scale);
        badges.push_back(Badge{sb, 118, 178, 242});
      }
      const std::string anim_lbl = action_anim.activeActionLabel();
      if (!anim_lbl.empty()) {
        badges.push_back(Badge{anim_lbl, 188, 146, 238});
      }

      double bx = 12.0;
      const double by = 34.0;
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      for (const auto& badge : badges) {
        const double tw = g.measureText(badge.text).width;
        const double bw = tw + 14.0;
        g.fillStyle(rgbaCss(badge.r, badge.gr, badge.b, 0.22));
        g.beginPath();
        g.roundRect(bx, by, bw, 16.0, 3.0);
        g.fill();
        g.strokeStyle(rgbaCss(badge.r, badge.gr, badge.b, 0.92));
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(bx, by, bw, 16.0, 3.0);
        g.stroke();
        g.fillStyle(rgbaCss(246, 244, 232, 0.98));
        g.fillText(badge.text, bx + 7.0, by + 8.5);
        bx += bw + 5.0;
      }
    }

    if (!dev_state.panel_open) {
      return;
    }

    const shooter::render::DevPanelLayout layout =
        shooter::render::computeDevPanelLayout(w, h);
    const shooter::render::HudRect& p = layout.panel;
    const int kAmberR = 216;
    const int kAmberG = 169;
    const int kAmberB = 72;

    g.fillStyle("rgba(18, 24, 18, 0.94)");
    g.beginPath();
    g.roundRect(p.x, p.y, p.w, p.h, 6.0);
    g.fill();
    g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.80));
    g.lineWidth(1.4);
    g.beginPath();
    g.roundRect(p.x, p.y, p.w, p.h, 6.0);
    g.stroke();

    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.16));
    g.beginPath();
    g.roundRect(p.x + 2.0, p.y + 2.0, p.w - 4.0, 24.0, 4.5);
    g.fill();
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(244, 226, 168, 0.98));
    g.fillText("DEV SANDBOX [F1]", p.x + 10.0, p.y + 14.5, std::max(40.0, p.w - 60.0));

    const shooter::render::HudRect& cls = layout.btn_close;
    g.fillStyle("rgba(52, 22, 20, 0.92)");
    g.beginPath();
    g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
    g.fill();
    g.strokeStyle("rgba(240, 104, 98, 0.92)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
    g.stroke();
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(250, 220, 214, 0.98)");
    g.fillText("X", cls.x + cls.w * 0.5, cls.y + cls.h * 0.5 + 0.5);

    auto drawBtn = [&](const shooter::render::HudRect& r,
                       const std::string& label,
                       bool active,
                       int ar,
                       int ag,
                       int ab) {
      g.fillStyle(active ? rgbaCss(ar, ag, ab, 0.26) : "rgba(24, 31, 25, 0.90)");
      g.beginPath();
      g.roundRect(r.x, r.y, r.w, r.h, 3.5);
      g.fill();
      g.strokeStyle(active ? rgbaCss(ar, ag, ab, 0.98) : "rgba(116, 134, 102, 0.42)");
      g.lineWidth(active ? 1.5 : 1.0);
      g.beginPath();
      g.roundRect(r.x, r.y, r.w, r.h, 3.5);
      g.stroke();
      g.font(active ? "700 9px ui-monospace, monospace"
                    : "600 9px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(active ? rgbaCss(252, 240, 198, 0.99)
                         : rgbaCss(176, 190, 166, 0.94));
      g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 8.0);
    };

    drawBtn(layout.btn_god_mode, "GOD MODE", dev_state.god_mode, 58, 214, 132);
    drawBtn(layout.btn_enemy_esp, "ENEMY ESP", dev_state.enemy_esp, 240, 96, 52);
    drawBtn(layout.btn_third_person, "3RD PERSON", dev_state.third_person, kAmberR, kAmberG, kAmberB);
    drawBtn(layout.btn_orbit_cam, "360 ORBIT", dev_state.free_orbit_cam, kAmberR, kAmberG, kAmberB);
    drawBtn(layout.btn_test_pickup, "TEST PICKUP", action_anim.state().action ==
                                                shooter::gameplay::CharacterAnimAction::PickupFloorWeapon,
            118, 178, 242);
    drawBtn(layout.btn_test_vault, "TEST VAULT", action_anim.state().action ==
                                                shooter::gameplay::CharacterAnimAction::VaultFence,
            118, 178, 242);
    drawBtn(layout.btn_spawn_weapon, "DROP WEAPON", false, 58, 214, 132);

    char speed_buf[32];
    if (std::abs(dev_state.time_scale - 0.25) < 0.02) {
      std::snprintf(speed_buf, sizeof(speed_buf), "SPEED 0.25x");
    } else if (std::abs(dev_state.time_scale - 0.5) < 0.02) {
      std::snprintf(speed_buf, sizeof(speed_buf), "SPEED 0.5x");
    } else {
      std::snprintf(speed_buf, sizeof(speed_buf), "SPEED %.1fx", dev_state.time_scale);
    }
    drawBtn(layout.btn_slow_mo, speed_buf, dev_state.time_scale < 0.99,
            kAmberR, kAmberG, kAmberB);

    const double sec_y = layout.btn_mount_back_left.y - 14.0;
    g.font("700 8px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
    g.fillText("HOLSTER MOUNT SOCKET", p.x + 10.0, sec_y);
    g.strokeStyle("rgba(116, 134, 102, 0.32)");
    g.lineWidth(0.9);
    g.beginPath();
    g.moveTo(p.x + 138.0, sec_y);
    g.lineTo(p.x + p.w - 10.0, sec_y);
    g.stroke();

    const int mount_idx = devMountSlotIndex();
    drawBtn(layout.btn_mount_back_left, "BACK LEFT", mount_idx == 1, kAmberR, kAmberG, kAmberB);
    drawBtn(layout.btn_mount_back_right, "BACK RIGHT", mount_idx == 2, kAmberR, kAmberG, kAmberB);
    drawBtn(layout.btn_mount_pack_side, "PACK SIDE", mount_idx == 3, kAmberR, kAmberG, kAmberB);
    drawBtn(layout.btn_mount_chest, "CHEST RIG", mount_idx == 4, kAmberR, kAmberG, kAmberB);

    // Footer hint strip: close affordance plus the live action animation name.
    const double foot_y = layout.btn_mount_pack_side.y + layout.btn_mount_pack_side.h + 14.0;
    g.font("700 8px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
    g.fillText("[CLOSE] ESC / F1", p.x + 10.0, foot_y);
    const std::string anim_lbl = action_anim.activeActionLabel();
    g.textAlign("right");
    g.fillStyle(anim_lbl.empty() ? rgbaCss(150, 164, 140, 0.88)
                                 : rgbaCss(188, 146, 238, 0.98));
    g.fillText(anim_lbl.empty() ? "IDLE" : anim_lbl, p.x + p.w - 10.0, foot_y);

    g.textAlign("left");
  }

  /** Step 11 custom HUD pass: telemetry pill, hazard pill, mask filter, Gunsmith workbench, Map Editor. */
  void drawStep11Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const bool narrow = (w < 920);
    const bool compact = (w < 1020 || h < 560);
    const bool stacked_bottom = (w < 980);

    // 1) Top-left Step-11 telemetry pill docked between Squad Frame and DOM toolbar strip.
    {
      const char* w_name = weather.presetName();
      const int mask_pct = static_cast<int>(
          std::lround(std::clamp(gas_mask.filter_ratio, 0.0, 1.0) * 100.0));
      const int wet_pct = static_cast<int>(std::lround(
          std::clamp(pe_scene.wetness_system.wetness(), 0.0, 1.0) * 100.0));
      char line_buf[192];
      const bool dungeon_telemetry = (is_dungeon_map && dungeon_sys.isActive());
      if (dungeon_telemetry) {
        const auto* fl = dungeon_sys.currentFloor();
        const int depth_m =
            fl != nullptr ? static_cast<int>(std::lround(std::abs(fl->floor_y_m) + 12.0)) : 12;
        const std::string mut_lbl =
            shooter::gameplay::formatActiveMutatorsLabel(dungeon_sys.activeMutators());
        if (gas_mask.equipped) {
          std::snprintf(line_buf,
                        sizeof(line_buf),
                        "DEPTH -%dM | MASK %d%% | %s | %s",
                        depth_m,
                        mask_pct,
                        shooter::gameplay::dungeonDifficultyName(dungeon_sys.difficultyTier()),
                        mut_lbl.c_str());
        } else if (dungeon_sys.activeMutators() != shooter::gameplay::kMutatorNone) {
          std::snprintf(line_buf,
                        sizeof(line_buf),
                        "DEPTH -%dM | %s | %s",
                        depth_m,
                        shooter::gameplay::dungeonDifficultyName(dungeon_sys.difficultyTier()),
                        mut_lbl.c_str());
        } else {
          std::snprintf(line_buf,
                        sizeof(line_buf),
                        "SUBTERRANEAN -%dM | %s",
                        depth_m,
                        shooter::gameplay::dungeonDifficultyName(dungeon_sys.difficultyTier()));
        }
      } else if (gas_mask.equipped) {
        std::snprintf(line_buf,
                      sizeof(line_buf),
                      "WX %s | PORTALS %zu/%zu | MASK %d%% | WET %d%%",
                      w_name,
                      portal_visibility.visible_rooms.size(),
                      portal_visibility.rooms_culled,
                      mask_pct,
                      wet_pct);
      } else {
        std::snprintf(line_buf,
                      sizeof(line_buf),
                      "WX %s | PORTALS %zu/%zu | WET %d%%",
                      w_name,
                      portal_visibility.visible_rooms.size(),
                      portal_visibility.rooms_culled,
                      wet_pct);
      }
      const double bx = 12.0;
      const double by = narrow ? 182.0 : 96.0;
      g.font("700 8.5px ui-monospace, monospace");
      const double measured_w = g.measureText(line_buf).width + 16.0;
      const double bw = dungeon_telemetry
                            ? std::min(narrow ? 280.0 : 418.0, std::max(262.0, measured_w))
                            : (narrow ? 232.0 : 262.0);
      const double bh = 18.0;
      const bool storm = (weather.preset() != fs::env::WeatherPreset::Clear);
      const char* dungeon_border =
          (dungeon_sys.difficultyTier() == shooter::gameplay::DungeonDifficultyTier::AnomalySurge)
              ? "rgba(232, 121, 249, 0.85)"
              : ((dungeon_sys.difficultyTier() == shooter::gameplay::DungeonDifficultyTier::Hard)
                     ? "rgba(251, 191, 36, 0.82)"
                     : "rgba(56, 189, 248, 0.65)");
      g.fillStyle(dungeon_telemetry ? "rgba(11, 20, 28, 0.86)" : "rgba(15, 20, 18, 0.82)");
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 4.0);
      g.fill();
      g.strokeStyle(dungeon_telemetry
                        ? dungeon_border
                        : (storm ? "rgba(112, 186, 245, 0.78)" : "rgba(116, 134, 102, 0.52)"));
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 4.0);
      g.stroke();
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(dungeon_telemetry
                      ? "rgba(186, 230, 253, 0.96)"
                      : (storm ? "rgba(176, 226, 255, 0.98)" : "rgba(206, 222, 202, 0.94)"));
      g.fillText(fitTextLabel(line_buf, dungeon_telemetry ? (narrow ? 38u : 66u) : (narrow ? 26u : 30u)),
                 bx + 7.0, by + bh * 0.5 + 0.5);
    }

    // 2) Pulsing hazard warning pill above the reticle.
    if (last_hazard_sample.intensity > 0.05) {
      hazard_pulse_phase_s += 0.22;
      const double pulse = 0.5 + 0.5 * std::sin(hazard_pulse_phase_s);
      const std::string htxt = gas_mask.equipped
                                   ? ("! " + last_hazard_sample.label + " - MASK ACTIVE !")
                                   : ("! " + last_hazard_sample.label + " - PRESS F7 GAS MASK !");
      g.font("700 9.5px ui-monospace, monospace");
      const double tw = g.measureText(htxt).width;
      const double bw = std::min(fw - 24.0, std::max(240.0, tw + 30.0));
      const double bh = 22.0;
      const double bx = (fw - bw) * 0.5;
      const double by = std::max(84.0, fh * 0.5 - 92.0);
      const int hr = static_cast<int>(std::lround(214.0 + 22.0 * pulse));
      const int hg = static_cast<int>(std::lround(196.0 - 34.0 * pulse));
      const int hb = 54;
      g.fillStyle("rgba(34, 30, 10, 0.88)");
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 5.0);
      g.fill();
      g.strokeStyle(rgbaCss(hr, hg, hb, 0.62 + 0.36 * pulse));
      g.lineWidth(1.2 + 1.0 * pulse);
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 5.0);
      g.stroke();
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(250, 238, 176, 0.98)");
      g.fillText(fitTextLabel(htxt, 54u), bx + bw * 0.5, by + bh * 0.5 + 0.5);
    }

    // 3) Wearable Gas Mask compact filter bar.
    if (gas_mask.equipped) {
      const int pct = static_cast<int>(
          std::lround(std::clamp(gas_mask.filter_ratio, 0.0, 1.0) * 100.0));
      int fr = 88;
      int fg = 196;
      int fb = 128;
      if (pct <= 15) {
        fr = 240;
        fg = 74;
        fb = 72;
      } else if (pct <= 40) {
        fr = 216;
        fg = 169;
        fb = 72;
      }
      const double bw = 214.0;
      const double bh = 25.0;
      const double bx = (fw - bw) * 0.5;
      const double by = std::max(118.0, fh * 0.5 + 132.0);
      g.fillStyle("rgba(10, 14, 12, 0.90)");
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 4.5);
      g.fill();
      g.strokeStyle(rgbaCss(fr, fg, fb, 0.88));
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 4.5);
      g.stroke();
      char fbuf[48];
      std::snprintf(fbuf, sizeof(fbuf), "MASK FILTER %d%%", pct);
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(fr, fg, fb, 0.98));
      g.fillText(fbuf, bx + 9.0, by + 9.0);
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(bx + 9.0, by + 15.5, bw - 18.0, 5.0, 2.5);
      g.fill();
      const double frac = std::clamp(gas_mask.filter_ratio, 0.0, 1.0);
      if (frac > 0.0) {
        g.fillStyle(rgbaCss(fr, fg, fb, 0.96));
        g.beginPath();
        g.roundRect(bx + 9.0, by + 15.5, std::max(2.0, (bw - 18.0) * frac), 5.0, 2.5);
        g.fill();
      }
    }

    // 4) Live chat lines stacked cleanly above the left chat/kill-feed box.
    if (!hud_state.chat_lines.empty()) {
      const double cw = compact ? 214.0 : 286.0;
      const double ch = compact ? 74.0 : 92.0;
      const double vitals_ph = compact ? 68.0 : 74.0;
      const double quickbar_clearance = stacked_bottom ? 78.0 : 0.0;
      const double cx = 14.0;
      const double cy = std::max(
          44.0,
          fh - vitals_ph - 12.0 - quickbar_clearance - ch - 6.0);
      const std::size_t show_n = std::min<std::size_t>(hud_state.chat_lines.size(), 3u);
      const double line_h = 13.0;
      const double total_h = static_cast<double>(show_n) * line_h + 6.0;
      const double box_y = cy - total_h - 4.0;
      if (box_y > 126.0) {
        g.fillStyle("rgba(12, 18, 22, 0.78)");
        g.beginPath();
        g.roundRect(cx, box_y, cw, total_h, 4.0);
        g.fill();
        g.strokeStyle("rgba(92, 174, 224, 0.55)");
        g.lineWidth(1.0);
        g.beginPath();
        g.roundRect(cx, box_y, cw, total_h, 4.0);
        g.stroke();
        g.font("600 9px ui-monospace, monospace");
        g.textAlign("left");
        g.textBaseline("middle");
        double ty = box_y + 9.0;
        const std::size_t start_idx = hud_state.chat_lines.size() - show_n;
        for (std::size_t i = 0; i < show_n; ++i) {
          const std::string& cl = hud_state.chat_lines[start_idx + i];
          const bool is_squad_ch = cl.rfind("[SQUAD]", 0) == 0;
          const bool is_trade_ch = cl.rfind("[TRADE]", 0) == 0;
          g.fillStyle(is_squad_ch ? "rgba(244, 212, 110, 0.96)"
                                  : (is_trade_ch ? "rgba(132, 236, 178, 0.96)"
                                                 : "rgba(174, 224, 252, 0.96)"));
          g.fillText(fitTextLabel(cl, compact ? 31u : 44u), cx + 7.0, ty);
          ty += line_h;
        }
      }
    }

    // 5) 3D Gunsmith Inspect Workbench panel (F2).
    if (gunsmith_inspect.active) {
      const shooter::render::GunsmithInspectLayout layout =
          shooter::render::computeGunsmithInspectLayout(w, h);
      const shooter::render::HudRect& p = layout.panel;
      g.fillStyle("rgba(16, 22, 18, 0.92)");
      g.beginPath();
      g.roundRect(p.x, p.y, p.w, p.h, 6.0);
      g.fill();
      g.strokeStyle("rgba(216, 169, 72, 0.84)");
      g.lineWidth(1.4);
      g.beginPath();
      g.roundRect(p.x, p.y, p.w, p.h, 6.0);
      g.stroke();

      g.fillStyle("rgba(216, 169, 72, 0.16)");
      g.beginPath();
      g.roundRect(p.x + 2.0, p.y + 2.0, p.w - 4.0, 24.0, 4.5);
      g.fill();
      g.font("700 9.5px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(244, 226, 168, 0.98)");
      g.fillText("3D GUNSMITH [F2]", p.x + 10.0, p.y + 14.5, std::max(40.0, p.w - 70.0));

      const shooter::render::HudRect& cls = layout.btn_close;
      g.fillStyle("rgba(52, 22, 20, 0.92)");
      g.beginPath();
      g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
      g.fill();
      g.strokeStyle("rgba(240, 104, 98, 0.92)");
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
      g.stroke();
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(250, 220, 214, 0.98)");
      g.fillText("X", cls.x + cls.w * 0.5, cls.y + cls.h * 0.5 + 0.5);

      auto drawGsBtn = [&](const shooter::render::HudRect& r,
                           const std::string& label,
                           bool active,
                           int ar,
                           int ag,
                           int ab) {
        g.fillStyle(active ? rgbaCss(ar, ag, ab, 0.28) : "rgba(24, 31, 25, 0.90)");
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 3.5);
        g.fill();
        g.strokeStyle(active ? rgbaCss(ar, ag, ab, 0.98) : "rgba(116, 134, 102, 0.42)");
        g.lineWidth(active ? 1.5 : 1.0);
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 3.5);
        g.stroke();
        g.font(active ? "700 8.5px ui-monospace, monospace" : "600 8.5px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(active ? "rgba(242, 236, 204, 0.99)" : "rgba(176, 190, 166, 0.94)");
        g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 8.0);
      };

      const bool filled[5] = {
          has_suppressor,
          (has_scope_4x || has_red_dot),
          has_vertical_grip,
          has_ext_mag,
          has_laser_sight,
      };
      static const char* const kSlotLabels[5] = {
          "MUZZLE", "OPTIC", "GRIP", "MAGAZINE", "LASER"};
      const shooter::render::HudRect* const slots[5] = {
          &layout.btn_slot_muzzle,
          &layout.btn_slot_optic,
          &layout.btn_slot_grip,
          &layout.btn_slot_mag,
          &layout.btn_slot_laser};
      for (std::size_t i = 0; i < 5u; ++i) {
        drawGsBtn(*slots[i], kSlotLabels[i], filled[i],
                  gunsmith_inspect.selected_slot == static_cast<int>(i) ? 216 : 88,
                  gunsmith_inspect.selected_slot == static_cast<int>(i) ? 169 : 178,
                  gunsmith_inspect.selected_slot == static_cast<int>(i) ? 72 : 224);
      }

      const double stats_top = p.y + 140.0;
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(216, 169, 72, 0.94)");
      g.fillText("LIVE 3D STATS", p.x + 10.0, stats_top);
      g.strokeStyle("rgba(116, 134, 102, 0.34)");
      g.lineWidth(0.9);
      g.beginPath();
      g.moveTo(p.x + 94.0, stats_top);
      g.lineTo(p.x + p.w - 10.0, stats_top);
      g.stroke();

      const shooter::gameplay::GunsmithStatBars bars =
          shooter::gameplay::evaluateGunsmithStats(
              weaponSpecForId(primary_weapon_id), player_inventory.primary_attachments);
      const double values[5] = {
          bars.damage_norm,
          bars.rpm_norm,
          bars.accuracy_norm,
          bars.control_norm,
          bars.stealth_norm};
      static const char* const kStatNames[5] = {
          "DAMAGE", "FIRE RATE", "ACCURACY", "CONTROL", "STEALTH"};
      const double bar_x = p.x + 72.0;
      const double bar_w = std::max(24.0, p.w - 72.0 - 34.0);
      const double row_h = 15.0;
      const double first_row_y = stats_top + 12.0;
      for (std::size_t i = 0; i < 5u; ++i) {
        const double ry = first_row_y + static_cast<double>(i) * row_h;
        const double val = std::clamp(values[i], 0.0, 1.0);
        int vr = 92;
        int vg = 194;
        int vb = 126;
        if (val < 0.34) {
          vr = 240;
          vg = 74;
          vb = 72;
        } else if (val < 0.62) {
          vr = 216;
          vg = 169;
          vb = 72;
        }
        g.font("600 8px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle("rgba(168, 180, 158, 0.94)");
        g.fillText(kStatNames[i], p.x + 10.0, ry);
        g.fillStyle("rgba(255, 255, 255, 0.14)");
        g.beginPath();
        g.roundRect(bar_x, ry - 3.5, bar_w, 7.0, 2.5);
        g.fill();
        if (val > 0.0) {
          g.fillStyle(rgbaCss(vr, vg, vb, 0.96));
          g.beginPath();
          g.roundRect(bar_x, ry - 3.5, std::max(2.0, bar_w * val), 7.0, 2.5);
          g.fill();
        }
        g.textAlign("right");
        g.font("700 8px ui-monospace, monospace");
        g.fillStyle(rgbaCss(vr, vg, vb, 0.96));
        g.fillText(std::to_string(static_cast<int>(std::lround(val * 100.0))),
                   p.x + p.w - 10.0, ry);
      }

      drawGsBtn(layout.btn_reset_view, "RESET VIEW", false, 216, 169, 72);
      const double hint_y = layout.btn_reset_view.y + layout.btn_reset_view.h + 12.0;
      g.font("600 7.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(160, 174, 150, 0.90)");
      g.fillText("[DRAG] ROTATE 360 DEG", p.x + p.w * 0.5, hint_y, p.w - 20.0);
      g.fillText("[CLICK] CYCLE HARDPOINT", p.x + p.w * 0.5, hint_y + 12.0, p.w - 20.0);
      g.textAlign("left");
    }

    // 6) In-Game Scenario Map Editor panel (F3).
    if (map_editor.isEnabled()) {
      const shooter::render::MapEditorLayout layout =
          shooter::render::computeMapEditorLayout(w, h);
      const MapEditorFooterRects footer = splitMapEditorFooter(layout);
      const shooter::render::HudRect& p = layout.panel;
      g.fillStyle("rgba(16, 22, 18, 0.92)");
      g.beginPath();
      g.roundRect(p.x, p.y, p.w, p.h, 6.0);
      g.fill();
      g.strokeStyle("rgba(216, 169, 72, 0.84)");
      g.lineWidth(1.4);
      g.beginPath();
      g.roundRect(p.x, p.y, p.w, p.h, 6.0);
      g.stroke();

      g.fillStyle("rgba(216, 169, 72, 0.16)");
      g.beginPath();
      g.roundRect(p.x + 2.0, p.y + 2.0, p.w - 4.0, 24.0, 4.5);
      g.fill();
      g.font("700 9.5px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(244, 226, 168, 0.98)");
      g.fillText("MAP EDITOR [F3]", p.x + 10.0, p.y + 14.5, std::max(40.0, p.w - 50.0));

      const shooter::render::HudRect& cls = layout.btn_close;
      g.fillStyle("rgba(52, 22, 20, 0.92)");
      g.beginPath();
      g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
      g.fill();
      g.strokeStyle("rgba(240, 104, 98, 0.92)");
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
      g.stroke();
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(250, 220, 214, 0.98)");
      g.fillText("X", cls.x + cls.w * 0.5, cls.y + cls.h * 0.5 + 0.5);

      auto drawEdBtn = [&](const shooter::render::HudRect& r,
                           const std::string& label,
                           bool active,
                           int ar,
                           int ag,
                           int ab) {
        g.fillStyle(active ? rgbaCss(ar, ag, ab, 0.28) : "rgba(24, 31, 25, 0.90)");
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 3.5);
        g.fill();
        g.strokeStyle(active ? rgbaCss(ar, ag, ab, 0.98) : "rgba(116, 134, 102, 0.44)");
        g.lineWidth(active ? 1.4 : 1.0);
        g.beginPath();
        g.roundRect(r.x, r.y, r.w, r.h, 3.5);
        g.stroke();
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(active ? "rgba(244, 236, 206, 0.99)" : "rgba(196, 210, 184, 0.94)");
        g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 6.0);
      };

      drawEdBtn(layout.btn_prev_brush, "< PREV", false, 216, 169, 72);
      drawEdBtn(layout.btn_next_brush, "NEXT >", false, 216, 169, 72);
      const double brush_x = layout.btn_prev_brush.x + layout.btn_prev_brush.w + 4.0;
      const double brush_w = layout.btn_next_brush.x - brush_x - 4.0;
      if (brush_w > 8.0) {
        g.fillStyle("rgba(21, 28, 24, 0.90)");
        g.beginPath();
        g.roundRect(brush_x, layout.btn_prev_brush.y, brush_w,
                    layout.btn_prev_brush.h, 3.5);
        g.fill();
        g.strokeStyle("rgba(216, 169, 72, 0.72)");
        g.lineWidth(1.0);
        g.beginPath();
        g.roundRect(brush_x, layout.btn_prev_brush.y, brush_w,
                    layout.btn_prev_brush.h, 3.5);
        g.stroke();
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(246, 226, 168, 0.98)");
        const char* brush_name =
            shooter::gameplay::scenarioPropKindName(map_editor.activeBrush());
        g.fillText(brush_name,
                   brush_x + brush_w * 0.5,
                   layout.btn_prev_brush.y + layout.btn_prev_brush.h * 0.5 + 0.5,
                   brush_w - 6.0);
      }

      drawEdBtn(layout.btn_place, "PLACE AT AIM", true, 216, 169, 72);
      drawEdBtn(layout.btn_undo, "UNDO", false, 88, 178, 242);
      drawEdBtn(layout.btn_clear, "CLEAR", false, 240, 74, 72);
      // Step 12: the footer carries EXPORT JSON (auto-save) and IMPORT JSON
      // (one-click restore of the auto-saved scenario).
      drawEdBtn(footer.export_json, "EXPORT JSON", false, 92, 194, 126);
      drawEdBtn(footer.import_json, "IMPORT JSON", false, 92, 176, 226);

      char count_buf[64];
      std::snprintf(count_buf,
                    sizeof(count_buf),
                    "PLACED OBJECTS: %zu",
                    map_editor.objectCount());
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(216, 169, 72, 0.96)");
      g.fillText(count_buf,
                 p.x + 10.0,
                 layout.btn_export_json.y + layout.btn_export_json.h + 14.0,
                 p.w - 20.0);
      g.font("600 8px ui-monospace, monospace");
      g.fillStyle("rgba(160, 174, 150, 0.92)");
      g.fillText("SNAPS TO CROSSHAIR BVH HIT POINT",
                 p.x + 10.0,
                 layout.btn_export_json.y + layout.btn_export_json.h + 28.0,
                 p.w - 20.0);
      g.fillText("[F3] CLOSE EDITOR",
                 p.x + 10.0,
                 layout.btn_export_json.y + layout.btn_export_json.h + 42.0,
                 p.w - 20.0);
      g.textAlign("left");
    }
  }

  /** Step 10/11 custom HUD overlay pass: Enemy ESP, Dev Sandbox, Weather, Hazards, Gunsmith, Map Editor. */
  /**
   * Step 12 HUD pass: tactical body-state badges (LEAN / PRONE / SLIDE / MOUNTED),
   * the qualitative magazine check readout, the PostFX + acoustics + wetness strip,
   * CAM/TUR hardware counters, and the centered dynamic raid-event banner.
   */
  void drawStep12Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const bool narrow = (w < 920);
    const shooter::gameplay::TacticalMovementState& tst = tactical_move.state();

    auto drawPill = [&](double x,
                        double y,
                        const std::string& label,
                        int r,
                        int gr,
                        int b,
                        bool filled) {
      g.font("700 8.5px ui-monospace, monospace");
      const double tw = g.measureText(label).width;
      const double pill_w = tw + 14.0;
      const double pill_h = 16.0;
      g.fillStyle(filled ? rgbaCss(r, gr, b, 0.30) : "rgba(14, 19, 16, 0.86)");
      g.beginPath();
      g.roundRect(x, y, pill_w, pill_h, 3.5);
      g.fill();
      g.strokeStyle(rgbaCss(r, gr, b, 0.92));
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(x, y, pill_w, pill_h, 3.5);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(r, gr, b, 0.99));
      g.fillText(label, x + 7.0, y + pill_h * 0.5 + 0.5);
      return pill_w;
    };

    // 1) Body-state badge row docked directly above the vitals panel.
    {
      const double vitals_ph = (w < 1020 || h < 560) ? 68.0 : 74.0;
      const double by = std::max(12.0, fh - vitals_ph - 12.0 - 22.0);
      double bx = 14.0;
      if (tst.lean_amount < -0.12) {
        bx += drawPill(bx, by, "[LEAN L]", 112, 196, 248, false) + 5.0;
      }
      if (tst.lean_amount > 0.12) {
        bx += drawPill(bx, by, "[LEAN R]", 112, 196, 248, false) + 5.0;
      }
      if (tst.prone_active) {
        bx += drawPill(bx, by, "[PRONE]", 176, 214, 130, false) + 5.0;
      }
      if (tst.sliding) {
        bx += drawPill(bx, by, "[SLIDE]", 236, 188, 92, true) + 5.0;
      }
      if (tst.weapon_mounted) {
        bx += drawPill(bx, by, "[MOUNTED -65%]", 216, 169, 72, true) + 5.0;
      }

      // 2) Qualitative Check-Mag readout, fading after the inspection animation.
      const double mag_alpha = std::clamp(
          mag_check_hold_s > 0.0 ? 1.0 : (1.0 - tst.check_mag_timer_s * 0.4), 0.0, 1.0);
      if (mag_alpha > 0.02 && !tst.last_mag_label.empty()) {
        const std::string mag_txt = "[MAG] " + tst.last_mag_label;
        g.font("700 9px ui-monospace, monospace");
        const double tw = g.measureText(mag_txt).width;
        const double pw = tw + 18.0;
        const double px = (fw - pw) * 0.5;
        const double py = std::max(96.0, fh * 0.5 + 96.0);
        g.fillStyle(rgbaCss(18, 24, 20, 0.90 * mag_alpha));
        g.beginPath();
        g.roundRect(px, py, pw, 19.0, 3.5);
        g.fill();
        g.strokeStyle(rgbaCss(216, 169, 72, 0.92 * mag_alpha));
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(px, py, pw, 19.0, 3.5);
        g.stroke();
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(246, 226, 168, 0.99 * mag_alpha));
        g.fillText(mag_txt, px + pw * 0.5, py + 10.0, pw - 8.0);
      }
    }

    // 3) Centered dynamic raid-event banner (airdrop, boss, GLB load, import).
    if (raid_banner_timer_s > 0.0 && !raid_banner.empty()) {
      const double fade = std::clamp(raid_banner_timer_s, 0.0, 1.0);
      g.font("700 10px ui-monospace, monospace");
      const double tw = g.measureText(raid_banner).width;
      const double pw = std::min(fw - 32.0, std::max(240.0, tw + 28.0));
      const double ph = 22.0;
      const double px = (fw - pw) * 0.5;
      const double py = 40.0;
      g.fillStyle(rgbaCss(30, 22, 10, 0.86 * fade));
      g.beginPath();
      g.roundRect(px, py, pw, ph, 4.0);
      g.fill();
      g.strokeStyle(rgbaCss(232, 176, 84, 0.94 * fade));
      g.lineWidth(1.3);
      g.beginPath();
      g.roundRect(px, py, pw, ph, 4.0);
      g.stroke();
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(250, 234, 186, 0.99 * fade));
      g.fillText(raid_banner, px + pw * 0.5, py + ph * 0.5 + 0.5, pw - 12.0);
    }

    // 4) PostFX / acoustics / wetness / hardware counters cleanly above chat & quickbar.
    if (!hud_state.inventory_open && !online_ux.lobby().overlay_open && !replay_open) {
      char strip[224];
      std::snprintf(strip,
                    sizeof(strip),
                    "POSTFX %s | AC %s | WET %d%% | CAM %zu TUR %zu",
                    postfx_ctrl.presetName(),
                    acoustic_zone.label,
                    static_cast<int>(std::lround(
                        std::clamp(pe_scene.wetness_system.wetness(), 0.0, 1.0) * 100.0)),
                    security_events.activeCameraCount(),
                    security_events.activeTurretCount());
      g.font("700 8px ui-monospace, monospace");
      const double tw = g.measureText(strip).width;
      const double pw = std::min(fw - 24.0, tw + 16.0);
      const double px = narrow ? 12.0 : std::max(12.0, (fw - pw) * 0.5);
      const double py = std::max(12.0, fh - 126.0);
      g.fillStyle("rgba(12, 17, 14, 0.80)");
      g.beginPath();
      g.roundRect(px, py, pw, 14.0, 3.0);
      g.fill();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(186, 202, 176, 0.94)");
      g.fillText(fitTextLabel(strip, narrow ? 46u : 74u), px + 8.0, py + 7.5);
    }
  }

  /**
   * Step 13 HUD pass: FPV drone downlink, binocular rangefinder, thermal vision,
   * the DriveSim-inspired 3D replay transport bar, the 5-sector Commo-Rose order
   * wheel, the Contract / Killhouse objective badge, the ALPHA-2 ally pill and
   * the 7-tab modal HIDEOUT / CRAFT-MKT pages.
   */
  void drawStep13Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const bool narrow = (w < 920);
    const bool compact = (w < 1020 || h < 560);

    auto drawChip = [&](double x,
                        double y,
                        const std::string& label,
                        int r,
                        int gr,
                        int b,
                        bool filled,
                        double max_w = 1.0e9) {
      g.font("700 8.5px ui-monospace, monospace");
      const double tw = g.measureText(label).width;
      const double chip_w = std::min(max_w, tw + 14.0);
      const double chip_h = 16.0;
      g.fillStyle(filled ? rgbaCss(r, gr, b, 0.30) : "rgba(12, 17, 14, 0.86)");
      g.beginPath();
      g.roundRect(x, y, chip_w, chip_h, 3.5);
      g.fill();
      g.strokeStyle(rgbaCss(r, gr, b, 0.90));
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(x, y, chip_w, chip_h, 3.5);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(r, gr, b, 0.98));
      g.fillText(fitTextLabel(label, static_cast<std::size_t>(chip_w / 4.6)),
                 x + 7.0, y + chip_h * 0.5 + 0.5);
      return chip_w;
    };

    // 1) Thermal Vision: unmistakable FLIR white-hot grade over the whole viewport.
    if (gadgets.binoculars().thermal_active) {
      // Deep cold-navy / indigo FLIR tint: everything reads as "cold sensor glass".
      g.fillStyle("rgba(8, 22, 52, 0.54)");
      g.fillRect(0.0, 0.0, fw, fh);
      const double cx = fw * 0.5;
      const double cy = fh * 0.5;
      const double outer_r = std::hypot(cx, cy);
      const fs::CanvasGradient thermal = g.createRadialGradient(
          cx, cy, outer_r * 0.24, cx, cy, outer_r);
      thermal.addColorStop(0.0, rgbaCss(64, 92, 150, 0.16));
      thermal.addColorStop(0.55, rgbaCss(18, 38, 84, 0.26));
      thermal.addColorStop(1.0, rgbaCss(4, 10, 28, 0.80));
      g.fillStyle(thermal);
      g.fillRect(0.0, 0.0, fw, fh);

      // Crisp FLIR sensor scanlines: faint horizontal lines every 4 px.
      g.strokeStyle("rgba(126, 168, 226, 0.10)");
      g.lineWidth(1.0);
      g.beginPath();
      for (double sy = 0.0; sy < fh; sy += 4.0) {
        g.moveTo(0.0, sy + 0.5);
        g.lineTo(fw, sy + 0.5);
      }
      g.stroke();

      // Bright amber / white FLIR header so the mode is never in doubt.
      g.font("700 11px ui-monospace, monospace");
      const char* kFlirHeader = "FLIR THERMAL WHITE-HOT [F9 / SHIFT+N]";
      const double th_w = g.measureText(kFlirHeader).width + 22.0;
      g.fillStyle("rgba(8, 18, 40, 0.92)");
      g.beginPath();
      g.roundRect((fw - th_w) * 0.5, 22.0, th_w, 22.0, 4.0);
      g.fill();
      g.strokeStyle("rgba(255, 214, 132, 0.96)");
      g.lineWidth(1.3);
      g.beginPath();
      g.roundRect((fw - th_w) * 0.5, 22.0, th_w, 22.0, 4.0);
      g.stroke();
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(255, 246, 214, 0.99)");
      g.fillText(kFlirHeader, fw * 0.5, 33.5, th_w - 12.0);
      g.textAlign("left");

      // Second line: live rangefinder target label (or SCANNING while idle).
      char th_buf[96];
      std::snprintf(th_buf,
                    sizeof(th_buf),
                    "TRACK %s",
                    gadgets.binoculars().target_label.empty()
                        ? "SCANNING"
                        : gadgets.binoculars().target_label.c_str());
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(176, 214, 255, 0.96)");
      g.fillText(fitTextLabel(th_buf, 44u), fw * 0.5, 54.0, fw * 0.6);
      g.textAlign("left");

      // Project glowing white-hot / orange-hot heat signatures onto every live
      // thermal source in front of the camera (bodies, powered hardware, fuel).
      struct ThermalSource {
        shooter::Vec3 world{};
        double heat_c = 36.0;
        const char* tag = "BOT";
      };
      std::vector<ThermalSource> thermal_sources;
      {
        std::vector<shooter::CharacterProxyState> bodies;
        collectEnemyTargets(bodies);
        for (const auto& b : bodies) {
          if (!b.alive) {
            continue;
          }
          thermal_sources.push_back(ThermalSource{
              shooter::Vec3{b.position.x, b.position.y + 1.05, b.position.z},
              37.0 + 1.4 * static_cast<double>(b.health / 100.0f),
              "BOT"});
        }
        const auto& ally = squad_contracts.squadmate();
        if (ally.active && ally.alive) {
          thermal_sources.push_back(ThermalSource{
              shooter::Vec3{ally.position.x, ally.position.y + 1.05, ally.position.z},
              36.8,
              "ALLY"});
        }
        for (const auto& cam : security_events.cameras()) {
          if (cam.destroyed || !cam.powered) {
            continue;
          }
          thermal_sources.push_back(ThermalSource{
              cam.mount_pos, 41.5, "CAM"});
        }
        for (const auto& tur : security_events.turrets()) {
          if (tur.destroyed || !tur.powered) {
            continue;
          }
          thermal_sources.push_back(ThermalSource{
              shooter::Vec3{tur.base_pos.x, tur.base_pos.y + 0.72, tur.base_pos.z},
              58.0,
              "TUR"});
        }
        for (const auto& barrel : director.barrels()) {
          if (barrel.exploded) {
            continue;
          }
          thermal_sources.push_back(ThermalSource{
              shooter::Vec3{barrel.position.x, barrel.position.y + 0.45, barrel.position.z},
              24.0,
              "BARREL"});
        }
        if (security_events.airdrop().active) {
          thermal_sources.push_back(ThermalSource{
              security_events.airdrop().position, 31.0, "DROP"});
        }
      }
      const shooter::Vec3 thermal_eye{
          pe_scene.camera ? pe_scene.camera->position.x : 0.0,
          pe_scene.camera ? pe_scene.camera->position.y : 0.0,
          pe_scene.camera ? pe_scene.camera->position.z : 0.0};
      for (const auto& src : thermal_sources) {
        double hx = 0.0;
        double hy = 0.0;
        if (!projectWorldToHud(src.world, hx, hy)) {
          continue;
        }
        if (hx < -24.0 || hx > fw + 24.0 || hy < -24.0 || hy > fh + 24.0) {
          continue;
        }
        const double dist_m = shooter::distance(thermal_eye, src.world);
        const double heat01 = std::clamp((src.heat_c - 20.0) / 45.0, 0.0, 1.0);
        const double core_r = std::clamp(9.5 - dist_m * 0.035, 3.2, 9.5);
        const double halo_r = core_r * 3.1;

        // Orange-yellow heat halo.
        const fs::CanvasGradient halo =
            g.createRadialGradient(hx, hy, core_r * 0.4, hx, hy, halo_r);
        halo.addColorStop(0.0, rgbaCss(255, 236, 168, 0.62));
        halo.addColorStop(0.42, rgbaCss(255, 148, 42, 0.34));
        halo.addColorStop(1.0, rgbaCss(255, 96, 24, 0.0));
        g.fillStyle(halo);
        g.beginPath();
        g.arc(hx, hy, halo_r, 0.0, kPi * 2.0, false);
        g.fill();

        // Blown-out white-hot core.
        g.fillStyle(rgbaCss(255, 255, 255, 0.94 - 0.22 * (1.0 - heat01)));
        g.beginPath();
        g.arc(hx, hy, core_r * 0.46, 0.0, kPi * 2.0, false);
        g.fill();

        // Crisp HEAT tag so every signature reads as a live temperature contact.
        char heat_buf[64];
        std::snprintf(heat_buf,
                      sizeof(heat_buf),
                      "HEAT %dC %dM %s",
                      static_cast<int>(std::lround(src.heat_c)),
                      static_cast<int>(std::lround(dist_m)),
                      src.tag);
        g.font("700 8px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(255, 244, 210, 0.97)");
        g.fillText(fitTextLabel(heat_buf, 22u), hx, hy - halo_r * 0.72, 128.0);
        g.textAlign("left");
      }
    }

    // 2) Binoculars rangefinder overlay (dual lenses, reticle, laser readout).
    if (gadgets.binoculars().active) {
      const double cx = fw * 0.5;
      const double cy = fh * 0.5;
      const double radius = std::min(fw * 0.23, fh * 0.36);
      const double half = radius * 0.80;
      const double theta = std::acos(std::clamp(half / std::max(1e-3, radius),
                                                -1.0, 1.0));
      const double ax = cx - half;
      const double bx = cx + half;

      // Opaque mask outside the twin lens ports. `rect()` winds clockwise in the
      // Y-down canvas frame (winding +1) while both lens arcs are traced
      // counter-clockwise (winding -1), so the nonzero rule leaves the inside of
      // BOTH lenses at +1 + (-1) = 0: a fully clear, un-dimmed optical window.
      g.fillStyle("rgba(4, 7, 6, 0.94)");
      g.beginPath();
      g.rect(0.0, 0.0, fw, fh);
      // Right lens: counter-clockwise from the bottom intersection (pi - theta)
      // through the outer right edge (angle 0) up to the top intersection.
      g.moveTo(ax + radius * std::cos(theta), cy + radius * std::sin(theta));
      g.arc(bx, cy, radius, kPi - theta, theta - kPi, true);
      // Left lens: counter-clockwise from the top intersection (-theta) through
      // the outer left edge (-pi) back down to the bottom intersection.
      g.arc(ax, cy, radius, -theta, theta - 2.0 * kPi, true);
      g.closePath();
      g.fill();

      // Thin crisp lens rims so the twin optics read as real glass.
      g.strokeStyle("rgba(150, 214, 160, 0.78)");
      g.lineWidth(1.4);
      for (int side = -1; side <= 1; side += 2) {
        g.beginPath();
        g.arc(cx + static_cast<double>(side) * half, cy, radius, 0.0, kPi * 2.0,
              false);
        g.stroke();
      }
      g.strokeStyle("rgba(96, 148, 108, 0.42)");
      g.lineWidth(3.0);
      for (int side = -1; side <= 1; side += 2) {
        g.beginPath();
        g.arc(cx + static_cast<double>(side) * half, cy, radius + 1.6, 0.0, kPi * 2.0,
              false);
        g.stroke();
      }

      // Mil-dot reticle + laser rangefinder readout.
      const auto& binos = gadgets.binoculars();
      g.strokeStyle("rgba(126, 244, 176, 0.90)");
      g.lineWidth(1.2);
      g.beginPath();
      g.moveTo(cx - radius * 0.62, cy);
      g.lineTo(cx - half * 0.22, cy);
      g.moveTo(cx + half * 0.22, cy);
      g.lineTo(cx + radius * 0.62, cy);
      g.moveTo(cx, cy - radius * 0.62);
      g.lineTo(cx, cy - half * 0.22);
      g.moveTo(cx, cy + half * 0.22);
      g.lineTo(cx, cy + radius * 0.62);
      g.stroke();
      for (int i = 1; i <= 3; ++i) {
        const double dy = static_cast<double>(i) * 11.0;
        g.beginPath();
        g.moveTo(cx - 4.0, cy + dy);
        g.lineTo(cx + 4.0, cy + dy);
        g.moveTo(cx - 4.0, cy - dy);
        g.lineTo(cx + 4.0, cy - dy);
        g.stroke();
      }

      char range_buf[128];
      if (binos.measured_distance_m > 0.0) {
        std::snprintf(range_buf,
                      sizeof(range_buf),
                      "%s %dM | ZERO %dM | %.0fX",
                      binos.target_label.empty() ? "TARGET" : binos.target_label.c_str(),
                      static_cast<int>(std::lround(binos.measured_distance_m)),
                      static_cast<int>(std::lround(binos.recommended_zeroing_m)),
                      binos.zoom_level);
      } else {
        std::snprintf(range_buf,
                      sizeof(range_buf),
                      "LASER RANGEFINDER | NO RETURN | %.0fX",
                      binos.zoom_level);
      }
      g.font("700 10px ui-monospace, monospace");
      const double rb_w = std::min(fw - 40.0, g.measureText(range_buf).width + 24.0);
      const double rb_x = (fw - rb_w) * 0.5;
      const double rb_y = std::min(fh - 120.0, cy + radius + 12.0);
      g.fillStyle("rgba(8, 16, 12, 0.90)");
      g.beginPath();
      g.roundRect(rb_x, rb_y, rb_w, 22.0, 4.0);
      g.fill();
      g.strokeStyle("rgba(126, 244, 176, 0.90)");
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(rb_x, rb_y, rb_w, 22.0, 4.0);
      g.stroke();
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(196, 252, 214, 0.98)");
      g.fillText(range_buf, fw * 0.5, rb_y + 11.5, rb_w - 12.0);
      g.textAlign("left");
    }

    // 3) FPV drone downlink: 4 thin corner brackets, a tiny center dot, crisp
    // bottom-left telemetry, and 3D red/amber targeting diamonds on every live
    // hostile bot / camera / turret / airdrop inside the drone's frustum.
    if (gadgets.drone().active) {
      const double cx = fw * 0.5;
      const double cy = fh * 0.5;
      const double inset = 26.0;
      const double arm = 30.0;
      const double x0 = inset;
      const double y0 = inset;
      const double x1 = fw - inset;
      const double y1 = fh - inset;

      // Unobtrusive corner L-brackets: the center of the downlink stays clear.
      g.strokeStyle("rgba(96, 224, 244, 0.88)");
      g.lineWidth(2.0);
      g.beginPath();
      g.moveTo(x0, y0 + arm);
      g.lineTo(x0, y0);
      g.lineTo(x0 + arm, y0);
      g.moveTo(x1 - arm, y0);
      g.lineTo(x1, y0);
      g.lineTo(x1, y0 + arm);
      g.moveTo(x0, y1 - arm);
      g.lineTo(x0, y1);
      g.lineTo(x0 + arm, y1);
      g.moveTo(x1 - arm, y1);
      g.lineTo(x1, y1);
      g.lineTo(x1, y1 - arm);
      g.stroke();

      // Tiny center dot only: no crosshair arms blocking the flight view.
      g.fillStyle("rgba(150, 244, 255, 0.92)");
      g.beginPath();
      g.arc(cx, cy, 1.8, 0.0, kPi * 2.0, false);
      g.fill();

      // 3D live targeting diamonds projected through the shared HUD projector.
      const auto& drone = gadgets.drone();
      struct DroneContact {
        shooter::Vec3 world{};
        const char* tag = "BOT";
        int r = 255;
        int gr = 84;
        int b = 72;
      };
      std::vector<DroneContact> contacts;
      {
        std::vector<shooter::CharacterProxyState> hostiles;
        collectEnemyTargets(hostiles);
        for (const auto& h : hostiles) {
          if (!h.alive) {
            continue;
          }
          contacts.push_back(DroneContact{
              shooter::Vec3{h.position.x, h.position.y + 1.05, h.position.z},
              "BOT",
              255,
              84,
              72});
        }
        for (const auto& cam : security_events.cameras()) {
          if (cam.destroyed) {
            continue;
          }
          contacts.push_back(DroneContact{cam.mount_pos, "CAM", 248, 176, 72});
        }
        for (const auto& tur : security_events.turrets()) {
          if (tur.destroyed) {
            continue;
          }
          contacts.push_back(DroneContact{
              shooter::Vec3{tur.base_pos.x, tur.base_pos.y + 0.72, tur.base_pos.z},
              "TUR",
              248,
              176,
              72});
        }
        if (security_events.airdrop().active) {
          contacts.push_back(DroneContact{
              security_events.airdrop().position, "DROP", 96, 224, 244});
        }
      }
      const shooter::Vec3 drone_eye{drone.position.x, drone.position.y, drone.position.z};
      for (const auto& c : contacts) {
        double px = 0.0;
        double py = 0.0;
        if (!projectWorldToHud(c.world, px, py)) {
          continue;
        }
        if (px < x0 || px > x1 || py < y0 || py > y1) {
          continue;
        }
        const double dist_m = shooter::distance(drone_eye, c.world);
        const double d = std::clamp(16.0 - dist_m * 0.06, 6.0, 16.0);

        g.strokeStyle(rgbaCss(c.r, c.gr, c.b, 0.96));
        g.lineWidth(1.5);
        g.beginPath();
        g.moveTo(px, py - d);
        g.lineTo(px + d, py);
        g.lineTo(px, py + d);
        g.lineTo(px - d, py);
        g.closePath();
        g.stroke();

        char tag_buf[64];
        std::snprintf(tag_buf,
                      sizeof(tag_buf),
                      "%s %dM",
                      c.tag,
                      static_cast<int>(std::lround(dist_m)));
        g.font("700 8px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(c.r, c.gr, c.b, 0.98));
        g.fillText(fitTextLabel(tag_buf, 16u), px, py - d - 7.0, 96.0);
        g.textAlign("left");
      }

      // Crisp bottom-left telemetry block (battery bar + live flight readout).
      const double battery = std::clamp(drone.battery_ratio, 0.0, 1.0);
      const double bx0 = x0 + 12.0;
      const double by0 = y1 - 34.0;
      const double bar_w = std::min(184.0, fw * 0.24);
      g.fillStyle("rgba(6, 16, 20, 0.88)");
      g.beginPath();
      g.roundRect(bx0, by0, bar_w, 22.0, 3.5);
      g.fill();
      g.strokeStyle("rgba(96, 224, 244, 0.72)");
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(bx0, by0, bar_w, 22.0, 3.5);
      g.stroke();
      g.fillStyle("rgba(255, 255, 255, 0.12)");
      g.beginPath();
      g.roundRect(bx0 + 5.0, by0 + 15.0, bar_w - 10.0, 3.5, 1.75);
      g.fill();
      g.fillStyle(battery > 0.3 ? "rgba(126, 244, 176, 0.96)"
                                : "rgba(248, 128, 96, 0.96)");
      g.beginPath();
      g.roundRect(bx0 + 5.0, by0 + 15.0,
                  std::max(2.0, (bar_w - 10.0) * battery), 3.5, 1.75);
      g.fill();
      char drone_buf[96];
      std::snprintf(drone_buf,
                    sizeof(drone_buf),
                    "FPV %d%% | %dM | %zu SPOTTED",
                    static_cast<int>(std::lround(battery * 100.0)),
                    static_cast<int>(std::lround(
                        shooter::distance(drone.position, currentLocalPlayerPos()))),
                    drone.spotted_entities.size());
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(176, 244, 252, 0.98)");
      g.fillText(drone_buf, bx0 + 5.0, by0 + 7.5, bar_w - 10.0);

      g.font("600 8px ui-monospace, monospace");
      g.fillStyle("rgba(140, 210, 226, 0.94)");
      g.fillText("WASD FLY | SHIFT TURBO | LMB PING | [0] RECALL",
                 bx0, by0 - 9.0,
                 fw - bx0 - 20.0);
    }

    // 4) Contract / Killhouse objective badge docked under the objective bar.
    {
      const auto& contract = squad_contracts.contract();
      const auto& killhouse = squad_contracts.killhouse();
      const bool contract_live =
          contract.stage != shooter::gameplay::RaidContractStage::Inactive;
      const bool killhouse_live = killhouse.active || killhouse.finished;
      if (contract_live || killhouse_live) {
        const double badge_w = narrow ? 246.0 : 300.0;
        const double badge_h = 40.0;
        const double bx = 12.0;
        const double by = std::max(120.0, narrow ? 208.0 : 122.0);
        g.fillStyle("rgba(14, 20, 16, 0.88)");
        g.beginPath();
        g.roundRect(bx, by, badge_w, badge_h, 5.0);
        g.fill();
        g.strokeStyle(killhouse_live ? "rgba(96, 224, 244, 0.86)"
                                     : "rgba(232, 176, 84, 0.90)");
        g.lineWidth(1.3);
        g.beginPath();
        g.roundRect(bx, by, badge_w, badge_h, 5.0);
        g.stroke();

        g.font("700 8px ui-monospace, monospace");
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(killhouse_live ? "rgba(168, 240, 252, 0.98)"
                                   : "rgba(250, 228, 172, 0.98)");
        g.fillText(killhouse_live ? "KILLHOUSE TIME-TRIAL" : "RAID CONTRACT",
                   bx + 9.0, by + 10.0, badge_w - 18.0);

        if (killhouse_live) {
          char kh_buf[96];
          std::snprintf(kh_buf,
                        sizeof(kh_buf),
                        "%.2fS | %zu HOSTILES LEFT | %u NO-SHOOT HIT",
                        killhouse.finished ? (killhouse.elapsed_s + killhouse.penalty_s)
                                           : killhouse.elapsed_s,
                        squad_contracts.remainingKillhouseHostiles(),
                        static_cast<unsigned>(killhouse.no_shoot_hits));
          g.font("600 8.5px ui-monospace, monospace");
          g.fillStyle("rgba(206, 234, 240, 0.96)");
          g.fillText(fitTextLabel(kh_buf, narrow ? 30u : 40u), bx + 9.0, by + 24.0,
                     badge_w - 18.0);
        } else {
          g.font("600 8.5px ui-monospace, monospace");
          g.fillStyle("rgba(226, 232, 216, 0.94)");
          g.fillText(fitTextLabel(squad_contracts.contractObjectiveLabel(),
                                  narrow ? 30u : 40u),
                     bx + 9.0, by + 24.0, badge_w - 18.0);
          const double prog = std::clamp(squad_contracts.contractProgressRatio(), 0.0,
                                         1.0);
          g.fillStyle("rgba(255, 255, 255, 0.12)");
          g.beginPath();
          g.roundRect(bx + 9.0, by + badge_h - 8.0, badge_w - 18.0, 4.0, 2.0);
          g.fill();
          g.fillStyle("rgba(232, 176, 84, 0.96)");
          g.beginPath();
          g.roundRect(bx + 9.0, by + badge_h - 8.0,
                      std::max(2.0, (badge_w - 18.0) * prog), 4.0, 2.0);
          g.fill();
        }
      }
    }

    // 5) ALPHA-2 allied pill on the right edge with live HP and current order.
    {
      const auto& ally = squad_contracts.squadmate();
      if (ally.active) {
        const double pw = narrow ? 152.0 : 176.0;
        const double ph = 32.0;
        const double px = fw - pw - 14.0;
        // Step 17/18: pushed below the biome pill and the wind/hunting strip so the
        // right column reads radar -> biome -> wildlife -> ALPHA-2 with no overlap.
        const RightColumnLane lane = resolveRightColumnLane(w, h);
        const double py = std::max(std::max(96.0, fh * 0.5 - 96.0), lane.squad_top);
        g.fillStyle("rgba(12, 20, 24, 0.88)");
        g.beginPath();
        g.roundRect(px, py, pw, ph, 5.0);
        g.fill();
        g.strokeStyle(ally.alive ? "rgba(104, 214, 248, 0.88)"
                                 : "rgba(240, 96, 92, 0.90)");
        g.lineWidth(1.2);
        g.beginPath();
        g.roundRect(px, py, pw, ph, 5.0);
        g.stroke();

        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle("rgba(196, 240, 252, 0.98)");
        g.fillText(ally.alive ? ally.callsign : (ally.callsign + " DOWN"), px + 8.0,
                   py + 10.0, pw - 16.0);

        const double hp = std::clamp(
            static_cast<double>(ally.health) / std::max(1.0, static_cast<double>(ally.max_health)),
            0.0, 1.0);
        g.fillStyle("rgba(255, 255, 255, 0.12)");
        g.beginPath();
        g.roundRect(px + 8.0, py + 17.0, pw - 16.0, 5.0, 2.5);
        g.fill();
        g.fillStyle(hp > 0.5 ? "rgba(126, 244, 176, 0.96)"
                             : (hp > 0.2 ? "rgba(248, 208, 112, 0.96)"
                                         : "rgba(248, 112, 96, 0.96)"));
        g.beginPath();
        g.roundRect(px + 8.0, py + 17.0, std::max(2.0, (pw - 16.0) * hp), 5.0, 2.5);
        g.fill();

        g.font("600 8px ui-monospace, monospace");
        g.fillStyle("rgba(160, 208, 222, 0.94)");
        g.fillText(fitTextLabel(std::string("ORDER: ") +
                                    shooter::gameplay::squadOrderName(ally.order),
                                narrow ? 21u : 25u),
                   px + 8.0, py + 27.0, pw - 16.0);
      }
    }

    // 6) 3D Replay / Killcam bottom transport bar with markers and camera state.
    if (replay_open && replay_playback.active()) {
      const double bar_w = std::min(fw - 28.0, 880.0);
      const double bar_h = 74.0;
      const double bx = (fw - bar_w) * 0.5;
      const double by = std::max(24.0, fh - bar_h - 16.0);

      g.fillStyle("rgba(10, 14, 18, 0.94)");
      g.beginPath();
      g.roundRect(bx, by, bar_w, bar_h, 6.0);
      g.fill();
      g.strokeStyle("rgba(96, 224, 244, 0.76)");
      g.lineWidth(1.4);
      g.beginPath();
      g.roundRect(bx, by, bar_w, bar_h, 6.0);
      g.stroke();

      g.font("700 10px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(168, 240, 252, 0.98)");
      g.fillText(replay_playback.playing() ? "3D REPLAY / KILLCAM  [>] PLAYING"
                                           : "3D REPLAY / KILLCAM  [||] PAUSED",
                 bx + 12.0, by + 13.0);

      char speed_buf[64];
      std::snprintf(speed_buf,
                    sizeof(speed_buf),
                    "%s  %.2fx",
                    fs::replay::replayCameraModeName(replay_playback.cameraMode()),
                    replay_playback.speed());
      g.textAlign("right");
      g.fillStyle("rgba(226, 232, 216, 0.96)");
      g.fillText(speed_buf, bx + bar_w - 12.0, by + 13.0, bar_w * 0.44);

      const double rel_t = std::max(0.0, replay_playback.currentTime() -
                                             replay_timeline.start());
      char time_buf[64];
      std::snprintf(time_buf,
                    sizeof(time_buf),
                    "%02d:%05.2f / %02d:%05.2f",
                    static_cast<int>(rel_t) / 60,
                    std::fmod(rel_t, 60.0),
                    static_cast<int>(replay_timeline.duration()) / 60,
                    std::fmod(replay_timeline.duration(), 60.0));
      g.font("700 9.5px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle("rgba(158, 176, 166, 0.96)");
      g.fillText(time_buf, bx + 12.0, by + 32.0);

      const double track_x = bx + 12.0;
      const double track_w = bar_w - 24.0;
      const double track_y = by + 41.0;
      g.fillStyle("rgba(255, 255, 255, 0.12)");
      g.beginPath();
      g.roundRect(track_x, track_y, track_w, 7.0, 3.5);
      g.fill();
      const double prog = std::clamp(replay_playback.normalizedProgress(), 0.0, 1.0);
      g.fillStyle("rgba(96, 224, 244, 0.96)");
      g.beginPath();
      g.roundRect(track_x, track_y, std::max(2.0, track_w * prog), 7.0, 3.5);
      g.fill();

      // Marker notches positioned by their real timeline time.
      const double span = std::max(1e-3, replay_timeline.duration());
      for (const auto& marker : replay_timeline.markers()) {
        const double frac =
            std::clamp((marker.t - replay_timeline.start()) / span, 0.0, 1.0);
        const int sr = (marker.category == "kill" || marker.category == "headshot")
                           ? 248
                           : 216;
        const int sg = (marker.category == "kill" || marker.category == "headshot")
                           ? 128
                           : 169;
        const int sb = (marker.category == "kill" || marker.category == "headshot")
                           ? 96
                           : 72;
        g.fillStyle(rgbaCss(sr, sg, sb, 0.92));
        g.fillRect(track_x + track_w * frac - 0.6, track_y - 3.0, 1.2, 13.0);
      }

      const double head_x = track_x + track_w * prog;
      g.fillStyle("rgba(248, 240, 196, 0.98)");
      g.beginPath();
      g.arc(head_x, track_y + 3.5, 4.2, 0.0, kPi * 2.0, false);
      g.fill();

      g.font("700 9px ui-monospace, monospace");
      g.textAlign("left");
      const fs::replay::ReplayMarker* recent =
          replay_timeline.recentMarkerAt(replay_playback.currentTime(), 6.0);
      if (recent != nullptr) {
        g.fillStyle("rgba(252, 232, 178, 0.98)");
        g.fillText("MARKER: " + recent->label, bx + 12.0, by + 58.0, bar_w * 0.42);
      } else {
        g.fillStyle("rgba(150, 166, 158, 0.90)");
        g.fillText("NO MARKER IN WINDOW", bx + 12.0, by + 58.0, bar_w * 0.36);
      }
      g.font("600 8.5px ui-monospace, monospace");
      g.textAlign("right");
      g.fillStyle("rgba(150, 166, 158, 0.94)");
      g.fillText("[SPACE] Play | [ / ] Scrub | [V] Cam | [B] Speed | [F10] Exit",
                 bx + bar_w - 12.0, by + 58.0, bar_w * 0.58);
      g.textAlign("left");
    }

    // 7) Commo-Rose: six 60-degree order sectors around a radio dial.
    if (commo_rose_open) {
      const double cx = fw * 0.5;
      const double cy = fh * 0.5;
      const double outer_r = std::min(std::min(fw, fh) * 0.27, 190.0);
      const double inner_r = outer_r * 0.52;

      g.fillStyle("rgba(6, 9, 8, 0.44)");
      g.fillRect(0.0, 0.0, fw, fh);

      static const char* const kOrderHotkey[6] = {"1", "2", "3", "4", "5", "6"};
      static const char* const kOrderLabel[6] = {
          "FOLLOW", "HOLD", "ASSAULT", "COVER", "REVIVE", "BREACH+FLASH"};
      static const shooter::gameplay::SquadOrderKind kRoseOrder[6] = {
          shooter::gameplay::SquadOrderKind::Follow,
          shooter::gameplay::SquadOrderKind::HoldPosition,
          shooter::gameplay::SquadOrderKind::Assault,
          shooter::gameplay::SquadOrderKind::CoverSector,
          shooter::gameplay::SquadOrderKind::RevivePlayer,
          shooter::gameplay::SquadOrderKind::BreachAndFlash};
      const auto& ally = squad_contracts.squadmate();

      for (int i = 0; i < 6; ++i) {
        const double a0 = -kPi * 0.5 + static_cast<double>(i) * (2.0 * kPi / 6.0);
        const double a1 = a0 + (2.0 * kPi / 6.0);
        const bool active = (ally.order == kRoseOrder[i]);
        const bool is_breach = (i == 5);
        const int sr = active ? 126 : (is_breach ? 248 : 96);
        const int sg = active ? 244 : (is_breach ? 178 : 224);
        const int sb = active ? 176 : (is_breach ? 72 : 244);

        g.fillStyle(rgbaCss(sr, sg, sb, active ? 0.30 : 0.16));
        g.beginPath();
        g.moveTo(cx + inner_r * std::cos(a0), cy + inner_r * std::sin(a0));
        g.arc(cx, cy, outer_r, a0, a1, false);
        g.lineTo(cx + inner_r * std::cos(a1), cy + inner_r * std::sin(a1));
        g.arc(cx, cy, inner_r, a1, a0, true);
        g.closePath();
        g.fill();
        g.strokeStyle(rgbaCss(sr, sg, sb, active ? 0.98 : 0.62));
        g.lineWidth(active ? 1.8 : 1.1);
        g.stroke();

        const double mid_a = 0.5 * (a0 + a1);
        const double label_r = inner_r + (outer_r - inner_r) * 0.56;
        const double lx = cx + label_r * std::cos(mid_a);
        const double ly = cy + label_r * std::sin(mid_a);

        g.font("700 10px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(sr, sg, sb, 0.98));
        g.fillText(kOrderHotkey[i], lx, ly - 7.0);
        g.font(is_breach ? "700 7px ui-monospace, monospace" : "600 8px ui-monospace, monospace");
        g.fillStyle("rgba(226, 236, 216, 0.94)");
        g.fillText(kOrderLabel[i], lx, ly + 6.0, 76.0);
      }

      g.fillStyle("rgba(12, 20, 18, 0.94)");
      g.beginPath();
      g.arc(cx, cy, inner_r * 0.86, 0.0, kPi * 2.0, false);
      g.fill();
      g.strokeStyle("rgba(176, 240, 208, 0.86)");
      g.lineWidth(1.3);
      g.beginPath();
      g.arc(cx, cy, inner_r * 0.86, 0.0, kPi * 2.0, false);
      g.stroke();
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(196, 248, 216, 0.98)");
      g.fillText("COMMO-ROSE", cx, cy - 8.0);
      g.font("600 7.5px ui-monospace, monospace");
      g.fillStyle("rgba(160, 190, 174, 0.94)");
      g.fillText("1..6 ORDER | [/] CLOSE", cx, cy + 6.0);
      g.textAlign("left");
    }

    // 8) Step-13 gadget / career telemetry strip stacked cleanly above chat & PostFX.
    if (!hud_state.inventory_open && !online_ux.lobby().overlay_open && !replay_open) {
      const auto& prof = hideout_econ.profile();
      char strip[224];
      std::snprintf(strip,
                    sizeof(strip),
                    "LV%u %.0f%% | K %u | SCRAP %u ELEC %u | TW %d C4 %d | LOD %zu/%zu",
                    static_cast<unsigned>(prof.level),
                    prof.levelProgressRatio() * 100.0,
                    static_cast<unsigned>(prof.kills_total),
                    static_cast<unsigned>(prof.scrap_parts),
                    static_cast<unsigned>(prof.electronics_parts),
                    gadgets.tripwireAmmo(),
                    gadgets.c4Ammo(),
                    lod_visible_chunks,
                    lod_loaded_chunks);
      g.font("700 8px ui-monospace, monospace");
      const double tw = g.measureText(strip).width;
      const double pw = std::min(fw - 24.0, tw + 16.0);
      const double ph = 15.0;
      const double px = compact ? 12.0 : std::max(12.0, (fw - pw) * 0.5);
      const double py = std::max(12.0, fh - 144.0);
      g.fillStyle("rgba(10, 16, 13, 0.82)");
      g.beginPath();
      g.roundRect(px, py, pw, ph, 3.0);
      g.fill();
      g.strokeStyle("rgba(116, 176, 140, 0.58)");
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(px, py, pw, ph, 3.0);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(188, 232, 202, 0.94)");
      g.fillText(fitTextLabel(strip, compact ? 46u : 74u), px + 8.0, py + 8.0);
    }

    // 9) Active body-state chips (thermal / drone / binos / C4 armed).
    {
      double bx = 14.0;
      const double by = narrow ? 268.0 : 264.0;
      if (gadgets.binoculars().thermal_active) {
        bx += drawChip(bx, by, "[FLIR F9/^N]", 248, 196, 96, true) + 5.0;
      }
      if (gadgets.drone().active) {
        bx += drawChip(bx, by, "[DRONE 0]", 96, 224, 244, true) + 5.0;
      }
      if (gadgets.binoculars().active) {
        bx += drawChip(bx, by, "[BINOS 9]", 126, 244, 176, true) + 5.0;
      }
      if (gadgets.hasArmedC4()) {
        bx += drawChip(bx, by, "[C4 ARMED =]", 248, 140, 96, true) + 5.0;
      }
      if (squad_contracts.killhouse().active) {
        (void)drawChip(bx, by, "[KILLHOUSE]", 96, 224, 244, true);
      }
    }
  }

  /**
   * Step-14 HUD pass: Height-over-Bore "X BORE" obstruction marker,
   * context cover indicator (directional chevron + status chips), and
   * clean contextual bottom cover prompt yielding to interact/airdrop prompts.
   */
  void drawStep14Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const double cx = fw * 0.5;
    const double cy = fh * 0.5;
    const bool hide_gameplay =
        gadgets.drone().active || gadgets.binoculars().active || replay_open ||
        gunsmith_inspect.active || map_editor.isEnabled() ||
        hud_state.inventory_open || hud_state.player_dead ||
        online_ux.lobby().overlay_open ||
        (vertical_ctrl.state().optiwand.mode != shooter::gameplay::OptiwandMode::Inactive);
    if (hide_gameplay) {
      return;
    }
    const shooter::gameplay::CoverApertureCombatState& cst = cover_ctrl.state();

    auto drawCoverChip = [&](double x,
                             double y,
                             const std::string& label,
                             int r,
                             int gr,
                             int b,
                             bool filled) {
      g.font("700 8.5px ui-monospace, monospace");
      const double tw = g.measureText(label).width;
      const double chip_w = tw + 14.0;
      const double chip_h = 16.0;
      g.fillStyle(filled ? rgbaCss(r, gr, b, 0.30) : "rgba(12, 17, 14, 0.86)");
      g.beginPath();
      g.roundRect(x, y, chip_w, chip_h, 3.5);
      g.fill();
      g.strokeStyle(rgbaCss(r, gr, b, 0.90));
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(x, y, chip_w, chip_h, 3.5);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(r, gr, b, 0.98));
      g.fillText(label, x + 7.0, y + chip_h * 0.5 + 0.5);
      return chip_w;
    };

    // 1) Height-over-Bore "X BORE BLOCKED" marker projected onto the sill/jamb.
    if (cst.bore_blocked) {
      double bx = 0.0;
      double by = 0.0;
      if (projectWorldToHud(cst.bore_block_point, bx, by)) {
        const double pulse = 0.82 + 0.18 * std::sin(sim_time_s * 12.0);
        const double r = 9.0;
        g.fillStyle(rgbaCss(248, 140, 24, 0.24 * pulse));
        g.beginPath();
        g.moveTo(bx, by - r);
        g.lineTo(bx + r, by);
        g.lineTo(bx, by + r);
        g.lineTo(bx - r, by);
        g.closePath();
        g.fill();
        g.strokeStyle(rgbaCss(255, 168, 44, 0.98 * pulse));
        g.lineWidth(1.8);
        g.beginPath();
        g.moveTo(bx, by - r);
        g.lineTo(bx + r, by);
        g.lineTo(bx, by + r);
        g.lineTo(bx - r, by);
        g.closePath();
        g.stroke();

        const double xr = 4.2;
        g.strokeStyle(rgbaCss(255, 232, 170, 0.99));
        g.lineWidth(1.9);
        g.beginPath();
        g.moveTo(bx - xr, by - xr);
        g.lineTo(bx + xr, by + xr);
        g.moveTo(bx + xr, by - xr);
        g.lineTo(bx - xr, by + xr);
        g.stroke();

        g.font("700 8px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("bottom");
        g.fillStyle(rgbaCss(255, 190, 86, 0.98));
        g.fillText("BORE", bx, by - r - 2.0);
        g.textAlign("left");
      }
    }

    // 2) Context Cover Indicator around the reticle when in cover or blind-firing.
    if (cst.in_cover || cst.blind_fire_active) {
      // Directional arrow glyph near the reticle (^ / < / > / []).
      const char* arrow = "";
      std::string cover_chip;
      switch (cst.cover_type) {
        case shooter::gameplay::CoverApertureType::WindowSill:
          arrow = "^";
          cover_chip = "[WINDOW SILL]";
          break;
        case shooter::gameplay::CoverApertureType::LowCover:
          arrow = "^";
          cover_chip = "[LOW COVER]";
          break;
        case shooter::gameplay::CoverApertureType::CornerLeft:
          arrow = "<";
          cover_chip = "[CORNER L]";
          break;
        case shooter::gameplay::CoverApertureType::CornerRight:
          arrow = ">";
          cover_chip = "[CORNER R]";
          break;
        case shooter::gameplay::CoverApertureType::NarrowSlit:
          arrow = "[]";
          cover_chip = "[NARROW SLIT]";
          break;
        case shooter::gameplay::CoverApertureType::None:
        default:
          break;
      }
      if (arrow[0] != '\0') {
        g.font("700 12px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(8, 12, 10, 0.72)");
        g.fillText(arrow, cx + 42.0, cy - 22.0 + 1.0);
        g.fillStyle(cst.blind_fire_active ? rgbaCss(248, 184, 72, 0.98)
                                          : rgbaCss(112, 224, 246, 0.96));
        g.fillText(arrow, cx + 42.0, cy - 22.0);
        g.textAlign("left");
      }

      // Status chips row below the crosshair.
      double bx = cx - 112.0;
      const double by = cy + 30.0;
      if (!cover_chip.empty()) {
        bx += drawCoverChip(bx, by, cover_chip, 126, 214, 244, false) + 5.0;
      }
      if (cst.auto_peeking) {
        bx += drawCoverChip(bx, by, "[AUTO-PEEK]", 96, 224, 244, true) + 5.0;
      }
      if (cst.cover_braced) {
        bx += drawCoverChip(bx, by, "[BRACED -60%]", 86, 228, 148, true) + 5.0;
      }
      if (cst.blind_fire_active) {
        bx += drawCoverChip(bx, by, "[BLIND-FIRE]", 248, 184, 72, true) + 5.0;
      }
      if (cst.weapon_tuck_alpha > 0.45) {
        bx += drawCoverChip(bx, by, "[WALL TUCK]", 244, 146, 64, true) + 5.0;
      }

      // 3) Clean contextual bottom prompt yielding to interact / airdrop prompts.
      if (hud_state.interact_prompt.empty() && !cst.auto_peeking &&
          !cst.blind_fire_active && !cst.cover_prompt.empty()) {
        const std::string prompt = cst.cover_prompt;
        g.font("700 9px ui-monospace, monospace");
        const double tw = g.measureText(prompt).width;
        const double pw = std::min(fw - 24.0, tw + 20.0);
        const double ph = 19.0;
        const double px = (fw - pw) * 0.5;
        const double py = cy + 96.0;
        g.fillStyle("rgba(12, 18, 16, 0.86)");
        g.beginPath();
        g.roundRect(px, py, pw, ph, 4.0);
        g.fill();
        g.strokeStyle(rgbaCss(96, 212, 236, 0.88));
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(px, py, pw, ph, 4.0);
        g.stroke();
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(208, 242, 250, 0.98));
        g.fillText(fitTextLabel(prompt, 52u), px + pw * 0.5, py + ph * 0.5 + 0.5);
        g.textAlign("left");
      }
    }
  }

  /** Step 15 HUD pass: canted micro RDS, Optiwand fiber-optic viewfinder + tags,
   *  Squad AI 2.0 radio callout, vertical traversal chip, 3D radio pings and Lobby/Scoreboard. */
  void drawStep15Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const double cx = fw * 0.5;
    const double cy = fh * 0.5;
    const bool hide_gameplay =
        gadgets.drone().active || gadgets.binoculars().active || replay_open ||
        gunsmith_inspect.active || map_editor.isEnabled() ||
        hud_state.inventory_open || hud_state.player_dead;
    const auto& ost = optics_ctrl.state();
    const auto& vst = vertical_ctrl.state();
    const bool optiwand_active =
        (vst.optiwand.mode != shooter::gameplay::OptiwandMode::Inactive);
    const bool show_lobby = online_ux.lobby().overlay_open;

    // 1) Optiwand / Snake-Cam fiber-optic viewfinder (CCW inner arc = transparent center lens).
    if (!hide_gameplay && optiwand_active) {
      const double lens_r = std::max(72.0, std::min(fw, fh) * 0.34);
      g.save();
      g.fillStyle("rgba(3, 6, 5, 0.96)");
      g.beginPath();
      g.rect(0.0, 0.0, fw, fh);
      g.arc(cx, cy, lens_r, 0.0, kPi * 2.0, true);
      g.fill();
      g.restore();

      // Fiber-optic bezel and crosshair ticks.
      g.strokeStyle("rgba(62, 196, 184, 0.88)");
      g.lineWidth(2.6);
      g.beginPath();
      g.arc(cx, cy, lens_r, 0.0, kPi * 2.0, false);
      g.stroke();
      g.strokeStyle("rgba(180, 248, 240, 0.72)");
      g.lineWidth(1.2);
      g.beginPath();
      g.moveTo(cx - 18.0, cy);
      g.lineTo(cx + 18.0, cy);
      g.moveTo(cx, cy - 18.0);
      g.lineTo(cx, cy + 18.0);
      g.stroke();

      g.font("700 10px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(164, 246, 238, 0.96)");
      const std::string wand_hdr =
          "OPTIWAND [U]  |  " +
          (vst.optiwand.status_label.empty() ? std::string("PEEKING")
                                             : vst.optiwand.status_label);
      g.fillText(wand_hdr, cx, cy + lens_r + 18.0, fw - 40.0);
      g.textAlign("left");
    }

    // 2) Optiwand tagged 3D diamonds (visible during & for 12s after peeking).
    if (!hide_gameplay && !vst.optiwand.marked_targets.empty()) {
      for (const auto& tag : vst.optiwand.marked_targets) {
        double tx = 0.0;
        double ty = 0.0;
        if (!projectWorldToHud(tag.position, tx, ty)) {
          continue;
        }
        const int cr = tag.is_gadget ? 248 : 96;
        const int cg = tag.is_gadget ? 188 : 232;
        const int cb = tag.is_gadget ? 72 : 252;
        const double pulse = 0.78 + 0.22 * std::sin(sim_time_s * 10.0);
        const double r = 8.5;
        g.fillStyle(rgbaCss(cr, cg, cb, 0.24 * pulse));
        g.beginPath();
        g.moveTo(tx, ty - r);
        g.lineTo(tx + r, ty);
        g.lineTo(tx, ty + r);
        g.lineTo(tx - r, ty);
        g.closePath();
        g.fill();
        g.strokeStyle(rgbaCss(cr, cg, cb, 0.96));
        g.lineWidth(1.6);
        g.stroke();

        g.font("700 8px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("bottom");
        g.fillStyle(rgbaCss(cr, cg, cb, 0.98));
        const double dist = shooter::distance(currentLocalPlayerPos(), tag.position);
        char tag_buf[64];
        std::snprintf(tag_buf, sizeof(tag_buf), "%s %.0fm",
                      tag.label.empty() ? "TAG" : tag.label.c_str(), dist);
        g.fillText(tag_buf, tx, ty - r - 2.0);
        g.textAlign("left");
      }
    }

    // 3) 45-degree Canted Backup Red-Dot micro sight picture when canted is active.
    if (!hide_gameplay && ost.canted_alpha > 0.50 && hud_state.ads_alpha > 0.35 &&
        !hud_state.scope_4x_overlay) {
      const double r = 24.0;
      g.strokeStyle("rgba(10, 14, 12, 0.82)");
      g.lineWidth(3.0);
      g.beginPath();
      g.arc(cx, cy, r, 0.0, kPi * 2.0, false);
      g.stroke();
      g.strokeStyle("rgba(242, 98, 78, 0.92)");
      g.lineWidth(1.4);
      g.beginPath();
      g.arc(cx, cy, r, 0.0, kPi * 2.0, false);
      g.stroke();
      g.fillStyle("rgba(255, 64, 52, 0.98)");
      g.beginPath();
      g.arc(cx, cy, 2.6, 0.0, kPi * 2.0, false);
      g.fill();

      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(255, 178, 154, 0.96)");
      g.fillText("[45 DEG RDS]", cx, cy + r + 14.0);
      g.textAlign("left");
    }

    // 4) Squad AI 2.0 enemy radio callout subtitle strip & vertical traversal status chip.
    if (!hide_gameplay && !online_ux.lobby().overlay_open) {
      const std::string callout = squad_ai2.latestCalloutText();
      if (!callout.empty()) {
        g.font("700 10px ui-monospace, monospace");
        const std::string line = "[RADIO HOSTILE] " + callout;
        const double tw = g.measureText(line).width;
        const double pw = std::min(fw - 24.0, tw + 24.0);
        const double ph = 22.0;
        const double px = (fw - pw) * 0.5;
        const double py = std::max(64.0, fh * 0.5 - 156.0);
        g.fillStyle("rgba(24, 12, 12, 0.86)");
        g.beginPath();
        g.roundRect(px, py, pw, ph, 4.0);
        g.fill();
        g.strokeStyle("rgba(248, 112, 96, 0.88)");
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(px, py, pw, ph, 4.0);
        g.stroke();
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(255, 214, 200, 0.98)");
        g.fillText(line, cx, py + ph * 0.5 + 0.5, pw - 12.0);
        g.textAlign("left");
      }

      if (vst.mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder) {
        const char* lbl = "[LADDER] W/S CLIMB  |  [SPACE] JUMP OFF";
        g.font("700 9px ui-monospace, monospace");
        const double tw = g.measureText(lbl).width + 18.0;
        const double px = cx - tw * 0.5;
        const double py = cy + 98.0;
        g.fillStyle("rgba(14, 28, 24, 0.88)");
        g.beginPath();
        g.roundRect(px, py, tw, 20.0, 4.0);
        g.fill();
        g.strokeStyle("rgba(112, 228, 192, 0.92)");
        g.lineWidth(1.1);
        g.stroke();
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(198, 250, 232, 0.98)");
        g.fillText(lbl, cx, py + 10.5);
        g.textAlign("left");
      } else if (vst.mode == shooter::gameplay::VerticalMoveMode::RidingZipline) {
        const char* lbl = vst.one_handed_fire_allowed
                              ? "[ZIPLINE 1H FIRE]  |  [SPACE] DROP"
                              : "[ZIPLINE] STOW TWO-HAND  |  [SPACE] DROP";
        g.font("700 9px ui-monospace, monospace");
        const double tw = g.measureText(lbl).width + 18.0;
        const double px = cx - tw * 0.5;
        const double py = cy + 98.0;
        g.fillStyle("rgba(16, 26, 34, 0.88)");
        g.beginPath();
        g.roundRect(px, py, tw, 20.0, 4.0);
        g.fill();
        g.strokeStyle("rgba(108, 212, 248, 0.92)");
        g.lineWidth(1.1);
        g.stroke();
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(198, 238, 255, 0.98)");
        g.fillText(lbl, cx, py + 10.5);
        g.textAlign("left");
      }
    }

    // 5) 3D Tactical Radio Ping markers projected into the viewport.
    if (!hide_gameplay && !online_ux.lobby().overlay_open) {
      const shooter::Vec3 local_pos = currentLocalPlayerPos();
      for (const auto& ping : online_ux.radioPings()) {
        double px = 0.0;
        double py = 0.0;
        if (!projectWorldToHud(ping.position, px, py)) {
          continue;
        }
        int pr = 248;
        int pg = 96;
        int pb = 92;
        switch (ping.kind) {
          case shooter::gameplay::TacticalRadioPingKind::Enemy:
            pr = 248; pg = 92; pb = 86;
            break;
          case shooter::gameplay::TacticalRadioPingKind::Sniper:
            pr = 248; pg = 182; pb = 64;
            break;
          case shooter::gameplay::TacticalRadioPingKind::Breach:
            pr = 244; pg = 128; pb = 54;
            break;
          case shooter::gameplay::TacticalRadioPingKind::Extract:
            pr = 96; pg = 224; pb = 168;
            break;
          case shooter::gameplay::TacticalRadioPingKind::NeedHelp:
            pr = 112; pg = 196; pb = 252;
            break;
        }
        const double fade = std::clamp(1.0 - ping.age_s / std::max(0.5, ping.lifetime_s), 0.15, 1.0);
        const double r = 8.0;
        g.fillStyle(rgbaCss(pr, pg, pb, 0.26 * fade));
        g.beginPath();
        g.moveTo(px, py - r * 1.5);
        g.lineTo(px + r, py);
        g.lineTo(px, py + r);
        g.lineTo(px - r, py);
        g.closePath();
        g.fill();
        g.strokeStyle(rgbaCss(pr, pg, pb, 0.96 * fade));
        g.lineWidth(1.5);
        g.stroke();

        const double dist = shooter::distance(local_pos, ping.position);
        char pbuf[64];
        std::snprintf(pbuf, sizeof(pbuf), "%s %.0fm",
                      shooter::gameplay::tacticalRadioPingLabel(ping.kind), dist);
        g.font("700 8px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("bottom");
        g.fillStyle(rgbaCss(pr, pg, pb, 0.98 * fade));
        g.fillText(pbuf, px, py - r * 1.5 - 2.0);
        g.textAlign("left");
      }
    }

    // 6) Clean clickable Canvas2D Squad Lobby & Live Scoreboard overlay.
    if (show_lobby) {
      const shooter::render::LobbyScoreboardLayout layout =
          shooter::render::computeLobbyScoreboardLayout(w, h);
      g.fillStyle("rgba(5, 8, 7, 0.74)");
      g.fillRect(0.0, 0.0, fw, fh);

      const double px = layout.panel.x;
      const double py = layout.panel.y;
      const double pw = layout.panel.w;
      const double ph = layout.panel.h;
      g.fillStyle("rgba(14, 20, 17, 0.96)");
      g.beginPath();
      g.roundRect(px, py, pw, ph, 7.0);
      g.fill();
      g.strokeStyle("rgba(216, 169, 72, 0.86)");
      g.lineWidth(1.5);
      g.beginPath();
      g.roundRect(px, py, pw, ph, 7.0);
      g.stroke();

      // Header bar.
      const double header_h = 30.0;
      g.fillStyle("rgba(216, 169, 72, 0.14)");
      g.beginPath();
      g.roundRect(px + 3.0, py + 3.0, pw - 6.0, header_h, 5.0);
      g.fill();
      g.font("700 11.5px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(232, 238, 224, 0.98)");
      g.fillText("SQUAD LOBBY // LIVE SCOREBOARD [' / F12]", px + 14.0,
                 py + header_h * 0.5 + 1.0, std::max(80.0, pw - 220.0));

      // Room code badge.
      const std::string room_txt = "ROOM " + online_ux.lobby().room_code;
      g.font("700 9px ui-monospace, monospace");
      const double rw = g.measureText(room_txt).width + 14.0;
      const double rx = layout.btn_close.x - rw - 8.0;
      const double room_ry = py + 9.0;
      g.fillStyle("rgba(12, 26, 20, 0.92)");
      g.beginPath();
      g.roundRect(rx, room_ry, rw, 18.0, 3.5);
      g.fill();
      g.strokeStyle("rgba(110, 226, 164, 0.86)");
      g.lineWidth(1.0);
      g.stroke();
      g.textAlign("center");
      g.fillStyle("rgba(196, 250, 214, 0.98)");
      g.fillText(room_txt, rx + rw * 0.5, room_ry + 9.5);

      // Close button.
      const auto& cb = layout.btn_close;
      g.fillStyle("rgba(40, 22, 20, 0.92)");
      g.beginPath();
      g.roundRect(cb.x, cb.y, cb.w, cb.h, 3.5);
      g.fill();
      g.strokeStyle("rgba(242, 92, 84, 0.90)");
      g.lineWidth(1.2);
      g.stroke();
      g.fillStyle("rgba(250, 218, 212, 0.98)");
      g.fillText("[X] CLOSE", cb.x + cb.w * 0.5, cb.y + cb.h * 0.5 + 0.5);

      // Mode selector buttons (5): the four Step-15 modes plus Step-16 LAIR PURGE,
      // re-tiled across the same strip so no chip overlaps at any viewport width.
      const Step16LobbyModeRects mode_row = step16LobbyModeRects(layout);
      static const char* const kModes[5] = {"CO-OP RAID", "PvPvE EXTRACTION",
                                            "4v4 DOMINATION", "SNIPER DUEL",
                                            "LAIR PURGE"};
      for (int i = 0; i < 5; ++i) {
        const auto& btn = mode_row.buttons[static_cast<std::size_t>(i)];
        const bool act =
            (static_cast<int>(online_ux.lobby().selected_mode) == i);
        const bool purge = (i == 4);
        const int cr = purge ? 208 : 216;
        const int cg = purge ? 112 : 169;
        const int cb2 = purge ? 240 : 72;
        g.fillStyle(act ? rgbaCss(cr, cg, cb2, 0.30) : "rgba(20, 27, 23, 0.88)");
        g.beginPath();
        g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
        g.fill();
        g.strokeStyle(act ? rgbaCss(cr, cg, cb2, 0.98)
                          : std::string("rgba(116, 134, 102, 0.55)"));
        g.lineWidth(act ? 1.6 : 1.0);
        g.beginPath();
        g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
        g.stroke();
        g.textAlign("center");
        g.fillStyle(act ? rgbaCss(std::min(255, cr + 36),
                                  std::min(255, cg + 48),
                                  std::min(255, cb2 + 20),
                                  0.99)
                        : std::string("rgba(184, 196, 174, 0.92)"));
        g.fillText(kModes[i], btn.x + btn.w * 0.5, btn.y + btn.h * 0.5 + 0.5,
                   btn.w - 8.0);
      }

      // Sorted scoreboard table.
      const double table_x = px + 12.0;
      const double table_w = std::max(60.0, pw - 24.0);
      const double head_y = layout.btn_mode[0].y + layout.btn_mode[0].h + 12.0;
      const double head_h = 16.0;
      const double row_h = 18.0;
      const double row_gap = 2.0;
      const double footer_top = layout.btn_ping[0].y - 10.0;
      const double col_rank = table_x + 6.0;
      const double col_name = table_x + 26.0;
      const double col_role = table_x + table_w * 0.50;
      const double col_k = table_x + table_w * 0.70;
      const double col_d = table_x + table_w * 0.78;
      const double col_hs = table_x + table_w * 0.86;
      const double col_ping = table_x + table_w - 6.0;

      g.fillStyle("rgba(12, 18, 15, 0.94)");
      g.beginPath();
      g.roundRect(table_x, head_y, table_w, head_h, 3.0);
      g.fill();
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle("rgba(216, 169, 72, 0.94)");
      g.fillText("#", col_rank, head_y + head_h * 0.5 + 0.5);
      g.fillText("OPERATOR", col_name, head_y + head_h * 0.5 + 0.5);
      g.fillText("ROLE", col_role, head_y + head_h * 0.5 + 0.5);
      g.textAlign("center");
      g.fillText("K", col_k, head_y + head_h * 0.5 + 0.5);
      g.fillText("D", col_d, head_y + head_h * 0.5 + 0.5);
      g.fillText("HS", col_hs, head_y + head_h * 0.5 + 0.5);
      g.textAlign("right");
      g.fillText("PING", col_ping, head_y + head_h * 0.5 + 0.5);
      g.textAlign("left");

      double ry = head_y + head_h + 4.0;
      const std::size_t max_rows = static_cast<std::size_t>(
          std::max(0.0, std::floor((footer_top - ry) / (row_h + row_gap))));
      const auto& rows = online_ux.scoreboard();
      const std::size_t visible = std::min(max_rows, rows.size());
      if (visible == 0u) {
        g.font("600 9px ui-monospace, monospace");
        g.textAlign("center");
        g.fillStyle("rgba(151, 163, 144, 0.92)");
        g.fillText("AWAITING ROSTER SYNC...", table_x + table_w * 0.5,
                   ry + row_h * 0.5);
        g.textAlign("left");
      }
      for (std::size_t i = 0; i < visible; ++i) {
        const auto& row = rows[i];
        g.fillStyle(row.is_local ? "rgba(42, 62, 48, 0.88)"
                                 : "rgba(18, 24, 21, 0.84)");
        g.beginPath();
        g.roundRect(table_x, ry, table_w, row_h, 3.0);
        g.fill();
        g.strokeStyle(row.team_id == 0u ? "rgba(96, 212, 244, 0.45)"
                                        : "rgba(242, 98, 90, 0.45)");
        g.lineWidth(1.0);
        g.stroke();

        g.font("600 8.5px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle("rgba(216, 169, 72, 0.94)");
        g.fillText("#" + std::to_string(i + 1u), col_rank, ry + row_h * 0.5 + 0.5);
        g.fillStyle(row.alive ? "rgba(232, 238, 224, 0.98)" : "rgba(168, 122, 118, 0.82)");
        g.fillText(fitTextLabel(row.callsign, 18u), col_name, ry + row_h * 0.5 + 0.5);
        g.fillStyle(row.team_id == 0u ? "rgba(146, 224, 248, 0.92)"
                                      : "rgba(248, 148, 136, 0.92)");
        g.fillText(row.role_tag, col_role, ry + row_h * 0.5 + 0.5);
        g.textAlign("center");
        g.fillStyle("rgba(232, 238, 224, 0.98)");
        g.fillText(std::to_string(row.kills), col_k, ry + row_h * 0.5 + 0.5);
        g.fillText(std::to_string(row.deaths), col_d, ry + row_h * 0.5 + 0.5);
        g.fillText(std::to_string(row.headshots), col_hs, ry + row_h * 0.5 + 0.5);
        g.textAlign("right");
        g.fillStyle("rgba(160, 188, 170, 0.94)");
        g.fillText(std::to_string(row.ping_ms) + "ms", col_ping,
                   ry + row_h * 0.5 + 0.5);
        g.textAlign("left");
        ry += row_h + row_gap;
      }

      // Footer quick-ping buttons (5).
      static const char* const kPings[5] = {
          "ENEMY", "SNIPER", "BREACH", "EXTRACT", "NEED HELP"};
      for (int i = 0; i < 5; ++i) {
        const auto& btn = layout.btn_ping[i];
        g.fillStyle("rgba(20, 28, 24, 0.90)");
        g.beginPath();
        g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
        g.fill();
        g.strokeStyle("rgba(112, 184, 228, 0.78)");
        g.lineWidth(1.1);
        g.stroke();
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("center");
        g.fillStyle("rgba(214, 240, 255, 0.98)");
        g.fillText(kPings[i], btn.x + btn.w * 0.5, btn.y + btn.h * 0.5 + 0.5,
                   btn.w - 6.0);
      }
      g.textAlign("left");
    }
  }

  /**
   * Step 16 HUD pass: top-center Grav-Behemoth boss bar with live phase, the
   * pulsing telegraph warning banner, the Psy-Weaver lock ring and magenta
   * vignette, the VoltPack EMP interference stripes, the Acid pool green lower
   * vignette, the AegisBreacher white strobe and the compact mob status pill.
   */
  void drawStep16Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const double cx = fw * 0.5;
    const double cy = fh * 0.5;
    const bool hide_gameplay =
        hud_state.inventory_open || hud_state.player_dead || replay_open ||
        gunsmith_inspect.active || map_editor.isEnabled() ||
        online_ux.lobby().overlay_open;

    // Shared vertical lanes for the two centred banners, positioned cleanly below
    // `#hud-dev-bar` (`y = 122..150`) so the boss header never collides with DOM pills.
    const double warn_y = std::max(176.0, std::min(194.0, fh * 0.22));
    const double boss_y = warn_y + ((!hide_gameplay && !hud_state.mob_warning_banner.empty())
                                        ? 46.0
                                        : 0.0);

    // Hide floating DOM bars whenever a full-screen Canvas2D modal is active so
    // nothing overlaps the 8-tab Inventory/Bestiary modal or Lobby/Scoreboard.
    static bool s_prev_dom_modal_hidden = false;
    const bool dom_modal_active =
        hud_state.inventory_open || online_ux.lobby().overlay_open || replay_open;
    if (dom_modal_active != s_prev_dom_modal_hidden) {
      s_prev_dom_modal_hidden = dom_modal_active;
#if SH_HAS_EMSCRIPTEN_BRIDGE
      EM_ASM(
          {
            if (typeof document !== 'undefined' && document.body) {
              document.body.classList.toggle('sh-modal-open', Boolean($0));
            }
          },
          dom_modal_active ? 1 : 0);
#endif
    }

    // 1) Psy-Weaver magenta disorientation vignette + lock progress ring at the reticle.
    if (hud_state.psy_disorient_alpha > 0.02 || hud_state.psy_lock_progress > 0.02) {
      const double alpha =
          std::clamp(std::max(hud_state.psy_disorient_alpha,
                              hud_state.psy_lock_progress * 0.62),
                     0.0, 1.0);
      const fs::CanvasGradient vig =
          g.createRadialGradient(cx, cy, std::min(fw, fh) * 0.24, cx, cy,
                                 std::max(fw, fh) * 0.62);
      vig.addColorStop(0.0, "rgba(196, 92, 240, 0.00)");
      vig.addColorStop(0.62, rgbaCss(150, 52, 208, 0.16 * alpha));
      vig.addColorStop(1.0, rgbaCss(110, 24, 168, 0.60 * alpha));
      g.fillStyle(vig);
      g.fillRect(0.0, 0.0, fw, fh);

      if (!hide_gameplay) {
        const double ring_r = 34.0;
        g.strokeStyle("rgba(18, 8, 24, 0.80)");
        g.lineWidth(4.0);
        g.beginPath();
        g.arc(cx, cy, ring_r, 0.0, kPi * 2.0, false);
        g.stroke();
        const double lock = std::clamp(hud_state.psy_lock_progress, 0.0, 1.0);
        g.strokeStyle(rgbaCss(232, 118, 252, 0.96));
        g.lineWidth(3.4);
        g.beginPath();
        g.arc(cx, cy, ring_r, -kPi * 0.5, -kPi * 0.5 + kPi * 2.0 * lock, false);
        g.stroke();
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle("rgba(248, 208, 255, 0.98)");
        g.fillText("[PSY-LOCK " +
                       std::to_string(static_cast<int>(std::lround(lock * 100.0))) +
                       "%]",
                   cx, cy + ring_r + 14.0);
        g.textAlign("left");
      }
    }

    // 2) VoltPack EMP interference scanline stripes.
    if (hud_state.emp_disrupt_alpha > 0.03) {
      const double a = std::clamp(hud_state.emp_disrupt_alpha, 0.0, 1.0);
      g.fillStyle(rgbaCss(38, 176, 224, 0.10 * a));
      g.fillRect(0.0, 0.0, fw, fh);
      const int stripes = std::max(6, static_cast<int>(fh / 26.0));
      for (int i = 0; i < stripes; ++i) {
        const double sy = static_cast<double>(i) * (fh / static_cast<double>(stripes)) +
                          std::fmod(sim_time_s * 42.0, fh / static_cast<double>(stripes));
        g.fillStyle(rgbaCss(96, 220, 255, 0.10 * a));
        g.fillRect(0.0, sy, fw, 3.0);
      }
    }

    // 3) Acid pool toxic green lower vignette.
    if (hud_state.acid_pool_intensity > 0.03) {
      const double a = std::clamp(hud_state.acid_pool_intensity, 0.0, 1.0);
      const fs::CanvasGradient tox =
          g.createLinearGradient(0.0, fh * 0.42, 0.0, fh);
      tox.addColorStop(0.0, "rgba(56, 132, 44, 0.00)");
      tox.addColorStop(0.72, rgbaCss(84, 168, 52, 0.22 * a));
      tox.addColorStop(1.0, rgbaCss(120, 208, 64, 0.52 * a));
      g.fillStyle(tox);
      g.fillRect(0.0, fh * 0.42, fw, fh * 0.58);
    }

    // 4) AegisBreacher white strobe blind flash.
    if (step16_strobe_alpha > 0.02) {
      g.fillStyle(rgbaCss(255, 250, 236, 0.42 * step16_strobe_alpha));
      g.fillRect(0.0, 0.0, fw, fh);
    }

    // 5) Pulsing telegraph warning banner (psy-lock / seismic / debris / acid).
    if (!hide_gameplay && !hud_state.mob_warning_banner.empty()) {
      const double pulse = 0.62 + 0.38 * std::abs(std::sin(sim_time_s * 5.2));
      g.font("700 12px ui-monospace, monospace");
      const std::string banner = hud_state.mob_warning_banner;
      const double tw = g.measureText(banner).width;
      const double pw = std::min(fw - 28.0, std::max(232.0, tw + 30.0));
      const double ph = 26.0;
      const double px = cx - pw * 0.5;
      const double py = warn_y;
      g.fillStyle(rgbaCss(52, 16, 18, 0.90 * pulse));
      g.beginPath();
      g.roundRect(px, py, pw, ph, 4.0);
      g.fill();
      g.strokeStyle(rgbaCss(250, 96, 84, 0.98 * pulse));
      g.lineWidth(1.8);
      g.beginPath();
      g.roundRect(px, py, pw, ph, 4.0);
      g.stroke();
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(255, 226, 214, 0.99));
      g.fillText(banner, cx, py + ph * 0.5 + 0.5, pw - 12.0);
      g.textAlign("left");
    }

    // 6) Top-center Grav-Behemoth boss health bar with phase readout.
    if (!hide_gameplay && hud_state.mob_boss_active) {
      const double bw = std::min(fw - 40.0, 520.0);
      const double bar_h = 14.0;
      const double bx = cx - bw * 0.5;
      const double by = boss_y;
      const double panel_h = 40.0;

      g.fillStyle("rgba(22, 12, 16, 0.92)");
      g.beginPath();
      g.roundRect(bx - 8.0, by - 16.0, bw + 16.0, panel_h + 16.0, 6.0);
      g.fill();
      g.strokeStyle("rgba(224, 108, 92, 0.92)");
      g.lineWidth(1.5);
      g.beginPath();
      g.roundRect(bx - 8.0, by - 16.0, bw + 16.0, panel_h + 16.0, 6.0);
      g.stroke();

      g.font("700 11px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(252, 214, 186, 0.98)");
      g.fillText(hud_state.mob_boss_name.empty() ? std::string("GRAV-BEHEMOTH")
                                                 : hud_state.mob_boss_name,
                 bx, by - 6.0);
      g.textAlign("right");
      const char* phase_lbl = (hud_state.mob_boss_phase >= 3)
                                  ? "PHASE III"
                                  : ((hud_state.mob_boss_phase == 2) ? "PHASE II"
                                                                    : "PHASE I");
      g.fillStyle("rgba(248, 176, 152, 0.98)");
      g.fillText(phase_lbl, bx + bw, by - 6.0);
      g.textAlign("left");

      const double ratio = std::clamp(static_cast<double>(hud_state.mob_boss_hp_ratio),
                                      0.0, 1.0);
      g.fillStyle("rgba(46, 22, 24, 0.94)");
      g.beginPath();
      g.roundRect(bx, by, bw, bar_h, 3.0);
      g.fill();
      const fs::CanvasGradient hp =
          g.createLinearGradient(bx, by, bx + bw, by);
      hp.addColorStop(0.0, "rgba(252, 176, 72, 0.98)");
      hp.addColorStop(1.0, "rgba(226, 62, 58, 0.98)");
      g.fillStyle(hp);
      if (ratio > 0.001) {
        g.beginPath();
        g.roundRect(bx, by, std::max(2.0, bw * ratio), bar_h, 3.0);
        g.fill();
      }
      // Phase break notches at 70% (P2) and 35% (P3) with micro-labels.
      g.strokeStyle("rgba(16, 10, 12, 0.94)");
      g.lineWidth(1.5);
      for (const double frac : {0.35, 0.70}) {
        g.beginPath();
        g.moveTo(bx + bw * frac, by);
        g.lineTo(bx + bw * frac, by + bar_h);
        g.stroke();
      }
      g.font("700 7.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(255, 240, 224, 0.88)");
      g.fillText("P3", bx + bw * 0.35, by + bar_h * 0.5 + 0.5);
      g.fillText("P2", bx + bw * 0.70, by + bar_h * 0.5 + 0.5);
      g.strokeStyle(hud_state.mob_boss_phase >= 3
                        ? "rgba(255, 82, 82, 0.96)"
                        : (hud_state.mob_boss_phase == 2 ? "rgba(232, 121, 249, 0.95)"
                                                         : "rgba(248, 208, 168, 0.86)"));
      g.lineWidth(1.3);
      g.beginPath();
      g.roundRect(bx, by, bw, bar_h, 3.0);
      g.stroke();

      g.font("600 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle("rgba(238, 226, 208, 0.94)");
      std::string boss_hint = "APEX MINI-BOSS  |  JUMP (SPACE) THE SEISMIC WAVES";
      if (hud_state.mob_boss_name == "RIFT-LEVIATHAN") {
        if (hud_state.mob_boss_phase <= 1u) {
          boss_hint = "RAID BOSS  |  P1 ARMORED CARAPACE - USE AP / WEAKPOINTS";
        } else if (hud_state.mob_boss_phase == 2u) {
          boss_hint = "RAID BOSS  |  P2 SEISMIC SHATTER & ARCS - BUILD PYLONS";
        } else {
          boss_hint = "RAID BOSS  |  P3 EXPOSED CORE ENRAGE - FOCUS FIRE!";
        }
      } else if (hud_state.mob_boss_name == "SLAG GOLEM") {
        boss_hint = "VITRIFIED MINI-BOSS  |  BUILD PYLONS & DODGE SLAMS";
      }
      g.fillText("HP " +
                     std::to_string(static_cast<int>(std::lround(ratio * 100.0))) +
                     "%  |  " + boss_hint,
                 bx + bw * 0.5, by + bar_h + 10.0);
      g.textAlign("left");
    }

    // 7) Compact mob / lair / trophy status pill (top-left under the dev strip).
    if (!hide_gameplay &&
        (hud_state.alive_mob_count > 0u || hud_state.active_lair_count > 0u ||
         hud_state.total_mob_trophies > 0u)) {
      char pill[96];
      std::snprintf(pill,
                    sizeof(pill),
                    "[MOBS:%zu LAIRS:%zu TROPHIES:%u]",
                    hud_state.alive_mob_count,
                    hud_state.active_lair_count,
                    static_cast<unsigned>(hud_state.total_mob_trophies));
      g.font("700 8.5px ui-monospace, monospace");
      const double tw = g.measureText(pill).width + 16.0;
      const double px = 14.0;
      // Left screen edge at mid height: never collides with the squad frame, the
      // chat log, the vitals panel or the centred reticle cluster.
      const double py = fh * 0.5 - 8.5;
      g.fillStyle("rgba(30, 16, 34, 0.82)");
      g.beginPath();
      g.roundRect(px, py, tw, 17.0, 3.5);
      g.fill();
      g.strokeStyle("rgba(212, 128, 240, 0.80)");
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(px, py, tw, 17.0, 3.5);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle("rgba(242, 214, 252, 0.98)");
      g.fillText(pill, px + 8.0, py + 9.0);
    }

    // 8) Codex discovery toast stacked directly under the mob status pill.
    if (!hide_gameplay && step16_codex_toast_s > 0.0 && !step16_codex_toast.empty()) {
      const double fade = std::clamp(step16_codex_toast_s, 0.0, 1.0);
      g.font("700 8.5px ui-monospace, monospace");
      const std::string toast = fitTextLabel(step16_codex_toast, 56u);
      const double tw = g.measureText(toast).width + 16.0;
      const double pw = std::min(fw - 28.0, std::max(200.0, tw));
      const double px = 14.0;
      const double py = fh * 0.5 + 12.0;
      g.fillStyle(rgbaCss(34, 18, 40, 0.88 * fade));
      g.beginPath();
      g.roundRect(px, py, pw, 17.0, 3.5);
      g.fill();
      g.strokeStyle(rgbaCss(228, 150, 244, 0.92 * fade));
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(px, py, pw, 17.0, 3.5);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(250, 224, 252, 0.99 * fade));
      g.fillText(toast, px + 8.0, py + 9.0, pw - 12.0);
    }

    // 9) Step-18 wildlife codex / optical tag toast stacked under the mob toast so
    // a newly spotted species never covers the Bestiary unlock it lands beside.
    if (!hide_gameplay && wildlife_codex_toast_s > 0.0 && !wildlife_codex_toast.empty()) {
      const double fade = std::clamp(wildlife_codex_toast_s, 0.0, 1.0);
      double toast_y = fh * 0.5 + 12.0;
      if (step16_codex_toast_s > 0.0 && !step16_codex_toast.empty()) {
        toast_y += 20.0;
      }
      g.font("700 8.5px ui-monospace, monospace");
      const std::string toast = fitTextLabel(wildlife_codex_toast, 56u);
      const double tw = g.measureText(toast).width + 16.0;
      const double pw = std::min(fw - 28.0, std::max(200.0, tw));
      const double px = 14.0;
      g.fillStyle(rgbaCss(16, 30, 20, 0.88 * fade));
      g.beginPath();
      g.roundRect(px, toast_y, pw, 17.0, 3.5);
      g.fill();
      g.strokeStyle(rgbaCss(132, 204, 128, 0.92 * fade));
      g.lineWidth(1.1);
      g.beginPath();
      g.roundRect(px, toast_y, pw, 17.0, 3.5);
      g.stroke();
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(224, 248, 220, 0.99 * fade));
      g.fillText(toast, px + 8.0, toast_y + 9.0, pw - 12.0);
    }
  }

  /**
   * Step 17 HUD pass: the biome / season warning banner and the Rift Chasm raid
   * readout. The docked biome pill itself is painted by `drawBiomePill` in the
   * right column, so this pass only owns the centred overlays.
   */
  void drawStep17Hud(fs::Ctx2D& g, int w, int h) {
    if (!hud_state.biome_hud_active) {
      return;
    }
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const double cx = fw * 0.5;
    const bool hide_gameplay =
        hud_state.inventory_open || hud_state.player_dead || replay_open ||
        gunsmith_inspect.active || map_editor.isEnabled() ||
        online_ux.lobby().overlay_open;
    if (hide_gameplay || !hud_state.mob_warning_banner.empty()) {
      return;
    }
    if (hud_state.biome_warning_banner.empty()) {
      return;
    }
    const double pulse = 0.72 + 0.28 * std::abs(std::sin(sim_time_s * 4.4));
    const int ar = static_cast<int>((hud_state.biome_accent_hex >> 16) & 0xFFu);
    const int ag = static_cast<int>((hud_state.biome_accent_hex >> 8) & 0xFFu);
    const int ab = static_cast<int>(hud_state.biome_accent_hex & 0xFFu);
    g.font("700 11px ui-monospace, monospace");
    const std::string banner = fitTextLabel(hud_state.biome_warning_banner, 54u);
    const double tw = g.measureText(banner).width;
    const double pw = std::min(fw - 28.0, std::max(228.0, tw + 28.0));
    const double ph = 24.0;
    const double px = cx - pw * 0.5;
    const double py = std::max(208.0, std::min(230.0, fh * 0.26));
    g.fillStyle(rgbaCss(18, 26, 18, 0.92 * pulse));
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(ar, ag, ab, 0.98 * pulse));
    g.lineWidth(1.6);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.stroke();
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(std::min(255, ar + 48),
                        std::min(255, ag + 48),
                        std::min(255, ab + 40),
                        0.99));
    g.fillText(banner, cx, py + ph * 0.5 + 0.5, pw - 12.0);
    g.textAlign("left");
  }

  /**
   * Step 18 HUD pass: toxic-green venom vignette plus the `[H]` cure chip, the
   * lower-centre hunting prompt (cleanly offset above the generic interact prompt),
   * and the wildlife / scent warning banner when no mob telegraph owns the lane.
   */
  void drawStep18Hud(fs::Ctx2D& g, int w, int h) {
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const double cx = fw * 0.5;
    const bool hide_gameplay =
        hud_state.inventory_open || hud_state.player_dead || replay_open ||
        gunsmith_inspect.active || map_editor.isEnabled() ||
        online_ux.lobby().overlay_open;

    // 1) Toxic green venom vignette + cure chip.
    if (hud_state.venom_intensity > 0.02) {
      const double a = std::clamp(hud_state.venom_intensity, 0.0, 1.0);
      const double pulse = 0.70 + 0.30 * std::abs(std::sin(sim_time_s * 3.6));
      const double edge = std::max(fw, fh) * 0.62;
      const fs::CanvasGradient vig =
          g.createRadialGradient(cx, fh * 0.5, std::min(fw, fh) * 0.30, cx, fh * 0.5, edge);
      vig.addColorStop(0.0, "rgba(72, 176, 64, 0.00)");
      vig.addColorStop(0.60, rgbaCss(96, 196, 62, 0.16 * a * pulse));
      vig.addColorStop(1.0, rgbaCss(132, 226, 68, 0.58 * a * pulse));
      g.fillStyle(vig);
      g.fillRect(0.0, 0.0, fw, fh);

      if (!hide_gameplay) {
        g.font("700 9px ui-monospace, monospace");
        const std::string chip = "VENOM! [H] MEDKIT / ANTIDOTE";
        const double tw = g.measureText(chip).width;
        const double pw = std::min(fw - 28.0, std::max(210.0, tw + 22.0));
        const double ph = 20.0;
        const double px = cx - pw * 0.5;
        // Below the raid banner lane (40..62) and the thermal header pair (22..54),
        // above the telegraph banner lane (>=176) so nothing is ever overdrawn.
        const double py = 70.0;
        g.fillStyle(rgbaCss(16, 34, 14, 0.90));
        g.beginPath();
        g.roundRect(px, py, pw, ph, 4.0);
        g.fill();
        g.strokeStyle(rgbaCss(140, 230, 88, 0.96 * pulse));
        g.lineWidth(1.4);
        g.beginPath();
        g.roundRect(px, py, pw, ph, 4.0);
        g.stroke();
        g.textAlign("center");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(216, 250, 176, 0.99));
        g.fillText(chip, cx, py + ph * 0.5 + 0.5, pw - 12.0);
        g.textAlign("left");
      }
    }

    if (hide_gameplay) {
      return;
    }

    // 2) Lower-centre hunting prompt, offset above the generic interact prompt so a
    // door / crate prompt below it never collides with the hunting action.
    if (!hud_state.hunting_prompt.empty()) {
      const double iy = fh * 0.5 + 68.0;
      const double iw = std::min(fw - 28.0, 276.0);
      g.fillStyle("rgba(12, 26, 16, 0.88)");
      g.beginPath();
      g.roundRect(cx - iw * 0.5, iy, iw, 24.0, 5.0);
      g.fill();
      g.strokeStyle("rgba(132, 204, 128, 0.94)");
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(cx - iw * 0.5, iy, iw, 24.0, 5.0);
      g.stroke();
      g.font("700 10.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(224, 250, 200, 0.99)");
      g.fillText(fitTextLabel(hud_state.hunting_prompt, 34u), cx, iy + 12.5, iw - 12.0);
      g.textAlign("left");
    }

    // 3) Wildlife / scent warning banner, only when no mob telegraph owns the lane.
    if (!hud_state.mob_warning_banner.empty() || hud_state.wildlife_warning_banner.empty()) {
      return;
    }
    const double pulse = 0.66 + 0.34 * std::abs(std::sin(sim_time_s * 5.0));
    g.font("700 11.5px ui-monospace, monospace");
    const std::string banner = fitTextLabel(hud_state.wildlife_warning_banner, 52u);
    const double tw = g.measureText(banner).width;
    const double pw = std::min(fw - 28.0, std::max(230.0, tw + 28.0));
    const double ph = 24.0;
    const double px = cx - pw * 0.5;
    const double py = std::max(176.0, std::min(194.0, fh * 0.22));
    g.fillStyle(rgbaCss(46, 22, 12, 0.92 * pulse));
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(244, 152, 74, 0.98 * pulse));
    g.lineWidth(1.6);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.stroke();
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(255, 232, 200, 0.99));
    g.fillText(banner, cx, py + ph * 0.5 + 0.5, pw - 12.0);
    g.textAlign("left");
  }

  /** Step 19: -75 C cryo frost vignette, dungeon interact prompt & tactical build bar. */
  void drawStep19Hud(fs::Ctx2D& g, int w, int h) {
    if (!hud_state.dungeon_hud_active) {
      return;
    }
    const double fw = static_cast<double>(w);
    const double fh = static_cast<double>(h);
    const double cx = fw * 0.5;
    const bool hide_gameplay =
        hud_state.inventory_open || online_ux.lobby().overlay_open || replay_open;

    // 1) Sub-zero Cryo frost radial edge vignette.
    if (hud_state.dungeon_cryo_vignette > 0.02) {
      const double cryo = std::clamp(hud_state.dungeon_cryo_vignette, 0.0, 1.0);
      const double outer_r = std::hypot(cx, fh * 0.5);
      const double inner_r = std::min(fw, fh) * (0.46 - 0.14 * cryo);
      const fs::CanvasGradient frost =
          g.createRadialGradient(cx, fh * 0.5, inner_r, cx, fh * 0.5, outer_r);
      frost.addColorStop(0.0, "rgba(125, 211, 252, 0.00)");
      frost.addColorStop(0.68, rgbaCss(125, 211, 252, 0.16 * cryo));
      frost.addColorStop(1.0, rgbaCss(186, 230, 253, 0.54 * cryo));
      g.fillStyle(frost);
      g.fillRect(0.0, 0.0, fw, fh);
    }

    if (hide_gameplay) {
      return;
    }

    // 2) Contextual dungeon interact chip (switches, airlocks, caches, vertical lifts).
    if (!last_dungeon_tick.interact_prompt.empty()) {
      const double iy = fh * 0.5 + 40.0;
      const double iw = std::min(fw - 28.0, 316.0);
      g.fillStyle("rgba(10, 18, 24, 0.90)");
      g.beginPath();
      g.roundRect(cx - iw * 0.5, iy, iw, 24.0, 5.0);
      g.fill();
      g.strokeStyle("rgba(56, 189, 248, 0.92)");
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(cx - iw * 0.5, iy, iw, 24.0, 5.0);
      g.stroke();
      g.font("700 10px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle("rgba(224, 242, 254, 0.99)");
      g.fillText(fitTextLabel(last_dungeon_tick.interact_prompt, 42u), cx, iy + 12.5, iw - 12.0);
      g.textAlign("left");
    }

    // 3) Interactive 3D Tactical Build Bar docked cleanly above the bottom chat/hotbar band.
    if (hud_state.dungeon_build_mode) {
      const double bw = std::min(fw - 28.0, 540.0);
      const double bh = 54.0;
      const double bx = cx - bw * 0.5;
      const double chat_clearance = (w < 980) ? 242.0 : 178.0;
      const double by = std::max(80.0, fh - chat_clearance);
      const bool ok = hud_state.dungeon_ghost_valid;
      const int sr = ok ? 34 : 239;
      const int sg = ok ? 197 : 68;
      const int sb = ok ? 94 : 68;

      g.fillStyle("rgba(10, 15, 18, 0.92)");
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 6.0);
      g.fill();
      g.strokeStyle(rgbaCss(sr, sg, sb, 0.88));
      g.lineWidth(1.5);
      g.beginPath();
      g.roundRect(bx, by, bw, bh, 6.0);
      g.stroke();

      g.textAlign("left");
      g.textBaseline("middle");
      g.font("700 10px ui-monospace, monospace");
      g.fillStyle(rgbaCss(sr, sg, sb, 0.98));
      const std::string status_tag = ok ? "[VALID - ENTER TO PLACE]" : ("[BLOCKED: " + hud_state.dungeon_ghost_reason + "]");
      g.fillText("TACTICAL BUILD: " + hud_state.dungeon_selected_buildable, bx + 10.0, by + 13.0, bw * 0.55);

      g.textAlign("right");
      g.font("700 9px ui-monospace, monospace");
      g.fillText(fitTextLabel(status_tag, 32u), bx + bw - 10.0, by + 13.0, bw * 0.44);

      // 5 buildable pill chips across the lower row.
      static const char* kShortNames[5] = {"BRIDGE", "PYLON", "BARRICADE", "STOVE", "RELAY"};
      const double pad = 10.0;
      const double gap = 5.0;
      const double cw = (bw - pad * 2.0 - gap * 4.0) / 5.0;
      const double cy = by + 24.0;
      const int sel_idx = static_cast<int>(dungeon_sys.selectedBuildable());
      for (int i = 0; i < 5; ++i) {
        const double rx = bx + pad + static_cast<double>(i) * (cw + gap);
        const bool active = (i == sel_idx);
        const auto& sp = shooter::gameplay::buildableSpec(
            static_cast<shooter::gameplay::BuildableKind>(i));
        g.fillStyle(active ? rgbaCss(sr, sg, sb, 0.28) : "rgba(22, 30, 34, 0.82)");
        g.beginPath();
        g.roundRect(rx, cy, cw, 22.0, 3.5);
        g.fill();
        g.strokeStyle(active ? rgbaCss(sr, sg, sb, 0.95) : "rgba(116, 134, 102, 0.45)");
        g.lineWidth(active ? 1.4 : 0.9);
        g.beginPath();
        g.roundRect(rx, cy, cw, 22.0, 3.5);
        g.stroke();

        g.textAlign("center");
        g.font("700 8px ui-monospace, monospace");
        g.fillStyle(active ? "rgba(244, 252, 246, 0.99)" : "rgba(182, 198, 188, 0.92)");
        char chip_buf[32];
        std::snprintf(chip_buf, sizeof(chip_buf), "%s %uS/%uE",
                      kShortNames[i],
                      static_cast<unsigned>(sp.scrap_cost),
                      static_cast<unsigned>(sp.electronics_cost));
        g.fillText(chip_buf, rx + cw * 0.5, cy + 11.5, cw - 4.0);
      }
      g.textAlign("left");
    }
  }

  void drawCustomHud(fs::Ctx2D& g, int w, int h) {
    drawDevEspMarkers(g, w, h);
    drawStep11Hud(g, w, h);
    drawStep12Hud(g, w, h);
    drawStep13Hud(g, w, h);
    drawStep14Hud(g, w, h);
    drawStep15Hud(g, w, h);
    drawStep16Hud(g, w, h);
    drawStep17Hud(g, w, h);
    drawStep18Hud(g, w, h);
    drawStep19Hud(g, w, h);
    drawDevSandboxOverlay(g, w, h);
  }

  void paintHud() {
    if (!hud_ctx || !hud_canvas) {
      return;
    }
    const int w = hud_css_w;
    const int h = hud_css_h;
    if (w <= 0 || h <= 0) {
      return;
    }
    hud_ctx.setTransform(hud_dpr, 0.0, 0.0, hud_dpr, 0.0, 0.0);
    hud_ctx.clearRect(0.0, 0.0, static_cast<double>(w), static_cast<double>(h));
    hud_ctx.lineJoin("round");

    drawScreenOverlays(hud_ctx, w, h);
    drawScope4xOverlay(hud_ctx, w, h);
    drawCompassStrip(hud_ctx, w);
    drawObjectiveBar(hud_ctx, w);
    drawSquadFrame(hud_ctx, w, h);
    drawTacticalRadar(hud_ctx, w, h);
    // Step 17/18/19: biome pill, wind/hunting strip, then dungeon strip docked under
    // the radar with the ALPHA-2 card pushed clear of all of them.
    {
      const RightColumnLane column = resolveRightColumnLane(w, h);
      drawBiomePill(hud_ctx, column);
      drawWildlifeStrip(hud_ctx, column);
      drawDungeonStrip(hud_ctx, column);
    }
    if (!hud_state.scope_4x_overlay &&
        !(dev_state.third_person && dev_state.free_orbit_cam) &&
        !gunsmith_inspect.active && !map_editor.isEnabled() &&
        !gadgets.binoculars().active && !gadgets.drone().active &&
        !replay_open && !commo_rose_open &&
        !online_ux.lobby().overlay_open &&
        vertical_ctrl.state().optiwand.mode == shooter::gameplay::OptiwandMode::Inactive) {
      drawCrosshair(hud_ctx, w, h);
    }
    drawHitMarker(hud_ctx, w, h);
    drawDamageIndicators(hud_ctx, w, h);
    drawVitalsPanel(hud_ctx, w, h);
    drawChatLogBox(hud_ctx, w, h);
    drawQuickBar(hud_ctx, w, h);
    drawWeaponPanel(hud_ctx, w, h);
    drawConsumableProgress(hud_ctx, w, h);
    drawSafeZoneBanner(hud_ctx, w, h);
    drawPointerLockHint(hud_ctx, w, h);
    drawCustomHud(hud_ctx, w, h);
    if (hud_state.inventory_open) {
      drawInventoryOverlay(hud_ctx, w, h);
    }
    drawEliminatedOverlay(hud_ctx, w, h);
  }

  void updateHudState(double dt_s) {
    const bool ws_live = isWsLive();
    const shooter::net::PredictedClient& pred =
        ws_live ? ws_client->predicted() : client;
    const shooter::CharacterProxyState& predicted_ch = pred.localPredictedState();
    const shooter::CharacterProxyState& ch =
        (ws_live && ws_consumable_initialized) ? ws_consumable_state : predicted_ch;
    const shooter::Vec3 local_pos =
        ws_live ? pred.localPredictedState().position
                : (server.findPlayer(local_player_id)
                       ? server.findPlayer(local_player_id)->character.position
                       : predicted_ch.position);
    const auto& ws = activeLocalWeaponState();
    const shooter::weapons::WeaponSpec& base_spec = weaponSpecForId(ws.weapon_id);
    const shooter::weapons::WeaponSpec spec =
        (ws.weapon_id == 1) ? active_carbine_spec
                            : ((ws.weapon_id == primary_weapon_id) ? active_primary_spec : base_spec);
    const double phase_dur =
        (ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty)
            ? spec.reload_empty_s
            : spec.reload_tactical_s;

    hud_state.health = ch.health;
    hud_state.max_health = 100.0f;
    hud_state.armor = ch.armor;
    hud_state.max_armor = 50.0f;
    hud_state.stamina = static_cast<float>(std::clamp(stamina, 0.0, 100.0));
    hud_state.max_stamina = 100.0f;
    hud_state.weapon_name = weaponDisplayName(ws.weapon_id);
    hud_state.caliber_label = weaponCaliberLabel(ws.weapon_id);
    hud_state.fire_mode = ws.fire_mode;
    hud_state.weapon_phase = ws.phase;
    hud_state.ammo_in_mag = ws.ammo_in_mag;
    hud_state.round_in_chamber = ws.round_in_chamber;
    hud_state.reserve_ammo = static_cast<std::uint16_t>(
        std::min<int>(9999,
                      static_cast<int>(ws.reserve_ammo) +
                          static_cast<int>(pickup_ammo_bonus)));
    if (ws.phase == shooter::weapons::WeaponPhase::ReloadingTactical ||
        ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty) {
      hud_state.reload_progress =
          std::clamp(1.0 - ws.phase_timer_s / std::max(0.05, phase_dur), 0.0, 1.0);
    } else {
      hud_state.reload_progress = 0.0;
    }
    hud_state.ads_alpha = ws.ads_alpha;
    hud_state.in_safe_zone = director.isInsideAnySafeZone(local_pos);
    hud_state.weapon_condition = std::clamp(ws.condition, 0.0, 1.0);
    hud_state.weapon_jammed = (ws.phase == shooter::weapons::WeaponPhase::Jammed);
    hud_state.holding_breath = (ws.holding_breath ||
                                (action_map.isDown("ads") && action_map.isDown("sprint")));
    hud_state.scope_4x_overlay = (has_scope_4x && ws.ads_alpha >= 0.72 &&
                                  !hud_state.inventory_open && !hud_state.player_dead &&
                                  !dev_state.third_person &&
                                  !gunsmith_inspect.active && !map_editor.isEnabled() &&
                                  vertical_ctrl.state().optiwand.mode == shooter::gameplay::OptiwandMode::Inactive &&
                                  !online_ux.lobby().overlay_open &&
                                  optics_ctrl.shouldShowScopeOverlay(ws.ads_alpha, has_scope_4x));
    hud_state.player_dead = (ws_live ? !predicted_ch.alive : !ch.alive);
    hud_state.respawn_countdown_s = respawn_timer_s;
    hud_state.kills = local_kills;
    hud_state.deaths = local_deaths;
    hud_state.headshots = local_headshots;
    hud_state.stash_cells = stash_cells_storage;
    const double base_spread =
        spec.spread_hip_base_rad * (1.0 - ws.ads_alpha) +
        spec.spread_ads_base_rad * ws.ads_alpha;
    hud_state.effective_spread_rad =
        (base_spread + ws.spread_bloom_rad) * cover_ctrl.state().blind_fire_spread_mult;
    hud_state.is_networked_udp = ws_live;
    hud_state.rtt_ms = ws_live
                           ? std::clamp(ws_client->measuredRttMs(), 0.0, 9999.0)
                           : static_cast<double>(emulated_rtt_ms);
    hud_state.aoi_entity_count =
        ws_live ? (pred.remoteEntities().size() + 1u) : server.players().size();
    if (alife_initialized) {
      hud_state.alife_online_squads = alife.onlineSquadCount();
      hud_state.alife_offline_squads = alife.offlineSquadCount();
    } else {
      hud_state.alife_online_squads = 0;
      hud_state.alife_offline_squads = 0;
    }

    // Step 5 objective, attachment, and inventory HUD telemetry.
    hud_state.map_label = map_label;
    hud_state.mode_label =
        is_dungeon_map
            ? "CO-OP RAID"
            : ((game_modes.mode() == shooter::gameplay::GameModeKind::Domination)
                   ? "DOMINATION"
                   : "EXTRACTION");
    hud_state.team0_score = game_modes.teamScore(0);
    hud_state.team1_score = game_modes.teamScore(1);
    hud_state.winner_team = game_modes.winnerTeam();
    hud_state.zones.clear();
    for (const auto& zone : game_modes.captureZones()) {
      hud_state.zones.push_back(shooter::render::HudZoneBadge{
          zone.label, zone.owner_team, zone.progress, zone.contested});
    }
    hud_state.attachment_summary = attachmentSummaryLabel(player_inventory.primary_attachments);
    hud_state.armor_plates = player_inventory.armor_plates;
    hud_state.medkits = player_inventory.medkits;
    hud_state.backpack_credits = player_inventory.backpackValue();
    hud_state.extracted_credits = player_inventory.extracted_credits;
    if (player_inventory.using_plate) {
      hud_state.consumable_progress = std::clamp(
          1.0 - player_inventory.plate_timer_s / kPlateActionDurationS, 0.0, 1.0);
      hud_state.consumable_label = "INSERTING ARMOR PLATE";
    } else if (player_inventory.using_medkit) {
      hud_state.consumable_progress = std::clamp(
          1.0 - player_inventory.medkit_timer_s / kMedkitActionDurationS, 0.0, 1.0);
      hud_state.consumable_label = "USING MEDKIT";
    } else {
      hud_state.consumable_progress = 0.0;
      hud_state.consumable_label.clear();
    }
    hud_state.extraction_progress = 0.0;
    if (game_modes.mode() == shooter::gameplay::GameModeKind::Extraction &&
        !game_modes.extractionZones().empty()) {
      const auto& ez = game_modes.extractionZones().front();
      const auto it = ez.player_progress_s.find(local_player_id);
      if (it != ez.player_progress_s.end() && ez.hold_required_s > 1e-4) {
        hud_state.extraction_progress =
            std::clamp(it->second / ez.hold_required_s, 0.0, 1.0);
      }
    }

    // Step 6 Tactical Survival MMO HUD telemetry.
    hud_state.heading_deg = wrapHeadingDeg(static_cast<double>(-yaw_rad) * 180.0 / kPi);
    hud_state.radar_range_m = 60.0;
    hud_state.cluster_cell_label =
        "CELL " + std::to_string((server.currentTick() / 600u) % 8u);
    hud_state.inventory_open = hud_state.inventory_open;
    hud_state.max_carry_weight_kg = mod_pack.rules.max_carry_weight_kg;
    hud_state.flash_blind_alpha = std::clamp(tactical.flashAlpha(), 0.0, 1.0);
    hud_state.suppression_alpha = std::clamp(
        std::max(tactical.suppressionAlpha(), squad_ai2.blackboard().suppression_pressure),
        0.0,
        1.0);

    // Carry weight calculation from equipped loadout + backpack items.
    double weight = 8.4;
    weight += static_cast<double>(hud_state.armor_plates) * 1.4;
    weight += static_cast<double>(hud_state.medkits) * 0.9;
    weight += static_cast<double>(frag_grenades) * 0.55;
    weight += static_cast<double>(smoke_charges) * 0.45;
    for (const auto& item : player_inventory.backpack) {
      weight += 1.8 * static_cast<double>(item.quantity);
    }
    hud_state.carry_weight_kg = std::min(weight, hud_state.max_carry_weight_kg + 12.0);

    // Quick-access hotbar 1..6 with live counts and consumable progress fill.
    hud_state.quick_slots.clear();
    hud_state.quick_slots.reserve(6);
    const double plate_prog =
        player_inventory.using_plate
            ? std::clamp(1.0 - player_inventory.plate_timer_s / kPlateActionDurationS, 0.0, 1.0)
            : 0.0;
    const double med_prog =
        player_inventory.using_medkit
            ? std::clamp(1.0 - player_inventory.medkit_timer_s / kMedkitActionDurationS, 0.0, 1.0)
            : 0.0;
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        1, "BOLT", "bolt_action_rifle_7_62",
        ws.weapon_id == 4u ? static_cast<int>(hud_state.ammo_in_mag) : -1,
        ws.weapon_id == 4u, 0.0});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        2, "CARBINE", "carbine_556",
        ws.weapon_id == 1u ? static_cast<int>(hud_state.ammo_in_mag) : -1,
        ws.weapon_id == 1u, 0.0});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        3, "PISTOL", "pistol_9mm",
        ws.weapon_id == 2u ? static_cast<int>(hud_state.ammo_in_mag) : -1,
        ws.weapon_id == 2u, 0.0});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        4, "PLATE", "armor_plate", static_cast<int>(hud_state.armor_plates),
        player_inventory.using_plate, plate_prog});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        5, "MEDKIT", "medical_box", static_cast<int>(hud_state.medkits),
        player_inventory.using_medkit, med_prog});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        6,
        "SMOKE",
        "smoke_can",
        smoke_charges,
        false,
        smoke_cooldown_s > 0.0 ? std::clamp(1.0 - smoke_cooldown_s / kSmokeCooldownS, 0.0, 1.0)
                               : 0.0});

    // Backpack 5x4 grid cells populated from attachments + loot + consumables with icon keys.
    hud_state.backpack_cells.clear();
    hud_state.backpack_cells.reserve(20);
    for (const auto& item : player_inventory.backpack) {
      std::uint8_t cat = 4;
      switch (item.kind) {
        case shooter::gameplay::LootItemKind::AmmoBox:
          cat = 0;
          break;
        case shooter::gameplay::LootItemKind::ArmorPlate:
          cat = 1;
          break;
        case shooter::gameplay::LootItemKind::Medkit:
          cat = 2;
          break;
        case shooter::gameplay::LootItemKind::Attachment:
          cat = 3;
          break;
        case shooter::gameplay::LootItemKind::ValuableIntel:
        default:
          cat = 4;
          break;
      }
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          item.label,
          lootIconKeyForKind(item.kind, item.subtype),
          item.quantity,
          item.value_credits,
          cat,
          item.subtype,
          false});
    }
    for (const auto& cell : backpack_attachments) {
      if (hud_state.backpack_cells.size() >= 20u) {
        break;
      }
      shooter::render::HudInventoryCell c = cell;
      c.equipped = std::find(
                       player_inventory.primary_attachments.begin(),
                       player_inventory.primary_attachments.end(),
                       static_cast<shooter::gameplay::AttachmentKind>(c.subtype)) !=
                   player_inventory.primary_attachments.end();
      hud_state.backpack_cells.push_back(std::move(c));
    }
    for (const auto& cell : backpack_loot) {
      if (hud_state.backpack_cells.size() >= 20u) {
        break;
      }
      hud_state.backpack_cells.push_back(cell);
    }
    if (hud_state.backpack_cells.size() < 20u && hud_state.armor_plates > 0u) {
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          "ARMOR PLATE",
          "armor_plate",
          static_cast<std::uint16_t>(hud_state.armor_plates),
          150u,
          1u,
          0u,
          false});
    }
    if (hud_state.backpack_cells.size() < 20u && hud_state.medkits > 0u) {
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          "FIELD MEDKIT",
          "medical_box",
          static_cast<std::uint16_t>(hud_state.medkits),
          200u,
          2u,
          0u,
          false});
    }
    if (hud_state.backpack_cells.size() < 20u && smoke_charges > 0) {
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          "SMOKE CHARGE",
          "smoke_can",
          static_cast<std::uint16_t>(smoke_charges),
          80u,
          3u,
          0u,
          false});
    }

    // Squad party frame data: local operator + tactical squadmate.
    hud_state.squad_members.clear();
    const double op_hp_ratio =
        hud_state.max_health > 0.0f ? hud_state.health / hud_state.max_health : 0.0f;
    const double op_ar_ratio =
        hud_state.max_armor > 0.0f ? hud_state.armor / hud_state.max_armor : 0.0f;
    hud_state.squad_members.push_back(shooter::render::HudSquadMember{
        "OP-1 (YOU)",
        static_cast<float>(std::clamp(op_hp_ratio, 0.0, 1.0)),
        static_cast<float>(std::clamp(op_ar_ratio, 0.0, 1.0)),
        0.0,
        ch.alive,
        true});
    const double mate_dist = shooter::distance(local_pos, squadmate_state.position);
    hud_state.squad_members.push_back(shooter::render::HudSquadMember{
        "KESTREL",
        static_cast<float>(std::clamp(static_cast<double>(squadmate_state.health) / 100.0, 0.0, 1.0)),
        static_cast<float>(std::clamp(static_cast<double>(squadmate_state.armor) / 50.0, 0.0, 1.0)),
        mate_dist,
        squadmate_state.alive,
        false});
    // Step 13: the allied AI squadmate ALPHA-2 joins the party frame.
    {
      const auto& ally = squad_contracts.squadmate();
      if (ally.active) {
        hud_state.squad_members.push_back(shooter::render::HudSquadMember{
            ally.alive ? ally.callsign
                       : (ally.callsign + " (DOWN)"),
            static_cast<float>(hud_state.squadmate_hp_ratio),
            static_cast<float>(std::clamp(
                static_cast<double>(ally.health) /
                    std::max(1.0, static_cast<double>(ally.max_health)),
                0.0,
                1.0)),
            shooter::distance(local_pos, ally.position),
            ally.alive,
            false});
      }
    }

    // Radar blips centered on player, rotated into player yaw frame.
    hud_state.radar_blips.clear();
    const double forward_vec_x = -std::sin(static_cast<double>(yaw_rad));
    const double forward_vec_z = -std::cos(static_cast<double>(yaw_rad));
    const double right_vec_x = std::cos(static_cast<double>(yaw_rad));
    const double right_vec_z = -std::sin(static_cast<double>(yaw_rad));
    auto pushRadarBlip = [&](const shooter::Vec3& world_pos,
                             shooter::render::RadarBlipKind kind,
                             const std::string& tag) {
      const shooter::Vec3 d = world_pos - local_pos;
      const double rel_fwd = d.x * forward_vec_x + d.z * forward_vec_z;
      const double rel_right = d.x * right_vec_x + d.z * right_vec_z;
      hud_state.radar_blips.push_back(
          shooter::render::HudRadarBlip{rel_right, rel_fwd, kind, tag});
    };
    pushRadarBlip(squadmate_state.position, shooter::render::RadarBlipKind::Friendly, "MATE");
    // Step 13: ALPHA-2 and the Contract objective anchors join the radar.
    {
      const auto& ally = squad_contracts.squadmate();
      if (ally.active) {
        pushRadarBlip(ally.position, shooter::render::RadarBlipKind::Friendly, "ALPHA-2");
      }
      const auto& contract = squad_contracts.contract();
      switch (contract.stage) {
        case shooter::gameplay::RaidContractStage::FindKeycard:
          pushRadarBlip(contract.keycard_pos,
                        shooter::render::RadarBlipKind::Objective,
                        "KEYCARD");
          break;
        case shooter::gameplay::RaidContractStage::HackTerminal:
          pushRadarBlip(contract.terminal_pos,
                        shooter::render::RadarBlipKind::Objective,
                        "TERMINAL");
          break;
        case shooter::gameplay::RaidContractStage::ExtractRooftop:
          pushRadarBlip(contract.extract_pos,
                        shooter::render::RadarBlipKind::Extraction,
                        "EXTRACT");
          break;
        case shooter::gameplay::RaidContractStage::Inactive:
        case shooter::gameplay::RaidContractStage::Completed:
          break;
      }
    }
    for (const auto& zone : game_modes.captureZones()) {
      pushRadarBlip(zone.position, shooter::render::RadarBlipKind::Objective, zone.label);
    }
    for (const auto& ez : game_modes.extractionZones()) {
      pushRadarBlip(ez.position, shooter::render::RadarBlipKind::Extraction, ez.label);
    }
    for (const auto& drop : loot_registry.drops()) {
      if (!drop.picked_up) {
        pushRadarBlip(drop.position, shooter::render::RadarBlipKind::Loot, drop.item.label);
      }
    }
    for (const auto& ping : squad.pings()) {
      pushRadarBlip(ping.position, shooter::render::RadarBlipKind::Ping, ping.label);
    }
    // Step 18: spotted (or point-blank) wildlife and harvestable carcasses join the
    // radar as their own two blip kinds so the hunter never loses a body.
    for (const auto& animal : wildlife_sys.animals()) {
      const shooter::Vec3 delta{animal.position.x - local_pos.x,
                                0.0,
                                animal.position.z - local_pos.z};
      const double dist = shooter::length(delta);
      if (animal.alive) {
        if (dist > 42.0 || (animal.spotted_s <= 0.0 && dist > 18.0)) {
          continue;
        }
        pushRadarBlip(animal.position,
                      shooter::render::RadarBlipKind::Wildlife,
                      shooter::gameplay::wildlifeKindName(animal.kind));
      } else if (animal.carcass_harvestable && dist <= 55.0) {
        pushRadarBlip(animal.position,
                      shooter::render::RadarBlipKind::Carcass,
                      std::string(shooter::gameplay::wildlifeKindName(animal.kind)) +
                          " CARCASS");
      }
    }
    if (ws_live) {
      std::vector<shooter::net::InterpEntityView> views;
      interpolator.sample(sim_time_s, local_player_id, views);
      if (views.empty()) {
        for (const auto& re : pred.remoteEntities()) {
          if (re.alive) {
            pushRadarBlip(re.position, shooter::render::RadarBlipKind::Hostile, "ENEMY");
          }
        }
      } else {
        for (const auto& v : views) {
          if (v.alive) {
            pushRadarBlip(v.position, shooter::render::RadarBlipKind::Hostile, "ENEMY");
          }
        }
      }
    } else {
      for (const auto& slot : server.players()) {
        if (slot.character.entity_id == local_player_id || !slot.character.alive) {
          continue;
        }
        const auto kind = (slot.character.team_id == 0)
                              ? shooter::render::RadarBlipKind::Friendly
                              : shooter::render::RadarBlipKind::Hostile;
        pushRadarBlip(slot.character.position, kind, slot.is_bot ? "HOSTILE" : "ALLY");
      }
    }

    // Step 8: sync trader offers, mail parcels, respawn options, and zeroing/ammo telemetry.
    syncStep8UiLists();

    // Step 10: developer sandbox telemetry, Enemy ESP projection and X-ray capsules.
    hud_state.dev_panel_open = dev_state.panel_open;
    hud_state.dev_god_mode = dev_state.god_mode;
    hud_state.dev_enemy_esp = dev_state.enemy_esp;
    hud_state.dev_third_person = dev_state.third_person;
    hud_state.dev_orbit_cam = dev_state.free_orbit_cam;
    hud_state.dev_time_scale = dev_state.time_scale;
    hud_state.dev_mount_slot = devMountSlotIndex();
    hud_state.active_anim_label = action_anim.activeActionLabel();
    if (dev_state.god_mode) {
      hud_state.health = 100.0f;
      hud_state.armor = 50.0f;
      hud_state.stamina = 100.0f;
      hud_state.player_dead = false;
    }

    // Step 11: weather, gas mask, hazards, portal culling, gunsmith, and map editor HUD telemetry.
    hud_state.weather_label = weather.presetName();
    hud_state.gas_mask_on = gas_mask.equipped;
    hud_state.gas_mask_filter = std::clamp(gas_mask.filter_ratio, 0.0, 1.0);
    hud_state.hazard_intensity = std::clamp(last_hazard_sample.intensity, 0.0, 1.0);
    hud_state.hazard_label = last_hazard_sample.label;
    hud_state.portal_visible_rooms = portal_visibility.visible_rooms.size();
    hud_state.portal_culled_rooms = portal_visibility.rooms_culled;
    hud_state.gunsmith_inspect_open = gunsmith_inspect.active;
    {
      const shooter::gameplay::GunsmithStatBars gs_bars =
          shooter::gameplay::evaluateGunsmithStats(
              weaponSpecForId(primary_weapon_id), player_inventory.primary_attachments);
      hud_state.gs_damage_norm = gs_bars.damage_norm;
      hud_state.gs_rpm_norm = gs_bars.rpm_norm;
      hud_state.gs_accuracy_norm = gs_bars.accuracy_norm;
      hud_state.gs_control_norm = gs_bars.control_norm;
      hud_state.gs_stealth_norm = gs_bars.stealth_norm;
    }
    hud_state.map_editor_open = map_editor.isEnabled();
    hud_state.map_editor_brush =
        shooter::gameplay::scenarioPropKindName(map_editor.activeBrush());
    hud_state.map_editor_count = map_editor.objectCount();

    // Step 17: biome pill, season chip, snow / low-G readouts, Rift raid counter and
    // the biome footprints painted on the minimap. Reuses the exact player-yaw frame
    // that positions `hud_state.radar_blips` so both layers agree pixel for pixel.
    syncBiomeHudState(local_pos,
                      forward_vec_x,
                      forward_vec_z,
                      right_vec_x,
                      right_vec_z);

    // Step 12: tactical movement, security hardware, Post-FX, acoustics and wetness.
    {
      const shooter::gameplay::TacticalMovementState& tst = tactical_move.state();
      hud_state.lean_amount = std::clamp(tst.lean_amount, -1.0, 1.0);
      hud_state.prone_active = tst.prone_active;
      hud_state.slide_active = tst.sliding;
      hud_state.weapon_mounted = tst.weapon_mounted;
      hud_state.mag_check_text = tst.last_mag_label;
      hud_state.mag_check_alpha = std::clamp(
          mag_check_hold_s > 0.0 ? 1.0 : (1.0 - tst.check_mag_timer_s * 0.4), 0.0, 1.0);
      hud_state.postfx_label = postfx_ctrl.presetName();
      hud_state.acoustic_zone_label = acoustic_zone.label;
      hud_state.surface_wetness = std::clamp(pe_scene.wetness_system.wetness(), 0.0, 1.0);
      hud_state.raid_event_banner = (raid_banner_timer_s > 0.0) ? raid_banner : std::string();
      hud_state.active_cameras = security_events.activeCameraCount();
      hud_state.active_turrets = security_events.activeTurretCount();
      hud_state.custom_glb_name = custom_glb_name;
    }
    if (raid_banner_timer_s > 0.0) {
      raid_banner_timer_s = std::max(0.0, raid_banner_timer_s - dt_s);
    }

    // Step 13: gadgets, replay/killcam, hideout economy, ALPHA-2 orders,
    // Raid Contract objectives, Killhouse trial and LOD chunk streaming.
    {
      const auto& binos = gadgets.binoculars();
      const auto& drone = gadgets.drone();
      const auto& ally = squad_contracts.squadmate();
      const auto& contract = squad_contracts.contract();
      const auto& killhouse = squad_contracts.killhouse();
      const auto& prof = hideout_econ.profile();

      hud_state.drone_active = drone.active;
      hud_state.drone_battery = std::clamp(drone.battery_ratio, 0.0, 1.0);
      hud_state.binoculars_active = binos.active;
      hud_state.binoculars_zoom = binos.zoom_level;
      hud_state.rangefinder_m = binos.measured_distance_m;
      hud_state.rangefinder_tag = binos.target_label;
      // Step 18: a freshly spotted animal outranks the plain range readout so the
      // hunter immediately sees which species the optics just tagged.
      if (wildlife_rangefinder_tag_s > 0.0 && !wildlife_rangefinder_tag.empty()) {
        hud_state.rangefinder_tag = wildlife_rangefinder_tag;
      }
      hud_state.thermal_active = binos.thermal_active;
      hud_state.tripwire_ammo = gadgets.tripwireAmmo();
      hud_state.c4_ammo = gadgets.c4Ammo();
      hud_state.c4_armed = gadgets.hasArmedC4();

      hud_state.replay_active = replay_open && replay_playback.active();
      hud_state.replay_playing = replay_playback.playing();
      hud_state.replay_speed = replay_playback.speed();
      hud_state.replay_progress =
          std::clamp(replay_playback.normalizedProgress(), 0.0, 1.0);
      hud_state.replay_cam_label =
          fs::replay::replayCameraModeName(replay_playback.cameraMode());
      if (hud_state.replay_active) {
        const double rel_t =
            std::max(0.0, replay_playback.currentTime() - replay_timeline.start());
        char time_buf[48];
        std::snprintf(time_buf,
                      sizeof(time_buf),
                      "%02d:%05.2f / %02d:%05.2f",
                      static_cast<int>(rel_t) / 60,
                      std::fmod(rel_t, 60.0),
                      static_cast<int>(replay_timeline.duration()) / 60,
                      std::fmod(replay_timeline.duration(), 60.0));
        hud_state.replay_time_label = time_buf;
        const fs::replay::ReplayMarker* recent =
            replay_timeline.recentMarkerAt(replay_playback.currentTime(), 6.0);
        hud_state.replay_marker_label =
            (recent != nullptr) ? recent->label : std::string();
      } else {
        hud_state.replay_time_label.clear();
        hud_state.replay_marker_label.clear();
      }

      hud_state.commo_rose_open = commo_rose_open;
      hud_state.squadmate_order_label = shooter::gameplay::squadOrderName(ally.order);
      hud_state.squadmate_hp_ratio = static_cast<float>(std::clamp(
          static_cast<double>(ally.health) /
              std::max(1.0, static_cast<double>(ally.max_health)),
          0.0,
          1.0));
      hud_state.contract_objective =
          (contract.stage == shooter::gameplay::RaidContractStage::Inactive)
              ? std::string()
              : squad_contracts.contractObjectiveLabel();
      hud_state.contract_progress =
          std::clamp(squad_contracts.contractProgressRatio(), 0.0, 1.0);
      hud_state.killhouse_active = killhouse.active;
      hud_state.killhouse_timer_s = killhouse.elapsed_s + killhouse.penalty_s;
      hud_state.killhouse_targets_left =
          squad_contracts.remainingKillhouseHostiles();

      hud_state.fighter_level = prof.level;
      hud_state.fighter_xp_ratio = prof.levelProgressRatio();
      hud_state.clan_tag = prof.clan_tag;
      hud_state.scrap_parts = prof.scrap_parts;
      hud_state.electronics_parts = prof.electronics_parts;
      hud_state.lod_loaded_chunks = lod_loaded_chunks;
      hud_state.lod_visible_chunks = lod_visible_chunks;
    }

    // Step 14: tactical cover, auto-peek, bore clearance and blind-fire telemetry.
    {
      const auto& cst = cover_ctrl.state();
      hud_state.cover_active = cst.in_cover;
      hud_state.cover_auto_peeking = cst.auto_peeking;
      hud_state.cover_braced = cst.cover_braced;
      hud_state.blind_fire_active = cst.blind_fire_active;
      hud_state.cover_badge = cst.cover_badge;
      hud_state.cover_prompt = cst.cover_prompt;
      hud_state.bore_blocked = cst.bore_blocked;
      hud_state.weapon_tuck_alpha = cst.weapon_tuck_alpha;
    }

    // Step 15: Optics 2.0, vertical traversal, Optiwand, Squad AI 2.0 and Raid UX.
    {
      const auto& ost = optics_ctrl.state();
      const auto& vst = vertical_ctrl.state();
      hud_state.lpvo_zoom = ost.current_zoom;
      hud_state.canted_sight_active = (ost.canted_alpha > 0.45);
      hud_state.barrel_heat = ost.barrel_heat;
      hud_state.subsonic_ammo = (ammo_type == shooter::gameplay::AmmoType::Subsonic);
      hud_state.reticle_drops.clear();
      for (const auto& tick : ost.reticle_drops) {
        hud_state.reticle_drops.push_back(shooter::render::HudBallisticDropTick{
            tick.distance_m, tick.drop_mrad, tick.is_zero_mark});
      }
      if (vst.mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder) {
        hud_state.vertical_mode = 1;
      } else if (vst.mode == shooter::gameplay::VerticalMoveMode::RidingZipline) {
        hud_state.vertical_mode = 2;
      } else {
        hud_state.vertical_mode = 0;
      }
      hud_state.one_handed_zipline =
          (vst.mode == shooter::gameplay::VerticalMoveMode::RidingZipline) &&
          vst.one_handed_fire_allowed;
      hud_state.optiwand_active =
          (vst.optiwand.mode != shooter::gameplay::OptiwandMode::Inactive);
      hud_state.optiwand_status = vst.optiwand.status_label;
      hud_state.optiwand_tags.clear();
      for (const auto& tag : vst.optiwand.marked_targets) {
        double sx = 0.0;
        double sy = 0.0;
        if (!projectWorldToHud(tag.position, sx, sy)) {
          continue;
        }
        hud_state.optiwand_tags.push_back(shooter::render::HudOptiwandTag{
            sx, sy, tag.label, shooter::distance(local_pos, tag.position), tag.is_gadget});
      }
      hud_state.ai_radio_callout = squad_ai2.latestCalloutText();
      hud_state.lobby_scoreboard_open = online_ux.lobby().overlay_open;
      hud_state.selected_online_mode =
          static_cast<int>(online_ux.lobby().selected_mode);
      hud_state.lobby_room_code = online_ux.lobby().room_code;
      hud_state.scoreboard_rows.clear();
      for (const auto& row : online_ux.scoreboard()) {
        hud_state.scoreboard_rows.push_back(shooter::render::HudScoreboardRow{
            row.callsign,
            row.team_id,
            row.role_tag,
            row.kills,
            row.deaths,
            row.headshots,
            row.ping_ms,
            row.alive,
            row.is_local});
      }
      hud_state.radio_ping_markers.clear();
      for (const auto& ping : online_ux.radioPings()) {
        double sx = 0.0;
        double sy = 0.0;
        if (!projectWorldToHud(ping.position, sx, sy)) {
          continue;
        }
        hud_state.radio_ping_markers.push_back(shooter::render::HudRadioPingMarker{
            sx,
            sy,
            shooter::gameplay::tacticalRadioPingLabel(ping.kind),
            ping.sender_callsign,
            shooter::distance(local_pos, ping.position),
            static_cast<int>(ping.kind)});
      }
    }

    // Step 16: the Bestiary rows are only rebuilt while the codex tab is on screen;
    // the live counters, boss bar and telegraph banner are filled by `stepStep16Mobs`.
    if (hud_state.inventory_open && hud_state.inventory_tab == 7) {
      refreshStep16BestiaryRows();
    }

    // Step 18: the wind / scent compass, hunting bag, venom load and wildlife codex.
    syncWildlifeHudState();

    hud_state.step(dt_s);
    paintHud();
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

    if (ws_client) {
      const bool was_live = isWsLive();
      if (!was_live) {
        ws_client->poll(sim_time_s, bvh, pending_combat_events);
      }
      const bool now_live = isWsLive();
      if (now_live != interp_was_live) {
        interpolator.clear();
        interp_was_live = now_live;
      }
      if (!was_live && now_live) {
        hud_state.pushKillFeed("[ALL] WS: connected " + ws_url);
      } else if (was_live && !now_live) {
        hud_state.pushKillFeed("[ALL] WS: disconnected; fallback to loopback");
        pending_combat_events.clear();
      }
      ws_was_live = now_live;
      if (now_live) {
        ws_ping_timer_s += dt_s;
        if (ws_ping_timer_s >= 0.5) {
          ws_ping_timer_s = 0.0;
          ws_client->sendPing(sim_time_s);
        }
        const auto chat_packets = ws_client->takeChatMessages();
        for (const auto& cmsg : chat_packets) {
          const char* ch_lbl = chatChannelLabelFromEnum(cmsg.channel);
          const std::string sender =
              cmsg.sender_callsign.empty() ? "ALLY" : cmsg.sender_callsign;
          const std::string full_line =
              std::string("[") + ch_lbl + "] " + sender + ": " + cmsg.text;
          if (!last_sent_chat_text.empty() &&
              cmsg.text == last_sent_chat_text &&
              sender == player_callsign &&
              (sim_time_s - last_sent_chat_time_s) < 3.0) {
            last_sent_chat_text.clear();
          } else {
            pushChatLine(full_line);
          }
        }
        const auto world_packets = ws_client->takeWorldEvents();
        for (const auto& wpkt : world_packets) {
          for (const auto& wev : wpkt.events) {
            switch (wev.kind) {
              case shooter::net::WorldSyncEventKind::CrateSearched:
                hud_state.pushKillFeed("[WS] ALLY SEARCHED CRATE #" +
                                       std::to_string(wev.target_id));
                break;
              case shooter::net::WorldSyncEventKind::BarrelDetonated:
                pe_scene.vfx.spawnExplosion(wev.position, 6.5);
                playSfxTone("barrel_boom");
                hud_state.pushKillFeed("[WS] BARREL DETONATED #" +
                                       std::to_string(wev.target_id));
                break;
              case shooter::net::WorldSyncEventKind::RallyBeaconDeployed:
                (void)respawn.registerBeacon(
                    shooter::gameplay::RespawnBeaconKind::SquadRally,
                    "ALLY RALLY",
                    wev.position,
                    wev.team_id,
                    wev.actor_id,
                    10.0,
                    0u);
                hud_state.pushKillFeed("[WS] ALLY RALLY BEACON SYNCED");
                break;
              case shooter::net::WorldSyncEventKind::RespawnRequested:
                hud_state.pushKillFeed("[WS] ALLY REQUESTED RESPAWN");
                break;
              default:
                break;
            }
          }
        }
      }
    }

    // Step 10: Slow-Motion scales how much simulated time each frame accumulates,
    // while keeping the authoritative fixed tick at exactly `kFixedDt`.
    const double scaled_dt = dt_s * std::clamp(dev_state.time_scale, 0.05, 4.0);
    stepOrbitKeys(dt_s);
    stepDevActionAnimation(scaled_dt);

    accum_s += scaled_dt;
    int steps = 0;
    constexpr int kMaxStepsPerFrame = 6;
    while (accum_s >= shooter::kFixedDt && steps < kMaxStepsPerFrame) {
      stepFixedTick();
      accum_s -= shooter::kFixedDt;
      ++steps;
    }
    if (steps == kMaxStepsPerFrame) {
      accum_s = 0.0;
    }

    if (isWsLive()) {
      const shooter::net::PredictedClient& pred = ws_client->predicted();
      const shooter::Vec3 eye_pos{pred.localPredictedState().position.x,
                                  pred.localPredictedState().position.y + 1.62,
                                  pred.localPredictedState().position.z};
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      for (const auto& ev : pending_combat_events) {
        dispatchCombatEvents(ev.shots,
                             ev.tracers,
                             ev.impacts,
                             ev.detonations,
                             eye_pos,
                             fwd);
      }
      pending_combat_events.clear();
      pe_scene.syncFromRemoteEntities(pred, &bvh, show_hitboxes, 0.0, dt_s);
      pe_scene.syncRemotePlayers3P(pred.remoteEntities(), ws_client->localEntityId(), dt_s);
    } else {
      const double rewind_preview_s =
          std::clamp(0.5 * static_cast<double>(emulated_rtt_ms) * 0.001, 0.0, 0.45);
      pe_scene.syncFromWorld(server, client, show_hitboxes, rewind_preview_s, dt_s);
    }

    // Apply attachment-driven ADS FOV scale onto the active camera.
    const shooter::net::PredictedClient& active_pred =
        isWsLive() ? ws_client->predicted() : client;
    const shooter::weapons::WeaponState active_ws = activeLocalWeaponState();
    const double ads_alpha = std::clamp(active_ws.ads_alpha, 0.0, 1.0);
    const bool in_editor_overlay = gunsmith_inspect.active || map_editor.isEnabled();
    const bool has_magnified_lpvo =
        has_scope_4x &&
        (active_ws.weapon_id == 1u || active_ws.weapon_id == 3u ||
         active_ws.weapon_id == 4u || primary_weapon_id == 4u);
    const bool scope_active =
        optics_ctrl.shouldShowScopeOverlay(ads_alpha, has_magnified_lpvo) &&
        !hud_state.inventory_open && !hud_state.player_dead &&
        !dev_state.third_person && !in_editor_overlay &&
        vertical_ctrl.state().optiwand.mode == shooter::gameplay::OptiwandMode::Inactive;
    if (pe_scene.camera && !gadgets.drone().active) {
      constexpr double kBaseFovDeg = 75.0;
      const double fov_deg =
          in_editor_overlay
              ? kBaseFovDeg
              : optics_ctrl.effectiveFovDeg(kBaseFovDeg, ads_alpha, has_magnified_lpvo);
      if (std::abs(pe_scene.camera->fov - fov_deg) > 1e-4) {
        pe_scene.camera->fov = fov_deg;
        pe_scene.camera->updateProjectionMatrix();
      }
    }

    // Step 7: articulated 3D first-person weapon viewmodel + camera recoil punch.
    {
      const shooter::CharacterProxyState& active_ch = active_pred.localPredictedState();
      const double hspeed = std::hypot(active_ch.velocity.x, active_ch.velocity.z);
      const double target_move = std::clamp(hspeed / 6.5, 0.0, 1.0);
      smooth_move_speed_norm =
          smooth_move_speed_norm * 0.82 + target_move * 0.18;
      if (smooth_move_speed_norm > 0.04 && active_ch.grounded) {
        walk_bob_phase += dt_s * (6.5 + 4.5 * smooth_move_speed_norm);
      }
      const std::pair<double, double> look_res = action_map.consumeLookDelta(false);
      vm_lag_x = vm_lag_x * 0.85 + std::clamp(look_res.first * 3.5, -0.06, 0.06) * 0.15;
      vm_lag_y = vm_lag_y * 0.85 + std::clamp(look_res.second * 3.5, -0.06, 0.06) * 0.15;

      shooter::render::WeaponViewmodelState vm{};
      vm.weapon_id = active_ws.weapon_id;
      vm.ads_alpha = ads_alpha;
      vm.bolt_cycle_progress = std::clamp(active_ws.bolt_cycle_progress, 0.0, 1.0);
      if (active_ws.phase == shooter::weapons::WeaponPhase::ReloadingTactical ||
          active_ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty) {
        const shooter::weapons::WeaponSpec& sp = weaponSpecForId(active_ws.weapon_id);
        const double dur = (active_ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty)
                               ? sp.reload_empty_s
                               : sp.reload_tactical_s;
        vm.reload_progress = std::clamp(1.0 - active_ws.phase_timer_s / std::max(0.05, dur), 0.0, 1.0);
      }
      if (active_ws.phase == shooter::weapons::WeaponPhase::ClearingJam) {
        const shooter::weapons::WeaponSpec& sp = weaponSpecForId(active_ws.weapon_id);
        vm.jam_clear_progress =
            std::clamp(1.0 - active_ws.phase_timer_s / std::max(0.05, sp.jam_clear_time_s), 0.0, 1.0);
      }
      vm.walk_bob_phase = walk_bob_phase;
      vm.move_speed_norm = smooth_move_speed_norm;
      vm.sway_yaw_rad = active_ws.sway_yaw_rad;
      vm.sway_pitch_rad = active_ws.sway_pitch_rad;
      vm.look_lag_x = vm_lag_x;
      vm.look_lag_y = vm_lag_y;
      vm.trigger_pulled = (active_ws.phase == shooter::weapons::WeaponPhase::Cycling);
      vm.has_round_in_chamber = active_ws.round_in_chamber || active_ws.ammo_in_mag > 0u;
      vm.has_scope_4x = has_scope_4x;
      vm.has_red_dot = has_red_dot;
      vm.has_suppressor = has_suppressor;
      vm.has_vertical_grip = has_vertical_grip;
      vm.has_ext_mag = has_ext_mag;
      vm.has_laser_sight = has_laser_sight;
      vm.laser_enabled = laser_enabled;
      {
        const shooter::Vec3 eye_laser{
            active_ch.position.x, active_ch.position.y + 1.62, active_ch.position.z};
        const shooter::Vec3 aim_laser = shooter::lookDirection(
            static_cast<double>(active_pred.localPredictedState().yaw_rad),
            static_cast<double>(active_pred.localPredictedState().pitch_rad) +
                zeroing_pitch_offset_rad);
        shooter::RayQuery lq{};
        lq.origin = eye_laser;
        lq.dir = aim_laser;
        lq.t_min = 0.2;
        lq.t_max = 80.0;
        const shooter::RayHit lhit = bvh.raycast(lq);
        vm.laser_beam_length_m = lhit.hit ? std::clamp(lhit.t, 0.3, 80.0) : 60.0;
      }
      // Step 12: leaning off a parapet or bracing on it visibly steadies the gun.
      // Step 14: cover bracing (-65% sway / -60% recoil) and blind-fire/tuck drive the weapon rig.
      const double eff_recoil_mult = std::min(
          tactical_move.state().mount_recoil_mult, cover_ctrl.state().recoil_mult);
      {
        const shooter::gameplay::TacticalMovementState& tst = tactical_move.state();
        const shooter::gameplay::CoverApertureCombatState& cst = cover_ctrl.state();
        const double eff_sway_mult = std::min(tst.mount_sway_mult, cst.sway_mult);
        vm.sway_yaw_rad *= eff_sway_mult;
        vm.sway_pitch_rad *= eff_sway_mult;
        vm.look_lag_x *= eff_sway_mult;
        vm.look_lag_y *= eff_sway_mult;
        vm.wall_tuck_alpha = cst.weapon_tuck_alpha;
        vm.blind_fire_active = cst.blind_fire_active;
        vm.blind_fire_side = cst.blind_fire_side;
        vm.cover_braced = cst.cover_braced;
        if (tst.sliding) {
          vm.move_speed_norm = std::max(vm.move_speed_norm, 0.85);
        }
      }
      // Step 15: canted RDS roll, thermal barrel heat (+ mirage sway), one-handed zipline ride.
      vm.canted_alpha = optics_ctrl.state().canted_alpha;
      vm.barrel_heat = optics_ctrl.state().barrel_heat;
      vm.one_handed_ride =
          (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::RidingZipline);
      if (optics_ctrl.state().mirage_sway_mult > 1.001) {
        vm.sway_yaw_rad *= optics_ctrl.state().mirage_sway_mult;
        vm.sway_pitch_rad *= optics_ctrl.state().mirage_sway_mult;
      }
      vm.in_safe_zone = hud_state.in_safe_zone;
      vm.gunsmith_inspect = gunsmith_inspect.active;
      vm.inspect_yaw_rad = gunsmith_inspect.orbit_yaw_rad;
      vm.inspect_pitch_rad = gunsmith_inspect.orbit_pitch_rad;
      vm.inspect_zoom = gunsmith_inspect.zoom;
      vm.floor_y_m = active_ch.position.y;
      vm.hide_for_scope_overlay =
          scope_active || replay_open ||
          (!gunsmith_inspect.active && dev_state.third_person);
      // Step 13: the FPV drone and the binocular rangefinder take over the view,
      // so the hip weapon drops out of frame while either is live.
      vm.hide_for_scope_overlay =
          vm.hide_for_scope_overlay || gadgets.drone().active ||
          gadgets.binoculars().active ||
          (vertical_ctrl.state().optiwand.mode != shooter::gameplay::OptiwandMode::Inactive);

      if (pe_scene.camera) {
        if (gunsmith_inspect.active) {
          // Step 11: fixed first-person workbench camera with floating 360-degree weapon.
          pe_scene.camera->rotation.order(fs::Euler::YXZ);
          pe_scene.camera->rotation.set(0.04, static_cast<double>(active_pred.localPredictedState().yaw_rad), 0.0);
          pe_scene.camera->updateMatrixWorld(true);
          weapon_viewmodel.update(*pe_scene.camera, vm, dt_s);
          shooter::render::ThirdPersonPoseInput tp{};
          tp.visible = false;
          tp.position = active_ch.position;
          tp.yaw_rad = static_cast<double>(yaw_rad);
          tp.carried_weapons = mount_loadout.entries();
          third_person_rig.update(tp, dt_s);
        } else if (dev_state.third_person) {
          // Step 10: over-the-shoulder / 360-degree free-orbit inspection camera.
          const shooter::render::ThirdPersonCameraPose pose =
              shooter::render::computeThirdPersonCamera(
                  active_ch.position,
                  static_cast<double>(yaw_rad),
                  static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad,
                  dev_state,
                  bvh);
          pe_scene.camera->position.set(pose.eye.x, pose.eye.y, pose.eye.z);
          pe_scene.camera->rotation.order(fs::Euler::YXZ);
          pe_scene.camera->lookAt(pose.look_at.x, pose.look_at.y, pose.look_at.z);
          pe_scene.camera->updateMatrixWorld(true);
          weapon_viewmodel.update(*pe_scene.camera, vm, dt_s);

          shooter::render::ThirdPersonPoseInput tp{};
          tp.position = active_ch.position;
          tp.yaw_rad = static_cast<double>(yaw_rad);
          tp.pitch_rad = static_cast<double>(pitch_rad);
          tp.horiz_speed_mps = hspeed;
          tp.walk_phase_rad = walk_bob_phase;
          tp.stance = active_ch.stance;
          tp.grounded = active_ch.grounded;
          tp.aiming_ads = ads_alpha >= 0.5;
          tp.visible = true;
          tp.action_anim = action_anim.state();
          // Step 12: lean, slide and bipod flags drive the articulated rig pose.
          // Step 14: cover blind-fire and sill peek feed the 3P pose.
          const shooter::gameplay::CoverApertureCombatState& cst = cover_ctrl.state();
          tp.lean_amount = tactical_move.state().lean_amount;
          tp.sliding = tactical_move.state().sliding;
          tp.weapon_mounted = tactical_move.state().weapon_mounted;
          tp.blind_fire_active = cst.blind_fire_active;
          tp.blind_fire_side = cst.blind_fire_side;
          tp.cover_peek_y_m = cst.peek_eye_offset.y;
          tp.canted_sight = optics_ctrl.state().canted_alpha > 0.45;
          tp.on_ladder =
              (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder);
          tp.on_zipline =
              (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::RidingZipline);
          tp.flashlight_on = flashlight_on;
          tp.laser_on = laser_enabled;
          tp.scoping_glint = optics_ctrl.shouldShowScopeOverlay(ads_alpha, has_magnified_lpvo);
          tp.carried_weapons = mount_loadout.entries();
          third_person_rig.update(tp, dt_s);
          third_person_sync_timer_s -= dt_s;
          if (third_person_sync_timer_s <= 0.0) {
            third_person_sync_timer_s = 0.25;
            third_person_rig.syncGroundWeapons(ground_weapons, sim_time_s);
          }
        } else {
          // Step 12: lean adds a lateral eye offset plus a camera Dutch roll.
          // Step 14: cover auto-peek adds sill lift / corner shift and lean roll.
          const shooter::gameplay::TacticalMovementState& tst = tactical_move.state();
          const shooter::gameplay::CoverApertureCombatState& cst = cover_ctrl.state();
          pe_scene.camera->rotation.order(fs::Euler::YXZ);
          pe_scene.camera->rotation.set(
              static_cast<double>(active_pred.localPredictedState().pitch_rad) +
                  zeroing_pitch_offset_rad + blind_fire_kick_rad_,
              static_cast<double>(active_pred.localPredictedState().yaw_rad),
              fp_cam_roll_rad + tst.lean_roll_rad + cst.peek_lean_roll_rad);
          if (fp_cam_dip_m != 0.0) {
            pe_scene.camera->position.y += fp_cam_dip_m;
          }
          if (std::abs(tst.lean_eye_offset.x) > 1e-5 ||
              std::abs(tst.lean_eye_offset.y) > 1e-5 ||
              std::abs(tst.lean_eye_offset.z) > 1e-5) {
            pe_scene.camera->position.x += static_cast<double>(tst.lean_eye_offset.x);
            pe_scene.camera->position.y += static_cast<double>(tst.lean_eye_offset.y);
            pe_scene.camera->position.z += static_cast<double>(tst.lean_eye_offset.z);
          }
          if (std::abs(cst.peek_eye_offset.x) > 1e-5 ||
              std::abs(cst.peek_eye_offset.y) > 1e-5 ||
              std::abs(cst.peek_eye_offset.z) > 1e-5) {
            pe_scene.camera->position.x += static_cast<double>(cst.peek_eye_offset.x);
            pe_scene.camera->position.y += static_cast<double>(cst.peek_eye_offset.y);
            pe_scene.camera->position.z += static_cast<double>(cst.peek_eye_offset.z);
          }
          pe_scene.camera->updateMatrixWorld(true);
          weapon_viewmodel.update(*pe_scene.camera, vm, dt_s);
          shooter::render::ThirdPersonPoseInput tp{};
          tp.visible = false;
          tp.position = active_ch.position;
          tp.yaw_rad = static_cast<double>(yaw_rad);
          tp.blind_fire_active = cst.blind_fire_active;
          tp.blind_fire_side = cst.blind_fire_side;
          tp.cover_peek_y_m = cst.peek_eye_offset.y;
          tp.canted_sight = optics_ctrl.state().canted_alpha > 0.45;
          tp.on_ladder =
              (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::ClimbingLadder);
          tp.on_zipline =
              (vertical_ctrl.state().mode == shooter::gameplay::VerticalMoveMode::RidingZipline);
          tp.flashlight_on = flashlight_on;
          tp.laser_on = laser_enabled;
          tp.scoping_glint = optics_ctrl.shouldShowScopeOverlay(ads_alpha, has_magnified_lpvo);
          tp.carried_weapons = mount_loadout.entries();
          third_person_rig.update(tp, dt_s);
        }
        blind_fire_kick_rad_ *= std::exp(-11.0 * dt_s);
        const double punch_p =
            weapon_viewmodel.cameraPunchPitchRad() * eff_recoil_mult + blind_fire_kick_rad_;
        const double punch_r =
            weapon_viewmodel.cameraPunchRollRad() * eff_recoil_mult +
            (cover_ctrl.state().blind_fire_active ? -0.06 : 0.0);
        if (!dev_state.third_person &&
            (std::abs(punch_p) > 1e-5 || std::abs(punch_r) > 1e-5)) {
          double rx = pe_scene.camera->rotation.x;
          double ry = pe_scene.camera->rotation.y;
          double rz = pe_scene.camera->rotation.z;
          pe_scene.camera->rotation.set(rx + punch_p, ry, rz + punch_r);
          pe_scene.camera->updateMatrixWorld(true);
        }
      }
    }

    // Step 13: an airborne FPV drone or raised binoculars take the live camera so
    // the pilot / spotter actually sees from the gadget instead of the operator.
    if (pe_scene.camera && !replay_open) {
      if (gadgets.drone().active) {
        const auto& drone = gadgets.drone();
        pe_scene.camera->position.set(drone.position.x, drone.position.y, drone.position.z);
        pe_scene.camera->rotation.order(fs::Euler::YXZ);
        pe_scene.camera->rotation.set(
            std::clamp(drone.pitch_rad, -1.45, 1.45), drone.yaw_rad, 0.0);
        // Wide action-cam FOV so the downlink reads like a real FPV feed.
        if (std::abs(pe_scene.camera->fov - 88.0) > 1e-4) {
          pe_scene.camera->fov = 88.0;
          pe_scene.camera->updateProjectionMatrix();
        }
        pe_scene.camera->updateMatrixWorld(true);
      } else if (gadgets.binoculars().active) {
        const auto& binos = gadgets.binoculars();
        const double zoom = std::clamp(binos.zoom_level, 1.0, 8.0);
        constexpr double kBaseFovDeg = 75.0;
        const double bin_fov = std::clamp(kBaseFovDeg / zoom, 6.0, 75.0);
        if (std::abs(pe_scene.camera->fov - bin_fov) > 1e-4) {
          pe_scene.camera->fov = bin_fov;
          pe_scene.camera->updateProjectionMatrix();
        }
        pe_scene.camera->rotation.order(fs::Euler::YXZ);
        pe_scene.camera->rotation.set(
            static_cast<double>(pitch_rad) + zeroing_pitch_offset_rad,
            static_cast<double>(yaw_rad),
            0.0);
        pe_scene.camera->updateMatrixWorld(true);
      } else if (vertical_ctrl.state().optiwand.mode != shooter::gameplay::OptiwandMode::Inactive) {
        // Step 15: Optiwand / Snake Cam lays low or peeks around the corner.
        const auto& wand = vertical_ctrl.state().optiwand;
        pe_scene.camera->position.set(wand.camera_eye.x, wand.camera_eye.y, wand.camera_eye.z);
        pe_scene.camera->rotation.order(fs::Euler::YXZ);
        pe_scene.camera->rotation.set(
            std::clamp(wand.camera_pitch_rad, -1.2, 1.2),
            wand.camera_yaw_rad,
            0.0);
        if (std::abs(pe_scene.camera->fov - 74.0) > 1e-4) {
          pe_scene.camera->fov = 74.0;
          pe_scene.camera->updateProjectionMatrix();
        }
        pe_scene.camera->updateMatrixWorld(true);
      }
    }

    // Step 8/11: Day/Night Sky Dome, Dynamic Weather, Portal Culling, Interactive World & Flashlight.
    {
      const shooter::gameplay::CoverApertureCombatState& cst = cover_ctrl.state();
      const shooter::Vec3 active_eye{
          pe_scene.camera ? pe_scene.camera->position.x : localEyePos().x,
          pe_scene.camera ? pe_scene.camera->position.y : localEyePos().y,
          pe_scene.camera ? pe_scene.camera->position.z : localEyePos().z};
      pe_scene.syncTacticalWindows(cover_ctrl.windows());
      pe_scene.syncCoverDebugLines(cst, active_eye, show_hitboxes || dev_state.panel_open);
    }
    if (pe_scene.camera && pe_scene.scene) {
      const shooter::CharacterProxyState& latest_ch = active_pred.localPredictedState();
      const fs::Vector3 player_pos_vec3(
          static_cast<float>(latest_ch.position.x),
          static_cast<float>(latest_ch.position.y),
          static_cast<float>(latest_ch.position.z));
      if (!is_dungeon_map) {
        day_night.follow(*pe_scene.camera, player_pos_vec3);

        // Step 11: update dynamic weather, fog modulation, rain streaks, lightning & thunder.
        weather_audio = fs::env::WeatherAudioEvent{};
        weather.update(scaled_dt, *pe_scene.camera, &day_night, &weather_audio);
      }
      if (weather_audio.thunder_now) {
        if (audio && audio->initialized() && audio->hasClip("sfx_thunder_boom")) {
          fs::audio::SpatialSourceParams th{};
          th.position = fs::Vector3(player_pos_vec3.x + 25.0f,
                                    player_pos_vec3.y + 32.0f,
                                    player_pos_vec3.z - 20.0f);
          th.gain = std::clamp(0.65 + 0.40 * weather_audio.intensity, 0.35, 1.0);
          th.refDistance = 40.0;
          th.maxDistance = 600.0;
          th.enableDoppler = false;
          audio->playClip3D("sfx_thunder_boom", th);
        }
        hud_state.pushKillFeed("[WEATHER] THUNDERSTRIKE");
      }

      const fs::Vector3 eye(
          static_cast<float>(pe_scene.camera->position.x),
          static_cast<float>(pe_scene.camera->position.y),
          static_cast<float>(pe_scene.camera->position.z));
      const shooter::Vec3 cam_fwd =
          shooter::lookDirection(
              static_cast<double>(latest_ch.yaw_rad),
              static_cast<double>(latest_ch.pitch_rad) + zeroing_pitch_offset_rad);
      const fs::Vector3 fwd(
          static_cast<float>(cam_fwd.x),
          static_cast<float>(cam_fwd.y),
          static_cast<float>(cam_fwd.z));
      flashlight.update(eye, fwd, day_night.darkness());

      // Step 11: advance interactive doors/portals, dim unpowered floor lights, evaluate portal culling.
      interactive_world.step(scaled_dt, &portal_culler);
      applyFloorPowerLighting();
      const double cam_fov_rad =
          std::clamp(pe_scene.camera->fov, 5.0, 175.0) * kPi / 180.0;
      const double cam_aspect =
          (pe_scene.camera->aspect > 0.1) ? pe_scene.camera->aspect : 1.7778;
      portal_visibility = portal_culler.evaluateVisibility(eye, fwd, cam_fov_rad, cam_aspect);

      // Step 12: classify the live acoustic zone (concrete garage vs open rooftop),
      // trigger surface-aware footsteps, and advance PBR rain-wetness sheen.
      const shooter::Vec3 ear_pos{latest_ch.position.x,
                                  latest_ch.position.y + 1.62,
                                  latest_ch.position.z};
      updateAcousticZone(ear_pos);
      stepFootstepAudio(latest_ch, scaled_dt);
      pe_scene.updateSurfaceWetness(scaled_dt, weather.rainIntensity());
    }
    pe_scene.syncInteractiveWorld(interactive_world, sim_time_s);
    // Step 12: power-linked CCTV cameras, auto turrets, airdrop and boss raid events.
    stepSecurityAndEvents(dt_s);

    // Step 17: season palettes, biome atmosphere blend, EMP/portal/spore prop state,
    // overhead energy arcs and the seismic Rift shockwave rings.
    if (is_biome_world_map) {
      const shooter::Vec3 biome_focus = currentLocalPlayerPos();
      pe_scene.syncBiomesAndSeason(biome_world,
                                   last_biome_tick,
                                   biome_focus,
                                   sim_time_s,
                                   scaled_dt,
                                   &day_night);
    }

    // Step 13: 3D FPV drone, tripwires, C4 packs and shootable ceiling lights.
    // The drone's own carbon body and lens are hidden while it feeds the camera,
    // so the FPV downlink is never blocked by the airframe itself.
    const bool hide_drone_mesh = (gadgets.drone().active && !replay_open);
    pe_scene.syncGadgetsAndLights(gadgets, sim_time_s, /*hide_drone_mesh=*/hide_drone_mesh);
    // Step 13: 3D ALPHA-2 rig, hackable terminal and Killhouse plate course.
    pe_scene.syncSquadAndContracts(squad_contracts, sim_time_s, dt_s);

    // Step 13: distance-hysteresis LOD streaming around the live viewer.
    {
      const shooter::Vec3 lod_viewer =
          isWsLive() ? ws_client->predicted().localPredictedState().position
                     : currentLocalPlayerPos();
      const fs::spatial::LodStreamStepResult lod_step =
          pe_scene.updateLodStreaming(lod_viewer, sim_time_s);
      lod_loaded_chunks = lod_step.loaded_count;
      lod_visible_chunks = lod_step.high_count + lod_step.med_count +
                           lod_step.low_count;
    }

    // Step 13: an open replay owns the camera, entities and replay tracers.
    if (replay_open && replay_playback.active()) {
      replay_playback.advance(scaled_dt);
      if (replay_playback.cameraMode() == fs::replay::ReplayCameraMode::FreeCam) {
        const double fwd_axis = action_map.isDown("move_forward") ? 1.0 : 0.0;
        const double back_axis = action_map.isDown("move_back") ? 1.0 : 0.0;
        const double right_axis = action_map.isDown("move_right") ? 1.0 : 0.0;
        const double left_axis = action_map.isDown("move_left") ? 1.0 : 0.0;
        const double up_axis = (action_map.isDown("jump") ? 1.0 : 0.0) -
                               (action_map.isDown("crouch") ? 1.0 : 0.0);
        replay_playback.moveFreeCam(fwd_axis - back_axis,
                                    right_axis - left_axis,
                                    up_axis,
                                    scaled_dt,
                                    12.0);
      }
      pe_scene.syncFromReplayPlayback(replay_playback, dt_s);
    }

    // Smooth squadmate patrol and squad coordinator member sync.
    squadmate_patrol_phase += dt_s * 0.65;
    const shooter::Vec3 mate_base = player_spawn_pos + shooter::Vec3{3.6, 0.0, -3.0};
    squadmate_state.entity_id = squadmate_entity_id;
    squadmate_state.team_id = 0;
    squadmate_state.alive = true;
    squadmate_state.health = 100.0f;
    squadmate_state.armor = 50.0f;
    squadmate_state.position = {
        mate_base.x + std::sin(squadmate_patrol_phase) * 2.2,
        mate_base.y,
        mate_base.z + std::cos(squadmate_patrol_phase * 0.7) * 1.6,
    };
    const shooter::Vec3 squad_viewer_pos =
        isWsLive()
            ? ws_client->predicted().localPredictedState().position
            : (server.findPlayer(local_player_id)
                   ? server.findPlayer(local_player_id)->character.position
                   : player_spawn_pos);
    squad.updateMemberFromState(squadmate_state, squad_viewer_pos);

    pe_scene.syncObjectivesAndLoot(game_modes, loot_registry, sim_time_s);
    if (!is_dungeon_map) {
      pe_scene.syncStep7WorldEffects(director, squad, tactical, sim_time_s);
      pe_scene.syncSafeZoneNpcs(npc_registry, sim_time_s);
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

    if (pe_scene.scene && pe_scene.camera) {
      // Step 10: refresh Enemy ESP X-ray capsules and projected markers for this frame.
      updateDevEnemyEsp();
      // Step 12: the Post-FX controller drives `renderer.lighting` tiers (CLASSIC /
      // GI+BLOOM / ULTRA+FXAA) plus ACES exposure from weather, suppression and blast
      // concussion, and the HDR GI pipeline renders the frame with the live sun rig.
      fs::env::PostFxFrameParams fx{};
      fx.dt_s = dt_s;
      fx.base_exposure = 0.85;
      fx.suppression_alpha = std::clamp(
          tactical.suppressionAlpha() + hud_state.suppression_alpha * 0.5, 0.0, 1.0);
      fx.concussion_alpha = std::clamp(tactical.flashAlpha(), 0.0, 1.0);
      fx.lightning_flash = std::clamp(weather.lightningFlashAlpha(), 0.0, 1.0);
      fx.rain_wetness = std::clamp(pe_scene.wetness_system.wetness(), 0.0, 1.0);
      fx.nvg_active = nvg_enabled;
      postfx_ctrl.applyToRenderer(renderer, fx);
      renderer.toneMappingExposure = postfx_ctrl.effectiveExposure();

      fs::Vector3 sun_dir(0.0, 1.0, 0.0);
      fs::Color sun_color(1.0, 1.0, 1.0);
      double sun_intensity = 1.0;
      if (day_night.sun) {
        const double elev = day_night.sunElevationDeg() * kPi / 180.0;
        const double azim = day_night.sunAzimuthDeg() * kPi / 180.0;
        sun_dir.set(std::cos(elev) * std::sin(azim),
                    std::sin(elev),
                    std::cos(elev) * std::cos(azim));
        sun_color = day_night.sun->color;
        sun_intensity = day_night.sun->intensity;
      }
      gi_pipeline.render(
          renderer, *pe_scene.scene, *pe_scene.camera, sun_dir, sun_color, sun_intensity);
    }

    updateHudState(dt_s);

    fs::plat::requestAnimationFrame([this](double next_ms) { onFrame(next_ms); });
  }

  bool init() {
    const int init_w = std::max(1, fs::plat::innerWidth());
    const int init_h = std::max(1, fs::plat::innerHeight());

    canvas = fs::dom::getElementById("canvas");
    if (!canvas) {
      canvas = fs::dom::el("canvas");
      canvas.id("canvas");
      fs::dom::body().append(canvas);
    }

    hud_el = fs::dom::getElementById("hud");
    if (hud_el) {
      hud_canvas = fs::Canvas(hud_el);
    }

    if (!fs::plat::gl::createContext("canvas", init_w, init_h)) {
      setBootStatus("WebGL 2 context creation failed. Please use a WebGL 2 capable browser.");
      fs::plat::error("[shooter_web] WebGL 2 context creation failed");
      return false;
    }

    if (!renderer.init()) {
      setBootStatus("Progressive Engine renderer initialization failed.");
      fs::plat::error("[shooter_web] Renderer::init() failed");
      return false;
    }

    // Match DriveSim's ACES Filmic exposure and shadow map cadence for DayNightSky.
    renderer.toneMapping = true;
    renderer.toneMappingExposure = 0.85;
    renderer.shadowMap.enabled = true;
    renderer.shadowMap.every = 2;

    renderer.setPixelRatio(std::clamp(fs::plat::devicePixelRatio(), 1.0, 2.0));
    resizeRenderer();

    auto audio_engine = std::make_unique<fs::audio::SpatialAudioEngine>();
    if (audio_engine->init()) {
      audio_engine->registerDefaultCombatClips();
      audio = std::move(audio_engine);
      setupSuppressedAudioClip();
      registerProceduralSfxClips();
    } else {
      fs::plat::warn("[shooter_web] SpatialAudioEngine unavailable; running silent");
    }

    // Parse query string: ?connect=ws://...&map=dungeon|world|biomes|baunatal|parkhaus|range
    //&mode=domination|extraction&time=dawn|noon|dusk|night&season=spring|summer|autumn|winter&floor=1..5
    const std::string search = fs::plat::locationSearch();
    const std::string map_param = toLowerAscii(extractQueryParam(search, "map"));
    const std::string mode_param = toLowerAscii(extractQueryParam(search, "mode"));
    const std::string time_param = extractQueryParam(search, "time");
    const std::string season_param = toLowerAscii(extractQueryParam(search, "season"));
    const std::string dungeon_param = toLowerAscii(extractQueryParam(search, "dungeon"));
    const std::string floor_param = extractQueryParam(search, "floor");
    const std::string tier_param = toLowerAscii(extractQueryParam(search, "tier"));
    ws_url = extractQueryParam(search, "connect");
    is_baunatal_map = (map_param == "baunatal");
    const bool world_map_param = (map_param == "world" || map_param == "biomes");
    const bool dungeon_map_param = (map_param == "dungeon");
    is_parkhaus_map = (map_param == "parkhaus" || is_baunatal_map);
    map_label = is_baunatal_map ? "BAUNATAL ZOB"
                                : (is_parkhaus_map
                                       ? "PARKHAUS 4F"
                                       : (world_map_param
                                              ? "WORLD BIOMES & RIFT"
                                              : (dungeon_map_param ? "PROVING DUNGEON"
                                                                   : "RANGE")));
    const bool start_extraction = (mode_param == "extraction");
    current_time_preset = timePresetFromParam(time_param);

    shooter::ArenaGeometrySpec range_spec{};
    shooter::Vec3 spawn_pos{0.0, 0.0, 18.0};
    shooter::spatial::ParkhausArenaInfo* parkhaus_info_ptr = nullptr;
    shooter::spatial::ParkhausArenaInfo parkhaus_info{};

    if (dungeon_map_param) {
      std::uint32_t start_floor = 1u;
      if (!floor_param.empty()) {
        const int parsed = std::atoi(floor_param.c_str());
        if (parsed >= 1 && parsed <= 8) {
          start_floor = static_cast<std::uint32_t>(parsed);
        }
      }
      auto tier = shooter::gameplay::DungeonDifficultyTier::Normal;
      if (tier_param == "hard") {
        tier = shooter::gameplay::DungeonDifficultyTier::Hard;
      } else if (tier_param == "surge" || tier_param == "anomaly_surge") {
        tier = shooter::gameplay::DungeonDifficultyTier::AnomalySurge;
      }
      range_spec = setupDungeonMap(dungeon_param, start_floor, tier);
      spawn_pos = range_spec.player_spawn_pos;
    } else if (world_map_param) {
      setupBiomeWorldMap();
      applyInitialBiomeSeason(season_param);
      spawn_pos = biome_world.villageSpawnPos();
      populateGameplayForWorld();
      range_spec.player_spawn_pos = spawn_pos;
      range_spec.arena_half_extent_m = 120.0;
      range_spec.bvh_triangle_count = bvh.triangles().size();
      // Step 17: patrol anchors keep the Step-7 bots inside the open geography.
      range_spec.bot_patrol_20m_a = {-8.0, 0.0, 56.0};
      range_spec.bot_patrol_20m_b = {8.0, 0.0, 56.0};
      range_spec.bot_patrol_40m_a = {-48.0, 0.0, 58.0};
      range_spec.bot_patrol_40m_b = {-40.0, 0.0, 58.0};
      range_spec.bot_patrol_65m_a = {-64.0, 0.0, -50.0};
      range_spec.bot_patrol_65m_b = {-72.0, 0.0, -56.0};
    } else if (is_parkhaus_map) {
      parkhaus_info = shooter::spatial::buildParkhausArena(bvh, &pe_scene);
      parkhaus_info_ptr = &parkhaus_info;
      spawn_pos = parkhaus_info.player_spawn;
      fs::plat::log("[shooter_web] parkhaus arena ready: glb_bytes=" +
                    std::to_string(parkhaus_info.glb_byte_size) +
                    " bvh_tris=" + std::to_string(parkhaus_info.bvh_triangle_count) +
                    " static_meshes=" + std::to_string(parkhaus_info.static_mesh_count));
      populateGameplayForParkhaus(parkhaus_info);
      range_spec.player_spawn_pos = spawn_pos;
    } else {
      range_spec = shooter::buildMultiStoryRangeArena(bvh, &pe_scene, "");
      spawn_pos = range_spec.player_spawn_pos;
      fs::plat::log("[shooter_web] range arena ready: bvh_tris=" +
                    std::to_string(range_spec.bvh_triangle_count) +
                    " static_meshes=" +
                    std::to_string(range_spec.pe_static_mesh_count));
      populateGameplayForRange();
    }

    server.setWorldBvh(&bvh);
    server.setImpactBallistics(&ballistics_adapter);
    server.setCharacterProxy(&body_rig_adapter);
    server.setLagCompensationEnabled(true);

    local_player_id = server.spawnPlayer(spawn_pos, 0);
    if (is_dungeon_map) {
      // Dungeon floors populate their own sculpted hero/mob waves; skip outdoor range target bots.
    } else if (parkhaus_info_ptr != nullptr && !parkhaus_info_ptr->bot_spawns.empty()) {
      const auto& spawns = parkhaus_info_ptr->bot_spawns;
      for (std::size_t i = 0; i < spawns.size() && i < 6; ++i) {
        const shooter::Vec3& p = spawns[i];
        const double dir_x = (i % 2 == 0) ? 1.0 : -1.0;
        const shooter::Vec3 a{p.x - 4.0 * dir_x, p.y, p.z};
        const shooter::Vec3 b{p.x + 4.0 * dir_x, p.y, p.z};
        server.spawnPatrolBot(a, b, 3.2 + 0.4 * static_cast<double>(i % 3), 1);
      }
    } else {
      server.spawnPatrolBot(range_spec.bot_patrol_20m_a, range_spec.bot_patrol_20m_b, 3.2, 1);
      server.spawnPatrolBot(range_spec.bot_patrol_40m_a, range_spec.bot_patrol_40m_b, 4.0, 1);
      server.spawnPatrolBot(range_spec.bot_patrol_65m_a, range_spec.bot_patrol_65m_b, 4.8, 1);
    }

    client.init(local_player_id, spawn_pos);
    configureNetworkLatency(0);
    initALife(range_spec);

    // Step 7: initialize articulated 3D weapon viewmodel rig.
    weapon_viewmodel.init(pe_scene.scene);

    // Default starter primary weapon = Poly Haven Bolt-Action 7.62x54R (slot 1).
    primary_weapon_id = 4u;
    if (auto* slot0 = findLocalServerSlotMut()) {
      slot0->primary_weapon = shooter::weapons::makeInitialWeaponState(
          shooter::weapons::presetBoltRifle762(), 60);
      slot0->secondary_weapon = shooter::weapons::makeInitialWeaponState(
          shooter::weapons::presetPistol9mm(), 60);
      slot0->active_slot = 0;
    }

    // Initialize Step 4 / Step 5 / Step 6 / Step 7 gameplay, stash, and tactical state.
    player_spawn_pos = spawn_pos;
    player_inventory.grantDefaultKit();
    configureGameMode(start_extraction);
    configureActionMap();
    attachment_loadout_index = 0;
    player_inventory.primary_attachments.clear();
    backpack_attachments = {
        shooter::render::HudInventoryCell{
            "SCOPE 4X", "scope_4x", 1u, 450u, 3u,
            static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::Scope4x), false},
        shooter::render::HudInventoryCell{
            "SUPPRESSOR", "suppressor", 1u, 500u, 3u,
            static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::Suppressor), false},
        shooter::render::HudInventoryCell{
            "VERT GRIP", "vertical_grip", 1u, 220u, 3u,
            static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::VerticalGrip), false},
        shooter::render::HudInventoryCell{
            "RED DOT", "red_dot", 1u, 260u, 3u,
            static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::RedDotOptic), false},
        shooter::render::HudInventoryCell{
            "EXT MAG", "ext_mag", 1u, 300u, 3u,
            static_cast<std::uint16_t>(shooter::gameplay::AttachmentKind::ExtendedMag), false},
    };
    backpack_loot.clear();
    for (const auto& item : player_inventory.backpack) {
      backpack_loot.push_back(shooter::render::HudInventoryCell{
          item.label,
          lootIconKeyForKind(item.kind, item.subtype),
          item.quantity,
          item.value_credits,
          4u,
          item.subtype,
          false});
    }
    loadStashPersistence();
    applyAttachmentFlagsFromInventory();
    setupStep7Director(spawn_pos);
    std::vector<shooter::Vec3> step8_extra_crates;
    if (parkhaus_info_ptr != nullptr && !parkhaus_info_ptr->loot_spawns.empty()) {
      if (parkhaus_info_ptr->loot_spawns.size() >= 1u) {
        step8_extra_crates.push_back(parkhaus_info_ptr->loot_spawns[0]);
      }
      if (parkhaus_info_ptr->loot_spawns.size() >= 2u) {
        step8_extra_crates.push_back(parkhaus_info_ptr->loot_spawns[1]);
      }
    }
    setupStep8Systems(spawn_pos, step8_extra_crates);
    // Step 10: spawn the developer sandbox arena (vault fences, ground weapons, 3P rig).
    setupStep10DevArena(spawn_pos);
    if (!is_dungeon_map) {
      // Step 11: spawn weather, portal culling, interactive doors/breakers/hazards, and editors.
      setupStep11World(spawn_pos);
      // Step 12: PBR wetness, power-linked cameras/turrets, Post-FX and acoustics.
      setupStep12Systems(spawn_pos);
      // Step 13: ceiling lights, ALPHA-2, Raid Contract anchors and LOD streaming.
      setupStep13Systems(spawn_pos);
      // Step 14: fortified concrete window frames, sills, jambs and breakable glass.
      setupStep14CoverWindows(spawn_pos);
      // Step 15: Optics 2.0, vertical traversal, Optiwand, Squad AI 2.0 & Raid UX.
      setupStep15Systems(spawn_pos, arena_floor_ys);
    }
    // Step 16: Safe-Zone-guarded mobs, dynamic lairs and the Bestiary codex.
    setupStep16Mobs(spawn_pos, arena_floor_ys);
    // Step 18: seed the natural-wildlife ecology (all eight species on the open
    // world) or clear it for an interior arena while the spawn Safe Zone stays a
    // permanent no-animal guard so editor-placed herds always respect it.
    setupStep18Wildlife();
    // Step 13: restore the persistent Fighter Profile (level, XP, kills, stash
    // credits, hideout upgrades and the Killhouse record) after a page refresh.
    restoreFighterProfileFromStorage();
    quest_journal.loadDefaultContracts();
    faction_rep.reset();
    syncStep9UiLists();
    was_local_alive = true;
    prev_local_weapon_phase = shooter::weapons::WeaponPhase::Ready;
    startAsyncAssetLoading();
    if (is_baunatal_map) {
      loadBaunatalParkhausCoroutine().detach();
    }

    shooter::net::InterpolatorConfig interp_cfg{};
    interp_cfg.interp_delay_s = 0.090;
    interp_cfg.max_extrapolation_s = 0.120;
    interp_cfg.snap_distance_m = 12.0;
    interpolator.configure(interp_cfg);
    interpolator.clear();
    tactical.clear();
    squad.clear();

    squadmate_state = shooter::CharacterProxyState{};
    squadmate_state.entity_id = squadmate_entity_id;
    squadmate_state.position = spawn_pos + shooter::Vec3{3.6, 0.0, -3.0};
    squadmate_state.team_id = 0;
    squadmate_state.alive = true;
    squadmate_state.health = 100.0f;
    squadmate_state.armor = 50.0f;
    shooter::gameplay::SquadMemberStatus op_status{};
    op_status.entity_id = local_player_id;
    op_status.callsign = "OP-1";
    op_status.position = spawn_pos;
    op_status.is_leader = true;
    squad.setMember(op_status);
    squad.updateMemberFromState(squadmate_state, spawn_pos);

    if (!ws_url.empty()) {
      ws_client = std::make_unique<shooter::net::WsShooterClient>();
      if (ws_client->connect(ws_url, 0)) {
        hud_state.pushKillFeed("[ALL] WS: connecting " + ws_url);
      } else {
        hud_state.pushKillFeed("[ALL] WS: connect failed " + ws_url);
      }
    } else {
      hud_state.pushKillFeed("[ALL] " + map_label + " READY - TAB: INVENTORY, Z: PING");
    }

    attachInputHandlers();
    pe_scene.syncObjectivesAndLoot(game_modes, loot_registry, sim_time_s);
    pe_scene.syncFromWorld(server, client, show_hitboxes, 0.0, 0.0);
    updateHudState(0.0);

    if (auto overlay = fs::dom::getElementById("boot-overlay")) {
      overlay.hidden(true);
    }
    setBootStatus("");
    return true;
  }
};

/**
 * Live application handle used by the Step-12 `EMSCRIPTEN_KEEPALIVE` C exports so the
 * browser frontend can drive `.glb` drops, scenario import, Post-FX and raid events.
 */
WebShooterApp* g_web_app = nullptr;

}  // namespace

int main() {
  static std::unique_ptr<WebShooterApp> app = std::make_unique<WebShooterApp>();
  g_web_app = app.get();
  if (!app->init()) {
    return 1;
  }

  fs::plat::requestAnimationFrame([app_ptr = app.get()](double now_ms) {
    app_ptr->onFrame(now_ms);
  });

  // Compiled with -s EXIT_RUNTIME=0: returning from main() keeps the static
  // WebShooterApp and Progressive Engine requestAnimationFrame loop alive.
  return 0;
}

/**
 * Step-12 WebAssembly bridge: builds a dropped `.glb` building into the live world.
 * `data`/`size` are the raw GLB bytes, `filename` is the user-visible file name.
 */
SH_WASM_EXPORT int sh_load_custom_glb(const std::uint8_t* data,
                                      int size,
                                      const char* filename) {
  if (g_web_app == nullptr || data == nullptr || size <= 0) {
    return 0;
  }
  std::vector<std::uint8_t> bytes(data, data + static_cast<std::size_t>(size));
  const std::string name =
      (filename != nullptr) ? std::string(filename) : std::string();
  g_web_app->loadCustomGlbBuilding(bytes, name);
  return 1;
}

/** Step-12 WebAssembly bridge: imports a Scenario Editor 2.0 JSON document. */
SH_WASM_EXPORT int sh_import_scenario_json(const char* json_str) {
  if (g_web_app == nullptr || json_str == nullptr) {
    return 0;
  }
  return g_web_app->importScenarioJsonLive(std::string(json_str)) ? 1 : 0;
}

/** Step-12 WebAssembly bridge: cycles Post-FX tiers exactly like the `F4` hotkey. */
SH_WASM_EXPORT int sh_cycle_postfx() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->cyclePostFx();
  return g_web_app->postFxPresetIndex();
}

/** Step-12 WebAssembly bridge: triggers the next dynamic raid event like `F8`. */
SH_WASM_EXPORT int sh_trigger_raid_event() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->triggerRaidEvent();
  return 1;
}

/** Step-12 WebAssembly bridge: exports and auto-saves the scenario JSON. */
SH_WASM_EXPORT int sh_export_scenario_json() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->exportEditorJson();
  return 1;
}

/** Step-12 WebAssembly bridge: restores the auto-saved scenario JSON. */
SH_WASM_EXPORT int sh_import_saved_scenario_json() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->importScenarioJsonFromStorage();
  return 1;
}

/** Step-12 WebAssembly bridge: returns the current Post-FX preset index. */
SH_WASM_EXPORT int sh_postfx_preset_index() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return g_web_app->postFxPresetIndex();
}

// ---------------------------------------------------------------------------
// Step-13 WebAssembly bridge: replay/killcam, drone, thermal, contracts,
// Killhouse, Commo-Rose and the persistent Fighter Profile.
// ---------------------------------------------------------------------------

/** `F10`: toggles the 3D replay / killcam viewer. Returns 1 while it is open. */
SH_WASM_EXPORT int sh_toggle_replay() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->toggleReplayViewer();
  return g_web_app->replayViewerOpen() ? 1 : 0;
}

/** `Digit0`: launches or recalls the FPV recon drone. Returns 1 when airborne. */
SH_WASM_EXPORT int sh_toggle_drone() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->toggleDrone();
  return g_web_app->droneActive() ? 1 : 0;
}

/** `F9` / `Shift+N`: toggles thermal vision. Returns 1 when thermal is on. */
SH_WASM_EXPORT int sh_toggle_thermal() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->toggleThermalVision();
  return g_web_app->thermalActive() ? 1 : 0;
}

/** `F11`: starts the 3-stage Raid Contract. Returns the live stage index. */
SH_WASM_EXPORT int sh_start_contract() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->startRaidContract();
  return g_web_app->contractStageIndex();
}

/** `Shift+F11`: starts the Killhouse time trial. Returns 1 when it is running. */
SH_WASM_EXPORT int sh_start_killhouse() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->startKillhouseTrial();
  return g_web_app->killhouseActive() ? 1 : 0;
}

/** `Backslash` / `Slash`: toggles the Commo-Rose radial squad orders. */
SH_WASM_EXPORT int sh_toggle_commo_rose() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->toggleCommoRose();
  return g_web_app->commoRoseOpen() ? 1 : 0;
}

/** Restores the persistent Fighter Profile JSON produced by the web frontend. */
SH_WASM_EXPORT int sh_load_fighter_profile(const char* json_str) {
  if (g_web_app == nullptr || json_str == nullptr) {
    return 0;
  }
  return g_web_app->loadFighterProfileJson(std::string(json_str)) ? 1 : 0;
}

/** Exports the Fighter Profile JSON so the page can persist it explicitly. */
SH_WASM_EXPORT const char* sh_export_fighter_profile() {
  static std::string exported;
  if (g_web_app == nullptr) {
    return "";
  }
  exported = g_web_app->fighterProfileJson();
  return exported.c_str();
}

// ---------------------------------------------------------------------------
// Step-15 WebAssembly bridge: Squad Lobby / Scoreboard, Online Match Mode
// Switcher, and 3D Tactical Radio Pings.
// ---------------------------------------------------------------------------

/** `Quote` (`'`) / DOM pill: toggles the Squad Lobby & Live Scoreboard overlay. */
SH_WASM_EXPORT int sh_toggle_lobby_scoreboard() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->toggleLobbyScoreboard();
  return g_web_app->lobbyScoreboardOpen() ? 1 : 0;
}

/** Selects online match mode `0..3` (CoopRaid / PvPvEExtraction / Domination4v4 / SniperDuel). */
SH_WASM_EXPORT int sh_lobby_select_mode(int mode) {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->selectLobbyMode(mode);
  return 1;
}

/** Sends a 3D tactical radio ping `0..4` (Enemy / Sniper / Breach / Extract / NeedHelp). */
SH_WASM_EXPORT int sh_send_radio_ping(int kind) {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->sendTacticalRadioPing(kind);
  return 1;
}

// ---------------------------------------------------------------------------
// Step-16 WebAssembly bridge: Mob / Boss spawning, the Bestiary codex tab and
// the live mob telemetry consumed by the browser dev bar.
// ---------------------------------------------------------------------------

/** Cycles the 7 unique-ability mob kinds and spawns one 16 m ahead. */
SH_WASM_EXPORT int sh_spawn_next_mob() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  (void)g_web_app->spawnNextMobAhead();
  return static_cast<int>(g_web_app->aliveMobCount());
}

/** Spawns the GRAV-BEHEMOTH 3-phase apex boss 22 m ahead of the operator. */
SH_WASM_EXPORT int sh_spawn_behemoth_boss() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  (void)g_web_app->spawnBehemothBossAhead();
  return static_cast<int>(g_web_app->aliveMobCount());
}

/** Opens the tactical modal directly on the 8th BESTIARY codex tab (`inventory_tab == 7`). */
SH_WASM_EXPORT int sh_open_bestiary() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  g_web_app->openBestiaryTab();
  return g_web_app->inventoryTabIndex();
}

/** Returns the live mob count (drives the `Spawn Mob` pill badge). */
SH_WASM_EXPORT int sh_alive_mob_count() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return static_cast<int>(g_web_app->aliveMobCount());
}

/** Returns the collected trophy bag size (drives the `Bestiary` pill badge). */
SH_WASM_EXPORT int sh_mob_trophy_count() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return static_cast<int>(g_web_app->totalMobTrophies());
}

/** Step 18: live natural-wildlife count for the hunting pill badge. */
SH_WASM_EXPORT int sh_alive_wildlife_count() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return static_cast<int>(g_web_app->aliveWildlifeCount());
}

/** Step 18: harvestable carcasses waiting for an `[E]` field-dress. */
SH_WASM_EXPORT int sh_harvestable_carcass_count() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return static_cast<int>(g_web_app->harvestableCarcassCount());
}

/** Step 18: total credit value of the hunting bag (Village trade payout). */
SH_WASM_EXPORT int sh_hunting_bag_value() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return static_cast<int>(std::min<std::uint32_t>(
      g_web_app->huntingBagValueCredits(), 2000000000u));
}

// ---------------------------------------------------------------------------
// Step-19 WebAssembly bridge: Multi-Level Subterranean Dungeon & Tactical Building
// ---------------------------------------------------------------------------

/** Enters the Step-19 Subterranean Dungeon (or cycles floors if already inside). */
SH_WASM_EXPORT int sh_enter_dungeon() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  return g_web_app->enterOrDescendDungeon(0);
}

/** Toggles interactive 3D Tactical Build Mode (green/red ghost preview). */
SH_WASM_EXPORT int sh_toggle_dungeon_build_mode() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  return g_web_app->toggleDungeonBuildMode() ? 1 : 0;
}

/** Cycles the 5 tactical dungeon buildables (+1 / -1). */
SH_WASM_EXPORT int sh_cycle_dungeon_buildable(int delta) {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->cycleDungeonBuildable(delta == 0 ? 1 : delta);
  return static_cast<int>(g_web_app->dungeon_sys.selectedBuildable());
}

/** Places the currently selected tactical dungeon buildable at the ghost pose. */
SH_WASM_EXPORT int sh_place_dungeon_structure() {
  if (g_web_app == nullptr) {
    return 0;
  }
  g_web_app->unlockAudio();
  return static_cast<int>(g_web_app->placeDungeonSelectedStructure());
}

/** Returns active dungeon floor number (0 if not in a dungeon). */
SH_WASM_EXPORT int sh_dungeon_floor_number() {
  if (g_web_app == nullptr || !g_web_app->is_dungeon_map) {
    return 0;
  }
  return static_cast<int>(g_web_app->dungeon_sys.currentFloorNumber());
}

/** Returns count of player-built tactical structures in the active dungeon. */
SH_WASM_EXPORT int sh_dungeon_built_count() {
  if (g_web_app == nullptr) {
    return 0;
  }
  return static_cast<int>(g_web_app->dungeon_sys.structuresBuiltCount());
}

/** Returns 1 when subterranean radar is online (BaunaMesh Relay active), else 0. */
SH_WASM_EXPORT int sh_dungeon_radar_online() {
  if (g_web_app == nullptr) {
    return 1;
  }
  return g_web_app->hud_state.dungeon_radar_online ? 1 : 0;
}

#else

int main() {
  std::fprintf(stderr, "[shooter_web] built without Progressive Engine support\n");
  return 1;
}

#endif
