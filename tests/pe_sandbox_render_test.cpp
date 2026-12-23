// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "net/bitstream.hpp"
#include "net/sim_loopback.hpp"
#include "render/combat_hud.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "ai/tactical_ai_alife.hpp"
#include "audio/spatial3d.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "platform/native/audio_native.h"
#include "platform/native/native.h"
#if defined(FS_NATIVE_GL)
#include <GLES3/gl3.h>
#endif
#endif

namespace {

using namespace shooter;

void testArenaGeometryAndBvhConsistency() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe);

  assert(bvh.stats().triangle_count == spec.bvh_triangle_count);
  assert(spec.bvh_triangle_count > 150u);
  assert(spec.cover_column_count == 6u);
  assert(spec.pe_static_mesh_count >= 20u);

  // Verify multi-story deck and ramp exist in the BVH via raycasts.
  // Looking straight down onto the upper-right deck at x = 15.75, z = -15.25 should hit y ~ 4.0.
  const RayHit deck_hit = bvh.raycast(
      {{15.75, 10.0, -15.25}, {0.0, -1.0, 0.0}, 0.0, 30.0, CollisionLayer::kAll, false});
  assert(deck_hit.hit);
  assert(std::abs(deck_hit.point.y - 4.0) < 0.05);

  // Ramp midpoint at (17.0, 2.0, 0.0): vertical ray from above hits ramp deck.
  const RayHit ramp_hit = bvh.raycast(
      {{17.0, 8.0, 0.0}, {0.0, -1.0, 0.0}, 0.0, 20.0, CollisionLayer::kAll, false});
  assert(ramp_hit.hit);
  assert(ramp_hit.point.y > 1.5 && ramp_hit.point.y < 2.5);

  // Penetrable timber barrier at (-4.0, 0.9, -10.0)
  const RayHit timber_hit = bvh.raycast(
      {{-4.0, 0.9, 0.0}, {0.0, 0.0, -1.0}, 0.0, 30.0, CollisionLayer::kAll, false});
  assert(timber_hit.hit);
  assert(timber_hit.material == MaterialSurfaceId::WoodTimber);
  assert((timber_hit.layer_mask & CollisionLayer::kPenetrableCover) != 0u);

  // Thin RHA steel plate at (4.5, 1.25, -14.0)
  const RayHit steel_hit = bvh.raycast(
      {{4.5, 1.25, 0.0}, {0.0, 0.0, -1.0}, 0.0, 30.0, CollisionLayer::kAll, false});
  assert(steel_hit.hit);
  assert(steel_hit.material == MaterialSurfaceId::SteelRha);
  assert(std::abs(steel_hit.point.z - (-13.996)) < 0.01);

  // Soda-lime glass pane at (-4.5, 1.3, -15.0); start at z = -11.0 past the timber barrier at z = -10.0.
  const RayHit glass_hit = bvh.raycast(
      {{-4.5, 1.3, -11.0}, {0.0, 0.0, -1.0}, 0.0, 10.0, CollisionLayer::kAll, false});
  assert(glass_hit.hit);
  assert(glass_hit.material == MaterialSurfaceId::GlassSodaLime);

#if SH_HAS_PROGRESSIVE_ENGINE
  assert(pe.scene != nullptr);
  assert(pe.camera != nullptr);
  assert(pe.dynamic_group != nullptr);
  assert(pe.tracer_lines != nullptr);
  assert(pe.hitbox_lines != nullptr);
  assert(pe.scene->children.size() >= 4u);
  assert(pe.scene->getObjectByName("arena_static_geometry") != nullptr);
  assert(pe.dynamic_group->children.size() == 2u);
  assert(pe.scene->getObjectByName("combat_vfx_group") != nullptr);
  assert(pe.scene->getObjectByName("impact_decals") != nullptr);
  assert(pe.scene->getObjectByName("vfx_particles") != nullptr);
  assert(pe.scene->getObjectByName("vfx_timed_tracers") != nullptr);
  assert(pe.scene->getObjectByName("vfx_dynamic_flash_light") != nullptr);
#endif

  std::printf("[PASS] Arena geometry & BVH/render single-source-of-truth (%zu tris, %zu meshes)\n",
              spec.bvh_triangle_count, spec.pe_static_mesh_count);
}

void testSimulationSyncAndOffscreenRender() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe);

  net::AuthoritativeCellWorld server;
  server.setWorldBvh(&bvh);
  server.setLagCompensationEnabled(true);

  const EntityId local_id = server.spawnPlayer(spec.player_spawn_pos, 0);
  server.spawnPatrolBot(spec.bot_patrol_20m_a, spec.bot_patrol_20m_b, 3.2, 1);
  server.spawnPatrolBot(spec.bot_patrol_40m_a, spec.bot_patrol_40m_b, 4.0, 1);
  server.spawnPatrolBot(spec.bot_patrol_65m_a, spec.bot_patrol_65m_b, 4.8, 1);

  net::PredictedClient client;
  client.init(local_id, spec.player_spawn_pos);

  // 100 ms emulated RTT (50 ms one-way latency) to exercise lag compensation and ghost rewind.
  net::NetEmulationConfig net_cfg{};
  net_cfg.one_way_latency_ms = 50.0;
  net::LoopbackNetChannel c2s;
  net::LoopbackNetChannel s2c;
  c2s.configure(net_cfg);
  s2c.configure(net_cfg);

  std::size_t char_hits = 0;
  std::size_t world_impacts = 0;
  double sim_time_s = 0.0;
  double min_ads_fov = 75.0;

  for (int tick = 1; tick <= 104; ++tick) {
    InputCmd raw{};
    raw.tick = static_cast<Tick>(tick);
    raw.client_rtt_ms = 100;
    raw.yaw_rad = 0.0f;
    raw.pitch_rad = 0.0f;
    if (tick >= 20 && tick <= 26) {
      raw.move_forward = 1.0f;
    }
    if ((tick >= 5 && tick <= 42) || (tick >= 90 && tick <= 94)) {
      raw.buttons |= InputButton::kFire;
    }
    if (tick == 20) {
      raw.buttons |= InputButton::kThrowGrenade;
    }
    if (tick >= 55 && tick <= 85) {
      raw.buttons |= InputButton::kAds;
    }
    if (tick == 45) {
      raw.buttons |= InputButton::kToggleFireMode;
    }

    const InputCmd predicted_cmd = client.sampleAndPredict(raw, bvh, kFixedDt);

    {
      net::BitWriter w;
      net::encodeInputCmd(predicted_cmd, w);
      c2s.send(w.bytes(), sim_time_s);
      std::vector<std::vector<std::uint8_t>> pkts;
      c2s.receiveReady(sim_time_s, pkts);
      for (const auto& p : pkts) {
        net::BitReader r(p);
        InputCmd decoded{};
        if (net::decodeInputCmd(r, decoded)) {
          server.submitInput(local_id, decoded);
        }
      }
    }

    server.stepTick();
    for (const auto& imp : server.lastTickImpacts()) {
      if (imp.hit_character) {
        ++char_hits;
      } else {
        ++world_impacts;
      }
    }

    {
      const net::WorldSnapshotPacket snap = server.buildSnapshotFor(local_id);
      net::BitWriter w;
      net::encodeSnapshot(snap, w);
      s2c.send(w.bytes(), sim_time_s);
      std::vector<std::vector<std::uint8_t>> pkts;
      s2c.receiveReady(sim_time_s, pkts);
      for (const auto& p : pkts) {
        net::BitReader r(p);
        net::WorldSnapshotPacket decoded{};
        if (net::decodeSnapshot(r, decoded)) {
          client.applyServerSnapshot(decoded, bvh);
        }
      }
    }

    sim_time_s += kFixedDt;

    pe.syncFromWorld(server, client, /*show_debug_hitboxes=*/true, /*rewind_preview_s=*/0.05);
#if SH_HAS_PROGRESSIVE_ENGINE
    if (pe.camera) {
      min_ads_fov = std::min(min_ads_fov, pe.camera->fov);
    }
    const auto& local_state = client.localPredictedState();
    const Vec3 listener_pos{local_state.position.x, local_state.position.y + 1.62, local_state.position.z};
    const Vec3 listener_fwd = lookDirection(
        static_cast<double>(local_state.yaw_rad), static_cast<double>(local_state.pitch_rad));
    pe.processCombatEvents(server.lastTickShots(),
                           server.lastTickTracers(),
                           server.lastTickImpacts(),
                           server.lastTickDetonations(),
                           bvh,
                           listener_pos,
                           listener_fwd,
                           nullptr);
    if (!server.lastTickShots().empty()) {
      assert(pe.vfx.flashLightActive());
    }
    if (!server.lastTickTracers().empty()) {
      assert(pe.vfx.tracerCount() > 0u);
    }
    if (!server.lastTickImpacts().empty()) {
      assert(pe.vfx.decalCount() > 0u);
      assert(pe.vfx.particleCount() > 0u);
    }
    pe.vfx.step(kFixedDt);
    pe.vfx.syncToScene();
#endif
  }

#if SH_HAS_PROGRESSIVE_ENGINE
  assert(pe.skinned_targets.size() == 3u);
  for (const auto& rig : pe.skinned_targets) {
    assert(rig.skeleton != nullptr);
    assert(rig.skeleton->boneTexture != nullptr);
    assert(!rig.skeleton->boneMatrices.empty());
    assert(rig.anim_time_s > 1.0);
  }
  assert(pe.target_meshes.size() == 3u);
  assert(pe.skinned_targets.size() == 3u);
  for (const auto& tm : pe.target_meshes) {
    assert(tm != nullptr);
    assert(tm->visible);
  }
  for (const auto& rig : pe.skinned_targets) {
    assert(rig.skinned_mesh != nullptr);
    assert(rig.skinned_mesh->type == fs::ObjectType::SkinnedMesh);
    assert(rig.skeleton != nullptr);
    assert(rig.skeleton->boneTexture != nullptr);
    assert(!rig.skeleton->boneMatrices.empty());
    assert(rig.skeleton->boneMatrices.size() == rig.bones.size() * 16u);
  }
  assert(!pe.grenade_meshes.empty());
  assert(pe.grenade_meshes[0]->visible);
  assert(pe.tracer_lines != nullptr && pe.tracer_lines->geometry != nullptr);
  assert(pe.tracer_lines->visible);
  assert(pe.tracer_lines->geometry->position()->count() >= 2u);
  assert(pe.hitbox_lines != nullptr && pe.hitbox_lines->geometry != nullptr);
  assert(pe.hitbox_lines->visible);
  assert(pe.hitbox_lines->geometry->position()->count() >= 40u);

  // Toggle debug hitbox wireframes off and confirm visibility update.
  pe.syncFromWorld(server, client, /*show_debug_hitboxes=*/false, 0.05);
  assert(!pe.hitbox_lines->visible);

  // Verify ADS narrowed FOV during ticks 55..85, and hip FOV returned to 75 deg by tick 90.
  assert(min_ads_fov < 60.0);
  assert(world_impacts > 0u || char_hits > 0u);
  const auto& local = client.localPredictedState();
  assert(pe.camera != nullptr);
  assert(std::abs(pe.camera->position.x - local.position.x) < 1e-6);
  assert(std::abs(pe.camera->position.y - (local.position.y + 1.62)) < 1e-3);
  assert(std::abs(pe.camera->position.z - local.position.z) < 1e-6);
  const double expected_fov =
      75.0 + (48.0 - 75.0) * std::clamp(client.localWeaponState().ads_alpha, 0.0, 1.0);
  assert(std::abs(pe.camera->fov - expected_fov) < 1e-3);
#endif

  std::printf(
      "[sim] 104 ticks verified (char_hits=%zu, world_impacts=%zu, active_grenades=%zu, recon_err=%.4f m)\n",
      char_hits,
      world_impacts,
      server.grenades().active().size(),
      client.lastReconciliationErrorMeters());

#if SH_HAS_PROGRESSIVE_ENGINE
  // Offscreen GLES3 render verification, gracefully skipped if headless EGL is unavailable.
  constexpr int kW = 320;
  constexpr int kH = 180;
  if (!fs::plat::gl::createContext("shooter_sandbox_offscreen", kW, kH)) {
    std::printf("[SKIP] Headless EGL/GLES3 context unavailable in this environment\n");
    return;
  }

  fs::Renderer renderer;
  if (!renderer.init()) {
    std::printf("[SKIP] Progressive Engine Renderer::init() failed in headless environment\n");
    return;
  }
  renderer.setSize(kW, kH);
  if (pe.camera) {
    pe.camera->aspect = static_cast<double>(kW) / static_cast<double>(kH);
    pe.camera->updateProjectionMatrix();
  }
  // Re-enable hitboxes for the rendered verification pass.
  pe.syncFromWorld(server, client, /*show_debug_hitboxes=*/true, 0.05);
  renderer.render(*pe.scene, *pe.camera);

#if defined(FS_NATIVE_GL)
  const GLenum gl_err = glGetError();
  assert(gl_err == GL_NO_ERROR);
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kW * kH * 4), 0);
  glReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

  const std::uint8_t bg_r = rgba[0];
  const std::uint8_t bg_g = rgba[1];
  const std::uint8_t bg_b = rgba[2];

  std::size_t distinct_from_bg = 0;
  std::size_t bucket_mask = 0;
  for (std::size_t i = 0; i < rgba.size(); i += 4) {
    const std::uint8_t r = rgba[i + 0];
    const std::uint8_t g = rgba[i + 1];
    const std::uint8_t b = rgba[i + 2];
    const int dr = std::abs(static_cast<int>(r) - static_cast<int>(bg_r));
    const int dg = std::abs(static_cast<int>(g) - static_cast<int>(bg_g));
    const int db = std::abs(static_cast<int>(b) - static_cast<int>(bg_b));
    if (dr + dg + db > 24) {
      ++distinct_from_bg;
    }
    const int idx = ((r >> 5) << 6) | ((g >> 5) << 3) | (b >> 5);
    bucket_mask |= (std::size_t{1} << idx);
  }

  const std::size_t distinct_color_buckets =
      static_cast<std::size_t>(std::popcount(bucket_mask));
  assert(distinct_from_bg > 1000u);
  assert(distinct_color_buckets >= 6u);
  std::printf(
      "[PASS] Offscreen GLES3 render on [%s] (%dx%d: %zu non-bg px, %zu color buckets)\n",
      fs::plat::gl::rendererName().c_str(),
      kW,
      kH,
      distinct_from_bg,
      distinct_color_buckets);
#else
  std::printf("[SKIP] FS_NATIVE_GL not defined; skipped pixel readback\n");
#endif

  // Verify CombatHudRenderer paints a valid HUD frame from sandbox state.
  {
    render::CombatHudState hud_state{};
    hud_state.health = 100.0f;
    hud_state.armor = 50.0f;
    hud_state.ammo_in_mag = 25;
    hud_state.round_in_chamber = true;
    hud_state.reserve_ammo = 120;
    hud_state.rtt_ms = 42.0;
    hud_state.is_networked_udp = true;
    hud_state.aoi_entity_count = 4;
    hud_state.alife_online_squads = 2;
    hud_state.alife_offline_squads = 2;
    hud_state.triggerHitMarker(render::HitMarkerKind::Headshot);
    hud_state.addDamageDirection(0.5, 0.9);
    hud_state.pushKillFeed("YOU [HEADSHOT] -> TARGET", true);

    render::CombatHudRenderer hud;
    hud.init(kW, kH);
    hud.paint(hud_state);
    const auto& rgba_hud = hud.rgbaPixels();
    assert(rgba_hud.size() == static_cast<std::size_t>(kW * kH * 4u));

    const int cx = kW / 2;
    const int cy = kH / 2;
    std::size_t non_zero_px = 0u;
    std::size_t center_non_zero_px = 0u;
    for (int y = 0; y < kH; ++y) {
      for (int x = 0; x < kW; ++x) {
        const std::size_t off =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(kW) +
             static_cast<std::size_t>(x)) *
            4u;
        const std::uint32_t a = rgba_hud[off + 3];
        if (a > 0u) {
          ++non_zero_px;
          if (std::abs(x - cx) <= 28 && std::abs(y - cy) <= 28) {
            ++center_non_zero_px;
          }
        }
      }
    }
    assert(non_zero_px > 400u);
    assert(center_non_zero_px > 0u);
    std::printf(
        "[PASS] CombatHudRenderer painted %dx%d frame (%zu non-zero px, %zu center crosshair px)\n",
        kW,
        kH,
        non_zero_px,
        center_non_zero_px);
  }
#endif
}

void testCombatVfxAndSpatialAudio() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe);

  // 1) Standalone CombatVfxSystem verification: decals, particles, timed tracers, flash light.
  render::CombatVfxSystem vfx;
  vfx.clear();
  assert(vfx.decalCount() == 0u);
  assert(vfx.particleCount() == 0u);
  assert(vfx.tracerCount() == 0u);
  assert(!vfx.flashLightActive());

  vfx.spawnMuzzleFlash({0.0, 1.55, 17.5}, {0.0, 0.0, -1.0});
  assert(vfx.particleCount() >= 6u);  // sparks + ejected brass shell casing
  assert(vfx.flashLightActive());

  vfx.spawnImpact({-4.0, 0.90, -10.12}, {0.0, 0.0, 1.0}, MaterialSurfaceId::WoodTimber);
  vfx.spawnImpact({4.5, 1.25, -13.996}, {0.0, 0.0, 1.0}, MaterialSurfaceId::SteelRha);
  vfx.spawnImpact({-4.5, 1.30, -15.008}, {0.0, 0.0, 1.0}, MaterialSurfaceId::GlassSodaLime);
  vfx.spawnImpact({0.0, 1.2, -5.0}, {0.0, 0.0, 1.0}, MaterialSurfaceId::Concrete);
  vfx.spawnImpact({0.0, 1.2, -3.0}, {0.0, 0.0, 1.0}, MaterialSurfaceId::SoftTissue);
  assert(vfx.decalCount() == 5u);
  assert(vfx.particleCount() > 20u);

  vfx.addTracer({0.0, 1.5, 17.0}, {0.0, 1.5, -20.0});
  assert(vfx.tracerCount() == 1u);

  vfx.spawnExplosion({2.0, 0.1, -6.0}, 8.0);
  assert(vfx.decalCount() == 6u);  // ground scorch decal
  assert(vfx.particleCount() > 40u);
  assert(vfx.flashLightActive());

  // Advance time past tracer lifetime (~0.14 s) and flash light lifetime (~0.22 s) but before decals expire.
  for (int i = 0; i < 30; ++i) {
    vfx.step(0.02);
  }
  assert(vfx.tracerCount() == 0u);
  assert(!vfx.flashLightActive());
  assert(vfx.decalCount() == 6u);

#if SH_HAS_PROGRESSIVE_ENGINE
  // 2) SpatialAudioEngine verification triggered through ShooterPeScene::processCombatEvents.
  fs::plat::native::manualClock(true);
  {
    fs::audio::SpatialAudioEngine audio;
    assert(audio.init());
    audio.registerDefaultCombatClips();
    assert(audio.activeVoiceCount() == 0u);

    const Vec3 listener_pos{0.0, 1.62, 12.0};
    const Vec3 listener_fwd{0.0, 0.0, -1.0};
    fs::audio::Listener3D listener{};
    listener.position = fs::Vector3(listener_pos.x, listener_pos.y, listener_pos.z);
    listener.forward = fs::Vector3(listener_fwd.x, listener_fwd.y, listener_fwd.z);
    audio.setListener(listener);

    std::vector<net::ShotFiredNetEvent> shots{
        net::ShotFiredNetEvent{
            .shooter_id = 2,
            .weapon_id = 1,
            .muzzle_pos = {6.0, 1.5, 2.0},
            .dir = {0.0, 0.0, -1.0},
        }};
    std::vector<combat::TracerSegment> tracers{
        combat::TracerSegment{
            .start = {6.0, 1.5, 2.0},
            .end = {0.5, 1.5, 10.0},  // passes within 4 m of listener for supersonic crack
            .projectile_id = 1,
            .speed_mps = 880.0,
        }};
    std::vector<combat::ProjectileImpactEvent> impacts{
        combat::ProjectileImpactEvent{
            .projectile_id = 1,
            .point = {4.5, 1.25, -13.996},
            .normal = {0.0, 0.0, 1.0},
            .material = MaterialSurfaceId::SteelRha,
            .impact_speed_mps = 820.0,
            .damage = 34.0,
        }};
    std::vector<combat::GrenadeDetonationEvent> detonations{
        combat::GrenadeDetonationEvent{
            .grenade_id = 1,
            .position = {3.0, 0.2, -4.0},
            .blast_radius_m = 8.0,
            .max_damage = 140.0,
        }};

    pe.processCombatEvents(shots,
                           tracers,
                           impacts,
                           detonations,
                           bvh,
                           listener_pos,
                           listener_fwd,
                           &audio);

    // Gunshot + shell casing + impact + explosion + supersonic crack voices must be active.
    assert(audio.activeVoiceCount() >= 5u);
    assert(pe.vfx.decalCount() >= 2u);
    assert(pe.vfx.tracerCount() >= 1u);
    assert(pe.vfx.flashLightActive());

    // Mix stereo audio frames and ensure non-zero signal without NaNs/errors.
    std::vector<float> pcm(512 * 2, 0.0f);
    fs::plat::native::advance(5.0);
    audio.updateAll();
    fs::audioNative::mix(pcm.data(), 512, 48000.0);
    double energy = 0.0;
    for (float s : pcm) {
      assert(std::isfinite(s));
      energy += static_cast<double>(s) * static_cast<double>(s);
    }
    assert(energy > 0.0);

    audio.stopAll();
    audio.shutdown();
  }
  fs::plat::native::manualClock(false);
#endif

  std::printf(
      "[PASS] CombatVfxSystem + SpatialAudioEngine verified (arena_tris=%zu, decals=%zu)\n",
      spec.bvh_triangle_count,
      vfx.decalCount());
}

void testOptionalGlbIntegration() {
#if SH_HAS_PROGRESSIVE_ENGINE
  const std::filesystem::path fixture =
      "/home/user/ds-cpp/tests/fixtures/assets/crate.glb";
  if (!std::filesystem::exists(fixture)) {
    std::printf("[SKIP] Optional GLB fixture not present at %s\n", fixture.c_str());
    return;
  }

  spatial::Bvh3D bvh;
  ShooterPeScene pe{};
  const ArenaGeometrySpec base_spec = buildMultiStoryRangeArena(bvh, nullptr, "");
  assert(!base_spec.glb_loaded);

  spatial::Bvh3D bvh_with_glb;
  ShooterPeScene pe_with_glb{};
  const ArenaGeometrySpec glb_spec =
      buildMultiStoryRangeArena(bvh_with_glb, &pe_with_glb, fixture.string());
  assert(glb_spec.glb_loaded);
  assert(glb_spec.glb_triangle_count > 0u);
  assert(bvh_with_glb.stats().triangle_count == glb_spec.bvh_triangle_count);
  assert(glb_spec.bvh_triangle_count > base_spec.bvh_triangle_count);
  assert(pe_with_glb.scene != nullptr);
  assert(pe_with_glb.scene->getObjectByName("glb_optional_prop") != nullptr);

  std::printf("[PASS] Optional GLB -> PE Scene + BVH integration (glb_tris=%zu, total_tris=%zu)\n",
              glb_spec.glb_triangle_count, glb_spec.bvh_triangle_count);
#else
  std::printf("[SKIP] Optional GLB test requires SH_HAS_PROGRESSIVE_ENGINE\n");
#endif
}

}  // namespace

int main() {
  testArenaGeometryAndBvhConsistency();
  testSimulationSyncAndOffscreenRender();
  testCombatVfxAndSpatialAudio();
  testOptionalGlbIntegration();
  std::printf("pe_sandbox_render_test: all checks passed\n");
  return 0;
}
