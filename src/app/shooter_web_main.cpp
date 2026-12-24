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
#include <unordered_set>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "ai/tactical_ai_alife.hpp"
#include "audio/spatial3d.h"
#include "engine/engine.h"
#include "engine/renderer.h"
#include "net/bitstream.hpp"
#include "net/sim_loopback.hpp"
#include "net/ws_bridge.hpp"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/glhost.h"
#include "platform/plat.h"
#include "render/combat_hud.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;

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

bool isReloadingPhase(shooter::weapons::WeaponPhase phase,
                      double reload_progress) noexcept {
  return phase == shooter::weapons::WeaponPhase::ReloadingTactical ||
         phase == shooter::weapons::WeaponPhase::ReloadingEmpty ||
         reload_progress > 0.0;
}

std::string extractConnectUrl(const std::string& search) {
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
    if (eq != std::string::npos && part.substr(0, eq) == "connect") {
      const std::string val = part.substr(eq + 1);
      std::string decoded;
      decoded.reserve(val.size());
      for (std::size_t i = 0; i < val.size(); ++i) {
        if (val[i] == '%' && i + 2 < val.size()) {
          auto hexVal = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
          };
          const int hi = hexVal(val[i + 1]);
          const int lo = hexVal(val[i + 2]);
          if (hi >= 0 && lo >= 0) {
            decoded.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
            continue;
          }
        }
        decoded.push_back(val[i]);
      }
      return decoded;
    }
    if (amp >= q.size()) {
      break;
    }
    pos = amp + 1;
  }
  return {};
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
  bool mouse_fire = false;
  bool mouse_ads = false;

  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;
  std::uint16_t one_shot_buttons = shooter::InputButton::kNone;
  std::unordered_set<std::string> held_keys;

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

  bool isKeyHeld(const char* code) const {
    return held_keys.find(code) != held_keys.end();
  }

  bool isWsLive() const noexcept {
    return (ws_client != nullptr && ws_client->isConnected());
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
      unlockAudio();
      held_keys.insert(ev.code);
      if (!ev.repeat) {
        if (ev.code == "KeyR") {
          one_shot_buttons |= shooter::InputButton::kReload;
        } else if (ev.code == "KeyG") {
          one_shot_buttons |= shooter::InputButton::kThrowGrenade;
        } else if (ev.code == "KeyB") {
          one_shot_buttons |= shooter::InputButton::kToggleFireMode;
        } else if (ev.code == "Digit1") {
          one_shot_buttons |= shooter::InputButton::kSwitchPrimary;
        } else if (ev.code == "Digit2") {
          one_shot_buttons |= shooter::InputButton::kSwitchSecondary;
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
      held_keys.erase(ev.code);
    };

    auto on_pointer_down = [this](fs::dom::Event& ev) {
      unlockAudio();
      if (fs::dom::pointerLockElement() != canvas) {
        canvas.requestPointerLock();
      }
      if (ev.button == 0) {
        mouse_fire = true;
      } else if (ev.button == 2) {
        mouse_ads = true;
      }
      ev.preventDefault();
    };

    auto on_pointer_up = [this](fs::dom::Event& ev) {
      if (ev.button == 0) {
        mouse_fire = false;
      } else if (ev.button == 2) {
        mouse_ads = false;
      }
    };

    auto on_pointer_move = [this](fs::dom::Event& ev) {
      if (fs::dom::pointerLockElement() != canvas) {
        return;
      }
      if (ev.movementX == 0.0 && ev.movementY == 0.0) {
        return;
      }
      constexpr double kMouseSensitivity = 0.0022;
      yaw_rad = static_cast<float>(
          std::remainder(
              static_cast<double>(yaw_rad) - ev.movementX * kMouseSensitivity,
              2.0 * kPi));
      pitch_rad = static_cast<float>(std::clamp(
          static_cast<double>(pitch_rad) - ev.movementY * kMouseSensitivity,
          -1.45,
          1.45));
      ev.preventDefault();
    };

    auto on_context_menu = [](fs::dom::Event& ev) { ev.preventDefault(); };

    fs::dom::window().on("keydown", on_keydown);
    fs::dom::window().on("keyup", on_keyup);
    fs::dom::window().on("pointerup", on_pointer_up);
    fs::dom::window().on("pointermove", on_pointer_move);
    fs::dom::window().on("blur", [this](fs::dom::Event&) {
      held_keys.clear();
      mouse_fire = false;
      mouse_ads = false;
    });
    canvas.on("pointerdown", on_pointer_down);
    canvas.on("contextmenu", on_context_menu);
    fs::dom::window().on("resize", [this](fs::dom::Event&) { resizeRenderer(); });
  }

  shooter::InputCmd buildInputCommand() {
    shooter::InputCmd cmd{};
    cmd.tick = sim_tick;
    float forward = 0.0f;
    float right = 0.0f;
    if (isKeyHeld("KeyW")) forward += 1.0f;
    if (isKeyHeld("KeyS")) forward -= 1.0f;
    if (isKeyHeld("KeyD")) right += 1.0f;
    if (isKeyHeld("KeyA")) right -= 1.0f;
    cmd.move_forward = forward;
    cmd.move_right = right;
    cmd.yaw_rad = yaw_rad;
    cmd.pitch_rad = pitch_rad;
    cmd.client_rtt_ms = emulated_rtt_ms;

    std::uint16_t buttons = one_shot_buttons;
    if (mouse_fire) {
      buttons |= shooter::InputButton::kFire;
    }
    if (mouse_ads) {
      buttons |= shooter::InputButton::kAds;
    }
    if (isKeyHeld("Space")) {
      buttons |= shooter::InputButton::kJump;
    }
    if (isKeyHeld("ShiftLeft")) {
      buttons |= shooter::InputButton::kSprint;
    }
    if (isKeyHeld("ControlLeft")) {
      buttons |= shooter::InputButton::kCrouch;
    }
    cmd.buttons = buttons;
    one_shot_buttons = shooter::InputButton::kNone;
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

  void stepFixedTick() {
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

    // Feed local authoritative combat events into 3D VFX and spatial audio.
    {
      const shooter::Vec3 eye_pos{
          local_state.position.x,
          local_state.position.y + 1.62,
          local_state.position.z};
      const shooter::Vec3 fwd = shooter::lookDirection(
          static_cast<double>(yaw_rad), static_cast<double>(pitch_rad));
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
    const double px = 16.0;
    const double pw = 228.0;
    const double ph = 70.0;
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
    g.textAlign("left");
  }

  void drawWeaponPanel(fs::Ctx2D& g, int w, int h) {
    const double pw = 244.0;
    const double ph = 70.0;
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
    g.fillText(mag_text, px + 12.0, py + 38.0);

    const double mag_w = g.measureText(mag_text).width;
    const std::string reserve_text = "/ " + std::to_string(hud_state.reserve_ammo);
    g.font("600 14px ui-monospace, monospace");
    g.fillStyle("rgba(176, 200, 220, 0.90)");
    g.fillText(reserve_text, px + 12.0 + mag_w + 10.0, py + 42.0);

    if (isReloadingPhase(hud_state.weapon_phase, hud_state.reload_progress)) {
      const double progress = std::clamp(hud_state.reload_progress, 0.0, 1.0);
      const double rx = px + 12.0;
      const double rw = pw - 24.0;
      const double ry = py + ph - 12.0;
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

  void drawTelemetryBar(fs::Ctx2D& g, int w) {
    (void)w;
    const bool ws_live = isWsLive();
    const std::string mode_text = ws_live ? "MODE: WS LIVE" : "MODE: LOOPBACK";
    const std::string rtt_text =
        "RTT: " + std::to_string(static_cast<long long>(std::lround(hud_state.rtt_ms))) + " ms";
    const std::string aoi_text = "AOI: " + std::to_string(hud_state.aoi_entity_count);
    const std::string alife_text = "A-LIFE: " + std::to_string(hud_state.alife_online_squads) +
                                   " on / " + std::to_string(hud_state.alife_offline_squads) + " off";
    const std::string fps_text =
        "FPS: " + std::to_string(static_cast<int>(std::lround(fps_ema)));
    const std::string hitbox_text = show_hitboxes ? "HITBOX: ON" : "HITBOX: OFF";
    const std::string full_text = mode_text + "  |  " + rtt_text + "  |  " + aoi_text +
                                  "  |  " + alife_text + "  |  " + fps_text +
                                  "  |  " + hitbox_text;

    g.font("600 12px ui-monospace, monospace");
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
    double y = 104.0;  // Keep clear of the top-right HTML connection bar.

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
    drawTelemetryBar(hud_ctx, w);
    drawKillFeed(hud_ctx, w);
    drawPointerLockHint(hud_ctx, w, h);
  }

  void updateHudState(double dt_s) {
    const bool ws_live = isWsLive();
    const shooter::net::PredictedClient& pred =
        ws_live ? ws_client->predicted() : client;
    const auto& ch = pred.localPredictedState();
    const auto& ws = pred.localWeaponState();
    const auto& spec = shooter::weapons::findWeaponPreset(ws.weapon_id);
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
      const double rewind_preview_s =
          std::clamp(0.5 * static_cast<double>(emulated_rtt_ms) * 0.001, 0.0, 0.45);
      pe_scene.syncFromWorld(server, client, show_hitboxes, rewind_preview_s, dt_s);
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
    } else {
      fs::plat::warn("[shooter_web] SpatialAudioEngine unavailable; running silent");
    }

    const shooter::ArenaGeometrySpec spec =
        shooter::buildMultiStoryRangeArena(bvh, &pe_scene, "");
    fs::plat::log("[shooter_web] arena ready: bvh_tris=" +
                  std::to_string(spec.bvh_triangle_count) +
                  " static_meshes=" +
                  std::to_string(spec.pe_static_mesh_count));

    server.setWorldBvh(&bvh);
    server.setLagCompensationEnabled(true);
    local_player_id = server.spawnPlayer(spec.player_spawn_pos, 0);
    server.spawnPatrolBot(spec.bot_patrol_20m_a, spec.bot_patrol_20m_b, 3.2, 1);
    server.spawnPatrolBot(spec.bot_patrol_40m_a, spec.bot_patrol_40m_b, 4.0, 1);
    server.spawnPatrolBot(spec.bot_patrol_65m_a, spec.bot_patrol_65m_b, 4.8, 1);
    client.init(local_player_id, spec.player_spawn_pos);
    configureNetworkLatency(0);
    initALife(spec);

    ws_url = extractConnectUrl(fs::plat::locationSearch());
    if (!ws_url.empty()) {
      ws_client = std::make_unique<shooter::net::WsShooterClient>();
      if (ws_client->connect(ws_url, 0)) {
        hud_state.pushKillFeed("WS: connecting " + ws_url);
      } else {
        hud_state.pushKillFeed("WS: connect failed " + ws_url);
      }
    } else {
      hud_state.pushKillFeed("LOOPBACK: local arena ready");
    }

    attachInputHandlers();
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
