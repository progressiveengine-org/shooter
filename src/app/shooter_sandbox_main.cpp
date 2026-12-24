// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "adapters/ecosystem_bridges.hpp"
#include "ai/tactical_ai_alife.hpp"
#include "audio/spatial3d.h"
#include "engine/engine.h"
#include "engine/renderer.h"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/mod_pack.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "input/actionmap.h"
#include "net/bitstream.hpp"
#include "net/client_interp.hpp"
#include "net/dedicated_server.hpp"
#include "net/sim_loopback.hpp"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/plat.h"
#include "platform/sdl/sdl_host.h"
#include "render/combat_hud.hpp"
#include "spatial/parkhaus_glb.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMouseSensitivity = 0.0022;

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

  shooter::ai::ALifeWorldSimulator alife;
  bool alife_initialized = false;
  bool alife_enabled = true;
  std::size_t last_alife_event_count = 0;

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
  shooter::spatial::ParkhausArenaInfo parkhaus_info;
  std::vector<shooter::Vec3> capture_zone_positions;
  std::vector<shooter::Vec3> loot_drop_positions;
  shooter::Vec3 extraction_zone_position{};

  std::size_t attachment_preset_idx = 0;
  shooter::weapons::WeaponSpec active_primary_spec =
      shooter::weapons::presetCarbine556();
  shooter::gameplay::WeaponLoadoutModifiers active_loadout_mods{};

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

  void applyAttachmentPreset(std::size_t idx) {
    const auto& presets = attachmentPresets();
    attachment_preset_idx = idx % presets.size();
    const auto& preset = presets[attachment_preset_idx];
    active_primary_spec = shooter::gameplay::applyAttachments(
        shooter::weapons::presetCarbine556(), preset.attachments, &active_loadout_mods);
    hud_state.attachment_summary = preset.hud_summary;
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
    if (next_mag > prev_mag) {
      for (auto& slot : server.playersMut()) {
        if (slot.character.entity_id == local_player_id) {
          if (slot.primary_weapon.ammo_in_mag == prev_mag) {
            slot.primary_weapon.ammo_in_mag =
                static_cast<std::uint16_t>(next_mag);
          }
          break;
        }
      }
    }
    hud_state.pushKillFeed(std::string("LOADOUT: ") +
                           presets[attachment_preset_idx].label);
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
    if (use_parkhaus) {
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

  void attachInputHandlers() {
    auto on_keydown = [this](fs::dom::Event& ev) {
      const std::string code = toDomKeyCode(ev.code, ev.key);
      action_map.feedKey(code, true);
      if (!ev.repeat) {
        if (code == "KeyP") {
          const std::uint16_t next_rtt =
              (emulated_rtt_ms == 0) ? 50 : (emulated_rtt_ms == 50 ? 150 : 0);
          configureNetworkLatency(next_rtt);
        } else if (code == "KeyH") {
          show_hitboxes = !show_hitboxes;
        } else if (code == "KeyT") {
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
        } else if (code == "Escape") {
          if (hud_state.inventory_open) {
            hud_state.inventory_open = false;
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
      action_map.feedKey(code, false);
    };

    auto on_pointer_down = [this](fs::dom::Event& ev) {
      if (fs::dom::pointerLockElement() != canvas) {
        canvas.requestPointerLock();
      }
      action_map.feedMouseButton(ev.button, true);
      ev.preventDefault();
    };

    auto on_pointer_up = [this](fs::dom::Event& ev) {
      action_map.feedMouseButton(ev.button, false);
    };

    auto on_pointer_move = [this](fs::dom::Event& ev) {
      if (ev.movementX == 0.0 && ev.movementY == 0.0) {
        return;
      }
      action_map.feedMouseDelta(ev.movementX, ev.movementY);
      ev.preventDefault();
    };

    auto on_context_menu = [](fs::dom::Event& ev) { ev.preventDefault(); };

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
    fs::dom::window().on("resize", [this](fs::dom::Event&) { resizeRenderer(); });
  }

  shooter::InputCmd buildInputCommand() {
    shooter::InputCmd cmd{};
    cmd.tick = sim_tick;
    cmd.move_forward = static_cast<float>(action_map.axis("move_y"));
    cmd.move_right = static_cast<float>(action_map.axis("move_x"));
    cmd.yaw_rad = yaw_rad;
    cmd.pitch_rad = pitch_rad;
    cmd.client_rtt_ms = emulated_rtt_ms;

    std::uint16_t buttons = shooter::InputButton::kNone;
    if (action_map.isDown("fire")) {
      buttons |= shooter::InputButton::kFire;
    }
    if (action_map.isDown("ads")) {
      buttons |= shooter::InputButton::kAds;
    }
    if (action_map.isDown("jump")) {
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
    if (action_map.wasPressed("slot_2")) {
      buttons |= shooter::InputButton::kSwitchSecondary;
    }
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
    (void)spec;
    alife_initialized = true;
    alife_enabled = true;
    last_alife_event_count = 0;
    hud_state.pushKillFeed("A-LIFE: 2 online / 2 offline squads initialized");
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
      } else if (headshot) {
        kind = shooter::render::HitMarkerKind::Headshot;
        hud_state.triggerHitMarker(kind);
      } else if (hit_armor) {
        kind = shooter::render::HitMarkerKind::Armor;
        hud_state.triggerHitMarker(kind);
      } else {
        kind = shooter::render::HitMarkerKind::Body;
        hud_state.triggerHitMarker(kind);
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

  void handleGameplayActions() {
    if (action_map.wasPressed("inventory")) {
      hud_state.inventory_open = !hud_state.inventory_open;
      if (hud_state.inventory_open && fs::dom::pointerLockElement() == canvas) {
        fs::dom::exitPointerLock();
      }
      hud_state.pushKillFeed(hud_state.inventory_open
                                 ? "INVENTORY: OPEN"
                                 : "INVENTORY: CLOSED");
    }

    const shooter::Vec3 player_pos =
        (udp_client && udp_client->isSocketOpen())
            ? udp_client->predicted().localPredictedState().position
            : ((findLocalCharacterMut() != nullptr)
                   ? findLocalCharacterMut()->position
                   : shooter::Vec3{});
    const shooter::Vec3 eye_pos{player_pos.x, player_pos.y + 1.62, player_pos.z};
    const shooter::Vec3 look_dir = shooter::lookDirection(
        static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));

    if (action_map.wasPressed("ping")) {
      const shooter::gameplay::SquadPing ping = squad.placePingRaycast(
          local_player_id, 0, shooter::gameplay::PingKind::Enemy, eye_pos,
          look_dir, bvh, 180.0);
      char buf[96];
      std::snprintf(buf, sizeof(buf), "[SQUAD] Ping placed at (%.1f, %.1f)",
                    ping.position.x, ping.position.z);
      hud_state.pushKillFeed(buf);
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

    if (action_map.wasPressed("interact")) {
      shooter::gameplay::LootItem picked{};
      if (loot_registry.tryPickupNearest(player_pos, 3.0, inventory, &picked)) {
        hud_state.pushKillFeed("LOOT: " + picked.label);
      }
    }

    if (action_map.wasPressed("cycle_attachment")) {
      cycleAttachmentPreset();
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

    // Step-6 squad, tactical utility, and stamina simulation.
    {
      const shooter::CharacterProxyState* local_ch = findLocalCharacterMut();
      if (local_ch != nullptr) {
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
          hud_state.pushKillFeed("EXTRACTED: " +
                                 std::to_string(r.credits_extracted) + " CR");
        }
      }
    }
  }

  void stepFixedTick() {
    action_map.beginTick();

    const bool ads_held = action_map.isDown("ads");
    const auto [d_yaw, d_pitch] = action_map.consumeLookDelta(ads_held);
    yaw_rad = static_cast<float>(
        std::remainder(static_cast<double>(yaw_rad) + d_yaw, 2.0 * kPi));
    pitch_rad = static_cast<float>(std::clamp(
        static_cast<double>(pitch_rad) + d_pitch, -1.45, 1.45));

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

    stepGameplayAndModes(shooter::kFixedDt);

    const auto& local_state = client.localPredictedState();
    server.stepTick();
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
      pe_scene.processCombatEvents(server.lastTickShots(),
                                   server.lastTickTracers(),
                                   server.lastTickImpacts(),
                                   server.lastTickDetonations(),
                                   bvh,
                                   eye_pos,
                                   fwd,
                                   audio.get());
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
          interpolator.pushSnapshot(decoded, sim_time_s);
          client.applyServerSnapshot(decoded, bvh);
        }
      }
    }

    updatePrevHealthMaps();
    ++sim_tick;
    sim_time_s += shooter::kFixedDt;
  }

  void updateHudState(double dt_s) {
    const bool networked = (udp_client != nullptr && udp_client->isSocketOpen());
    const shooter::net::PredictedClient& pred =
        networked ? udp_client->predicted() : client;
    const auto& ch = pred.localPredictedState();
    const auto& ws = pred.localWeaponState();
    const shooter::weapons::WeaponSpec& spec =
        (ws.weapon_id == 1) ? active_primary_spec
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
      case 2:
        hud_state.weapon_name = "PISTOL 9MM";
        hud_state.caliber_label = "9x19";
        break;
      case 3:
        hud_state.weapon_name = "DMR 7.62";
        hud_state.caliber_label = "7.62x51";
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
    hud_state.effective_spread_rad = base_spread + ws.spread_bloom_rad;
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

    // Step 5: mode, objective badges, inventory consumables, and extraction telemetry.
    hud_state.map_label = use_parkhaus ? "PARKHAUS" : "RANGE";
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

    hud_state.attachment_summary =
        attachmentPresets()[attachment_preset_idx].hud_summary;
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

    hud_state.backpack_credits = inventory.backpackValue();
    hud_state.extracted_credits = inventory.extracted_credits;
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
    hud_state.flash_blind_alpha = tactical.flashAlpha();
    hud_state.suppression_alpha = tactical.suppressionAlpha();
    hud_state.max_carry_weight_kg =
        std::max(1.0, active_mod_pack.rules.max_carry_weight_kg);
    {
      double weight = 4.2 + static_cast<double>(inventory.armor_plates) * 2.5 +
                      static_cast<double>(inventory.medkits) * 1.5;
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
        blip.rel_right_m = delta.x * right.x + delta.z * right.z;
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

    // 6-slot quick-access hotbar.
    hud_state.quick_slots.clear();
    const bool smoke_cd = !tactical.smokeClouds().empty();
    hud_state.quick_slots = {
        shooter::render::HudQuickSlot{1, "CARBINE", -1, ws.weapon_id == 1, 0.0},
        shooter::render::HudQuickSlot{2, "PISTOL", -1, ws.weapon_id == 2, 0.0},
        shooter::render::HudQuickSlot{3, "DMR", -1, ws.weapon_id == 3, 0.0},
        shooter::render::HudQuickSlot{4, "PLATE", static_cast<int>(inventory.armor_plates), false,
                                     inventory.using_plate
                                         ? std::clamp(1.0 - inventory.plate_timer_s / 1.8, 0.0, 1.0)
                                         : 0.0},
        shooter::render::HudQuickSlot{5, "MEDKIT", static_cast<int>(inventory.medkits), false,
                                     inventory.using_medkit
                                         ? std::clamp(1.0 - inventory.medkit_timer_s / 2.5, 0.0, 1.0)
                                         : 0.0},
        shooter::render::HudQuickSlot{6, "SMOKE", smoke_cd ? 1 : 2, tactical.flashAlpha() > 0.05, tactical.flashAlpha()},
    };

    // Grid Inventory 5x4 cells.
    hud_state.backpack_cells.clear();
    for (const auto& mod_item : active_mod_pack.loot_table) {
      if (hud_state.backpack_cells.size() >= 20u) {
        break;
      }
      shooter::render::HudInventoryCell cell{};
      cell.label = mod_item.label;
      cell.quantity = mod_item.quantity;
      cell.value_credits = mod_item.value_credits;
      switch (mod_item.kind) {
        case shooter::gameplay::LootItemKind::AmmoBox:
          cell.category = 0;
          break;
        case shooter::gameplay::LootItemKind::ArmorPlate:
          cell.category = 1;
          break;
        case shooter::gameplay::LootItemKind::Medkit:
          cell.category = 2;
          break;
        case shooter::gameplay::LootItemKind::Attachment:
          cell.category = 3;
          break;
        case shooter::gameplay::LootItemKind::ValuableIntel:
          cell.category = 4;
          break;
      }
      hud_state.backpack_cells.push_back(std::move(cell));
    }
    for (const auto& item : inventory.backpack) {
      if (hud_state.backpack_cells.size() >= 20u) {
        break;
      }
      shooter::render::HudInventoryCell cell{};
      cell.label = item.label;
      cell.quantity = item.quantity;
      cell.value_credits = item.value_credits;
      cell.category = 4;
      hud_state.backpack_cells.push_back(std::move(cell));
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
        use_parkhaus ? "PARKHAUS" : "RANGE",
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

    accum_s += dt_s;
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
        pe_scene.processCombatEvents(ev.shots,
                                     ev.tracers,
                                     ev.impacts,
                                     ev.detonations,
                                     bvh,
                                     eye_pos,
                                     fwd,
                                     audio.get());
      }
      pending_combat_events.clear();
      pe_scene.syncFromRemoteEntities(pred, &bvh, show_hitboxes, 0.0, dt_s);
    } else {
      std::vector<shooter::net::InterpEntityView> interp_views;
      interpolator.sample(sim_time_s, local_player_id, interp_views);
      pe_scene.syncFromWorld(server, client, show_hitboxes, rewind_preview_s, dt_s);
    }

    // Apply attachment-tuned ADS FOV scale onto the camera.
    if (pe_scene.camera) {
      const double ads_alpha =
          std::clamp(client.localWeaponState().ads_alpha, 0.0, 1.0);
      const double ads_fov =
          75.0 * std::clamp(active_primary_spec.ads_fov_scale, 0.15, 1.0);
      const double fov_deg = 75.0 + (ads_fov - 75.0) * ads_alpha;
      if (std::abs(pe_scene.camera->fov - fov_deg) > 1e-4) {
        pe_scene.camera->fov = fov_deg;
        pe_scene.camera->updateProjectionMatrix();
      }
    }

    pe_scene.syncObjectivesAndLoot(game_modes, loot_registry, sim_time_s);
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
      renderer.render(*pe_scene.scene, *pe_scene.camera);
    }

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
    } else if (arg == "--parkhaus") {
      use_parkhaus = true;
    } else if (arg == "--mode" && i + 1 < argc) {
      mode_arg = argv[++i];
    } else if (arg == "--mod" && i + 1 < argc) {
      mod_path = argv[++i];
    } else if (arg == "--help" || arg == "-h") {
      std::printf(
          "Usage: sh_sandbox [--glb <path.glb>] [--parkhaus] [--mode domination|extraction] [--mod <path.json>] [--connect <host:port>] [--headless-frames N]\n");
      return 0;
    }
  }

  const bool headless_mode = (headless_frames > 0);

  auto app = std::make_unique<SandboxApp>();
  app->use_parkhaus = use_parkhaus;
  app->initial_mode = (mode_arg == "extraction")
                          ? shooter::gameplay::GameModeKind::Extraction
                          : shooter::gameplay::GameModeKind::Domination;

  shooter::ArenaGeometrySpec spec{};
  if (use_parkhaus) {
    app->parkhaus_info =
        shooter::spatial::buildParkhausArena(app->bvh, &app->pe_scene);
    spec.bvh_triangle_count = app->parkhaus_info.bvh_triangle_count;
    spec.pe_static_mesh_count = app->parkhaus_info.static_mesh_count;
    spec.glb_loaded = true;
    spec.glb_triangle_count = app->parkhaus_info.bvh_triangle_count;
    spec.player_spawn_pos = app->parkhaus_info.player_spawn;
    if (!app->parkhaus_info.bot_spawns.empty()) {
      spec.bot_patrol_20m_a = app->parkhaus_info.bot_spawns[0];
      spec.bot_patrol_20m_b = app->parkhaus_info.bot_spawns[
          std::min<std::size_t>(1u, app->parkhaus_info.bot_spawns.size() - 1u)];
    }
    if (app->parkhaus_info.bot_spawns.size() >= 4u) {
      spec.bot_patrol_40m_a = app->parkhaus_info.bot_spawns[2];
      spec.bot_patrol_40m_b = app->parkhaus_info.bot_spawns[3];
    }
    if (app->parkhaus_info.bot_spawns.size() >= 6u) {
      spec.bot_patrol_65m_a = app->parkhaus_info.bot_spawns[4];
      spec.bot_patrol_65m_b = app->parkhaus_info.bot_spawns[5];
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
  } else {
    spec = shooter::buildMultiStoryRangeArena(app->bvh, &app->pe_scene, glb_path);
  }
  std::printf(
      "[sh_sandbox] arena ready (%s): bvh_tris=%zu static_meshes=%zu glb_loaded=%d glb_tris=%zu\n",
      use_parkhaus ? "parkhaus" : "range",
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
  app->resizeRenderer();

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
  } else {
    app->server.setWorldBvh(&app->bvh);
    app->server.setImpactBallistics(&app->ballistics_adapter);
    app->server.setCharacterProxy(&app->rig_adapter);
    app->server.setLagCompensationEnabled(true);
    app->local_player_id = app->server.spawnPlayer(spec.player_spawn_pos, 0);
    app->server.spawnPatrolBot(spec.bot_patrol_20m_a, spec.bot_patrol_20m_b, 3.2, 1);
    app->server.spawnPatrolBot(spec.bot_patrol_40m_a, spec.bot_patrol_40m_b, 4.0, 1);
    app->server.spawnPatrolBot(spec.bot_patrol_65m_a, spec.bot_patrol_65m_b, 4.8, 1);
    app->client.init(app->local_player_id, spec.player_spawn_pos);
    shooter::net::InterpolatorConfig interp_cfg{};
    app->interpolator.configure(interp_cfg);
    app->interpolator.clear();
    app->setupSquadRoster(spec.player_spawn_pos);
    app->configureNetworkLatency(0);
    app->initALife(spec);
  }

  app->attachInputHandlers();
  if (app->udp_client) {
    app->pe_scene.syncFromRemoteEntities(
        app->udp_client->predicted(), &app->bvh, app->show_hitboxes, 0.0);
  } else {
    app->pe_scene.syncFromWorld(app->server, app->client, app->show_hitboxes, 0.0);
  }
  app->pe_scene.syncObjectivesAndLoot(app->game_modes, app->loot_registry, 0.0);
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
