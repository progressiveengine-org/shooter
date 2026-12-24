// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-12 regression coverage:
// - security camera / auto turret / airdrop scene proxies,
// - PBR rain surface wetness with procedural micro-relief,
// - 3P rig tactical poses (lean, prone, sprint-slide, weapon mount),
// - closed-door acoustic occlusion plumbing for combat audio.
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "gameplay/dev_sandbox_and_anim.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "render/pe_shooter_scene.hpp"
#include "render/third_person_rig.hpp"
#include "spatial/bvh3d.hpp"
#include "spatial/parkhaus_glb.hpp"

namespace {

using namespace shooter;
using namespace shooter::render;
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

fs::Mesh* meshByName(fs::Scene& scene, const char* name) {
  return dynamic_cast<fs::Mesh*>(scene.getObjectByName(name));
}

void testWetnessSurfaces() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene{};
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(pe_scene.scene != nullptr);
  assert(pe_scene.dynamic_group != nullptr);
  assert(spec.pe_static_mesh_count > 0u);

  // A character rig and live combat VFX exist before registration, so the skip rules
  // (dynamic group, rig roots, VFX root, skinned meshes) are genuinely exercised.
  ThirdPersonCharacterRig rig{};
  rig.init(pe_scene.scene);
  ThirdPersonPoseInput pose{};
  pose.visible = true;
  pose.position = Vec3{0.0, 0.0, 6.0};
  rig.update(pose, kFixedDt);

  const std::size_t tracked = pe_scene.initWetnessSurfaces(true);
  assert(tracked > 0u);
  assert(pe_scene.wetness_system.trackedMaterialCount() == tracked);

  // Re-running clears and re-registers the same static surface set (idempotent).
  assert(pe_scene.initWetnessSurfaces(true) == tracked);

  // Dry weather keeps surfaces dry.
  pe_scene.updateSurfaceWetness(1.0, 0.0);
  assert(pe_scene.wetness_system.wetness() <= 1e-9);

  // A storm wetting ramp reaches a clearly wet state.
  for (int i = 0; i < 60; ++i) {
    pe_scene.updateSurfaceWetness(0.1, 1.0);
  }
  const double storm_wetness = pe_scene.wetness_system.wetness();
  assert(storm_wetness > 0.5);
  assert(storm_wetness <= 1.0 + 1e-9);
  assert(pe_scene.wetness_system.elapsedTimeSec() > 0.0);
  assert(pe_scene.wetness_system.trackedMaterialCount() == tracked);

  // Rain stopping dries the surfaces gradually.
  for (int i = 0; i < 60; ++i) {
    pe_scene.updateSurfaceWetness(0.1, 0.0);
  }
  const double drying_wetness = pe_scene.wetness_system.wetness();
  assert(drying_wetness < storm_wetness);
  assert(drying_wetness >= 0.0);

  // Extended drying returns the tracked concrete albedo to its dry value.
  fs::Mesh* wall = meshByName(*pe_scene.scene, "perimeter_backstop_south");
  assert(wall != nullptr);
  assert(wall->material != nullptr);
  const double wet_r = wall->material->color.r;
  for (int i = 0; i < 400; ++i) {
    pe_scene.updateSurfaceWetness(0.25, 0.0);
  }
  assert(pe_scene.wetness_system.wetness() < 1e-9);
  assert(wall->material->color.r > wet_r);

  std::printf(
      "[PASS] Test 1: wetness tracked %zu static materials (storm %.3f -> dry %.3f)\n",
      tracked, storm_wetness, drying_wetness);
}

void testSecurityCamerasTurretsAndAirdrop() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene{};
  const ArenaGeometrySpec arena = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(arena.bvh_triangle_count > 0u);
  assert(pe_scene.scene != nullptr);
  assert(pe_scene.dynamic_group != nullptr);
  assert(pe_scene.camera_groups.empty());
  assert(pe_scene.turret_groups.empty());
  assert(pe_scene.airdrop_group == nullptr);

  SecurityAndEventsSystem sec{};
  sec.spawnDefaultSecurity(Vec3{0.0, 0.0, 18.0}, {0.0, 4.0, 8.0}, Vec3{0.0, 8.0, -18.0});
  assert(sec.cameras().size() >= 3u);
  assert(sec.turrets().size() >= 2u);

  pe_scene.syncSecurityAndEvents(sec, 0.0);
  assert(pe_scene.camera_groups.size() == sec.cameras().size());
  assert(pe_scene.turret_groups.size() == sec.turrets().size());
  assert(finiteObject(*pe_scene.scene));

  // Every camera: ceiling bracket (child 0) + pan/tilt head (child 1) with body, LED, cone.
  for (std::size_t i = 0; i < pe_scene.camera_groups.size(); ++i) {
    const auto& group = pe_scene.camera_groups[i];
    assert(group != nullptr);
    assert(group->visible);
    assert(group->children.size() >= 2u);
    const fs::Object3D& head = *group->children[1];
    assert(head.children.size() >= 6u);
    const auto cone = std::dynamic_pointer_cast<fs::Mesh>(head.children[5]);
    assert(cone != nullptr);
    assert(cone->visible);
    assert(cone->material != nullptr);
    assert(cone->scale.z > 1.0);
    const auto led = std::dynamic_pointer_cast<fs::Mesh>(head.children[4]);
    assert(led != nullptr);
    assert(led->material != nullptr);
    // Powered idle camera: emerald status LED (green dominant in linear working space).
    const fs::Color& led_color = led->material->color;
    assert(led_color.g > led_color.r && led_color.g > led_color.b);
    assert(std::abs(static_cast<double>(head.rotation.y) -
                    sec.cameras()[i].current_yaw_rad) < 1e-9);
    assert(static_cast<double>(head.rotation.x) ==
           std::clamp(sec.cameras()[i].pitch_down_rad, -1.15, 0.45));
  }

  // Every turret: tripod base (child 0) + rotating head (child 1) with twin barrels.
  for (const auto& group : pe_scene.turret_groups) {
    assert(group != nullptr);
    assert(group->visible);
    assert(group->children.size() >= 2u);
    const fs::Object3D& head = *group->children[1];
    assert(head.children.size() >= 8u);
    const auto targeter = std::dynamic_pointer_cast<fs::Mesh>(head.children[7]);
    assert(targeter != nullptr);
    assert(targeter->material != nullptr);
    // Powered idle turret: amber targeter LED (the blue channel is the darkest one).
    const fs::Color& targeter_color = targeter->material->color;
    assert(targeter_color.r > targeter_color.b);
    assert(targeter_color.g > targeter_color.b);
  }

  // Destroyed cameras go dark and hide their vision cones.
  {
    SecurityAndEventsSystem damaged = sec;
    for (std::size_t i = 0; i < damaged.cameras().size(); ++i) {
      const Vec3 cam_pos = damaged.cameras()[i].mount_pos;
      const bool hit = damaged.applyBulletHit(
          cam_pos + Vec3{0.0, 0.0, 2.0}, {0.0, 0.0, -1.0}, 4.0, 500.0, nullptr);
      assert(hit);
    }
    pe_scene.syncSecurityAndEvents(damaged, 1.0);
    for (std::size_t i = 0; i < pe_scene.camera_groups.size(); ++i) {
      assert(damaged.cameras()[i].destroyed);
      const fs::Object3D& head = *pe_scene.camera_groups[i]->children[1];
      const auto cone = std::dynamic_pointer_cast<fs::Mesh>(head.children[5]);
      assert(cone != nullptr);
      assert(!cone->visible);
      const auto led = std::dynamic_pointer_cast<fs::Mesh>(head.children[4]);
      assert(led != nullptr);
      assert(led->material != nullptr);
      const fs::Color& dark = led->material->color;
      assert(dark.r < 0.35 && dark.g < 0.35 && dark.b < 0.35);
    }
  }

  // Destroyed turrets droop their barrels to -0.55 rad with a dark targeter.
  {
    SecurityAndEventsSystem damaged = sec;
    for (std::size_t i = 0; i < damaged.turrets().size(); ++i) {
      const Vec3 pivot = damaged.turrets()[i].base_pos + Vec3{0.0, 0.72, 0.0};
      const bool hit = damaged.applyBulletHit(
          pivot + Vec3{0.0, 0.0, 2.0}, {0.0, 0.0, -1.0}, 4.0, 900.0, nullptr);
      assert(hit);
    }
    pe_scene.syncSecurityAndEvents(damaged, 2.0);
    for (std::size_t i = 0; i < pe_scene.turret_groups.size(); ++i) {
      assert(damaged.turrets()[i].destroyed);
      const fs::Object3D& head = *pe_scene.turret_groups[i]->children[1];
      assert(std::abs(static_cast<double>(head.rotation.x) - (-0.55)) < 1e-9);
      const auto targeter = std::dynamic_pointer_cast<fs::Mesh>(head.children[7]);
      assert(targeter != nullptr);
      assert(targeter->material != nullptr);
      const fs::Color& dark = targeter->material->color;
      assert(dark.r < 0.35 && dark.g < 0.35 && dark.b < 0.35);
    }
  }

  std::printf(
      "[PASS] Test 2: %zu security cameras + %zu auto turrets synced, offline/destroyed poses applied\n",
      pe_scene.camera_groups.size(), pe_scene.turret_groups.size());
}

void testAirborneAirdrop() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene{};
  const ArenaGeometrySpec arena = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(arena.bvh_triangle_count > 0u);

  SecurityAndEventsSystem sec{};
  sec.triggerAirdrop(Vec3{0.0, 0.0, -18.0}, 26.0);
  assert(sec.airdrop().active);
  assert(!sec.airdrop().landed);

  pe_scene.syncSecurityAndEvents(sec, 0.0);
  assert(pe_scene.airdrop_group != nullptr);
  assert(pe_scene.airdrop_group->visible);
  assert(pe_scene.airdrop_group->children.size() >= 2u);
  // Airborne: parachute deployed and the crate sways under the canopy.
  assert(pe_scene.airdrop_group->children[1]->visible);
  const double sway_x = static_cast<double>(pe_scene.airdrop_group->rotation.x);
  const double sway_z = static_cast<double>(pe_scene.airdrop_group->rotation.z);
  assert(std::abs(sway_x) > 0.0 || std::abs(sway_z) > 0.0);
  if (pe_scene.airdrop_smoke_mesh) {
    assert(!pe_scene.airdrop_smoke_mesh->visible);
  }
  assert(finiteObject(*pe_scene.scene));
  assert(static_cast<double>(pe_scene.airdrop_group->position.y) > 1.0);

  std::printf("[PASS] Test 3a: airborne crate visible with deployed canopy at %.2f m\n",
              static_cast<double>(pe_scene.airdrop_group->position.y));
}

void testLandedAirdropAndSmokePillar() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene{};
  const ArenaGeometrySpec arena = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(arena.bvh_triangle_count > 0u);

  SecurityAndEventsSystem sec{};
  sec.triggerAirdrop(Vec3{0.0, 0.0, -18.0}, 26.0);
  InteractiveWorldSystem iw{};
  for (int i = 0; i < 400 && !sec.airdrop().landed; ++i) {
    sec.step(0.05, Vec3{0.0, 0.0, 18.0}, true, true, 1.0, bvh, iw, nullptr);
  }
  assert(sec.airdrop().landed);
  assert(sec.airdrop().smoke_remaining_s > 0.0);

  pe_scene.syncSecurityAndEvents(sec, 1.5);
  assert(pe_scene.airdrop_group != nullptr);
  assert(pe_scene.airdrop_group->visible);
  // Landed: canopy hidden, crate resting on the ground plane.
  assert(!pe_scene.airdrop_group->children[1]->visible);
  assert(std::abs(static_cast<double>(pe_scene.airdrop_group->position.y) -
                  sec.airdrop().ground_y) < 1e-9);

  // Landed: the translucent orange smoke beacon rises above the crate and sways.
  assert(pe_scene.airdrop_smoke_mesh != nullptr);
  assert(pe_scene.airdrop_smoke_mesh->visible);
  assert(pe_scene.airdrop_smoke_mesh->scale.y > 0.0);
  const double crate_y = static_cast<double>(pe_scene.airdrop_group->position.y);
  assert(static_cast<double>(pe_scene.airdrop_smoke_mesh->position.y) > crate_y + 2.0);

  const double first_x = static_cast<double>(pe_scene.airdrop_smoke_mesh->position.x);
  const double first_z = static_cast<double>(pe_scene.airdrop_smoke_mesh->position.z);
  pe_scene.syncSecurityAndEvents(sec, 4.0);
  const double later_x = static_cast<double>(pe_scene.airdrop_smoke_mesh->position.x);
  const double later_z = static_cast<double>(pe_scene.airdrop_smoke_mesh->position.z);
  assert(std::abs(first_x - later_x) > 1e-6 || std::abs(first_z - later_z) > 1e-6);

  // Looting the crate stops the beacon immediately.
  SecurityAndEventsSystem looted = sec;
  InteractiveWorldSystem loot_iw{};
  std::uint32_t credits = 0;
  std::uint16_t weapon_id = 0;
  const std::string claim =
      looted.lootAirdropNearest(Vec3{0.0, 0.0, -18.0}, &loot_iw, &credits, &weapon_id, 6.0);
  assert(!claim.empty());
  assert(looted.airdrop().looted);
  assert(credits > 0u);
  pe_scene.syncSecurityAndEvents(looted, 5.0);
  assert(!pe_scene.airdrop_smoke_mesh->visible);

  // With no live event the whole drop hides cleanly.
  SecurityAndEventsSystem empty{};
  pe_scene.syncSecurityAndEvents(empty, 6.0);
  assert(pe_scene.airdrop_group != nullptr);
  assert(!pe_scene.airdrop_group->visible);
  assert(!pe_scene.airdrop_smoke_mesh->visible);

  std::printf(
      "[PASS] Test 3b: landed crate hides canopy, beacon sways above it, loot stops smoke\n");
}

void testCameraAndTurretRebuild() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene{};
  const ArenaGeometrySpec arena = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(arena.bvh_triangle_count > 0u);

  SecurityAndEventsSystem sec{};
  SecurityCamera first_cam{};
  first_cam.mount_pos = Vec3{0.0, 4.0, 0.0};
  sec.addCamera(first_cam);
  AutoTurret first_turret{};
  first_turret.base_pos = Vec3{2.0, 0.0, 0.0};
  sec.addTurret(first_turret);

  pe_scene.syncSecurityAndEvents(sec, 0.0);
  assert(pe_scene.camera_groups.size() == 1u);
  assert(pe_scene.turret_groups.size() == 1u);

  // Growing the counts rebuilds proxy groups instead of leaving stale nodes behind.
  SecurityCamera second_cam{};
  second_cam.mount_pos = Vec3{6.0, 4.0, 0.0};
  second_cam.current_yaw_rad = 0.8;
  sec.addCamera(second_cam);
  AutoTurret second_turret{};
  second_turret.base_pos = Vec3{-4.0, 0.0, 2.0};
  sec.addTurret(second_turret);
  pe_scene.syncSecurityAndEvents(sec, 0.5);
  assert(pe_scene.camera_groups.size() == 2u);
  assert(pe_scene.turret_groups.size() == 2u);
  assert(finiteObject(*pe_scene.scene));

  // Shrinking back to a single camera/turret drops the extra proxies.
  SecurityAndEventsSystem single{};
  single.addCamera(first_cam);
  single.addTurret(first_turret);
  pe_scene.syncSecurityAndEvents(single, 0.75);
  assert(pe_scene.camera_groups.size() == 1u);
  assert(pe_scene.turret_groups.size() == 1u);

  // Null scene / null dynamic group return cleanly.
  ShooterPeScene empty_scene{};
  empty_scene.syncSecurityAndEvents(single, 1.0);
  assert(empty_scene.camera_groups.empty());
  assert(empty_scene.turret_groups.empty());
  assert(empty_scene.airdrop_group == nullptr);
  assert(empty_scene.initWetnessSurfaces(false) == 0u);
  empty_scene.updateSurfaceWetness(1.0, 1.0);

  std::printf("[PASS] Test 4: proxies rebuilt on count changes, null guards clean\n");
}

void testTacticalPoses() {
  auto scene = fs::make<fs::Scene>();
  scene->name = "step12_tactical_pose_scene";

  ThirdPersonCharacterRig rig{};
  rig.init(scene);
  assert(rig.isInitialized());

  fs::Object3D* pelvis = scene->getObjectByName("tp_pelvis");
  fs::Object3D* torso = scene->getObjectByName("tp_torso");
  fs::Object3D* head = scene->getObjectByName("tp_head");
  assert(pelvis != nullptr);
  assert(torso != nullptr);
  assert(head != nullptr);

  ThirdPersonPoseInput pose{};
  pose.position = Vec3{1.0, 0.0, -4.0};
  pose.yaw_rad = 0.35;
  pose.horiz_speed_mps = 4.0;
  pose.walk_phase_rad = 1.1;
  pose.stance = Stance::Standing;
  pose.visible = true;

  // Lean right: lateral torso offset plus torso/head roll into the peek.
  pose.lean_amount = 1.0;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));
  assert(std::abs(static_cast<double>(torso->position.x) - 0.16) < 1e-9);
  assert(std::abs(static_cast<double>(torso->position.y) - 0.10) < 1e-9);
  assert(std::abs(static_cast<double>(torso->rotation.z) - (-0.28)) < 1e-9);
  assert(std::abs(static_cast<double>(head->rotation.z) - (-0.12)) < 1e-9);

  // Lean left mirrors every offset.
  pose.lean_amount = -1.0;
  rig.update(pose, kFixedDt);
  assert(std::abs(static_cast<double>(torso->position.x) - (-0.16)) < 1e-9);
  assert(std::abs(static_cast<double>(torso->rotation.z) - 0.28) < 1e-9);
  assert(std::abs(static_cast<double>(head->rotation.z) - 0.12) < 1e-9);

  // Lean input is clamped to [-1 .. 1].
  pose.lean_amount = 4.0;
  rig.update(pose, kFixedDt);
  assert(std::abs(static_cast<double>(torso->position.x) - 0.16) < 1e-9);
  assert(finiteObject(*scene));

  // Prone: pelvis at 0.26 m, body pitched flat, legs trailing, head lifted to the sights.
  pose.lean_amount = 0.0;
  pose.stance = Stance::Prone;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));
  assert(std::abs(static_cast<double>(pelvis->position.y) - 0.26) < 1e-9);
  assert(std::abs(static_cast<double>(pelvis->rotation.x) - (-1.38)) < 1e-9);
  assert(std::abs(static_cast<double>(head->rotation.x) - 1.15) < 1e-9);
  // Prone suppresses the lateral lean offsets entirely.
  pose.lean_amount = 1.0;
  rig.update(pose, kFixedDt);
  assert(std::abs(static_cast<double>(torso->position.x)) < 1e-9);
  pose.lean_amount = 0.0;

  // Sprint-slide: hips at 0.48 m, torso reclined, leading leg kicked, trailing knee tucked.
  pose.stance = Stance::Standing;
  pose.sliding = true;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));
  assert(std::abs(static_cast<double>(pelvis->position.y) - 0.48) < 1e-9);
  assert(static_cast<double>(torso->rotation.x) > 0.0);
  fs::Object3D* leg_l = scene->getObjectByName("tp_leg_l");
  fs::Object3D* leg_r = scene->getObjectByName("tp_leg_r");
  fs::Object3D* shin_r = scene->getObjectByName("tp_shin_r");
  assert(leg_l != nullptr);
  assert(leg_r != nullptr);
  assert(shin_r != nullptr);
  assert(std::abs(static_cast<double>(leg_l->rotation.x) - 1.28) < 1e-9);
  assert(std::abs(static_cast<double>(leg_r->rotation.x) - 0.34) < 1e-9);
  assert(std::abs(static_cast<double>(shin_r->rotation.x) - (-1.88)) < 1e-9);

  // Weapon mounted: hips ride close to neutral (bob damped) and both arms brace forward.
  pose.sliding = false;
  pose.weapon_mounted = true;
  pose.horiz_speed_mps = 0.0;
  pose.walk_phase_rad = 0.0;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));
  const double mounted_pelvis_y = static_cast<double>(pelvis->position.y);

  fs::Object3D* arm_l = scene->getObjectByName("tp_arm_l");
  fs::Object3D* forearm_r = scene->getObjectByName("tp_forearm_r");
  assert(arm_l != nullptr);
  assert(forearm_r != nullptr);
  assert(static_cast<double>(arm_l->rotation.x) > 0.5);
  assert(static_cast<double>(forearm_r->rotation.x) > 0.7);

  pose.weapon_mounted = false;
  pose.horiz_speed_mps = 4.0;
  pose.walk_phase_rad = 1.1;
  rig.update(pose, kFixedDt);
  const double free_pelvis_y = static_cast<double>(pelvis->position.y);
  assert(std::abs(mounted_pelvis_y - 0.955) <= std::abs(free_pelvis_y - 0.955) + 1e-9);

  // The mounted pose still composes with action animations.
  pose.action_anim.action = CharacterAnimAction::ReloadPreview;
  pose.action_anim.duration_s = 0.6;
  pose.action_anim.elapsed_s = 0.3;
  pose.weapon_mounted = true;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));

  pose.action_anim.action = CharacterAnimAction::VaultFence;
  pose.action_anim.vault_start = pose.position;
  pose.action_anim.vault_apex = pose.position + Vec3{0.0, 0.7, -1.0};
  pose.action_anim.vault_end = pose.position + Vec3{0.0, 0.0, -2.0};
  pose.sliding = true;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));

  // Every tactical pose in combination must stay finite, even with a zero time step.
  pose.action_anim = CharacterActionAnimState{};
  pose.stance = Stance::Prone;
  pose.sliding = true;
  pose.lean_amount = -0.7;
  rig.update(pose, 0.0);
  assert(finiteObject(*scene));

  std::printf("[PASS] Test 5: lean/prone/slide/mounted poses produce finite articulated transforms\n");
}

void testDoorOccludedCombatAudio() {
  ShooterPeScene pe_scene{};
  spatial::Bvh3D bvh;
  std::vector<net::ShotFiredNetEvent> shots;
  std::vector<combat::TracerSegment> tracers;
  std::vector<combat::ProjectileImpactEvent> impacts;
  std::vector<combat::GrenadeDetonationEvent> detonations;

  std::vector<fs::audio::AcousticDoorObstacle> doors(1);
  doors[0].hinge_pos = fs::Vector3(0.0, 0.0, -3.0);
  doors[0].half_extents = fs::Vector3(0.7, 1.2, 0.08);
  doors[0].yaw_rad = 0.0;
  doors[0].open_ratio = 0.0;

  net::ShotFiredNetEvent shot{};
  shot.shooter_id = 1;
  shot.weapon_id = 1;
  shot.muzzle_pos = Vec3{0.0, 1.5, -8.0};
  shot.dir = Vec3{0.0, 0.0, 1.0};
  shots.push_back(shot);

  combat::ProjectileImpactEvent impact{};
  impact.point = Vec3{0.0, 1.2, -8.0};
  impact.normal = Vec3{0.0, 0.0, 1.0};
  impact.material = MaterialSurfaceId::Concrete;
  impacts.push_back(impact);

  // VFX-only path with no audio engine, but an indoor factor and closed-door list supplied.
  pe_scene.processCombatEvents(shots, tracers, impacts, detonations, bvh,
                               Vec3{0.0, 1.5, 0.0}, Vec3{0.0, 0.0, -1.0}, nullptr, 0.82,
                               &doors);
  // The legacy default-argument call shape still compiles and stays safe.
  pe_scene.processCombatEvents(shots, tracers, impacts, detonations, bvh,
                               Vec3{0.0, 1.5, 0.0}, Vec3{0.0, 0.0, -1.0});

  const double door_occ = fs::audio::evaluateDoorAcousticOcclusion(
      fs::Vector3(0.0, 1.2, -8.0), fs::Vector3(0.0, 1.5, 0.0), doors);
  assert(door_occ > 0.0);
  assert(door_occ <= 0.78);

  // A fully open door contributes no occlusion at all.
  std::vector<fs::audio::AcousticDoorObstacle> open_doors = doors;
  open_doors[0].open_ratio = 1.0;
  assert(fs::audio::evaluateDoorAcousticOcclusion(
             fs::Vector3(0.0, 1.2, -8.0), fs::Vector3(0.0, 1.5, 0.0), open_doors) < 1e-9);

  std::printf("[PASS] Test 6: closed-door occlusion %.3f plumbed through combat events\n",
              door_occ);
}

#else

void testHeadlessFallback() {
  spatial::Bvh3D bvh;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, nullptr);
  assert(spec.bvh_triangle_count > 0u);

  DevSandboxState dev{};
  dev.third_person = true;
  dev.third_person_distance_m = 3.0;
  const ThirdPersonCameraPose cam =
      computeThirdPersonCamera(Vec3{0.0, 0.0, 0.0}, 0.0, 0.0, dev, bvh);
  assert(std::isfinite(cam.eye.x) && std::isfinite(cam.eye.y) && std::isfinite(cam.eye.z));

  std::printf("[PASS] Headless build: arena BVH and third-person camera pose remain valid\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
#if SH_HAS_PROGRESSIVE_ENGINE
  testWetnessSurfaces();
  testSecurityCamerasTurretsAndAirdrop();
  testAirborneAirdrop();
  testLandedAirdropAndSmokePillar();
  testCameraAndTurretRebuild();
  testTacticalPoses();
  testDoorOccludedCombatAudio();
#else
  testHeadlessFallback();
#endif
  std::printf("[PASS] step12_scene_wetness_test completed\n");
  return 0;
}
