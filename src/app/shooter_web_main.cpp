// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "adapters/ecosystem_bridges.hpp"
#include "ai/tactical_ai_alife.hpp"
#include "audio/spatial3d.h"
#include "engine/engine.h"
#include "engine/renderer.h"
#include "gameplay/inventory_and_modes.hpp"
#include "input/actionmap.h"
#include "net/bitstream.hpp"
#include "net/sim_loopback.hpp"
#include "net/ws_bridge.hpp"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/glhost.h"
#include "platform/plat.h"
#include "render/combat_hud.hpp"
#include "spatial/parkhaus_glb.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPlateActionDurationS = 1.8;
constexpr double kMedkitActionDurationS = 2.5;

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
      return "gunshot_pistol9mm";
    case 3:
      return "gunshot_dmr762";
    case 1:
    default:
      return "gunshot_carbine556";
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
  int attachment_loadout_index = 0;

  std::vector<shooter::Vec3> capture_zone_positions;
  shooter::Vec3 extraction_zone_pos{};
  bool is_parkhaus_map = false;
  std::string map_label = "RANGE";
  std::uint16_t pickup_ammo_bonus = 0;
  shooter::CharacterProxyState ws_consumable_state{};
  bool ws_consumable_initialized = false;

  std::unique_ptr<fs::audio::SpatialAudioEngine> audio;
  fs::Renderer renderer;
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
    action_map.bindKey("on_foot", "interact", "KeyE");
    action_map.bindKey("on_foot", "cycle_attachment", "KeyF");
    action_map.bindKey("on_foot", "use_plate", "Digit4");
    action_map.bindKey("on_foot", "use_medkit", "Digit5");
    action_map.bindKey("on_foot", "toggle_mode", "KeyM");
    action_map.defineAxis("move_forward", "move_forward", "move_back");
    action_map.defineAxis("move_right", "move_right", "move_left");
  }

  void applyCurrentAttachmentLoadout() {
    attachment_loadout_index = ((attachment_loadout_index % 4) + 4) % 4;
    const std::vector<shooter::gameplay::AttachmentKind> atts =
        attachmentLoadoutList(attachment_loadout_index);
    player_inventory.primary_attachments = atts;
    active_carbine_spec = shooter::gameplay::applyAttachments(
        shooter::weapons::presetCarbine556(), atts, &attachment_mods);
    hud_state.attachment_summary = attachmentLoadoutLabel(attachment_loadout_index);
  }

  void cycleAttachmentLoadout() {
    attachment_loadout_index = (attachment_loadout_index + 1) % 4;
    applyCurrentAttachmentLoadout();
    hud_state.pushKillFeed(std::string("ATTACHMENTS: ") + hud_state.attachment_summary);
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

  void attachInputHandlers() {
    auto on_keydown = [this](fs::dom::Event& ev) {
      if (isTextInputFocused()) {
        return;
      }
      unlockAudio();
      action_map.feedKey(ev.code, true);
      if (!ev.repeat) {
        if (ev.code == "KeyR") {
          pending_tap_buttons |= shooter::InputButton::kReload;
        } else if (ev.code == "KeyG") {
          pending_tap_buttons |= shooter::InputButton::kThrowGrenade;
        } else if (ev.code == "KeyB") {
          pending_tap_buttons |= shooter::InputButton::kToggleFireMode;
        } else if (ev.code == "Digit1") {
          pending_tap_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit2") {
          pending_tap_buttons |= shooter::InputButton::kSwitchSecondary;
        } else if (ev.code == "KeyP") {
          const std::uint16_t next_rtt =
              (emulated_rtt_ms == 0) ? 50 : (emulated_rtt_ms == 50 ? 150 : 0);
          configureNetworkLatency(next_rtt);
          hud_state.pushKillFeed("LOOPBACK RTT: " + std::to_string(next_rtt) + " ms");
        } else if (ev.code == "KeyH") {
          show_hitboxes = !show_hitboxes;
          hud_state.pushKillFeed(show_hitboxes ? "HITBOXES: ON" : "HITBOXES: OFF");
        } else if (ev.code == "KeyT") {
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
        } else if (ev.code == "KeyL") {
          if (alife_initialized) {
            alife_enabled = !alife_enabled;
            hud_state.pushKillFeed(alife_enabled ? "A-LIFE: SIMULATION ON"
                                                 : "A-LIFE: SIMULATION PAUSED");
          }
        } else if (ev.code == "Escape") {
          if (fs::dom::pointerLockElement() == canvas) {
            fs::dom::exitPointerLock();
          }
        }
      }
      if (ev.code == "Space") {
        ev.preventDefault();
      }
    };

    auto on_keyup = [this](fs::dom::Event& ev) {
      action_map.feedKey(ev.code, false);
    };

    auto on_pointer_down = [this](fs::dom::Event& ev) {
      unlockAudio();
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
      if (fs::dom::pointerLockElement() != canvas) {
        return;
      }
      if (ev.movementX == 0.0 && ev.movementY == 0.0) {
        return;
      }
      action_map.feedMouseDelta(ev.movementX, ev.movementY);
      ev.preventDefault();
    };

    auto on_context_menu = [](fs::dom::Event& ev) { ev.preventDefault(); };

    fs::dom::window().on("keydown", on_keydown);
    fs::dom::window().on("keyup", on_keyup);
    fs::dom::window().on("pointerup", on_pointer_up);
    fs::dom::window().on("pointermove", on_pointer_move);
    fs::dom::window().on("blur", [this](fs::dom::Event&) {
      action_map.clearHeldState();
    });
    fs::dom::document().on("pointerlockchange", [this](fs::dom::Event&) {
      if (fs::dom::pointerLockElement() != canvas) {
        action_map.clearHeldState();
      }
    });
    canvas.on("pointerdown", on_pointer_down);
    canvas.on("contextmenu", on_context_menu);
    fs::dom::window().on("resize", [this](fs::dom::Event&) { resizeRenderer(); });
  }

  shooter::InputCmd buildInputCommand() {
    shooter::InputCmd cmd{};
    cmd.tick = sim_tick;
    cmd.move_forward = static_cast<float>(action_map.axis("move_forward"));
    cmd.move_right = static_cast<float>(action_map.axis("move_right"));
    cmd.yaw_rad = yaw_rad;
    cmd.pitch_rad = pitch_rad;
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
    if (action_map.isDown("jump")) {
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
    hud_state.pushKillFeed(next_extraction ? "MODE: EXTRACTION RAID"
                                           : "MODE: DOMINATION");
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
    pe_scene.processCombatEvents(
        kNoShots, tracers, impacts, detonations, bvh, eye_pos, fwd, audio.get());

    const bool audio_ready = (audio && audio->initialized());
    for (const auto& shot : shots) {
      pe_scene.vfx.spawnMuzzleFlash(shot.muzzle_pos, shot.dir);
      if (!audio_ready) {
        continue;
      }
      const bool is_local_shot =
          ws_client ? (shot.shooter_id == ws_client->localEntityId()) : true;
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

  void tickGameplaySystems(const shooter::Vec3& player_pos, bool ws_live) {
    // KeyE: pickup nearest loot drop within 3.0 m.
    if (action_map.wasPressed("interact")) {
      shooter::gameplay::LootItem picked{};
      if (loot_registry.tryPickupNearest(player_pos, 3.0, player_inventory, &picked)) {
        hud_state.pushKillFeed("LOOT: " + picked.label);
        if (picked.kind == shooter::gameplay::LootItemKind::AmmoBox) {
          pickup_ammo_bonus = static_cast<std::uint16_t>(std::min<int>(
              9999,
              static_cast<int>(pickup_ammo_bonus) + static_cast<int>(picked.quantity)));
          if (!ws_live) {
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
          hud_state.pushKillFeed("+ARMOR PLATE (" +
                                 std::to_string(player_inventory.armor_plates) + ")");
        } else if (picked.kind == shooter::gameplay::LootItemKind::Medkit) {
          hud_state.pushKillFeed("+MEDKIT (" +
                                 std::to_string(player_inventory.medkits) + ")");
        } else if (picked.kind == shooter::gameplay::LootItemKind::ValuableIntel) {
          hud_state.pushKillFeed("+INTEL " + std::to_string(picked.value_credits) +
                                 " CR");
        }
      }
    }

    // KeyF: cycle attachment loadouts.
    if (action_map.wasPressed("cycle_attachment")) {
      cycleAttachmentLoadout();
    }

    // KeyM: live toggle between Domination and Extraction modes.
    if (action_map.wasPressed("toggle_mode")) {
      switchGameMode();
    }

    // Character state for timed consumables (plate / medkit).
    shooter::CharacterProxyState consumable_ch{};
    if (ws_live) {
      const auto& pred_ch = ws_client->predicted().localPredictedState();
      if (!ws_consumable_initialized || !pred_ch.alive ||
          pred_ch.health < ws_consumable_state.health) {
        ws_consumable_state = pred_ch;
        ws_consumable_initialized = true;
      } else {
        ws_consumable_state.entity_id = pred_ch.entity_id;
        ws_consumable_state.position = pred_ch.position;
        ws_consumable_state.alive = pred_ch.alive;
        ws_consumable_state.health = std::max(ws_consumable_state.health, pred_ch.health);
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
        hud_state.pushKillFeed("APPLYING ARMOR PLATE...");
      } else if (player_inventory.using_plate) {
        hud_state.pushKillFeed("ALREADY APPLYING PLATE");
      } else if (player_inventory.armor_plates == 0) {
        hud_state.pushKillFeed("NO ARMOR PLATES");
      } else if (consumable_ch.armor >= 99.5f) {
        hud_state.pushKillFeed("ARMOR ALREADY FULL");
      } else if (player_inventory.using_medkit) {
        hud_state.pushKillFeed("BUSY USING MEDKIT");
      }
    }

    // Digit5: start using medkit.
    if (action_map.wasPressed("use_medkit")) {
      if (player_inventory.startUseMedkit(consumable_ch)) {
        hud_state.pushKillFeed("USING MEDKIT...");
      } else if (player_inventory.using_medkit) {
        hud_state.pushKillFeed("ALREADY USING MEDKIT");
      } else if (player_inventory.medkits == 0) {
        hud_state.pushKillFeed("NO MEDKITS");
      } else if (consumable_ch.health >= 99.5f) {
        hud_state.pushKillFeed("HEALTH ALREADY FULL");
      } else if (player_inventory.using_plate) {
        hud_state.pushKillFeed("BUSY INSERTING PLATE");
      }
    }

    player_inventory.stepConsumables(consumable_ch, shooter::kFixedDt);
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
              "EXTRACTED: " + std::to_string(receipt.credits_extracted) + " CR (" +
              std::to_string(receipt.items_extracted) + " ITEMS)");
        }
      }
    }
  }

  void stepFixedTick() {
    action_map.beginTick();
    const bool ads_active = action_map.isDown("ads");
    const std::pair<double, double> look_delta = action_map.consumeLookDelta(ads_active);
    yaw_rad = static_cast<float>(
        std::remainder(static_cast<double>(yaw_rad) + look_delta.first, 2.0 * kPi));
    pitch_rad = static_cast<float>(std::clamp(
        static_cast<double>(pitch_rad) + look_delta.second, -1.45, 1.45));

    const shooter::InputCmd raw_cmd = buildInputCommand();
    if (isWsLive()) {
      (void)ws_client->sendInputTick(raw_cmd, bvh, shooter::kFixedDt, sim_time_s);
      const std::size_t before = pending_combat_events.size();
      ws_client->poll(sim_time_s, bvh, pending_combat_events);
      const shooter::EntityId local_id = ws_client->localEntityId();
      const shooter::CharacterProxyState& local_state =
          ws_client->predicted().localPredictedState();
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
      tickGameplaySystems(local_state.position, true);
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
    total_detonations += server.lastTickDetonations().size();

    // Step gameplay systems (loot, attachments, consumables, modes) before snapshot.
    const auto* local_slot = server.findPlayer(local_player_id);
    const shooter::Vec3 local_pos =
        (local_slot != nullptr) ? local_slot->character.position : local_state.position;
    tickGameplaySystems(local_pos, false);

    // Feed local authoritative combat events into 3D VFX and spatial audio.
    {
      const shooter::Vec3 eye_pos{
          local_pos.x,
          local_pos.y + 1.62,
          local_pos.z};
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
      std::vector<shooter::net::ShotFiredNetEvent> local_shots;
      local_shots.reserve(server.lastTickShots().size());
      for (const auto& s : server.lastTickShots()) {
        local_shots.push_back(shooter::net::ShotFiredNetEvent{
            .shooter_id = s.shooter_id,
            .weapon_id = s.weapon_id,
            .muzzle_pos = s.muzzle_pos,
            .dir = s.dir,
        });
      }
      dispatchCombatEvents(local_shots,
                           server.lastTickTracers(),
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
        }
      }
    }

    updatePrevHealthMaps();
    ++sim_tick;
    sim_time_s += shooter::kFixedDt;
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

    g.strokeStyle("rgba(4, 10, 16, 0.55)");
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

    g.strokeStyle("rgba(232, 246, 255, 0.92)");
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
      g.fillStyle(rgbaCss(255, 76, 72, 0.95));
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
    int gr = 250;
    int b = 255;
    double alpha = fade * 0.95;
    double line_width = 2.6;

    switch (hud_state.hit_marker) {
      case shooter::render::HitMarkerKind::Body:
        break;
      case shooter::render::HitMarkerKind::Armor:
        r = 255;
        gr = 190;
        b = 48;
        break;
      case shooter::render::HitMarkerKind::Headshot:
      case shooter::render::HitMarkerKind::Kill:
        r = 255;
        gr = 28;
        b = 36;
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

      g.strokeStyle(rgbaCss(235, 42, 44, alpha * 0.72));
      g.lineWidth(11.0);
      g.lineCap("round");
      g.beginPath();
      g.arc(cx, cy, radius, start_angle, end_angle, false);
      g.stroke();

      g.strokeStyle(rgbaCss(255, 108, 104, alpha * 0.95));
      g.lineWidth(3.2);
      g.beginPath();
      g.arc(cx, cy, radius, start_angle, end_angle, false);
      g.stroke();
    }
  }

  void drawVitalsPanel(fs::Ctx2D& g, int w, int h) {
    (void)w;
    const double px = 16.0;
    const double pw = 252.0;
    const double ph = 98.0;
    const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

    g.fillStyle("rgba(10, 16, 24, 0.68)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 8.0);
    g.fill();

    g.strokeStyle("rgba(130, 185, 220, 0.35)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 8.0);
    g.stroke();

    const double hp = std::max(0.0, static_cast<double>(hud_state.health));
    const double max_hp = std::max(0.0, static_cast<double>(hud_state.max_health));
    const double hp_frac = max_hp > 0.0 ? std::clamp(hp / max_hp, 0.0, 1.0) : 0.0;

    int hp_r = 72;
    int hp_g = 222;
    int hp_b = 128;
    if (hp_frac <= 0.25) {
      hp_r = 245;
      hp_g = 62;
      hp_b = 70;
    } else if (hp_frac <= 0.50) {
      hp_r = 255;
      hp_g = 196;
      hp_b = 64;
    }

    const double ar = std::max(0.0, static_cast<double>(hud_state.armor));
    const double max_ar = std::max(0.0, static_cast<double>(hud_state.max_armor));
    const double ar_frac = max_ar > 0.0 ? std::clamp(ar / max_ar, 0.0, 1.0) : 0.0;

    const double bar_x = px + 58.0;
    const double bar_w = pw - 110.0;
    const double bar_h = 10.0;

    g.font("700 12px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");

    const double hp_row_y = py + 22.0;
    g.fillStyle("rgba(220, 236, 248, 0.92)");
    g.fillText("HP", px + 12.0, hp_row_y);
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(bar_x, hp_row_y - bar_h * 0.5, bar_w, bar_h, 3.0);
    g.fill();
    if (hp_frac > 0.0) {
      g.fillStyle(rgbaCss(hp_r, hp_g, hp_b, 0.95));
      g.beginPath();
      g.roundRect(bar_x, hp_row_y - bar_h * 0.5, std::max(2.0, bar_w * hp_frac), bar_h, 3.0);
      g.fill();
    }
    g.textAlign("right");
    g.fillStyle(rgbaCss(hp_r, hp_g, hp_b, 0.98));
    g.fillText(std::to_string(static_cast<int>(std::lround(hp))), px + pw - 12.0, hp_row_y);

    const double ar_row_y = py + 48.0;
    g.textAlign("left");
    g.fillStyle("rgba(220, 236, 248, 0.92)");
    g.fillText("ARMOR", px + 12.0, ar_row_y);
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(bar_x, ar_row_y - bar_h * 0.5, bar_w, bar_h, 3.0);
    g.fill();
    if (ar_frac > 0.0) {
      g.fillStyle("rgba(64, 214, 250, 0.95)");
      g.beginPath();
      g.roundRect(bar_x, ar_row_y - bar_h * 0.5, std::max(2.0, bar_w * ar_frac), bar_h, 3.0);
      g.fill();
    }
    g.textAlign("right");
    g.fillStyle("rgba(104, 224, 255, 0.98)");
    g.fillText(std::to_string(static_cast<int>(std::lround(ar))), px + pw - 12.0, ar_row_y);

    // Consumable counters: [4] PLATES and [5] MEDKIT.
    const double pill_y = py + 66.0;
    const double pill_h = 22.0;
    const double pill_gap = 8.0;
    const double pill_w = (pw - 24.0 - pill_gap) * 0.5;
    const double left_x = px + 12.0;
    const double right_x = left_x + pill_w + pill_gap;

    const bool plate_active = (hud_state.armor_plates > 0);
    g.fillStyle(plate_active ? "rgba(64, 160, 255, 0.22)" : "rgba(255, 255, 255, 0.06)");
    g.beginPath();
    g.roundRect(left_x, pill_y, pill_w, pill_h, 4.0);
    g.fill();
    g.strokeStyle(plate_active ? "rgba(96, 196, 255, 0.72)" : "rgba(130, 185, 220, 0.24)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(left_x, pill_y, pill_w, pill_h, 4.0);
    g.stroke();
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle(plate_active ? "rgba(190, 232, 255, 0.98)" : "rgba(154, 180, 203, 0.62)");
    g.fillText("[4] PLATES: " + std::to_string(hud_state.armor_plates),
               left_x + pill_w * 0.5,
               pill_y + pill_h * 0.5 + 0.5);

    const bool med_active = (hud_state.medkits > 0);
    g.fillStyle(med_active ? "rgba(72, 214, 162, 0.20)" : "rgba(255, 255, 255, 0.06)");
    g.beginPath();
    g.roundRect(right_x, pill_y, pill_w, pill_h, 4.0);
    g.fill();
    g.strokeStyle(med_active ? "rgba(72, 214, 162, 0.72)" : "rgba(130, 185, 220, 0.24)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(right_x, pill_y, pill_w, pill_h, 4.0);
    g.stroke();
    g.textAlign("center");
    g.fillStyle(med_active ? "rgba(164, 246, 214, 0.98)" : "rgba(154, 180, 203, 0.62)");
    g.fillText("[5] MEDKIT: " + std::to_string(hud_state.medkits),
               right_x + pill_w * 0.5,
               pill_y + pill_h * 0.5 + 0.5);
    g.textAlign("left");
  }

  void drawWeaponPanel(fs::Ctx2D& g, int w, int h) {
    const double pw = 244.0;
    const double ph = 98.0;
    const double px = std::max(8.0, static_cast<double>(w) - pw - 16.0);
    const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

    g.fillStyle("rgba(10, 16, 24, 0.68)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 8.0);
    g.fill();

    g.strokeStyle("rgba(130, 185, 220, 0.35)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 8.0);
    g.stroke();

    g.font("700 12px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(226, 240, 252, 0.95)");
    g.fillText(hud_state.weapon_name, px + 12.0, py + 16.0);

    const std::string mode_text = fireModeLabel(hud_state.fire_mode);
    const double badge_w = 52.0;
    const double badge_h = 18.0;
    const double badge_x = px + pw - badge_w - 12.0;
    const double badge_y = py + 7.0;
    g.fillStyle("rgba(64, 160, 255, 0.26)");
    g.beginPath();
    g.roundRect(badge_x, badge_y, badge_w, badge_h, 4.0);
    g.fill();
    g.strokeStyle("rgba(96, 196, 255, 0.85)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(badge_x, badge_y, badge_w, badge_h, 4.0);
    g.stroke();
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(176, 228, 255, 0.98)");
    g.fillText(mode_text, badge_x + badge_w * 0.5, badge_y + badge_h * 0.5 + 0.5);

    // Equipped attachment loadout badge.
    const double att_w = pw - 24.0;
    const double att_h = 18.0;
    const double att_x = px + 12.0;
    const double att_y = py + 29.0;
    g.fillStyle("rgba(72, 214, 162, 0.16)");
    g.beginPath();
    g.roundRect(att_x, att_y, att_w, att_h, 4.0);
    g.fill();
    g.strokeStyle("rgba(72, 214, 162, 0.55)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(att_x, att_y, att_w, att_h, 4.0);
    g.stroke();
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle("rgba(176, 244, 222, 0.98)");
    g.fillText("ATTACH: " + hud_state.attachment_summary,
               att_x + att_w * 0.5,
               att_y + att_h * 0.5 + 0.5);

    const bool low_ammo = (hud_state.ammo_in_mag <= 5);
    const bool empty_ammo = (hud_state.ammo_in_mag == 0 && !hud_state.round_in_chamber);
    const int ammo_r = empty_ammo ? 245 : (low_ammo ? 255 : 250);
    const int ammo_g = empty_ammo ? 62 : (low_ammo ? 196 : 252);
    const int ammo_b = empty_ammo ? 70 : (low_ammo ? 64 : 255);

    std::string mag_text = std::to_string(hud_state.ammo_in_mag);
    if (hud_state.round_in_chamber) {
      mag_text += "+1";
    }

    g.font("700 24px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(ammo_r, ammo_g, ammo_b, 0.98));
    g.fillText(mag_text, px + 12.0, py + 62.0);

    const double mag_w = g.measureText(mag_text).width;
    const std::string reserve_text = "/ " + std::to_string(hud_state.reserve_ammo);
    g.font("600 14px ui-monospace, monospace");
    g.fillStyle("rgba(176, 200, 220, 0.90)");
    g.fillText(reserve_text, px + 12.0 + mag_w + 10.0, py + 66.0);

    if (isReloadingPhase(hud_state.weapon_phase, hud_state.reload_progress)) {
      const double progress = std::clamp(hud_state.reload_progress, 0.0, 1.0);
      const double rx = px + 12.0;
      const double rw = pw - 24.0;
      const double ry = py + ph - 11.0;
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(rx, ry, rw, 5.0, 2.5);
      g.fill();
      if (progress > 0.0) {
        g.fillStyle("rgba(64, 214, 250, 0.95)");
        g.beginPath();
        g.roundRect(rx, ry, std::max(2.0, rw * progress), 5.0, 2.5);
        g.fill();
      }
    }
    g.textAlign("left");
  }

  void drawObjectiveBar(fs::Ctx2D& g, int w) {
    const bool is_dom = (game_modes.mode() == shooter::gameplay::GameModeKind::Domination);
    const double bw = 344.0;
    const double bh = is_dom ? 58.0 : 54.0;
    const double by = (w < 1280) ? 44.0 : 12.0;
    const double bx = std::max(12.0, (static_cast<double>(w) - bw) * 0.5);

    g.fillStyle("rgba(10, 16, 24, 0.74)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 8.0);
    g.fill();

    g.strokeStyle(is_dom ? "rgba(96, 196, 255, 0.48)" : "rgba(72, 214, 162, 0.52)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 8.0);
    g.stroke();

    g.font("700 11px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(226, 240, 252, 0.95)");
    const std::string header_left = hud_state.map_label + " | " + hud_state.mode_label;
    g.fillText(header_left, bx + 10.0, by + 14.0);

    g.textAlign("right");
    if (is_dom) {
      const std::string score_txt =
          "BLU " + std::to_string(static_cast<int>(std::lround(hud_state.team0_score))) +
          " : " + std::to_string(static_cast<int>(std::lround(hud_state.team1_score))) +
          " RED";
      g.fillStyle("rgba(168, 224, 255, 0.98)");
      g.fillText(score_txt, bx + bw - 10.0, by + 14.0);
    } else {
      const std::string cred_txt =
          "BAG " + std::to_string(hud_state.backpack_credits) +
          " CR | BANK " + std::to_string(hud_state.extracted_credits) + " CR";
      g.fillStyle("rgba(144, 236, 196, 0.98)");
      g.fillText(cred_txt, bx + bw - 10.0, by + 14.0);
    }

    if (is_dom) {
      const double pad = 8.0;
      const double gap = 6.0;
      const std::size_t count = std::min<std::size_t>(hud_state.zones.size(), 3u);
      const double slot_w = (bw - 2.0 * pad - gap * 2.0) / 3.0;
      const double badge_y = by + 26.0;
      const double badge_h = 25.0;
      for (std::size_t i = 0; i < 3; ++i) {
        const double zx = bx + pad + static_cast<double>(i) * (slot_w + gap);
        int fill_r = 28;
        int fill_g = 38;
        int fill_b = 52;
        int stroke_r = 120;
        int stroke_g = 146;
        int stroke_b = 176;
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
            fill_g = 96;
            fill_b = 178;
            stroke_r = 84;
            stroke_g = 190;
            stroke_b = 255;
          } else if (z.owner_team == 1) {
            fill_r = 168;
            fill_g = 38;
            fill_b = 44;
            stroke_r = 255;
            stroke_g = 104;
            stroke_b = 108;
          }
          if (contested) {
            stroke_r = 255;
            stroke_g = 196;
            stroke_b = 64;
          }
        }

        g.fillStyle(rgbaCss(fill_r, fill_g, fill_b, has_zone ? 0.72 : 0.35));
        g.beginPath();
        g.roundRect(zx, badge_y, slot_w, badge_h, 5.0);
        g.fill();
        g.strokeStyle(rgbaCss(stroke_r, stroke_g, stroke_b, has_zone ? 0.95 : 0.45));
        g.lineWidth(contested ? 1.6 : 1.1);
        g.beginPath();
        g.roundRect(zx, badge_y, slot_w, badge_h, 5.0);
        g.stroke();

        g.font("700 11px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle("rgba(240, 248, 255, 0.96)");
        g.fillText(label, zx + 7.0, badge_y + 10.0);

        if (contested) {
          g.font("700 9px ui-monospace, monospace");
          g.textAlign("right");
          g.fillStyle("rgba(255, 210, 88, 0.98)");
          g.fillText("CONTESTED", zx + slot_w - 5.0, badge_y + 10.0);
        } else if (has_zone) {
          const int pct = static_cast<int>(std::lround(std::abs(progress) * 100.0));
          g.font("600 9px ui-monospace, monospace");
          g.textAlign("right");
          g.fillStyle("rgba(216, 236, 252, 0.88)");
          g.fillText(std::to_string(pct) + "%", zx + slot_w - 5.0, badge_y + 10.0);
        }

        const double bar_x = zx + 7.0;
        const double bar_y = badge_y + 18.0;
        const double bar_w = slot_w - 14.0;
        const double bar_h = 4.0;
        g.fillStyle("rgba(255, 255, 255, 0.16)");
        g.beginPath();
        g.roundRect(bar_x, bar_y, bar_w, bar_h, 2.0);
        g.fill();
        if (has_zone && std::abs(progress) > 0.01) {
          const double frac = std::clamp(std::abs(progress), 0.0, 1.0);
          const double fill_w = std::max(2.0, bar_w * frac);
          const double fx = (progress >= 0.0) ? bar_x : (bar_x + bar_w - fill_w);
          g.fillStyle(progress >= 0.0 ? rgbaCss(84, 196, 255, 0.96)
                                      : rgbaCss(255, 92, 96, 0.96));
          g.beginPath();
          g.roundRect(fx, bar_y, fill_w, bar_h, 2.0);
          g.fill();
        }
      }
    } else {
      const double rx = bx + 10.0;
      const double rw = bw - 20.0;
      const double ry = by + 32.0;
      const double rh = 8.0;
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(rx, ry, rw, rh, 4.0);
      g.fill();
      const double prog = std::clamp(hud_state.extraction_progress, 0.0, 1.0);
      if (prog > 0.0) {
        g.fillStyle("rgba(72, 214, 162, 0.96)");
        g.beginPath();
        g.roundRect(rx, ry, std::max(2.0, rw * prog), rh, 4.0);
        g.fill();
      }
      g.font("600 10px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle(prog > 0.0 ? "rgba(144, 244, 200, 0.96)"
                             : "rgba(176, 200, 220, 0.85)");
      const std::string ex_txt =
          (prog > 0.0)
              ? ("EXTRACTING: " +
                 std::to_string(static_cast<int>(std::lround(prog * 100.0))) + "%")
              : "ENTER EXTRACTION ZONE TO BANK LOOT";
      g.fillText(ex_txt, rx, by + 48.0);
    }
    g.textAlign("left");
  }

  void drawConsumableProgress(fs::Ctx2D& g, int w, int h) {
    if (hud_state.consumable_progress <= 0.0 || hud_state.consumable_label.empty()) {
      return;
    }
    const double bw = 260.0;
    const double bh = 40.0;
    const double bx = (static_cast<double>(w) - bw) * 0.5;
    const double by = static_cast<double>(h) * 0.5 + 64.0;

    g.fillStyle("rgba(10, 16, 24, 0.78)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 7.0);
    g.fill();

    g.strokeStyle("rgba(72, 214, 162, 0.65)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 7.0);
    g.stroke();

    g.font("700 11px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(232, 246, 255, 0.96)");
    g.fillText(hud_state.consumable_label, bx + bw * 0.5, by + 13.0);

    const double bar_x = bx + 14.0;
    const double bar_y = by + 25.0;
    const double bar_w = bw - 28.0;
    const double bar_h = 7.0;
    g.fillStyle("rgba(255, 255, 255, 0.16)");
    g.beginPath();
    g.roundRect(bar_x, bar_y, bar_w, bar_h, 3.5);
    g.fill();
    const double prog = std::clamp(hud_state.consumable_progress, 0.0, 1.0);
    if (prog > 0.0) {
      g.fillStyle("rgba(72, 214, 162, 0.96)");
      g.beginPath();
      g.roundRect(bar_x, bar_y, std::max(2.0, bar_w * prog), bar_h, 3.5);
      g.fill();
    }
    g.textAlign("left");
  }

  void drawTelemetryBar(fs::Ctx2D& g, int w) {
    (void)w;
    const bool ws_live = isWsLive();
    const std::string mode_text = ws_live ? "WS LIVE" : "LOOPBACK";
    const std::string rtt_text =
        "RTT " + std::to_string(static_cast<long long>(std::lround(hud_state.rtt_ms))) + "ms";
    const std::string aoi_text = "AOI " + std::to_string(hud_state.aoi_entity_count);
    const std::string alife_text = "A-LIFE " +
                                   std::to_string(hud_state.alife_online_squads) + "/" +
                                   std::to_string(hud_state.alife_offline_squads);
    const std::string fps_text =
        "FPS " + std::to_string(static_cast<int>(std::lround(fps_ema)));
    const std::string hitbox_text = show_hitboxes ? "HB ON" : "HB OFF";
    const std::string full_text = mode_text + " | " + rtt_text + " | " + aoi_text +
                                  " | " + alife_text + " | " + fps_text +
                                  " | " + hitbox_text;

    g.font("600 11px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    const double tw = g.measureText(full_text).width;
    const double bx = 12.0;
    const double by = 12.0;
    const double bw = tw + 20.0;
    const double bh = 26.0;

    g.fillStyle("rgba(10, 16, 24, 0.66)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.fill();

    g.strokeStyle(ws_live ? "rgba(72, 214, 162, 0.55)"
                          : "rgba(130, 185, 220, 0.35)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.stroke();

    g.fillStyle("rgba(224, 240, 252, 0.94)");
    g.fillText(full_text, bx + 10.0, by + bh * 0.5 + 0.5);
  }

  void drawKillFeed(fs::Ctx2D& g, int w) {
    if (hud_state.kill_feed.empty()) {
      return;
    }
    const double row_h = 24.0;
    const double row_gap = 5.0;
    const double right_margin = 14.0;
    double y = 108.0;  // Keep clear of top-right connection panel and objective bar.

    g.font("700 12px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");

    for (auto it = hud_state.kill_feed.rbegin(); it != hud_state.kill_feed.rend(); ++it) {
      const auto& entry = *it;
      if (entry.lifetime_s <= 0.0 || entry.age_s >= entry.lifetime_s) {
        continue;
      }
      const double remaining = std::clamp(1.0 - (entry.age_s / entry.lifetime_s), 0.0, 1.0);
      const double alpha = std::clamp(remaining * 1.15, 0.0, 1.0);
      if (alpha <= 0.02) {
        continue;
      }
      const double tw = g.measureText(entry.text).width;
      const double bw = std::min(static_cast<double>(w) - 28.0, tw + 24.0);
      const double bx = std::max(8.0, static_cast<double>(w) - right_margin - bw);

      g.fillStyle(rgbaCss(10, 16, 24, 0.62 * alpha));
      g.beginPath();
      g.roundRect(bx, y, bw, row_h, 5.0);
      g.fill();

      g.fillStyle(entry.is_headshot ? rgbaCss(255, 38, 46, 0.96 * alpha)
                                    : rgbaCss(96, 178, 236, 0.85 * alpha));
      g.beginPath();
      g.roundRect(bx, y, 4.0, row_h, 2.0);
      g.fill();

      g.fillStyle(entry.is_headshot ? rgbaCss(255, 118, 122, alpha)
                                    : rgbaCss(236, 244, 252, alpha));
      g.fillText(entry.text, bx + 12.0, y + row_h * 0.5 + 0.5);

      y += row_h + row_gap;
    }
  }

  void drawPointerLockHint(fs::Ctx2D& g, int w, int h) {
    const bool locked = (fs::dom::pointerLockElement() == canvas);
    std::string hint;
    if (!locked) {
      hint = "CLICK CANVAS TO LOCK MOUSE  |  ESC TO RELEASE";
      if (ws_client && !ws_client->isConnected() && !ws_url.empty()) {
        hint = "CONNECTING WS: " + ws_url + "  |  CLICK CANVAS TO PLAY LOOPBACK";
      }
    } else if (ws_client && !ws_client->isConnected() && !ws_url.empty()) {
      hint = "WS CONNECTING: " + ws_url;
    }
    if (hint.empty()) {
      return;
    }

    g.font("700 12px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    const double tw = g.measureText(hint).width;
    const double bw = std::min(static_cast<double>(w) - 24.0, tw + 24.0);
    const double bh = 26.0;
    const double bx = (static_cast<double>(w) - bw) * 0.5;
    const double by = std::max(44.0, static_cast<double>(h) - 52.0);

    g.fillStyle("rgba(10, 16, 24, 0.72)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.fill();

    g.strokeStyle("rgba(130, 185, 220, 0.42)");
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.stroke();

    g.fillStyle("rgba(224, 240, 252, 0.94)");
    g.fillText(hint, bx + bw * 0.5, by + bh * 0.5 + 0.5);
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

    drawCrosshair(hud_ctx, w, h);
    drawHitMarker(hud_ctx, w, h);
    drawDamageIndicators(hud_ctx, w, h);
    drawVitalsPanel(hud_ctx, w, h);
    drawWeaponPanel(hud_ctx, w, h);
    drawObjectiveBar(hud_ctx, w);
    drawConsumableProgress(hud_ctx, w, h);
    drawTelemetryBar(hud_ctx, w);
    drawKillFeed(hud_ctx, w);
    drawPointerLockHint(hud_ctx, w, h);
  }

  void updateHudState(double dt_s) {
    const bool ws_live = isWsLive();
    const shooter::net::PredictedClient& pred =
        ws_live ? ws_client->predicted() : client;
    const shooter::CharacterProxyState& predicted_ch = pred.localPredictedState();
    const shooter::CharacterProxyState& ch =
        (ws_live && ws_consumable_initialized) ? ws_consumable_state : predicted_ch;
    const auto& ws = pred.localWeaponState();
    const shooter::weapons::WeaponSpec& base_spec =
        shooter::weapons::findWeaponPreset(ws.weapon_id);
    const shooter::weapons::WeaponSpec spec =
        (ws.weapon_id == 1) ? active_carbine_spec : base_spec;
    const double phase_dur =
        (ws.phase == shooter::weapons::WeaponPhase::ReloadingEmpty)
            ? spec.reload_empty_s
            : spec.reload_tactical_s;

    hud_state.health = ch.health;
    hud_state.max_health = 100.0f;
    hud_state.armor = ch.armor;
    hud_state.max_armor = 50.0f;
    switch (ws.weapon_id) {
      case 2:
        hud_state.weapon_name = "PISTOL 9MM";
        break;
      case 3:
        hud_state.weapon_name = "DMR 7.62";
        break;
      case 1:
      default:
        hud_state.weapon_name = "CARBINE 5.56";
        break;
    }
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
    const double base_spread =
        spec.spread_hip_base_rad * (1.0 - ws.ads_alpha) +
        spec.spread_ads_base_rad * ws.ads_alpha;
    hud_state.effective_spread_rad = base_spread + ws.spread_bloom_rad;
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
        (game_modes.mode() == shooter::gameplay::GameModeKind::Domination)
            ? "DOMINATION"
            : "EXTRACTION";
    hud_state.team0_score = game_modes.teamScore(0);
    hud_state.team1_score = game_modes.teamScore(1);
    hud_state.winner_team = game_modes.winnerTeam();
    hud_state.zones.clear();
    for (const auto& zone : game_modes.captureZones()) {
      hud_state.zones.push_back(shooter::render::HudZoneBadge{
          zone.label, zone.owner_team, zone.progress, zone.contested});
    }
    hud_state.attachment_summary = attachmentLoadoutLabel(attachment_loadout_index);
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
      if (!was_live && now_live) {
        hud_state.pushKillFeed("WS: connected " + ws_url);
      } else if (was_live && !now_live) {
        hud_state.pushKillFeed("WS: disconnected; fallback to loopback");
        pending_combat_events.clear();
      }
      ws_was_live = now_live;
      if (now_live) {
        ws_ping_timer_s += dt_s;
        if (ws_ping_timer_s >= 0.5) {
          ws_ping_timer_s = 0.0;
          ws_client->sendPing(sim_time_s);
        }
      }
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
    } else {
      const double rewind_preview_s =
          std::clamp(0.5 * static_cast<double>(emulated_rtt_ms) * 0.001, 0.0, 0.45);
      pe_scene.syncFromWorld(server, client, show_hitboxes, rewind_preview_s, dt_s);
    }

    // Apply attachment-driven ADS FOV scale onto the active camera.
    if (pe_scene.camera) {
      const shooter::net::PredictedClient& active_pred =
          isWsLive() ? ws_client->predicted() : client;
      const double ads_alpha =
          std::clamp(active_pred.localWeaponState().ads_alpha, 0.0, 1.0);
      constexpr double kBaseFovDeg = 75.0;
      const double fov_scale = std::clamp(attachment_mods.ads_fov_scale, 0.20, 1.0);
      const double fov_deg =
          kBaseFovDeg * (1.0 - ads_alpha + fov_scale * ads_alpha);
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

    renderer.setPixelRatio(std::clamp(fs::plat::devicePixelRatio(), 1.0, 2.0));
    resizeRenderer();

    auto audio_engine = std::make_unique<fs::audio::SpatialAudioEngine>();
    if (audio_engine->init()) {
      audio_engine->registerDefaultCombatClips();
      audio = std::move(audio_engine);
      setupSuppressedAudioClip();
    } else {
      fs::plat::warn("[shooter_web] SpatialAudioEngine unavailable; running silent");
    }

    // Parse query string: ?connect=ws://...&map=parkhaus|range&mode=domination|extraction
    const std::string search = fs::plat::locationSearch();
    const std::string map_param = toLowerAscii(extractQueryParam(search, "map"));
    const std::string mode_param = toLowerAscii(extractQueryParam(search, "mode"));
    ws_url = extractQueryParam(search, "connect");
    is_parkhaus_map = (map_param == "parkhaus");
    map_label = is_parkhaus_map ? "PARKHAUS 4F" : "RANGE";
    const bool start_extraction = (mode_param == "extraction");

    shooter::ArenaGeometrySpec range_spec{};
    shooter::Vec3 spawn_pos{0.0, 0.0, 18.0};
    shooter::spatial::ParkhausArenaInfo* parkhaus_info_ptr = nullptr;
    shooter::spatial::ParkhausArenaInfo parkhaus_info{};

    if (is_parkhaus_map) {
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
    if (parkhaus_info_ptr != nullptr && !parkhaus_info_ptr->bot_spawns.empty()) {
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

    // Initialize Step 4 / Step 5 gameplay state.
    player_inventory.grantDefaultKit();
    configureGameMode(start_extraction);
    configureActionMap();
    attachment_loadout_index = 0;
    applyCurrentAttachmentLoadout();

    if (!ws_url.empty()) {
      ws_client = std::make_unique<shooter::net::WsShooterClient>();
      if (ws_client->connect(ws_url, 0)) {
        hud_state.pushKillFeed("WS: connecting " + ws_url);
      } else {
        hud_state.pushKillFeed("WS: connect failed " + ws_url);
      }
    } else {
      hud_state.pushKillFeed(std::string("LOOPBACK: ") + map_label + " READY");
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

}  // namespace

int main() {
  static std::unique_ptr<WebShooterApp> app = std::make_unique<WebShooterApp>();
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

#else

int main() {
  std::fprintf(stderr, "[shooter_web] built without Progressive Engine support\n");
  return 1;
}

#endif
