// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_set>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "audio/spatial3d.h"
#include "engine/engine.h"
#include "engine/renderer.h"
#include "net/bitstream.hpp"
#include "net/dedicated_server.hpp"
#include "net/sim_loopback.hpp"
#include "platform/dom.h"
#include "platform/frame.h"
#include "platform/plat.h"
#include "platform/sdl/sdl_host.h"

#include <memory>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct SandboxApp {
  shooter::spatial::Bvh3D bvh;
  shooter::ShooterPeScene pe_scene;
  shooter::net::AuthoritativeCellWorld server;
  shooter::net::PredictedClient client;
  shooter::net::LoopbackNetChannel c2s_channel;
  shooter::net::LoopbackNetChannel s2c_channel;
  std::unique_ptr<shooter::net::UdpShooterClient> udp_client;
  std::vector<shooter::net::ServerCombatEventsPacket> pending_combat_events;
  std::unique_ptr<fs::audio::SpatialAudioEngine> audio;
  fs::Renderer renderer;
  fs::dom::El canvas;

  shooter::EntityId local_player_id = shooter::kInvalidEntityId;
  std::uint32_t sim_tick = 1;
  double sim_time_s = 0.0;
  double accum_s = 0.0;
  double last_frame_ms = -1.0;
  double title_timer_s = 0.0;
  double fps_ema = 60.0;

  std::uint16_t emulated_rtt_ms = 0;
  bool show_hitboxes = false;
  bool mouse_fire = false;
  bool mouse_ads = false;
  bool escape_requested = false;

  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;
  std::uint16_t one_shot_buttons = shooter::InputButton::kNone;
  std::unordered_set<std::string> held_keys;

  std::size_t total_impacts = 0;
  std::size_t total_character_hits = 0;
  std::size_t total_penetrations = 0;
  std::size_t total_ricochets = 0;
  std::size_t total_detonations = 0;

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
    }
  }

  void attachInputHandlers() {
    auto on_keydown = [this](fs::dom::Event& ev) {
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
        } else if (ev.code == "KeyH") {
          show_hitboxes = !show_hitboxes;
        } else if (ev.code == "Escape") {
          if (fs::dom::pointerLockElement() == canvas) {
            fs::dom::exitPointerLock();
          } else {
            escape_requested = true;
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

    // Keyboard events are dispatched to activeElement (canvas) or body and bubble to window.
    fs::dom::window().on("keydown", on_keydown);
    fs::dom::window().on("keyup", on_keyup);
    fs::dom::window().on("pointerup", on_pointer_up);
    fs::dom::window().on("blur", [this](fs::dom::Event&) {
      held_keys.clear();
      mouse_fire = false;
      mouse_ads = false;
    });
    canvas.on("pointerdown", on_pointer_down);
    canvas.on("pointermove", on_pointer_move);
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

  void stepFixedTick() {
    const shooter::InputCmd raw_cmd = buildInputCommand();
    if (udp_client && udp_client->isSocketOpen()) {
      (void)udp_client->sendInputTick(raw_cmd, bvh, shooter::kFixedDt, sim_time_s);
      udp_client->poll(sim_time_s, bvh, pending_combat_events);
      for (const auto& ev : pending_combat_events) {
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
        }
      }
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
    }
    total_detonations += server.lastTickDetonations().size();

    // Feed local authoritative combat events into 3D VFX and spatial audio.
    {
      const shooter::Vec3 eye_pos{
          client.localPredictedState().position.x,
          client.localPredictedState().position.y + 1.62,
          client.localPredictedState().position.z};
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

    ++sim_tick;
    sim_time_s += shooter::kFixedDt;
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
    char buf[256];
    std::snprintf(
        buf,
        sizeof(buf),
        "Progressive Engine Shooter Sandbox | FPS: %.0f | RTT: %u ms | Ammo: %u/%u | Hits: %zu | Recon: %.3f m | Hitbox: %s",
        fps_ema,
        static_cast<unsigned>(rtt_ms),
        static_cast<unsigned>(ws.ammo_in_mag),
        static_cast<unsigned>(ws.reserve_ammo),
        total_character_hits,
        pred.lastReconciliationErrorMeters(),
        show_hitboxes ? "ON" : "OFF");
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
      pe_scene.syncFromRemoteEntities(pred, &bvh, show_hitboxes, 0.0);
    } else {
      pe_scene.syncFromWorld(server, client, show_hitboxes, rewind_preview_s);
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

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--glb" && i + 1 < argc) {
      glb_path = argv[++i];
    } else if (arg == "--connect" && i + 1 < argc) {
      connect_addr = argv[++i];
    } else if (arg == "--headless-frames" && i + 1 < argc) {
      headless_frames = std::atoi(argv[++i]);
    } else if (arg == "--help" || arg == "-h") {
      std::printf(
          "Usage: sh_sandbox [--glb <path.glb>] [--connect <host:port>] [--headless-frames N]\n");
      return 0;
    }
  }

  const bool headless_mode = (headless_frames > 0);

  auto app = std::make_unique<SandboxApp>();
  const shooter::ArenaGeometrySpec spec =
      shooter::buildMultiStoryRangeArena(app->bvh, &app->pe_scene, glb_path);
  std::printf(
      "[sh_sandbox] arena ready: bvh_tris=%zu static_meshes=%zu glb_loaded=%d glb_tris=%zu\n",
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
  }

  if (!connect_addr.empty()) {
    shooter::net::UdpEndpoint ep{};
    if (!shooter::net::parseUdpEndpoint(connect_addr, ep)) {
      std::fprintf(stderr, "[sh_sandbox] invalid --connect endpoint: %s\n",
                   connect_addr.c_str());
      fs::sdl::close();
      return 1;
    }
    std::string conn_why;
    app->udp_client = std::make_unique<shooter::net::UdpShooterClient>();
    if (!app->udp_client->connect(ep, 0, &conn_why)) {
      std::fprintf(stderr, "[sh_sandbox] failed to connect to %s: %s\n",
                   connect_addr.c_str(), conn_why.c_str());
      fs::sdl::close();
      return 1;
    }
    std::printf("[sh_sandbox] connecting via UDP to %s\n",
                shooter::net::formatUdpEndpoint(ep).c_str());
  } else {
    app->server.setWorldBvh(&app->bvh);
    app->server.setLagCompensationEnabled(true);
    app->local_player_id = app->server.spawnPlayer(spec.player_spawn_pos, 0);
    app->server.spawnPatrolBot(spec.bot_patrol_20m_a, spec.bot_patrol_20m_b, 3.2, 1);
    app->server.spawnPatrolBot(spec.bot_patrol_40m_a, spec.bot_patrol_40m_b, 4.0, 1);
    app->server.spawnPatrolBot(spec.bot_patrol_65m_a, spec.bot_patrol_65m_b, 4.8, 1);
    app->client.init(app->local_player_id, spec.player_spawn_pos);
    app->configureNetworkLatency(0);
  }

  app->attachInputHandlers();
  if (app->udp_client) {
    app->pe_scene.syncFromRemoteEntities(
        app->udp_client->predicted(), &app->bvh, app->show_hitboxes, 0.0);
  } else {
    app->pe_scene.syncFromWorld(app->server, app->client, app->show_hitboxes, 0.0);
  }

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
