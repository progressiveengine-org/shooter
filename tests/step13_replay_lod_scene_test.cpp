// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-13 3D scene regression coverage:
// - FPV drone, laser tripwire mines, remote C4, and destructible ceiling lights with real PointLights,
// - Allied squadmate 3P rig, hackable security terminal, and Killhouse silhouettes,
// - ReplayPlayback 3D visualization across FollowBehind / FirstPerson / FreeCam modes,
// - LodChunkStreamer registration and distance-hysteresis updates.
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/replay_timeline.h"
#include "gameplay/gadgets_and_recon.hpp"
#include "gameplay/squad_ai_and_contracts.hpp"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;

#if SH_HAS_PROGRESSIVE_ENGINE

bool finiteObject(const fs::Object3D& obj) {
  const double numbers[9] = {static_cast<double>(obj.position.x),
                             static_cast<double>(obj.position.y),
                             static_cast<double>(obj.position.z),
                             static_cast<double>(obj.rotation.x),
                             static_cast<double>(obj.rotation.y),
                             static_cast<double>(obj.rotation.z),
                             static_cast<double>(obj.scale.x),
                             static_cast<double>(obj.scale.y),
                             static_cast<double>(obj.scale.z)};
  for (double v : numbers) {
    if (!std::isfinite(v)) {
      return false;
    }
  }
  for (const auto& child : obj.children) {
    if (child && !finiteObject(*child)) {
      return false;
    }
  }
  return true;
}

void testLodStreaming() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(spec.bvh_triangle_count > 0u);
  assert(pe_scene.scene != nullptr);

  const std::size_t chunks = pe_scene.initLodStreaming();
  assert(chunks > 0u);
  assert(pe_scene.lod_streamer.chunkCount() == chunks);
  assert(pe_scene.lod_streamer.chunkCount() > 1u);

  // Near viewer position: every chunk is visible and within High/Medium/Low bands.
  const fs::spatial::LodStreamStepResult near_step =
      pe_scene.updateLodStreaming(Vec3{0.0, 1.62, 18.0}, 1.0);
  assert(near_step.loaded_count == chunks);
  assert(near_step.high_count > 0u);
  assert(near_step.high_count + near_step.med_count + near_step.low_count == chunks);
  assert(near_step.culled_count == 0u);

  // Far viewer position: chunks outside cull_dist_m transition to Culled.
  const fs::spatial::LodStreamStepResult far_step =
      pe_scene.updateLodStreaming(Vec3{500.0, 0.0, 500.0}, 2.0);
  assert(far_step.culled_count == chunks);
  assert(far_step.high_count == 0u);

  // Returning to the arena brings chunks back inside active LOD tiers.
  const fs::spatial::LodStreamStepResult back_step =
      pe_scene.updateLodStreaming(Vec3{0.0, 1.62, 18.0}, 3.0);
  assert(back_step.culled_count == 0u);

  // Empty scene guard returns 0 chunks cleanly.
  ShooterPeScene empty_scene;
  assert(empty_scene.initLodStreaming() == 0u);
  const fs::spatial::LodStreamStepResult empty_step =
      empty_scene.updateLodStreaming(Vec3{}, 0.0);
  assert(empty_step.loaded_count == 0u);

  std::printf("[PASS] Test 1: LOD streamer registered %zu static chunks (near high=%zu, far culled=%zu)\n",
              chunks, near_step.high_count, far_step.culled_count);
}

void testGadgetsAndLights() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(spec.bvh_triangle_count > 0u);
  assert(pe_scene.scene != nullptr);
  assert(pe_scene.dynamic_group != nullptr);

  GadgetsAndReconSystem gadgets{};
  gadgets.addInventoryCharges(2, 2);

  // Activate FPV drone and move it forward.
  const bool drone_on = gadgets.toggleDrone(Vec3{0.0, 0.0, 16.0}, 0.0);
  assert(drone_on);
  assert(gadgets.drone().active);
  gadgets.stepDrone(kFixedDt, Vec3{0.0, 0.0, 16.0}, 1.0, 0.0, 0.2, 0.15, -0.05,
                    bvh, nullptr, nullptr);

  // Place a laser tripwire mine ahead of the player.
  const std::uint32_t mine_id =
      gadgets.placeTripwireMine(Vec3{0.0, 0.0, 10.0}, 0.0, bvh, 0, nullptr);
  assert(mine_id != 0u);
  assert(gadgets.tripwires().size() == 1u);

  // Plant a remote C4 charge against the south wall.
  const std::uint32_t c4_id = gadgets.plantC4Charge(
      Vec3{0.0, 1.5, 23.5}, Vec3{0.0, 0.0, 1.0}, bvh, nullptr, 0, nullptr);
  assert(c4_id != 0u);
  assert(gadgets.c4Charges().size() == 1u);

  // Spawn a destructible ceiling fixture and shatter it with a bullet hit.
  DestructibleLightFixture fixture{};
  fixture.floor_index = 0;
  fixture.position = Vec3{0.0, 4.8, 8.0};
  fixture.color_hex = 0xfff0d4u;
  fixture.base_intensity = 1.4;
  fixture.radius_m = 12.0;
  fixture.hp = 15.0;
  const std::uint32_t light_id = gadgets.addLightFixture(fixture);
  assert(light_id != 0u);
  assert(gadgets.lights().size() == 1u);

  GadgetTickOutput shot_out{};
  const bool shattered = gadgets.applyBulletHit(
      Vec3{0.0, 1.6, 8.0}, Vec3{0.0, 1.0, 0.0}, 10.0, 40.0, bvh, nullptr, &shot_out);
  assert(shattered);
  assert(gadgets.lights().empty() || gadgets.lights()[0].destroyed);

  pe_scene.syncGadgetsAndLights(gadgets, 1.5);
  assert(pe_scene.drone_group != nullptr);
  assert(pe_scene.drone_group->visible);
  assert(pe_scene.tripwire_groups.size() == 1u);
  assert(pe_scene.tripwire_groups[0] != nullptr);
  assert(pe_scene.tripwire_groups[0]->visible);
  assert(pe_scene.c4_groups.size() == 1u);
  assert(pe_scene.c4_groups[0] != nullptr);
  assert(pe_scene.c4_groups[0]->visible);
  assert(pe_scene.destructible_light_groups.size() == 1u);
  assert(pe_scene.destructible_point_lights.size() == 1u);
  assert(pe_scene.destructible_point_lights[0] != nullptr);
  assert(pe_scene.destructible_point_lights[0]->intensity == 0.0);
  assert(finiteObject(*pe_scene.scene));

  // Recalling the drone hides the quadcopter group.
  gadgets.recallDrone();
  pe_scene.syncGadgetsAndLights(gadgets, 2.0);
  assert(!pe_scene.drone_group->visible);

  // Null scene / dynamic group guards are clean.
  ShooterPeScene empty_scene;
  empty_scene.syncGadgetsAndLights(gadgets, 0.0);
  assert(empty_scene.drone_group == nullptr);

  std::printf(
      "[PASS] Test 2: drone/tripwire/C4/lights synced and shattered light intensity=%.1f\n",
      pe_scene.destructible_point_lights[0]->intensity);
}

void testSquadAndContracts() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(spec.bvh_triangle_count > 0u);

  SquadAiAndContractsSystem sc{};
  sc.initForArena(Vec3{0.0, 0.0, 18.0}, Vec3{0.0, 4.0, -10.0}, Vec3{0.0, 4.0, -18.0});
  assert(sc.squadmate().active);

  const std::string raid_msg = sc.startRaidContract();
  assert(!raid_msg.empty());
  assert(sc.contract().stage != RaidContractStage::Inactive);

  const std::string kh_msg = sc.startKillhouseTrial(Vec3{0.0, 0.0, 12.0}, 0.0);
  assert(!kh_msg.empty());
  assert(sc.killhouse().active);
  assert(!sc.killhouse().targets.empty());

  // Shoot the first Killhouse target straight on so it tips back.
  const KillhouseTarget& first_target = sc.killhouse().targets[0];
  const Vec3 ray_origin = first_target.position + Vec3{0.0, 0.0, 2.0};
  std::string shot_log;
  const bool hit = sc.recordKillhouseShot(
      ray_origin, Vec3{0.0, 0.0, -1.0}, 10.0, &shot_log);
  assert(hit);
  assert(sc.killhouse().targets[0].hit);

  pe_scene.syncSquadAndContracts(sc, 1.0, kFixedDt);
  assert(pe_scene.allied_squadmate_rig.isInitialized());
  assert(pe_scene.terminal_group != nullptr);
  assert(pe_scene.terminal_group->visible);
  assert(pe_scene.killhouse_groups.size() == sc.killhouse().targets.size());
  assert(pe_scene.killhouse_groups[0] != nullptr);
  assert(std::abs(static_cast<double>(pe_scene.killhouse_groups[0]->rotation.x) -
                  (-1.45)) < 1e-6);
  assert(finiteObject(*pe_scene.scene));

  // Null guard returns cleanly.
  ShooterPeScene empty_scene;
  empty_scene.syncSquadAndContracts(sc, 0.0, kFixedDt);
  assert(!empty_scene.allied_squadmate_rig.isInitialized());
  assert(empty_scene.terminal_group == nullptr);

  std::printf(
      "[PASS] Test 3: squadmate rig active, terminal visible, %zu Killhouse targets synced\n",
      pe_scene.killhouse_groups.size());
}

void testReplayPlaybackVisualization() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(spec.bvh_triangle_count > 0u);
  assert(pe_scene.scene != nullptr);
  assert(pe_scene.camera != nullptr);

  fs::replay::ReplayTimeline timeline(60.0);
  timeline.clear("subject");

  auto makeFrame = [](double t, float x, float z, double yaw) {
    fs::replay::ReplayKeyFrame frame{};
    frame.t = t;
    fs::Quaternion q;
    q.setFromAxisAngle(fs::Vector3(0.0, 1.0, 0.0), yaw);
    frame.subject_pose = fs::replay::Pose7{
        x, 0.0f, z,
        static_cast<float>(q.x), static_cast<float>(q.y),
        static_cast<float>(q.z), static_cast<float>(q.w)};

    fs::replay::ReplayEntitySample buddy{};
    buddy.entity_id = 101;
    buddy.kind = 1;
    buddy.team_id = 1;
    fs::Quaternion bq;
    bq.setFromAxisAngle(fs::Vector3(0.0, 1.0, 0.0), yaw);
    buddy.pose = fs::replay::Pose7{
        x + 1.5f, 0.0f, z - 2.0f,
        static_cast<float>(bq.x), static_cast<float>(bq.y),
        static_cast<float>(bq.z), static_cast<float>(bq.w)};
    buddy.yaw_rad = static_cast<float>(yaw);
    buddy.pitch_rad = 0.0f;
    buddy.health = 100.0f;
    buddy.alive = true;
    frame.entities.push_back(buddy);

    fs::replay::ReplayTracerSample tracer{};
    tracer.x0 = x;
    tracer.y0 = 1.5f;
    tracer.z0 = z;
    tracer.x1 = x;
    tracer.y1 = 1.4f;
    tracer.z1 = z - 6.0f;
    frame.tracers.push_back(tracer);
    return frame;
  };

  timeline.pushFrame(makeFrame(0.0, 0.0f, 14.0f, 0.0));
  timeline.pushFrame(makeFrame(0.5, 0.0f, 11.0f, 0.1));
  timeline.pushFrame(makeFrame(1.0, 1.0f, 8.0f, 0.25));

  // Inactive playback must no-op cleanly.
  fs::replay::ReplayPlayback inactive{};
  pe_scene.syncFromReplayPlayback(inactive, kFixedDt);
  assert(pe_scene.remote_player_rigs.empty());

  fs::replay::ReplayPlayback playback{};
  playback.bind(&timeline, 0.0);
  assert(playback.active());

  // 1) FollowBehind camera mode: smooth movement behind subject.
  playback.setCameraMode(fs::replay::ReplayCameraMode::FollowBehind);
  playback.setSpeed(1.0);
  playback.setPlaying(true);
  pe_scene.syncFromReplayPlayback(playback, kFixedDt);
  const fs::Vector3 follow_p0 = pe_scene.camera->position;
  assert(std::isfinite(follow_p0.x) && std::isfinite(follow_p0.y) && std::isfinite(follow_p0.z));
  assert(pe_scene.remote_player_rigs.count(101u) == 1u);
  assert(pe_scene.tracer_lines != nullptr && pe_scene.tracer_lines->visible);
  assert(finiteObject(*pe_scene.scene));

  for (int i = 0; i < 30; ++i) {
    playback.advance(kFixedDt);
    pe_scene.syncFromReplayPlayback(playback, kFixedDt);
  }
  const fs::Vector3 follow_p1 = pe_scene.camera->position;
  assert(std::isfinite(follow_p1.x) && std::isfinite(follow_p1.y) && std::isfinite(follow_p1.z));
  assert(follow_p0.distanceTo(follow_p1) > 0.5);

  // 2) FirstPerson camera mode: at subject eye height (y + 1.62) oriented by quaternion.
  playback.setCameraMode(fs::replay::ReplayCameraMode::FirstPerson);
  playback.seek(0.5);
  pe_scene.syncFromReplayPlayback(playback, kFixedDt);
  assert(std::abs(static_cast<double>(pe_scene.camera->position.y) - 1.62) < 1e-6);
  assert(finiteObject(*pe_scene.scene));

  // 3) FreeCam mode: follows playback.free_cam_pos and yaw/pitch.
  playback.setCameraMode(fs::replay::ReplayCameraMode::FreeCam);
  playback.free_cam_pos = {3.5, 4.0, 9.0};
  playback.free_cam_yaw_rad = -0.4;
  playback.free_cam_pitch_rad = -0.25;
  pe_scene.syncFromReplayPlayback(playback, kFixedDt);
  assert(std::abs(static_cast<double>(pe_scene.camera->position.x) - 3.5) < 1e-6);
  assert(std::abs(static_cast<double>(pe_scene.camera->position.y) - 4.0) < 1e-6);
  assert(std::abs(static_cast<double>(pe_scene.camera->position.z) - 9.0) < 1e-6);
  assert(std::abs(static_cast<double>(pe_scene.camera->rotation.y) - (-0.4)) < 1e-6);
  assert(std::abs(static_cast<double>(pe_scene.camera->rotation.x) - (-0.25)) < 1e-6);
  assert(finiteObject(*pe_scene.scene));

  pe_scene.scene->traverse([&](fs::Object3D& obj) {
    assert(std::isfinite(obj.position.x) && std::isfinite(obj.position.y) &&
           std::isfinite(obj.position.z));
  });

  std::printf(
      "[PASS] Test 4: ReplayPlayback 3D visualization verified across FollowBehind, FirstPerson, FreeCam\n");
}

#else

void testHeadlessFallback() {
  spatial::Bvh3D bvh;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, nullptr);
  assert(spec.bvh_triangle_count > 0u);

  std::printf("[PASS] Headless build: Step-13 arena BVH remains valid\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
#if SH_HAS_PROGRESSIVE_ENGINE
  testLodStreaming();
  testGadgetsAndLights();
  testSquadAndContracts();
  testReplayPlaybackVisualization();
#else
  testHeadlessFallback();
#endif
  std::printf("[PASS] step13_replay_lod_scene_test completed\n");
  return 0;
}
