// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "gameplay/dev_sandbox_and_anim.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

const CarriedWeaponEntry* findEntry(const WeaponMountLoadout& loadout, std::uint16_t weapon_id) {
  for (const CarriedWeaponEntry& entry : loadout.entries()) {
    if (entry.weapon_id == weapon_id) {
      return &entry;
    }
  }
  return nullptr;
}

void assertUniqueMountSlots(const WeaponMountLoadout& loadout) {
  std::set<int> used_slots;
  int active_count = 0;
  for (const CarriedWeaponEntry& entry : loadout.entries()) {
    const int slot_key = static_cast<int>(entry.mount_slot);
    assert(used_slots.find(slot_key) == used_slots.end());
    used_slots.insert(slot_key);
    if (entry.mount_slot == WeaponMountSlot::ActiveHands) {
      ++active_count;
    }
  }
  assert(active_count == 1);
}

void testMountSlotNamesAndTransforms() {
  assert(std::string(weaponMountSlotName(WeaponMountSlot::ActiveHands)) == "HANDS");
  assert(std::string(weaponMountSlotName(WeaponMountSlot::BackLeft)) == "BACK LEFT");
  assert(std::string(weaponMountSlotName(WeaponMountSlot::BackRight)) == "BACK RIGHT");
  assert(std::string(weaponMountSlotName(WeaponMountSlot::BackpackSide)) == "PACK SIDE");
  assert(std::string(weaponMountSlotName(WeaponMountSlot::ChestRig)) == "CHEST RIG");

  const WeaponMountTransform hands = defaultMountTransform(WeaponMountSlot::ActiveHands);
  assert(nearlyEqual(hands.local_offset.x, 0.0));
  assert(nearlyEqual(hands.local_offset.y, 0.0));
  assert(nearlyEqual(hands.local_offset.z, 0.0));

  const WeaponMountTransform back_left = defaultMountTransform(WeaponMountSlot::BackLeft);
  assert(nearlyEqual(back_left.local_offset.x, -0.18));
  assert(nearlyEqual(back_left.local_offset.y, 0.14));
  assert(nearlyEqual(back_left.local_offset.z, 0.19));
  assert(nearlyEqual(back_left.local_euler_rad.z, 1.32));

  const WeaponMountTransform back_right = defaultMountTransform(WeaponMountSlot::BackRight);
  assert(nearlyEqual(back_right.local_offset.x, 0.18));
  assert(nearlyEqual(back_right.local_euler_rad.z, -1.32));

  const WeaponMountTransform pack_side = defaultMountTransform(WeaponMountSlot::BackpackSide);
  assert(nearlyEqual(pack_side.local_offset.x, 0.29));
  assert(nearlyEqual(pack_side.local_offset.y, 0.08));
  assert(nearlyEqual(pack_side.local_offset.z, 0.28));
  assert(nearlyEqual(pack_side.local_euler_rad.z, 1.54));

  const WeaponMountTransform chest = defaultMountTransform(WeaponMountSlot::ChestRig);
  assert(nearlyEqual(chest.local_offset.x, 0.02));
  assert(nearlyEqual(chest.local_offset.y, 0.02));
  assert(nearlyEqual(chest.local_offset.z, -0.22));
  assert(nearlyEqual(chest.local_euler_rad.y, 1.57));

  std::printf("[PASS] Mount slot names and default transforms\n");
}

void testWeaponMountLoadout() {
  WeaponMountLoadout loadout;
  loadout.initDefault();

  assert(loadout.entries().size() == 4);
  assert(loadout.activeWeaponId() == 4);
  assert(loadout.preferredHolsterSlot() == WeaponMountSlot::BackLeft);
  assertUniqueMountSlots(loadout);

  const CarriedWeaponEntry* e4 = findEntry(loadout, 4);
  const CarriedWeaponEntry* e1 = findEntry(loadout, 1);
  const CarriedWeaponEntry* e5 = findEntry(loadout, 5);
  const CarriedWeaponEntry* e6 = findEntry(loadout, 6);
  assert(e4 != nullptr && e4->mount_slot == WeaponMountSlot::ActiveHands);
  assert(e1 != nullptr && e1->mount_slot == WeaponMountSlot::BackLeft);
  assert(e5 != nullptr && e5->mount_slot == WeaponMountSlot::BackpackSide);
  assert(e6 != nullptr && e6->mount_slot == WeaponMountSlot::ChestRig);

  // Cycle setPrimaryHolsterSlot through all 4 holster sockets without duplicate collisions.
  const WeaponMountSlot holsters[] = {
      WeaponMountSlot::BackRight,
      WeaponMountSlot::BackpackSide,
      WeaponMountSlot::ChestRig,
      WeaponMountSlot::BackLeft,
  };
  for (WeaponMountSlot slot : holsters) {
    loadout.setPrimaryHolsterSlot(slot);
    assert(loadout.preferredHolsterSlot() == slot);
    assertUniqueMountSlots(loadout);
    assert(loadout.entries().size() == 4);
    // Most recently stowed non-active weapon (SMG 9mm, id 6) is relocated to the requested slot.
    const CarriedWeaponEntry* smg = findEntry(loadout, 6);
    assert(smg != nullptr && smg->mount_slot == slot);
  }

  // ActiveHands is ignored by setPrimaryHolsterSlot.
  const WeaponMountSlot prev_pref = loadout.preferredHolsterSlot();
  loadout.setPrimaryHolsterSlot(WeaponMountSlot::ActiveHands);
  assert(loadout.preferredHolsterSlot() == prev_pref);

  // assignStowedMountSlot moves a specific weapon into an occupied slot while displacing the occupant.
  loadout.initDefault();
  loadout.assignStowedMountSlot(1, WeaponMountSlot::ChestRig);
  assertUniqueMountSlots(loadout);
  assert(findEntry(loadout, 1)->mount_slot == WeaponMountSlot::ChestRig);
  assert(findEntry(loadout, 6)->mount_slot == WeaponMountSlot::BackLeft);
  assert(findEntry(loadout, 5)->mount_slot == WeaponMountSlot::BackpackSide);

  // assignStowedMountSlot with ActiveHands delegates to setActiveWeapon.
  loadout.assignStowedMountSlot(5, WeaponMountSlot::ActiveHands);
  assertUniqueMountSlots(loadout);
  assert(loadout.activeWeaponId() == 5);
  assert(findEntry(loadout, 5)->mount_slot == WeaponMountSlot::ActiveHands);
  assert(findEntry(loadout, 4)->mount_slot == WeaponMountSlot::BackpackSide);

  // setActiveWeapon switches to an existing carried weapon, stowing prior active cleanly.
  loadout.initDefault();
  loadout.setActiveWeapon(1);
  assertUniqueMountSlots(loadout);
  assert(loadout.activeWeaponId() == 1);
  assert(loadout.entries().size() == 4);
  assert(findEntry(loadout, 1)->mount_slot == WeaponMountSlot::ActiveHands);
  assert(findEntry(loadout, 4)->mount_slot == WeaponMountSlot::BackLeft);

  // setActiveWeapon with a newly carried weapon adds it into ActiveHands.
  loadout.setActiveWeapon(3);
  assertUniqueMountSlots(loadout);
  assert(loadout.activeWeaponId() == 3);
  assert(loadout.entries().size() == 5);
  assert(findEntry(loadout, 3)->mount_slot == WeaponMountSlot::ActiveHands);
  assert(findEntry(loadout, 4)->mount_slot == WeaponMountSlot::BackLeft);
  assert(findEntry(loadout, 1)->mount_slot == WeaponMountSlot::BackRight);

  // equipPickedUpWeapon equips weapon and stows prior active directly onto preferredHolsterSlot.
  loadout.initDefault();
  loadout.setPrimaryHolsterSlot(WeaponMountSlot::BackpackSide);
  loadout.equipPickedUpWeapon(7);
  assertUniqueMountSlots(loadout);
  assert(loadout.activeWeaponId() == 7);
  assert(loadout.entries().size() == 5);
  assert(findEntry(loadout, 7)->mount_slot == WeaponMountSlot::ActiveHands);
  assert(findEntry(loadout, 4)->mount_slot == WeaponMountSlot::BackpackSide);

  // equipPickedUpWeapon with a weapon already carried swaps it into hands.
  loadout.initDefault();
  loadout.setPrimaryHolsterSlot(WeaponMountSlot::BackRight);
  loadout.equipPickedUpWeapon(5);
  assertUniqueMountSlots(loadout);
  assert(loadout.activeWeaponId() == 5);
  assert(findEntry(loadout, 5)->mount_slot == WeaponMountSlot::ActiveHands);
  assert(findEntry(loadout, 4)->mount_slot == WeaponMountSlot::BackRight);

  std::printf("[PASS] WeaponMountLoadout default, holster moves, active switch, pickup equip\n");
}

void testGroundWeaponRegistry() {
  GroundWeaponRegistry registry;
  const Vec3 camp_center{10.0, 0.0, -4.0};
  registry.spawnDefaultTestWeapons(camp_center);

  assert(registry.items().size() == 4);
  const GroundWeaponItem& shotgun = registry.items()[0];
  const GroundWeaponItem& carbine = registry.items()[1];
  const GroundWeaponItem& smg = registry.items()[2];
  const GroundWeaponItem& launcher = registry.items()[3];

  assert(shotgun.weapon_id == 5 && shotgun.label == "SHOTGUN 12G");
  assert(nearlyEqual(shotgun.position.x, camp_center.x - 2.4));
  assert(nearlyEqual(shotgun.position.y, camp_center.y));
  assert(nearlyEqual(shotgun.position.z, camp_center.z - 2.0));

  assert(carbine.weapon_id == 1 && carbine.label == "CARBINE 5.56");
  assert(nearlyEqual(carbine.position.x, camp_center.x + 2.4));
  assert(nearlyEqual(carbine.position.z, camp_center.z - 2.0));

  assert(smg.weapon_id == 6 && smg.label == "SMG 9MM");
  assert(nearlyEqual(smg.position.x, camp_center.x - 1.4));
  assert(nearlyEqual(smg.position.z, camp_center.z - 3.5));

  assert(launcher.weapon_id == 7 && launcher.label == "40MM LAUNCHER");
  assert(nearlyEqual(launcher.position.x, camp_center.x + 1.6));
  assert(nearlyEqual(launcher.position.z, camp_center.z - 3.5));

  // Nearest lookup from near the shotgun.
  const GroundWeaponItem* near_shotgun =
      registry.findNearest(shotgun.position + Vec3{0.3, 0.0, 0.2}, 2.6);
  assert(near_shotgun != nullptr);
  assert(near_shotgun->ground_id == shotgun.ground_id);

  // Out of pickup radius returns nullptr.
  assert(registry.findNearest(camp_center, 2.6) == nullptr);
  assert(registry.findNearest(shotgun.position, -1.0) == nullptr);

  // Marking shotgun picked up hides it from findNearest.
  assert(registry.markPickedUp(shotgun.ground_id));
  assert(!registry.markPickedUp(shotgun.ground_id));
  assert(!registry.markPickedUp(9999));
  assert(registry.findNearest(shotgun.position, 1.0) == nullptr);
  const GroundWeaponItem* near_after_shotgun = registry.findNearest(shotgun.position, 2.6);
  assert(near_after_shotgun != nullptr && near_after_shotgun->weapon_id == 6);

  // Clear and verify full weapon ID display-name table (1..7).
  registry.clear();
  assert(registry.items().empty());
  assert(registry.findNearest(shotgun.position, 5.0) == nullptr);

  const std::string expected_names[] = {
      "",
      "CARBINE 5.56",
      "PISTOL 9MM",
      "DMR 7.62",
      "BOLT RIFLE 7.62",
      "SHOTGUN 12G",
      "SMG 9MM",
      "40MM LAUNCHER",
  };
  for (std::uint16_t wid = 1; wid <= 7; ++wid) {
    const std::uint32_t gid =
        registry.spawnGroundWeapon(wid, Vec3{static_cast<double>(wid), 0.0, 0.0}, 0.2);
    assert(gid >= 1);
    assert(registry.items().back().label == expected_names[wid]);
  }
  assert(registry.items().size() == 7);
  assert(registry.markPickedUp(registry.items()[0].ground_id));
  assert(registry.findNearest(Vec3{1.0, 0.0, 0.0}, 0.5) == nullptr);
  const GroundWeaponItem* nearest_after = registry.findNearest(Vec3{1.0, 0.0, 0.0}, 3.0);
  assert(nearest_after != nullptr && nearest_after->weapon_id == 2);

  std::printf("[PASS] GroundWeaponRegistry default spawn, nearest lookup, pickup, names\n");
}

void testProbeVaultAhead() {
  // Build BVH: floor slab (top at y = 0), waist-high fence (1.04 m) along z = -1.40, tall wall (3.0 m) at x = 8.
  std::vector<spatial::Triangle> tris;
  spatial::appendBoxTriangles(tris, Vec3{0.0, -0.25, 0.0}, Vec3{20.0, 0.25, 20.0}, 9001,
                              CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);

  // Waist-high vaultable fence: center y = 0.52, half_extents.y = 0.52 => top at 1.04 m.
  // Front face at z = -1.26 (within 1.55 m waist ray reach).
  const VaultableFence front_fence{1, Vec3{0.0, 0.52, -1.40}, Vec3{2.2, 0.52, 0.14}};
  appendVaultableFenceTriangles(tris, front_fence, 9100);

  // Side vaultable fence along -X direction from player at x = 3.5, z = 0, yaw = pi/2.
  const VaultableFence side_fence{2, Vec3{2.2, 0.52, 0.0}, Vec3{0.14, 0.52, 2.2}};
  appendVaultableFenceTriangles(tris, side_fence, 9101);

  // Tall wall (3.0 m high) facing -Z at x = 8.0, front face at z = -1.26.
  spatial::appendBoxTriangles(tris, Vec3{8.0, 1.5, -1.40}, Vec3{2.2, 1.5, 0.14}, 9102,
                              CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.28);

  spatial::Bvh3D bvh;
  bvh.build(std::move(tris));

  // Facing the 1.04 m waist-high fence at yaw = 0 (forward = {0, 0, -1}).
  const Vec3 player_pos{0.0, 0.0, 0.0};
  const VaultProbeResult fence_probe = probeVaultAhead(player_pos, 0.0, bvh);
  assert(fence_probe.can_vault);
  assert(nearlyEqual(fence_probe.obstacle_height_m, 1.04, 1e-3));
  assert(nearlyEqual(fence_probe.start_pos.x, 0.0));
  assert(nearlyEqual(fence_probe.start_pos.y, 0.0));
  assert(nearlyEqual(fence_probe.start_pos.z, 0.0));
  assert(nearlyEqual(fence_probe.apex_pos.y, 1.04 + 0.32, 1e-3));
  assert(fence_probe.apex_pos.z <= -1.40 + 1e-6);
  assert(fence_probe.landing_pos.z < -1.54);  // solidly past the far side of the fence
  assert(nearlyEqual(fence_probe.landing_pos.y, 0.0, 1e-3));

  // Facing the 1.04 m fence from the side with yaw = pi/2 (forward = {-1, 0, 0}).
  const VaultProbeResult side_probe = probeVaultAhead(Vec3{3.5, 0.0, 0.0}, 0.5 * 3.14159265358979323846, bvh);
  assert(side_probe.can_vault);
  assert(nearlyEqual(side_probe.obstacle_height_m, 1.04, 1e-3));
  assert(side_probe.landing_pos.x < 2.06);
  assert(nearlyEqual(side_probe.landing_pos.y, 0.0, 1e-3));

  // Facing the 3.0 m tall wall => cannot vault.
  const VaultProbeResult wall_probe = probeVaultAhead(Vec3{8.0, 0.0, 0.0}, 0.0, bvh);
  assert(!wall_probe.can_vault);

  // Facing open air => cannot vault.
  const VaultProbeResult open_probe = probeVaultAhead(Vec3{-8.0, 0.0, 0.0}, 0.0, bvh);
  assert(!open_probe.can_vault);

  std::printf("[PASS] probeVaultAhead waist fence, side yaw fence, tall wall rejection, open air\n");
}

void testPlayerActionAnimController() {
  PlayerActionAnimController anim;
  assert(!anim.state().isActive());
  assert(std::string(anim.activeActionLabel()) == "");

  // Reject invalid vault probe.
  VaultProbeResult invalid_probe{};
  invalid_probe.can_vault = false;
  assert(!anim.startVault(invalid_probe));
  assert(!anim.state().isActive());

  // 1. VaultFence full arc from start over apex to landing.
  const Vec3 v_start{1.0, 0.0, 2.0};
  const Vec3 v_end{1.0, 0.0, 0.2};
  const Vec3 v_apex{1.0, 1.36, 1.1};
  VaultProbeResult valid_probe{};
  valid_probe.can_vault = true;
  valid_probe.start_pos = v_start;
  valid_probe.apex_pos = v_apex;
  valid_probe.landing_pos = v_end;
  valid_probe.obstacle_height_m = 1.04;

  assert(anim.startVault(valid_probe));
  assert(anim.state().isActive());
  assert(anim.state().action == CharacterAnimAction::VaultFence);
  assert(std::string(anim.activeActionLabel()) == "VAULT FENCE");

  const double dt = 1.0 / 120.0;
  double max_y = v_start.y;
  double max_dip_abs = 0.0;
  double max_roll_abs = 0.0;
  double saw_mid_pos = 0.0;
  bool reached_end = false;
  Vec3 last_override_pos{};
  int steps = 0;
  while (anim.state().isActive() && steps < 500) {
    const ActionAnimStepOutput out = anim.step(dt);
    assert(out.position_override);
    assert(!out.pickup_grab_now);
    last_override_pos = out.new_pos;
    max_y = std::max(max_y, out.new_pos.y);
    max_dip_abs = std::max(max_dip_abs, -out.fp_camera_dip_m);
    max_roll_abs = std::max(max_roll_abs, out.fp_camera_roll_rad);
    const double t = anim.state().normalizedProgress();
    if (std::abs(t - 0.5) < 0.02) {
      saw_mid_pos = out.new_pos.z;
    }
    if (nearlyEqual(out.new_pos.x, v_end.x, 1e-6) && nearlyEqual(out.new_pos.y, v_end.y, 1e-6) &&
        nearlyEqual(out.new_pos.z, v_end.z, 1e-6)) {
      reached_end = true;
    }
    ++steps;
  }
  assert(!anim.state().isActive());
  assert(anim.state().action == CharacterAnimAction::None);
  assert(std::string(anim.activeActionLabel()) == "");
  assert(reached_end);
  assert(nearlyEqual(last_override_pos.z, v_end.z, 1e-6));
  assert(max_y > 0.60);  // quadratic Bezier peak (0.5 * apex.y) clears the fence rail
  assert(saw_mid_pos > v_end.z && saw_mid_pos < v_start.z);
  assert(nearlyEqual(max_dip_abs, 0.14, 0.01));
  assert(nearlyEqual(max_roll_abs, 0.14, 0.01));

  // Synthetic vault preview completes cleanly too.
  anim.reset();
  assert(!anim.state().isActive());
  assert(anim.startSyntheticVaultPreview(Vec3{0.0, 0.0, 0.0}, 0.0));
  const ActionAnimStepOutput syn_mid = anim.step(0.33);
  assert(syn_mid.position_override);
  assert(syn_mid.new_pos.y > 0.50);
  assert(nearlyEqual(syn_mid.new_pos.z, -0.9, 1e-3));
  const ActionAnimStepOutput syn_end = anim.step(0.35);
  assert(!anim.state().isActive());
  assert(nearlyEqual(syn_end.new_pos.z, -1.8, 1e-3));
  assert(nearlyEqual(syn_end.new_pos.y, 0.0, 1e-4));

  // 2. PickupFloorWeapon full animation, grab fires exactly once near t ~ 0.48.
  anim.reset();
  GroundWeaponItem item{};
  item.ground_id = 42;
  item.weapon_id = 5;
  item.label = "SHOTGUN 12G";
  item.position = Vec3{0.5, 0.0, -0.8};
  item.picked_up = false;

  assert(anim.startPickupFloorWeapon(item));
  assert(anim.state().action == CharacterAnimAction::PickupFloorWeapon);
  assert(std::string(anim.activeActionLabel()) == "PICKUP WEAPON");

  int grab_count = 0;
  double grab_t_norm = -1.0;
  std::uint32_t grabbed_gid = 0;
  std::uint16_t grabbed_wid = 0;
  double max_pickup_dip = 0.0;
  double max_pickup_roll = 0.0;
  steps = 0;
  while (anim.state().isActive() && steps < 500) {
    const ActionAnimStepOutput out = anim.step(dt);
    assert(!out.position_override);
    max_pickup_dip = std::max(max_pickup_dip, -out.fp_camera_dip_m);
    max_pickup_roll = std::max(max_pickup_roll, std::abs(out.fp_camera_roll_rad));
    if (out.pickup_grab_now) {
      ++grab_count;
      grab_t_norm = anim.state().normalizedProgress();
      grabbed_gid = out.grabbed_ground_id;
      grabbed_wid = out.grabbed_weapon_id;
    }
    ++steps;
  }
  assert(!anim.state().isActive());
  assert(anim.state().action == CharacterAnimAction::None);
  assert(std::string(anim.activeActionLabel()) == "");
  assert(grab_count == 1);
  assert(grab_t_norm >= 0.48 && grab_t_norm < 0.52);
  assert(grabbed_gid == 42);
  assert(grabbed_wid == 5);
  assert(nearlyEqual(max_pickup_dip, 0.42, 0.01));
  assert(max_pickup_roll < 1e-6);

  // Picked-up item cannot start a new pickup.
  item.picked_up = true;
  assert(!anim.startPickupFloorWeapon(item));

  // Synthetic pickup preview works with ground_id = 0.
  assert(anim.startSyntheticPickupPreview(Vec3{0.0, 0.0, 0.0}, 0.0, 6));
  const ActionAnimStepOutput syn_pick = anim.step(0.72 * 0.5);
  assert(syn_pick.pickup_grab_now);
  assert(syn_pick.grabbed_ground_id == 0);
  assert(syn_pick.grabbed_weapon_id == 6);
  assert(syn_pick.fp_camera_dip_m < -0.40);
  anim.step(0.40);
  assert(!anim.state().isActive());

  // 3. ReloadPreview label and completion.
  assert(anim.startReloadPreview());
  assert(std::string(anim.activeActionLabel()) == "RELOAD PREVIEW");
  assert(anim.state().action == CharacterAnimAction::ReloadPreview);
  anim.step(1.10);
  assert(!anim.state().isActive());

  std::printf("[PASS] PlayerActionAnimController vault arc, pickup grab timing, reload preview\n");
}

}  // namespace

int main() {
  testMountSlotNamesAndTransforms();
  testWeaponMountLoadout();
  testGroundWeaponRegistry();
  testProbeVaultAhead();
  testPlayerActionAnimController();
  std::printf("dev_sandbox_vault_mounts_test passed\n");
  return 0;
}
