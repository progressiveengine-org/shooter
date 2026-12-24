// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "gameplay/dev_sandbox_and_anim.hpp"
#include "render/third_person_rig.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

namespace {

using namespace shooter;
using namespace shooter::render;
using namespace shooter::gameplay;

bool approx(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testCameraOpenSpace() {
  spatial::Bvh3D empty_bvh;
  const Vec3 player_pos{1.5, 0.0, -2.0};
  const double yaw = 0.35;
  const double pitch = 0.12;

  // Over-the-shoulder third-person mode.
  DevSandboxState dev{};
  dev.third_person = true;
  dev.free_orbit_cam = false;
  dev.third_person_distance_m = 3.2;

  const ThirdPersonCameraPose ots =
      computeThirdPersonCamera(player_pos, yaw, pitch, dev, empty_bvh);

  const Vec3 expected_right{std::cos(yaw), 0.0, -std::sin(yaw)};
  const Vec3 expected_look_at =
      player_pos + Vec3{0.0, 1.48, 0.0} + expected_right * 0.42;
  const Vec3 look_dir = lookDirection(yaw, pitch);
  const Vec3 expected_eye = expected_look_at + look_dir * (-3.2);

  assert(distance(ots.look_at, expected_look_at) < 1e-6);
  assert(distance(ots.eye, expected_eye) < 1e-6);
  assert(approx(distance(ots.eye, ots.look_at), 3.2, 1e-6));

  // Free-orbit 360 mode.
  dev.free_orbit_cam = true;
  dev.orbit_yaw_offset_rad = 0.75;
  dev.orbit_pitch_offset_rad = 0.16;
  dev.third_person_distance_m = 3.0;

  const ThirdPersonCameraPose orbit =
      computeThirdPersonCamera(player_pos, yaw, pitch, dev, empty_bvh);

  const Vec3 expected_orbit_look_at = player_pos + Vec3{0.0, 1.28, 0.0};
  const Vec3 orbit_look_dir = lookDirection(yaw + 0.75, 0.16);
  const Vec3 expected_orbit_eye = expected_orbit_look_at + orbit_look_dir * (-3.0);

  assert(distance(orbit.look_at, expected_orbit_look_at) < 1e-6);
  assert(distance(orbit.eye, expected_orbit_eye) < 1e-6);
  assert(approx(distance(orbit.eye, orbit.look_at), 3.0, 1e-6));

  std::printf("[PASS] Third-person camera open space (over-the-shoulder and free-orbit)\n");
}

void testCameraWallPullIn() {
  // Place a solid world wall directly behind the player (+Z direction at yaw = 0)
  // at z = +1.40 with thickness 0.20 (spans z in [1.30, 1.50]).
  std::vector<spatial::Triangle> tris;
  spatial::appendBoxTriangles(tris,
                              Vec3{0.0, 2.0, 1.45},
                              Vec3{4.0, 2.0, 0.15},
                              9001,
                              CollisionLayer::kWorldStatic,
                              MaterialSurfaceId::Concrete,
                              0.30);
  spatial::Bvh3D bvh;
  bvh.build(std::move(tris));

  const Vec3 player_pos{0.0, 0.0, 0.0};
  const double yaw = 0.0;
  const double pitch = 0.0;

  DevSandboxState dev{};
  dev.third_person = true;
  dev.free_orbit_cam = false;
  dev.third_person_distance_m = 3.4;  // Would reach z ~ +3.4 in open space.

  // Compute unobstructed distance first against empty BVH.
  spatial::Bvh3D empty_bvh;
  const ThirdPersonCameraPose open_pose =
      computeThirdPersonCamera(player_pos, yaw, pitch, dev, empty_bvh);
  const ThirdPersonCameraPose blocked_pose =
      computeThirdPersonCamera(player_pos, yaw, pitch, dev, bvh);

  const double open_dist = distance(open_pose.eye, open_pose.look_at);
  const double blocked_dist = distance(blocked_pose.eye, blocked_pose.look_at);

  assert(blocked_dist < open_dist);
  assert(blocked_pose.eye.z < 1.30);
  assert(blocked_dist >= 0.45 - 1e-6);

  // Also verify free-orbit facing the wall pulls in cleanly.
  dev.free_orbit_cam = true;
  dev.orbit_yaw_offset_rad = 0.0;
  dev.orbit_pitch_offset_rad = 0.0;
  dev.third_person_distance_m = 3.4;
  const ThirdPersonCameraPose orbit_blocked =
      computeThirdPersonCamera(player_pos, yaw, pitch, dev, bvh);
  const double orbit_dist = distance(orbit_blocked.eye, orbit_blocked.look_at);
  assert(orbit_dist < 3.4);
  assert(orbit_blocked.eye.z < 1.30);

  std::printf("[PASS] Third-person camera BVH wall pull-in (open %.2f m -> wall %.2f m)\n",
              open_dist, blocked_dist);
}

#if SH_HAS_PROGRESSIVE_ENGINE

bool hasFiniteHierarchy(const fs::Object3D& obj) {
  if (!std::isfinite(obj.position.x) || !std::isfinite(obj.position.y) ||
      !std::isfinite(obj.position.z) || !std::isfinite(obj.rotation.x) ||
      !std::isfinite(obj.rotation.y) || !std::isfinite(obj.rotation.z)) {
    return false;
  }
  for (const auto& child : obj.children) {
    if (child && !hasFiniteHierarchy(*child)) {
      return false;
    }
  }
  return true;
}

void testCharacterRigMountsAndAnimations() {
  auto scene = fs::make<fs::Scene>();
  scene->name = "third_person_rig_test_scene";

  ThirdPersonCharacterRig rig;
  assert(!rig.isInitialized());
  rig.init(scene);
  assert(rig.isInitialized());

  WeaponMountLoadout loadout;
  loadout.initDefault();

  ThirdPersonPoseInput pose{};
  pose.position = Vec3{2.0, 0.0, -3.0};
  pose.yaw_rad = 0.4;
  pose.pitch_rad = -0.05;
  pose.horiz_speed_mps = 3.2;
  pose.walk_phase_rad = 0.8;
  pose.stance = Stance::Standing;
  pose.grounded = true;
  pose.aiming_ads = false;
  pose.visible = true;
  pose.carried_weapons = loadout.entries();

  rig.update(pose, kFixedDt);
  assert(rig.holsteredMeshCount() == 4u);
  assert(hasFiniteHierarchy(*scene));

  // Relocate stowed weapon to BackRight and update again cleanly.
  loadout.setPrimaryHolsterSlot(WeaponMountSlot::BackRight);
  pose.carried_weapons = loadout.entries();
  pose.aiming_ads = true;
  pose.stance = Stance::Crouching;
  rig.update(pose, kFixedDt);
  assert(rig.holsteredMeshCount() == 4u);
  assert(hasFiniteHierarchy(*scene));

  // Verify all 5 mount slots via assignStowedMountSlot / setActiveWeapon updates.
  pose.stance = Stance::Standing;
  pose.aiming_ads = false;
  loadout.setActiveWeapon(2);
  loadout.assignStowedMountSlot(4, WeaponMountSlot::BackLeft);
  pose.carried_weapons = loadout.entries();
  rig.update(pose, kFixedDt);
  assert(rig.holsteredMeshCount() == loadout.entries().size());
  assert(hasFiniteHierarchy(*scene));

  // Step PickupFloorWeapon animation across t = 0.0, 0.25, 0.5, 0.75, 1.0.
  pose.action_anim.action = CharacterAnimAction::PickupFloorWeapon;
  pose.action_anim.duration_s = 0.65;
  pose.action_anim.vault_start = pose.position;
  pose.action_anim.vault_apex = pose.position + Vec3{0.0, 0.7, -1.0};
  pose.action_anim.vault_end = pose.position + Vec3{0.0, 0.0, -2.0};
  const double sample_ts[5] = {0.0, 0.25, 0.5, 0.75, 1.0};
  for (double t : sample_ts) {
    pose.action_anim.elapsed_s = t * pose.action_anim.duration_s;
    rig.update(pose, kFixedDt);
    assert(hasFiniteHierarchy(*scene));
  }

  // Step VaultFence animation across t = 0.0, 0.25, 0.5, 0.75, 1.0.
  pose.action_anim.action = CharacterAnimAction::VaultFence;
  pose.action_anim.duration_s = 0.72;
  for (double t : sample_ts) {
    pose.action_anim.elapsed_s = t * pose.action_anim.duration_s;
    rig.update(pose, kFixedDt);
    assert(hasFiniteHierarchy(*scene));
  }

  // Step ReloadPreview animation across sample progress points.
  pose.action_anim.action = CharacterAnimAction::ReloadPreview;
  pose.action_anim.duration_s = 0.60;
  for (double t : sample_ts) {
    pose.action_anim.elapsed_s = t * pose.action_anim.duration_s;
    rig.update(pose, kFixedDt);
    assert(hasFiniteHierarchy(*scene));
  }

  // Sync 4 ground weapons and 2 vaultable fences.
  GroundWeaponRegistry registry;
  registry.spawnDefaultTestWeapons(Vec3{0.0, 0.0, 0.0});
  assert(registry.items().size() == 4u);

  rig.syncGroundWeapons(registry, 1.25);
  assert(rig.groundWeaponMeshCount() == 4u);
  assert(hasFiniteHierarchy(*scene));

  // Mark one weapon picked up and verify update remains stable.
  assert(registry.markPickedUp(registry.items()[0].ground_id));
  rig.syncGroundWeapons(registry, 2.50);
  assert(rig.groundWeaponMeshCount() == 4u);

  std::vector<VaultableFence> fences(2);
  fences[0].fence_id = 1;
  fences[0].center = Vec3{0.0, 0.52, -4.0};
  fences[0].half_extents = Vec3{2.2, 0.52, 0.14};
  fences[1].fence_id = 2;
  fences[1].center = Vec3{5.0, 0.52, -2.0};
  fences[1].half_extents = Vec3{2.6, 0.50, 0.16};

  rig.syncVaultFences(fences);
  assert(rig.fenceMeshCount() == 2u);
  assert(hasFiniteHierarchy(*scene));

  std::printf("[PASS] Third-person rig mounts (4 sockets), action animations, 4 ground weapons, 2 vault fences\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
  testCameraOpenSpace();
  testCameraWallPullIn();
#if SH_HAS_PROGRESSIVE_ENGINE
  testCharacterRigMountsAndAnimations();
#endif
  std::printf("[PASS] third_person_rig_test completed\n");
  return 0;
}
