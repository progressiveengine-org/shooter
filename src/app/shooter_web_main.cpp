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
#include "gameplay/mod_pack.hpp"
#include "gameplay/squad_and_tactical.hpp"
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
#include "render/combat_hud.hpp"
#include "spatial/parkhaus_glb.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPlateActionDurationS = 1.8;
constexpr double kMedkitActionDurationS = 2.5;
constexpr double kSmokeCooldownS = 2.5;
constexpr double kFlashCooldownS = 2.0;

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

  // Step 6 tactical survival state: snapshot interpolation, squad pings, utility, mod pack.
  shooter::net::SnapshotInterpolator interpolator;
  shooter::gameplay::SquadCoordinator squad;
  shooter::gameplay::TacticalUtilitySystem tactical;
  shooter::gameplay::ModPack mod_pack = shooter::gameplay::ModPackLoader::makeDefaultPack();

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
    action_map.bindKey("on_foot", "ping", "KeyZ");
    action_map.clearActionBindings("on_foot", "smoke");
    action_map.bindKey("on_foot", "smoke", "KeyX");
    action_map.bindKey("on_foot", "smoke", "Digit6");
    action_map.clearActionBindings("on_foot", "flashbang");
    action_map.bindKey("on_foot", "flashbang", "KeyC");
    action_map.clearActionBindings("on_foot", "inventory");
    action_map.bindKey("on_foot", "inventory", "Tab");
    action_map.bindKey("on_foot", "inventory", "KeyI");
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
        } else if (ev.code == "KeyG" || ev.code == "Digit3") {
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
          hud_state.pushKillFeed("[ALL] LOOPBACK RTT: " + std::to_string(next_rtt) + " ms");
        } else if (ev.code == "KeyH") {
          show_hitboxes = !show_hitboxes;
          hud_state.pushKillFeed(show_hitboxes ? "[ALL] HITBOXES: ON" : "[ALL] HITBOXES: OFF");
        } else if (ev.code == "KeyT") {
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
          if (hud_state.inventory_open) {
            hud_state.inventory_open = false;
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
    hud_state.pushKillFeed(next_extraction ? "[ALL] MODE: EXTRACTION RAID"
                                           : "[ALL] MODE: DOMINATION");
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
            headshot ? "[COMBAT] YOU [HEADSHOT] -> TARGET"
                     : "[COMBAT] YOU -> TARGET";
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

    // Register enemy near-miss tracers for tactical suppression feedback.
    for (const auto& tracer : tracers) {
      if (shooter::distance(tracer.start, eye_pos) > 2.2) {
        tactical.registerNearMiss(tracer.start, tracer.end, eye_pos, 3.0);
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
      hud_state.inventory_open = !hud_state.inventory_open;
      hud_state.pushKillFeed(hud_state.inventory_open
                                 ? "[ALL] INVENTORY & STASH OPENED"
                                 : "[ALL] INVENTORY & STASH CLOSED");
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

    // KeyE: pickup nearest loot drop within 3.0 m.
    if (action_map.wasPressed("interact")) {
      shooter::gameplay::LootItem picked{};
      if (loot_registry.tryPickupNearest(player_pos, 3.0, player_inventory, &picked)) {
        hud_state.pushKillFeed("[LOOT] PICKED: " + picked.label);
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
          hud_state.pushKillFeed("[LOOT] +ARMOR PLATE (" +
                                 std::to_string(player_inventory.armor_plates) + ")");
        } else if (picked.kind == shooter::gameplay::LootItemKind::Medkit) {
          hud_state.pushKillFeed("[LOOT] +MEDKIT (" +
                                 std::to_string(player_inventory.medkits) + ")");
        } else if (picked.kind == shooter::gameplay::LootItemKind::ValuableIntel) {
          hud_state.pushKillFeed("[LOOT] +INTEL " + std::to_string(picked.value_credits) +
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
              "[LOOT] EXTRACTED: " + std::to_string(receipt.credits_extracted) + " CR (" +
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
    tickGameplaySystems(local_pos, false, shooter::kFixedDt);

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
          interpolator.pushSnapshot(decoded, sim_time_s);
        }
      }
    }

    updatePrevHealthMaps();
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
    g.fillText(hud_state.weapon_name, px + 10.0, py + 14.0);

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
    g.fillText(hud_state.caliber_label, att_x + 6.0, att_y + att_h * 0.5 + 0.5);
    g.textAlign("right");
    g.fillStyle("rgba(188, 204, 178, 0.92)");
    g.fillText(fitTextLabel(hud_state.attachment_summary, compact ? 19u : 22u),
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
    }
    g.textAlign("left");
  }

  void drawObjectiveBar(fs::Ctx2D& g, int w) {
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

      // Slot label
      g.font("700 8.5px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle(active ? "rgba(244, 230, 190, 0.98)" : "rgba(206, 216, 196, 0.90)");
      g.fillText(fitTextLabel(slot.label, compact ? 7u : 8u), sx + slot_w * 0.5, y + slot_h - 14.0);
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

  void drawInventoryOverlay(fs::Ctx2D& g, int w, int h) {
    const double sw = static_cast<double>(w);
    const double sh = static_cast<double>(h);
    // Dimmed backdrop
    g.fillStyle("rgba(6, 9, 8, 0.62)");
    g.fillRect(0.0, 0.0, sw, sh);

    const double mw = std::max(420.0, std::min(620.0, sw - 32.0));
    const double mh = std::max(300.0, std::min(410.0, sh - 40.0));
    const double mx = (sw - mw) * 0.5;
    const double my = (sh - mh) * 0.5;

    g.fillStyle("rgba(15, 20, 18, 0.96)");
    g.beginPath();
    g.roundRect(mx, my, mw, mh, 8.0);
    g.fill();

    g.strokeStyle("rgba(216, 169, 72, 0.72)");
    g.lineWidth(1.4);
    g.beginPath();
    g.roundRect(mx, my, mw, mh, 8.0);
    g.stroke();

    // Modal header
    g.font("700 13px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle("rgba(242, 214, 138, 0.98)");
    g.fillText("GRID INVENTORY & STASH", mx + 16.0, my + 20.0);

    g.font("600 10px ui-monospace, monospace");
    g.textAlign("right");
    g.fillStyle("rgba(166, 180, 154, 0.90)");
    g.fillText("[TAB / I] CLOSE", mx + mw - 16.0, my + 20.0);

    g.strokeStyle("rgba(116, 134, 102, 0.35)");
    g.lineWidth(1.0);
    g.beginPath();
    g.moveTo(mx + 12.0, my + 34.0);
    g.lineTo(mx + mw - 12.0, my + 34.0);
    g.stroke();

    // Equipped gear & stash summary column
    const double left_w = 196.0;
    const double lx = mx + 16.0;
    double ly = my + 54.0;
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.fillText("EQUIPPED LOADOUT", lx, ly);
    ly += 18.0;

    g.font("600 10px ui-monospace, monospace");
    g.fillStyle("rgba(220, 228, 210, 0.92)");
    g.fillText("PRIMARY: " + fitTextLabel(hud_state.weapon_name, 18u), lx, ly);
    ly += 15.0;
    g.fillText("CALIBER: " + hud_state.caliber_label, lx, ly);
    ly += 15.0;
    g.fillText("PLATES: " + std::to_string(hud_state.armor_plates) +
                   "  MEDKIT: " + std::to_string(hud_state.medkits),
               lx, ly);
    ly += 15.0;
    g.fillText("FRAG: " + std::to_string(frag_grenades) +
                   "  SMOKE: " + std::to_string(smoke_charges),
               lx, ly);
    ly += 15.0;
    g.fillText("ATTACH: " + fitTextLabel(hud_state.attachment_summary, 16u), lx, ly);
    ly += 24.0;

    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.font("700 10px ui-monospace, monospace");
    g.fillText("STASH CREDITS", lx, ly);
    ly += 18.0;
    g.font("700 14px ui-monospace, monospace");
    g.fillStyle("rgba(132, 232, 180, 0.98)");
    g.fillText(std::to_string(hud_state.extracted_credits) + " CR", lx, ly);
    ly += 18.0;
    g.font("600 10px ui-monospace, monospace");
    g.fillStyle("rgba(176, 192, 166, 0.90)");
    g.fillText("RAID BAG: " + std::to_string(hud_state.backpack_credits) + " CR", lx, ly);

    // Carry weight bar (kg / max kg)
    const double wy = my + mh - 46.0;
    g.fillStyle("rgba(220, 228, 210, 0.92)");
    g.font("700 10px ui-monospace, monospace");
    g.fillText("LOAD", lx, wy - 4.0);
    char wt_buf[64];
    std::snprintf(wt_buf,
                  sizeof(wt_buf),
                  "%.1f / %.1f kg",
                  hud_state.carry_weight_kg,
                  hud_state.max_carry_weight_kg);
    g.textAlign("right");
    g.fillStyle("rgba(232, 204, 128, 0.96)");
    g.fillText(wt_buf, lx + left_w - 6.0, wy - 4.0);
    g.textAlign("left");

    const double wfrac =
        hud_state.max_carry_weight_kg > 0.01
            ? std::clamp(hud_state.carry_weight_kg / hud_state.max_carry_weight_kg, 0.0, 1.0)
            : 0.0;
    g.fillStyle("rgba(255, 255, 255, 0.12)");
    g.beginPath();
    g.roundRect(lx, wy + 4.0, left_w - 6.0, 8.0, 3.0);
    g.fill();
    if (wfrac > 0.0) {
      g.fillStyle(wfrac > 0.85 ? "rgba(240, 76, 72, 0.95)" : "rgba(216, 169, 72, 0.95)");
      g.beginPath();
      g.roundRect(lx, wy + 4.0, std::max(2.0, (left_w - 6.0) * wfrac), 8.0, 3.0);
      g.fill();
    }

    // Right side: 5x4 Backpack Grid
    const double gx = mx + left_w + 32.0;
    const double gw = mw - left_w - 48.0;
    const double gy = my + 50.0;
    const double gh = mh - 70.0;
    const int cols = 5;
    const int rows = 4;
    const double cell_gap = 5.0;
    const double cell_w = (gw - cell_gap * (cols - 1)) / static_cast<double>(cols);
    const double cell_h = (gh - cell_gap * (rows - 1)) / static_cast<double>(rows);

    g.font("700 10px ui-monospace, monospace");
    g.fillStyle("rgba(216, 169, 72, 0.95)");
    g.fillText("BACKPACK (5x4)", gx, my + 40.0);

    for (int r = 0; r < rows; ++r) {
      for (int c = 0; c < cols; ++c) {
        const int idx = r * cols + c;
        const double cx = gx + static_cast<double>(c) * (cell_w + cell_gap);
        const double cy = gy + static_cast<double>(r) * (cell_h + cell_gap);

        const bool occupied =
            static_cast<std::size_t>(idx) < hud_state.backpack_cells.size();
        if (!occupied) {
          g.fillStyle("rgba(22, 29, 24, 0.72)");
          g.beginPath();
          g.roundRect(cx, cy, cell_w, cell_h, 4.0);
          g.fill();
          g.strokeStyle("rgba(116, 134, 102, 0.28)");
          g.lineWidth(1.0);
          g.beginPath();
          g.roundRect(cx, cy, cell_w, cell_h, 4.0);
          g.stroke();
          continue;
        }

        const auto& cell = hud_state.backpack_cells[static_cast<std::size_t>(idx)];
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

        g.fillStyle(rgbaCss(cr, cg, cb, 0.16));
        g.beginPath();
        g.roundRect(cx, cy, cell_w, cell_h, 4.0);
        g.fill();
        g.strokeStyle(rgbaCss(cr, cg, cb, 0.78));
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(cx, cy, cell_w, cell_h, 4.0);
        g.stroke();

        const std::size_t max_lbl =
            std::max<std::size_t>(5u, static_cast<std::size_t>((cell_w - 8.0) / 5.6));
        const std::size_t max_sub =
            std::max<std::size_t>(6u, static_cast<std::size_t>((cell_w - 8.0) / 5.2));
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(cr, cg, cb, 0.98));
        g.fillText(fitTextLabel(cell.label, max_lbl), cx + 4.0, cy + cell_h * 0.36);

        g.font("600 8px ui-monospace, monospace");
        g.fillStyle("rgba(226, 232, 216, 0.90)");
        std::string sub = "x" + std::to_string(cell.quantity);
        if (cell.value_credits > 0) {
          sub += " " + std::to_string(cell.value_credits) + "cr";
        }
        g.fillText(fitTextLabel(sub, max_sub), cx + 4.0, cy + cell_h * 0.72);
      }
    }
    g.textAlign("left");
  }

  void drawPointerLockHint(fs::Ctx2D& g, int w, int h) {
    if (hud_state.inventory_open) {
      return;
    }
    const bool locked = (fs::dom::pointerLockElement() == canvas);
    std::string hint;
    if (!locked) {
      hint = "CLICK CANVAS TO LOCK MOUSE  |  TAB / I INVENTORY  |  ESC RELEASE";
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
    drawCompassStrip(hud_ctx, w);
    drawObjectiveBar(hud_ctx, w);
    drawSquadFrame(hud_ctx, w, h);
    drawTacticalRadar(hud_ctx, w, h);
    drawCrosshair(hud_ctx, w, h);
    drawHitMarker(hud_ctx, w, h);
    drawDamageIndicators(hud_ctx, w, h);
    drawVitalsPanel(hud_ctx, w, h);
    drawChatLogBox(hud_ctx, w, h);
    drawQuickBar(hud_ctx, w, h);
    drawWeaponPanel(hud_ctx, w, h);
    drawConsumableProgress(hud_ctx, w, h);
    drawPointerLockHint(hud_ctx, w, h);
    if (hud_state.inventory_open) {
      drawInventoryOverlay(hud_ctx, w, h);
    }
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
    hud_state.stamina = static_cast<float>(std::clamp(stamina, 0.0, 100.0));
    hud_state.max_stamina = 100.0f;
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

    // Step 6 Tactical Survival MMO HUD telemetry.
    hud_state.heading_deg = wrapHeadingDeg(static_cast<double>(-yaw_rad) * 180.0 / kPi);
    hud_state.radar_range_m = 60.0;
    hud_state.cluster_cell_label =
        "CELL " + std::to_string((server.currentTick() / 600u) % 8u);
    hud_state.inventory_open = hud_state.inventory_open;
    hud_state.max_carry_weight_kg = mod_pack.rules.max_carry_weight_kg;
    hud_state.flash_blind_alpha = std::clamp(tactical.flashAlpha(), 0.0, 1.0);
    hud_state.suppression_alpha = std::clamp(tactical.suppressionAlpha(), 0.0, 1.0);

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
        1, "CARBINE", static_cast<int>(hud_state.ammo_in_mag), ws.weapon_id == 1, 0.0});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        2, "PISTOL", -1, ws.weapon_id == 2, 0.0});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        3, "FRAG", frag_grenades, false, 0.0});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        4, "PLATE", static_cast<int>(hud_state.armor_plates), player_inventory.using_plate, plate_prog});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        5, "MEDKIT", static_cast<int>(hud_state.medkits), player_inventory.using_medkit, med_prog});
    hud_state.quick_slots.push_back(shooter::render::HudQuickSlot{
        6,
        "SMOKE",
        smoke_charges,
        false,
        smoke_cooldown_s > 0.0 ? std::clamp(1.0 - smoke_cooldown_s / kSmokeCooldownS, 0.0, 1.0)
                               : 0.0});

    // Backpack 5x4 grid cells populated from PlayerInventory + equipped consumables.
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
          item.label, item.quantity, item.value_credits, cat});
    }
    if (hud_state.backpack_cells.size() < 20u && hud_state.armor_plates > 0u) {
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          "ARMOR PLATE",
          static_cast<std::uint16_t>(hud_state.armor_plates),
          150u,
          1});
    }
    if (hud_state.backpack_cells.size() < 20u && hud_state.medkits > 0u) {
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          "FIELD MEDKIT",
          static_cast<std::uint16_t>(hud_state.medkits),
          200u,
          2});
    }
    if (hud_state.backpack_cells.size() < 20u && smoke_charges > 0) {
      hud_state.backpack_cells.push_back(shooter::render::HudInventoryCell{
          "SMOKE CHARGE",
          static_cast<std::uint16_t>(smoke_charges),
          80u,
          3});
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

    // Initialize Step 4 / Step 5 / Step 6 gameplay and tactical state.
    player_spawn_pos = spawn_pos;
    player_inventory.grantDefaultKit();
    configureGameMode(start_extraction);
    configureActionMap();
    attachment_loadout_index = 0;
    applyCurrentAttachmentLoadout();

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
