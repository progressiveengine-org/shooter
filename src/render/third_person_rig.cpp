// SPDX-License-Identifier: AGPL-3.0-only

#include "render/third_person_rig.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#endif

namespace shooter::render {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;
constexpr std::uint32_t kCameraWallMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;

[[nodiscard]] Vec3 yawRight(double yaw_rad) noexcept {
  return {std::cos(yaw_rad), 0.0, -std::sin(yaw_rad)};
}

}  // namespace

ThirdPersonCameraPose computeThirdPersonCamera(
    const Vec3& player_pos,
    double yaw_rad,
    double pitch_rad,
    const gameplay::DevSandboxState& dev,
    const spatial::Bvh3D& bvh) noexcept {
  const double desired_dist = std::max(0.5, dev.third_person_distance_m);

  Vec3 look_at{};
  double cam_yaw = yaw_rad;
  double cam_pitch = 0.0;

  if (dev.free_orbit_cam) {
    cam_yaw = yaw_rad + dev.orbit_yaw_offset_rad;
    cam_pitch = std::clamp(dev.orbit_pitch_offset_rad, -0.75, 1.05);
    look_at = player_pos + Vec3{0.0, 1.28, 0.0};
  } else {
    cam_yaw = yaw_rad;
    cam_pitch = std::clamp(pitch_rad, -1.1, 1.1);
    const Vec3 shoulder_pivot = player_pos + Vec3{0.0, 1.48, 0.0};
    const Vec3 right = yawRight(cam_yaw);
    look_at = shoulder_pivot + right * 0.42;
  }

  const Vec3 look_dir = lookDirection(cam_yaw, cam_pitch);
  const Vec3 ray_dir = normalized(Vec3{-look_dir.x, -look_dir.y, -look_dir.z},
                                  {0.0, 0.0, 1.0});

  double final_dist = desired_dist;
  if (!bvh.empty()) {
    RayQuery query{};
    query.origin = look_at;
    query.dir = ray_dir;
    query.t_min = 0.0;
    query.t_max = desired_dist;
    query.layer_mask = kCameraWallMask;
    query.backface_cull = false;
    const RayHit hit = bvh.raycast(query);
    if (hit.hit && hit.t < desired_dist) {
      final_dist = std::min(desired_dist, std::max(0.45, hit.t - 0.22));
    }
  }

  ThirdPersonCameraPose pose{};
  pose.eye = look_at + ray_dir * final_dist;
  pose.look_at = look_at;
  return pose;
}

#if SH_HAS_PROGRESSIVE_ENGINE

namespace {

std::shared_ptr<fs::Mesh> createRigBox(const fs::Vector3& center,
                                       const fs::Vector3& half,
                                       const fs::MaterialPtr& mat,
                                       const std::string& name,
                                       bool cast_shadow = true) {
  auto geo = fs::boxGeometry(half.x * 2.0, half.y * 2.0, half.z * 2.0);
  auto mesh = fs::make<fs::Mesh>(geo, mat);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = cast_shadow;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> createRigCylinderY(double radius_top,
                                             double radius_bottom,
                                             double height,
                                             const fs::Vector3& center,
                                             const fs::MaterialPtr& mat,
                                             const std::string& name,
                                             int segments = 12,
                                             bool cast_shadow = true) {
  auto geo = fs::cylinderGeometry(radius_top, radius_bottom, height, segments, 1, false);
  auto mesh = fs::make<fs::Mesh>(geo, mat);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = cast_shadow;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> createRigCylinderZ(double radius,
                                             double length,
                                             const fs::Vector3& center,
                                             const fs::MaterialPtr& mat,
                                             const std::string& name,
                                             int segments = 12) {
  auto geo = fs::cylinderGeometry(radius, radius, length, segments, 1, false);
  auto mesh = fs::make<fs::Mesh>(geo, mat);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->rotation.set(kHalfPi, 0.0, 0.0);
  mesh->castShadow = true;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> createRigSphere(double radius,
                                          const fs::Vector3& center,
                                          const fs::MaterialPtr& mat,
                                          const std::string& name,
                                          int width_segments = 12,
                                          int height_segments = 10) {
  auto geo = fs::sphereGeometry(radius, width_segments, height_segments);
  auto mesh = fs::make<fs::Mesh>(geo, mat);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = true;
  mesh->receiveShadow = false;
  return mesh;
}

[[nodiscard]] fs::MaterialPtr makeWeaponSteel() {
  return fs::phong({
      .color = fs::Color(0x242930),
      .specular = fs::Color(0x9199a3),
      .shininess = 44.0,
      .name = "tp_wpn_dark_steel",
  });
}

[[nodiscard]] fs::MaterialPtr makeWeaponPolymer() {
  return fs::lambert({
      .color = fs::Color(0x191d22),
      .name = "tp_wpn_polymer",
  });
}

[[nodiscard]] fs::MaterialPtr makeWeaponBarrel() {
  return fs::phong({
      .color = fs::Color(0x15181d),
      .specular = fs::Color(0x7f8792),
      .shininess = 58.0,
      .name = "tp_wpn_barrel_steel",
  });
}

[[nodiscard]] fs::MaterialPtr makeWeaponWood() {
  return fs::lambert({
      .color = fs::Color(0x6e4520),
      .name = "tp_wpn_walnut_wood",
  });
}

[[nodiscard]] fs::MaterialPtr makeWeaponBrass() {
  return fs::lambert({
      .color = fs::Color(0x9a7028),
      .name = "tp_wpn_brass_accent",
  });
}

[[nodiscard]] fs::MaterialPtr makeWeaponOdGreen() {
  return fs::phong({
      .color = fs::Color(0x3f4f2d),
      .specular = fs::Color(0x6d7e57),
      .shininess = 28.0,
      .name = "tp_wpn_od_green",
  });
}

std::shared_ptr<fs::Group> buildTacticalFenceGroup() {
  // Canonical vaultable barrier built for half_extents = (2.2, 0.52, 0.14).
  auto group = fs::make<fs::Group>();
  group->name = "vault_fence_group";

  auto mat_concrete_light = fs::lambert({
      .color = fs::Color(0x94989d),
      .name = "vault_fence_concrete_base",
  });
  auto mat_concrete_mid = fs::lambert({
      .color = fs::Color(0x7b8086),
      .name = "vault_fence_concrete_core",
  });
  auto mat_steel_post = fs::phong({
      .color = fs::Color(0x4b535e),
      .specular = fs::Color(0xa8b2be),
      .shininess = 52.0,
      .name = "vault_fence_steel_post",
  });
  auto mat_steel_rail = fs::phong({
      .color = fs::Color(0x697482),
      .specular = fs::Color(0xc2ccd8),
      .shininess = 64.0,
      .name = "vault_fence_steel_handrail",
  });
  auto mat_hazard_yellow = fs::lambert({
      .color = fs::Color(0xe8b616),
      .name = "vault_fence_hazard_yellow",
  });
  auto mat_hazard_black = fs::lambert({
      .color = fs::Color(0x1c1e22),
      .name = "vault_fence_hazard_black",
  });

  constexpr double kHalfX = 2.2;
  constexpr double kHalfY = 0.52;
  constexpr double kHalfZ = 0.14;

  // Concrete jersey-barrier wide base (bottom 64% of total height).
  group->add(createRigBox({0.0, -0.15, 0.0},
                          {kHalfX, 0.37, kHalfZ * 0.90},
                          mat_concrete_light,
                          "fence_concrete_base"));
  // Upper concrete core below steel handrail.
  group->add(createRigBox({0.0, 0.34, 0.0},
                          {kHalfX - 0.02, 0.09, kHalfZ * 0.60},
                          mat_concrete_mid,
                          "fence_concrete_core"));

  // Four steel support posts connecting barrier wall to handrail height.
  const double post_xs[4] = {-1.85, -0.62, 0.62, 1.85};
  for (int i = 0; i < 4; ++i) {
    group->add(createRigBox({post_xs[i], 0.31, 0.0},
                            {0.055, 0.15, kHalfZ * 0.52},
                            mat_steel_post,
                            "fence_steel_post_" + std::to_string(i)));
  }

  // Top steel handrail bar + secondary mid steel rail.
  group->add(createRigBox({0.0, kHalfY - 0.045, 0.0},
                          {kHalfX, 0.045, kHalfZ * 0.68},
                          mat_steel_rail,
                          "fence_top_handrail"));
  group->add(createRigBox({0.0, 0.39, 0.0},
                          {kHalfX - 0.03, 0.022, kHalfZ * 0.40},
                          mat_steel_post,
                          "fence_mid_steel_rail"));

  // High-visibility yellow/black hazard stripes across front and back faces.
  constexpr int kStripeCount = 10;
  const double stripe_w = (kHalfX * 2.0) / static_cast<double>(kStripeCount);
  for (int i = 0; i < kStripeCount; ++i) {
    const double sx = -kHalfX + stripe_w * (static_cast<double>(i) + 0.5);
    const fs::MaterialPtr& mat = ((i % 2) == 0) ? mat_hazard_yellow : mat_hazard_black;
    group->add(createRigBox({sx, 0.18, -kHalfZ * 0.905},
                            {stripe_w * 0.48, 0.045, 0.008},
                            mat,
                            "fence_hazard_front_" + std::to_string(i),
                            false));
    group->add(createRigBox({sx, 0.18, kHalfZ * 0.905},
                            {stripe_w * 0.48, 0.045, 0.008},
                            mat,
                            "fence_hazard_back_" + std::to_string(i),
                            false));
  }

  return group;
}

}  // namespace

std::shared_ptr<fs::Group> ThirdPersonCharacterRig::buildMiniWeaponModel(
    std::uint16_t weapon_id) {
  auto group = fs::make<fs::Group>();
  group->name = "tp_weapon_" + std::to_string(weapon_id);

  auto mat_steel = makeWeaponSteel();
  auto mat_poly = makeWeaponPolymer();
  auto mat_barrel = makeWeaponBarrel();
  auto mat_wood = makeWeaponWood();
  auto mat_brass = makeWeaponBrass();
  auto mat_od = makeWeaponOdGreen();

  switch (weapon_id) {
    case 2: {
      // Pistol 9mm: compact slide, frame, barrel, grip.
      group->add(
          createRigBox({0.0, 0.036, -0.11}, {0.016, 0.018, 0.105}, mat_steel, "pistol_slide"),
          createRigBox({0.0, 0.008, -0.085}, {0.014, 0.014, 0.080}, mat_poly, "pistol_frame"),
          createRigCylinderZ(0.007, 0.038, {0.0, 0.033, -0.222}, mat_barrel, "pistol_barrel", 10),
          createRigBox({0.0, -0.056, 0.008}, {0.015, 0.056, 0.022}, mat_poly, "pistol_grip"),
          createRigBox({0.0, -0.112, 0.014}, {0.017, 0.007, 0.026}, mat_steel, "pistol_mag_base"),
          createRigBox({0.0, 0.056, -0.198}, {0.003, 0.004, 0.004}, mat_brass, "pistol_front_sight"),
          createRigBox({0.0, 0.056, -0.018}, {0.008, 0.004, 0.004}, mat_brass, "pistol_rear_sight"));
      break;
    }
    case 3: {
      // DMR 7.62: long precision barrel, adjustable stock, large optic.
      group->add(
          createRigBox({0.0, 0.018, -0.02}, {0.025, 0.032, 0.16}, mat_steel, "dmr_upper_receiver"),
          createRigBox({0.0, -0.018, 0.03}, {0.022, 0.024, 0.10}, mat_poly, "dmr_lower_receiver"),
          createRigBox({0.0, 0.022, -0.31}, {0.024, 0.026, 0.17}, mat_od, "dmr_precision_handguard"),
          createRigBox({0.0, 0.050, -0.30}, {0.018, 0.006, 0.15}, mat_steel, "dmr_top_rail"),
          createRigCylinderZ(0.0115, 0.56, {0.0, 0.024, -0.59}, mat_barrel, "dmr_long_barrel", 12),
          createRigCylinderZ(0.0165, 0.065, {0.0, 0.024, -0.89}, mat_steel, "dmr_muzzle_brake", 12),
          createRigCylinderZ(0.021, 0.30, {0.0, 0.092, -0.05}, mat_poly, "dmr_scope_tube", 12),
          createRigCylinderZ(0.029, 0.055, {0.0, 0.092, -0.205}, mat_poly, "dmr_scope_bell", 12),
          createRigCylinderZ(0.025, 0.045, {0.0, 0.092, 0.105}, mat_poly, "dmr_scope_eyepiece", 12),
          createRigBox({0.0, 0.068, -0.11}, {0.014, 0.016, 0.015}, mat_steel, "dmr_scope_ring_a"),
          createRigBox({0.0, 0.068, 0.02}, {0.014, 0.016, 0.015}, mat_steel, "dmr_scope_ring_b"),
          createRigBox({0.0, 0.002, 0.29}, {0.022, 0.048, 0.095}, mat_od, "dmr_precision_stock"),
          createRigBox({0.0, -0.012, 0.385}, {0.024, 0.056, 0.018}, mat_poly, "dmr_recoil_pad"),
          createRigBox({0.0, 0.058, 0.24}, {0.020, 0.018, 0.055}, mat_poly, "dmr_cheek_rest"),
          createRigBox({0.0, -0.082, -0.075}, {0.015, 0.064, 0.032}, mat_poly, "dmr_magazine"),
          createRigBox({0.0, -0.068, 0.075}, {0.016, 0.050, 0.022}, mat_poly, "dmr_pistol_grip"),
          createRigBox({0.0, -0.088, -0.50}, {0.046, 0.010, 0.014}, mat_steel, "dmr_folded_bipod"));
      break;
    }
    case 4: {
      // Bolt Rifle 7.62: long walnut stock + scope + bolt handle.
      group->add(
          createRigBox({0.0, -0.015, 0.17}, {0.023, 0.045, 0.135}, mat_wood, "bolt_buttstock"),
          createRigBox({0.0, -0.004, -0.18}, {0.021, 0.027, 0.205}, mat_wood, "bolt_fore_end"),
          createRigBox({0.0, 0.019, -0.055}, {0.024, 0.025, 0.115}, mat_steel, "bolt_receiver"),
          createRigBox({0.0, 0.056, -0.025}, {0.013, 0.013, 0.095}, mat_steel, "bolt_scope_mount"),
          createRigBox({0.0, 0.082, -0.025}, {0.017, 0.017, 0.125}, mat_poly, "bolt_scope_tube"),
          createRigCylinderZ(0.0110, 0.46, {0.0, 0.022, -0.39}, mat_barrel, "bolt_long_barrel", 12),
          createRigCylinderZ(0.0145, 0.06, {0.0, 0.022, -0.635}, mat_barrel, "bolt_muzzle_brake", 12),
          createRigBox({0.038, 0.032, 0.0}, {0.026, 0.008, 0.008}, mat_steel, "bolt_handle"),
          createRigBox({0.052, 0.016, 0.0}, {0.010, 0.016, 0.010}, mat_brass, "bolt_knob"),
          createRigBox({0.0, -0.058, 0.01}, {0.005, 0.012, 0.008}, mat_steel, "bolt_trigger"));
      break;
    }
    case 5: {
      // Shotgun 12G: brown walnut pump + long magazine tube.
      group->add(
          createRigBox({0.0, -0.020, 0.20}, {0.023, 0.043, 0.14}, mat_wood, "shotgun_stock"),
          createRigBox({0.0, -0.040, 0.345}, {0.025, 0.049, 0.016}, mat_poly, "shotgun_butt_pad"),
          createRigBox({0.0, 0.018, 0.02}, {0.029, 0.033, 0.125}, mat_steel, "shotgun_receiver"),
          createRigBox({0.0, -0.020, -0.28}, {0.027, 0.030, 0.090}, mat_wood, "shotgun_pump_forend"),
          createRigCylinderZ(0.0120, 0.52, {0.0, 0.024, -0.40}, mat_barrel, "shotgun_barrel", 12),
          createRigCylinderZ(0.0150, 0.045, {0.0, 0.024, -0.665}, mat_barrel, "shotgun_muzzle", 12),
          createRigCylinderZ(0.0140, 0.46, {0.0, -0.010, -0.37}, mat_steel, "shotgun_mag_tube", 12),
          createRigBox({0.0, 0.054, 0.0}, {0.014, 0.005, 0.11}, mat_steel, "shotgun_top_rib"),
          createRigBox({0.0, -0.058, 0.075}, {0.016, 0.046, 0.024}, mat_wood, "shotgun_wrist_grip"));
      break;
    }
    case 6: {
      // SMG 9mm: compact stubby receiver + vertical stick mag + shroud.
      group->add(
          createRigBox({0.0, 0.018, -0.02}, {0.024, 0.029, 0.115}, mat_steel, "smg_upper_receiver"),
          createRigBox({0.0, -0.016, -0.01}, {0.021, 0.022, 0.088}, mat_poly, "smg_lower_receiver"),
          createRigBox({0.0, 0.050, -0.01}, {0.018, 0.005, 0.105}, mat_steel, "smg_top_rail"),
          createRigCylinderZ(0.019, 0.165, {0.0, 0.022, -0.205}, mat_poly, "smg_vented_shroud", 10),
          createRigCylinderZ(0.010, 0.095, {0.0, 0.022, -0.315}, mat_barrel, "smg_compact_barrel", 10),
          createRigBox({0.0, -0.088, -0.045}, {0.015, 0.072, 0.022}, mat_steel, "smg_stick_mag"),
          createRigBox({0.0, -0.062, 0.020}, {0.015, 0.050, 0.020}, mat_poly, "smg_grip"),
          createRigBox({0.0, -0.052, -0.17}, {0.014, 0.038, 0.016}, mat_poly, "smg_foregrip"),
          createRigBox({0.0, 0.008, 0.16}, {0.020, 0.028, 0.070}, mat_poly, "smg_compact_stock"));
      break;
    }
    case 7: {
      // 40mm Launcher: chunky OD-green tube barrel + ladder sight + stock.
      group->add(
          createRigCylinderZ(0.032, 0.36, {0.0, 0.032, -0.25}, mat_od, "launcher_tube_barrel", 14),
          createRigCylinderZ(0.036, 0.055, {0.0, 0.032, -0.44}, mat_steel, "launcher_muzzle_ring", 14),
          createRigCylinderZ(0.034, 0.040, {0.0, 0.032, -0.085}, mat_steel, "launcher_breech_collar", 14),
          createRigBox({0.0, 0.028, 0.035}, {0.035, 0.038, 0.105}, mat_od, "launcher_od_chassis"),
          createRigBox({0.0, -0.018, -0.14}, {0.028, 0.018, 0.16}, mat_od, "launcher_forend"),
          createRigBox({0.0, -0.055, -0.14}, {0.018, 0.032, 0.022}, mat_poly, "launcher_foregrip"),
          createRigBox({0.0, -0.066, 0.06}, {0.017, 0.055, 0.025}, mat_poly, "launcher_grip"),
          createRigBox({0.0, 0.024, 0.20}, {0.020, 0.024, 0.085}, mat_steel, "launcher_stock_tube"),
          createRigBox({0.0, 0.006, 0.285}, {0.026, 0.042, 0.018}, mat_od, "launcher_stock_butt"),
          createRigBox({0.0, 0.088, -0.05}, {0.020, 0.006, 0.040}, mat_steel, "launcher_ladder_sight"),
          createRigBox({0.0, 0.122, -0.05}, {0.028, 0.006, 0.008}, mat_brass, "launcher_ladder_top"));
      break;
    }
    case 1:
    default: {
      // Carbine 5.56: black tactical rail + curved magazine + buffer stock.
      group->add(
          createRigBox({0.0, 0.015, -0.04}, {0.023, 0.030, 0.125}, mat_steel, "carbine_upper"),
          createRigBox({0.0, -0.020, 0.015}, {0.020, 0.022, 0.085}, mat_poly, "carbine_lower"),
          createRigBox({0.0, 0.020, -0.25}, {0.022, 0.024, 0.115}, mat_poly, "carbine_handguard"),
          createRigBox({0.0, 0.047, -0.25}, {0.018, 0.005, 0.110}, mat_steel, "carbine_top_rail"),
          createRigCylinderZ(0.010, 0.30, {0.0, 0.022, -0.42}, mat_barrel, "carbine_barrel", 10),
          createRigCylinderZ(0.0135, 0.048, {0.0, 0.022, -0.565}, mat_barrel, "carbine_muzzle", 10),
          createRigCylinderZ(0.016, 0.14, {0.0, 0.014, 0.16}, mat_steel, "carbine_buffer_tube", 10),
          createRigBox({0.0, 0.002, 0.255}, {0.020, 0.044, 0.022}, mat_poly, "carbine_stock"),
          createRigBox({0.0, -0.078, -0.052}, {0.014, 0.056, 0.028}, mat_poly, "carbine_curved_mag_a"),
          createRigBox({0.0, -0.132, -0.072}, {0.014, 0.024, 0.026}, mat_poly, "carbine_curved_mag_b"),
          createRigBox({0.0, -0.068, 0.055}, {0.015, 0.050, 0.021}, mat_poly, "carbine_grip"),
          createRigBox({0.0, 0.060, 0.045}, {0.014, 0.014, 0.010}, mat_steel, "carbine_rear_sight"),
          createRigBox({0.0, 0.060, -0.345}, {0.010, 0.015, 0.008}, mat_steel, "carbine_front_sight"));
      break;
    }
  }

  return group;
}

void ThirdPersonCharacterRig::init(const std::shared_ptr<fs::Scene>& scene) {
  scene_ = scene;
  root_.reset();
  pelvis_.reset();
  torso_.reset();
  head_.reset();
  backpack_.reset();
  arm_l_.reset();
  forearm_l_.reset();
  arm_r_.reset();
  forearm_r_.reset();
  hand_weapon_socket_.reset();
  leg_l_.reset();
  shin_l_.reset();
  leg_r_.reset();
  shin_r_.reset();
  weapon_slot_groups_.clear();
  world_props_root_.reset();
  ground_weapon_groups_.clear();
  fence_groups_.clear();
  tactical_flashlight_cone_.reset();
  tactical_laser_beam_.reset();
  scope_glint_star_.reset();

  if (!scene_) {
    return;
  }

  // Materials for unmistakable tactical operator readability.
  auto mat_olive = fs::lambert({
      .color = fs::Color(0x47513a),
      .name = "tp_op_dark_olive",
  });
  auto mat_olive_dark = fs::lambert({
      .color = fs::Color(0x353e2c),
      .name = "tp_op_olive_dark",
  });
  auto mat_vest = fs::phong({
      .color = fs::Color(0x272c33),
      .specular = fs::Color(0x545c66),
      .shininess = 18.0,
      .name = "tp_op_plate_carrier",
  });
  auto mat_coyote = fs::phong({
      .color = fs::Color(0x9c7d54),
      .specular = fs::Color(0xb89a72),
      .shininess = 12.0,
      .name = "tp_op_coyote_backpack",
  });
  auto mat_coyote_dark = fs::lambert({
      .color = fs::Color(0x745b3b),
      .name = "tp_op_coyote_pouch",
  });
  auto mat_boot = fs::lambert({
      .color = fs::Color(0x1e2126),
      .name = "tp_op_tactical_boot",
  });
  auto mat_metal = fs::phong({
      .color = fs::Color(0x505862),
      .specular = fs::Color(0xc8d2de),
      .shininess = 72.0,
      .name = "tp_op_sling_hardware",
  });
  auto mat_helmet = fs::phong({
      .color = fs::Color(0x3b4531),
      .specular = fs::Color(0x5d6b4e),
      .shininess = 26.0,
      .name = "tp_op_combat_helmet",
  });
  auto mat_visor = fs::phong({
      .color = fs::Color(0x3fa6c8),
      .emissive = fs::Color(0x124558),
      .emissiveIntensity = 0.85,
      .specular = fs::Color(0xd8f6ff),
      .shininess = 96.0,
      .name = "tp_op_visor_glass",
  });
  auto mat_nvg_lens = fs::basic({
      .color = fs::Color(0x58e6b5),
      .fog = false,
      .name = "tp_op_nvg_lens",
  });

  // Articulated skeleton root.
  root_ = fs::make<fs::Group>();
  root_->name = "third_person_operator_root";
  root_->visible = false;
  scene_->add(root_);

  // Pelvis (hip level).
  pelvis_ = fs::make<fs::Group>();
  pelvis_->name = "tp_pelvis";
  pelvis_->position.set(0.0, 0.955, 0.0);
  root_->add(pelvis_);

  // Duty belt and utility pouches on pelvis.
  pelvis_->add(
      createRigBox({0.0, 0.06, 0.0}, {0.215, 0.035, 0.145}, mat_vest, "tp_duty_belt"),
      createRigBox({0.0, 0.06, -0.155}, {0.045, 0.032, 0.020}, mat_metal, "tp_belt_buckle"),
      createRigBox({-0.21, 0.03, 0.01}, {0.038, 0.075, 0.060}, mat_coyote_dark, "tp_belt_pouch_l"),
      createRigBox({0.21, 0.03, 0.01}, {0.038, 0.075, 0.060}, mat_coyote_dark, "tp_belt_pouch_r"));

  // Torso (spine anchor at pelvis + 0.10).
  torso_ = fs::make<fs::Group>();
  torso_->name = "tp_torso";
  torso_->position.set(0.0, 0.10, 0.0);
  pelvis_->add(torso_);

  torso_->add(
      // Dark-olive combat tunic torso.
      createRigBox({0.0, 0.24, 0.0}, {0.20, 0.25, 0.12}, mat_olive, "tp_torso_tunic"),
      // Charcoal ballistic plate carrier vest.
      createRigBox({0.0, 0.27, -0.015}, {0.222, 0.21, 0.140}, mat_vest, "tp_plate_carrier"),
      // Shoulder straps.
      createRigBox({-0.125, 0.44, 0.0}, {0.045, 0.035, 0.135}, mat_vest, "tp_strap_l"),
      createRigBox({0.125, 0.44, 0.0}, {0.045, 0.035, 0.135}, mat_vest, "tp_strap_r"),
      // Front chest rig mag pouches.
      createRigBox({-0.11, 0.20, -0.165}, {0.042, 0.065, 0.025}, mat_coyote_dark, "tp_chest_pouch_l"),
      createRigBox({0.0, 0.20, -0.168}, {0.042, 0.065, 0.025}, mat_coyote_dark, "tp_chest_pouch_c"),
      createRigBox({0.11, 0.20, -0.165}, {0.042, 0.065, 0.025}, mat_coyote_dark, "tp_chest_pouch_r"),
      // Metallic sling attach bars on chest rig and back (backend mount cues).
      createRigBox({0.02, 0.02, -0.162}, {0.14, 0.014, 0.012}, mat_metal, "tp_chest_sling_bar"),
      createRigBox({-0.18, 0.14, 0.160}, {0.018, 0.050, 0.016}, mat_metal, "tp_back_sling_bar_l"),
      createRigBox({0.18, 0.14, 0.160}, {0.018, 0.050, 0.016}, mat_metal, "tp_back_sling_bar_r"));

  // Coyote/tan tactical backpack mounted on the back (+Z) of torso.
  backpack_ = fs::make<fs::Group>();
  backpack_->name = "tp_backpack";
  backpack_->position.set(0.0, 0.27, 0.21);
  torso_->add(backpack_);

  backpack_->add(
      createRigBox({0.0, 0.0, 0.0}, {0.155, 0.205, 0.080}, mat_coyote, "tp_pack_body"),
      createRigBox({0.0, 0.175, 0.005}, {0.162, 0.052, 0.088}, mat_olive, "tp_pack_top_roll"),
      createRigBox({-0.172, -0.03, 0.0}, {0.032, 0.105, 0.058}, mat_coyote_dark, "tp_pack_side_pouch_l"),
      createRigBox({0.172, -0.03, 0.0}, {0.032, 0.105, 0.058}, mat_coyote_dark, "tp_pack_side_pouch_r"),
      createRigBox({0.0, 0.02, 0.084}, {0.110, 0.120, 0.018}, mat_coyote_dark, "tp_pack_rear_pocket"),
      createRigBox({0.0, 0.23, 0.0}, {0.070, 0.015, 0.030}, mat_metal, "tp_pack_carry_handle"),
      createRigBox({0.155, 0.09, 0.01}, {0.014, 0.035, 0.022}, mat_metal, "tp_pack_sling_bar_r"),
      createRigBox({-0.155, 0.09, 0.01}, {0.014, 0.035, 0.022}, mat_metal, "tp_pack_sling_bar_l"));

  // Head + combat helmet + NVG mount + bright visor (unmistakable front vs back).
  head_ = fs::make<fs::Group>();
  head_->name = "tp_head";
  head_->position.set(0.0, 0.55, 0.0);
  torso_->add(head_);

  head_->add(
      createRigCylinderY(0.055, 0.060, 0.085, {0.0, 0.01, 0.0}, mat_vest, "tp_neck", 10),
      createRigBox({0.0, 0.11, 0.0}, {0.100, 0.105, 0.108}, mat_olive_dark, "tp_head_core"),
      // Combat helmet dome and side ear guards.
      createRigSphere(0.138, {0.0, 0.165, 0.005}, mat_helmet, "tp_helmet_dome", 14, 10),
      createRigBox({0.0, 0.125, 0.0}, {0.140, 0.055, 0.148}, mat_helmet, "tp_helmet_brim"),
      createRigBox({-0.142, 0.115, 0.0}, {0.022, 0.042, 0.045}, mat_vest, "tp_comm_ear_l"),
      createRigBox({0.142, 0.115, 0.0}, {0.022, 0.042, 0.045}, mat_vest, "tp_comm_ear_r"),
      // Front tactical visor/goggles (-Z) and NVG mount.
      createRigBox({0.0, 0.125, -0.132}, {0.105, 0.036, 0.024}, mat_vest, "tp_visor_frame"),
      createRigBox({0.0, 0.125, -0.156}, {0.088, 0.020, 0.008}, mat_visor, "tp_visor_lens"),
      createRigBox({0.0, 0.225, -0.135}, {0.038, 0.042, 0.028}, mat_metal, "tp_nvg_mount"),
      createRigBox({0.0, 0.220, -0.188}, {0.052, 0.028, 0.032}, mat_vest, "tp_nvg_housing"),
      createRigBox({0.0, 0.220, -0.224}, {0.036, 0.018, 0.006}, mat_nvg_lens, "tp_nvg_lens"),
      // Rear helmet counterweight pouch (+Z).
      createRigBox({0.0, 0.125, 0.145}, {0.072, 0.045, 0.022}, mat_coyote_dark, "tp_helmet_rear_pouch"));

  // Left arm (at -X).
  arm_l_ = fs::make<fs::Group>();
  arm_l_->name = "tp_arm_l";
  arm_l_->position.set(-0.250, 0.435, 0.0);
  torso_->add(arm_l_);
  arm_l_->add(
      createRigSphere(0.078, {0.0, 0.0, 0.0}, mat_vest, "tp_shoulder_l", 10, 8),
      createRigCylinderY(0.062, 0.055, 0.28, {0.0, -0.14, 0.0}, mat_olive, "tp_upper_arm_l", 10),
      createRigSphere(0.056, {0.0, -0.28, 0.0}, mat_vest, "tp_elbow_l", 10, 8));

  forearm_l_ = fs::make<fs::Group>();
  forearm_l_->name = "tp_forearm_l";
  forearm_l_->position.set(0.0, -0.28, 0.0);
  arm_l_->add(forearm_l_);
  forearm_l_->add(
      createRigCylinderY(0.053, 0.046, 0.26, {0.0, -0.13, 0.0}, mat_olive_dark, "tp_forearm_l_mesh", 10),
      createRigBox({0.0, -0.13, -0.040}, {0.036, 0.075, 0.022}, mat_coyote_dark, "tp_forearm_pad_l"),
      createRigSphere(0.050, {0.0, -0.285, 0.0}, mat_boot, "tp_hand_l", 10, 8));

  // Right arm (at +X).
  arm_r_ = fs::make<fs::Group>();
  arm_r_->name = "tp_arm_r";
  arm_r_->position.set(0.250, 0.435, 0.0);
  torso_->add(arm_r_);
  arm_r_->add(
      createRigSphere(0.078, {0.0, 0.0, 0.0}, mat_vest, "tp_shoulder_r", 10, 8),
      createRigCylinderY(0.062, 0.055, 0.28, {0.0, -0.14, 0.0}, mat_olive, "tp_upper_arm_r", 10),
      createRigSphere(0.056, {0.0, -0.28, 0.0}, mat_vest, "tp_elbow_r", 10, 8));

  forearm_r_ = fs::make<fs::Group>();
  forearm_r_->name = "tp_forearm_r";
  forearm_r_->position.set(0.0, -0.28, 0.0);
  arm_r_->add(forearm_r_);
  forearm_r_->add(
      createRigCylinderY(0.053, 0.046, 0.26, {0.0, -0.13, 0.0}, mat_olive_dark, "tp_forearm_r_mesh", 10),
      createRigBox({0.0, -0.13, -0.040}, {0.036, 0.075, 0.022}, mat_coyote_dark, "tp_forearm_pad_r"),
      createRigSphere(0.052, {0.0, -0.285, 0.0}, mat_boot, "tp_hand_r", 10, 8));

  // Right-hand weapon grip socket attached to right forearm end.
  hand_weapon_socket_ = fs::make<fs::Group>();
  hand_weapon_socket_->name = "tp_hand_weapon_socket";
  hand_weapon_socket_->position.set(0.0, -0.29, 0.0);
  forearm_r_->add(hand_weapon_socket_);

  // ---------------------------------------------------------------------------
  // Step 15: 3P tactical gear visuals. Three additional child meshes ride the grip socket
  // (the flashlight cone and the laser beam follow the muzzle) and the optic position (the
  // scope glint star). They are all emissive-only meshes created once here and started
  // hidden, so an operator without kit costs exactly zero draw calls and - importantly -
  // no `fs::Light` is ever created, parented or toggled at runtime: the WebGL 2 light count
  // never changes, so no shader is ever recompiled on a kit change.
  // ---------------------------------------------------------------------------

  // Warm-white flashlight cone: an open-ended cone whose apex sits on the lens and whose
  // mouth opens forward (-Z). A +pi/2 turn about X lays the cone's +Y axis onto +Z, and the
  // following shift puts the apex on the local origin with the base 2.6 m downrange.
  {
    constexpr double kConeLength = 2.6;
    auto cone_geo = fs::coneGeometry(0.30, kConeLength, 10, 1, true);
    cone_geo->rotateX(kHalfPi);
    cone_geo->translate(0.0, 0.0, -kConeLength * 0.5);
    auto cone_mat = fs::phong({
        .color = fs::Color(0x2a2620),
        .transparent = true,
        .opacity = 0.22,
        .side = fs::Side::Double,
        .depthWrite = false,
        .fog = false,
        .emissive = fs::Color(0xffe6b8),
        .emissiveIntensity = 0.95,
        .specular = fs::Color(0x000000),
        .shininess = 2.0,
        .name = "tp_tactical_flashlight_cone_mat",
    });
    tactical_flashlight_cone_ = fs::make<fs::Mesh>(cone_geo, cone_mat);
    tactical_flashlight_cone_->name = "tp_tactical_flashlight_cone";
    tactical_flashlight_cone_->position.set(0.0, 0.024, -0.42);
    tactical_flashlight_cone_->castShadow = false;
    tactical_flashlight_cone_->receiveShadow = false;
    tactical_flashlight_cone_->renderOrder = 3;
    tactical_flashlight_cone_->visible = false;
    hand_weapon_socket_->add(tactical_flashlight_cone_);
  }

  // Thin bright-green aiming laser: a taut 8 m box beam running forward from the muzzle.
  {
    constexpr double kBeamLength = 8.0;
    auto beam_geo = fs::boxGeometry(0.007, 0.007, kBeamLength);
    beam_geo->translate(0.0, 0.0, -kBeamLength * 0.5);
    auto beam_mat = fs::phong({
        .color = fs::Color(0x0b1a0f),
        .transparent = true,
        .opacity = 0.80,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Additive,
        .emissive = fs::Color(0x22ff55),
        .emissiveIntensity = 1.35,
        .specular = fs::Color(0x000000),
        .shininess = 2.0,
        .name = "tp_tactical_laser_beam_mat",
    });
    tactical_laser_beam_ = fs::make<fs::Mesh>(beam_geo, beam_mat);
    tactical_laser_beam_->name = "tp_tactical_laser_beam";
    tactical_laser_beam_->position.set(0.0, 0.050, -0.10);
    tactical_laser_beam_->castShadow = false;
    tactical_laser_beam_->receiveShadow = false;
    tactical_laser_beam_->renderOrder = 3;
    tactical_laser_beam_->visible = false;
    hand_weapon_socket_->add(tactical_laser_beam_);
  }

  // Pale-gold optic glint star: two four-sided pyramids joined base to base read as the
  // diamond flare a hostile optic throws when the sun catches its objective lens. Both cones
  // are slid along Z so their base rims meet at the local origin and the two apexes point
  // straight down the optical axis.
  {
    constexpr double kGlintConeLength = 0.115;
    auto glint_front = fs::coneGeometry(0.062, kGlintConeLength, 4, 1, false);
    glint_front->rotateX(-kHalfPi);
    glint_front->translate(0.0, 0.0, -kGlintConeLength * 0.5);
    auto glint_back = fs::coneGeometry(0.062, kGlintConeLength, 4, 1, false);
    glint_back->rotateX(kHalfPi);
    glint_back->translate(0.0, 0.0, kGlintConeLength * 0.5);
    fs::GeometryPtr glint_geo =
        fs::mergeGeometries(std::vector<fs::GeometryPtr>{glint_front, glint_back}, false);
    if (!glint_geo) {
      glint_geo = glint_front;
    }
    auto glint_mat = fs::phong({
        .color = fs::Color(0x2a2822),
        .transparent = true,
        .opacity = 0.90,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Additive,
        .emissive = fs::Color(0xfff3cc),
        .emissiveIntensity = 1.60,
        .specular = fs::Color(0x000000),
        .shininess = 2.0,
        .name = "tp_scope_glint_star_mat",
    });
    scope_glint_star_ = fs::make<fs::Mesh>(glint_geo, glint_mat);
    scope_glint_star_->name = "tp_scope_glint_star";
    scope_glint_star_->position.set(0.0, 0.085, -0.14);
    scope_glint_star_->castShadow = false;
    scope_glint_star_->receiveShadow = false;
    scope_glint_star_->renderOrder = 3;
    scope_glint_star_->visible = false;
    hand_weapon_socket_->add(scope_glint_star_);
  }

  // Left leg (at -X).
  leg_l_ = fs::make<fs::Group>();
  leg_l_->name = "tp_leg_l";
  leg_l_->position.set(-0.112, -0.010, 0.0);
  pelvis_->add(leg_l_);
  leg_l_->add(
      createRigCylinderY(0.082, 0.070, 0.44, {0.0, -0.22, 0.0}, mat_olive, "tp_thigh_l", 10),
      createRigBox({-0.072, -0.22, 0.0}, {0.022, 0.095, 0.050}, mat_vest, "tp_thigh_holster_l"));

  shin_l_ = fs::make<fs::Group>();
  shin_l_->name = "tp_shin_l";
  shin_l_->position.set(0.0, -0.44, 0.0);
  leg_l_->add(shin_l_);
  shin_l_->add(
      createRigSphere(0.072, {0.0, 0.0, -0.025}, mat_vest, "tp_knee_pad_l", 10, 8),
      createRigCylinderY(0.066, 0.056, 0.34, {0.0, -0.17, 0.0}, mat_olive_dark, "tp_shin_l_mesh", 10),
      createRigBox({0.0, -0.455, -0.038}, {0.062, 0.052, 0.112}, mat_boot, "tp_boot_l"),
      createRigBox({0.0, -0.502, -0.038}, {0.064, 0.010, 0.114}, mat_vest, "tp_boot_sole_l"));

  // Right leg (at +X).
  leg_r_ = fs::make<fs::Group>();
  leg_r_->name = "tp_leg_r";
  leg_r_->position.set(0.112, -0.010, 0.0);
  pelvis_->add(leg_r_);
  leg_r_->add(
      createRigCylinderY(0.082, 0.070, 0.44, {0.0, -0.22, 0.0}, mat_olive, "tp_thigh_r", 10),
      createRigBox({0.072, -0.22, 0.0}, {0.022, 0.095, 0.050}, mat_vest, "tp_thigh_pouch_r"));

  shin_r_ = fs::make<fs::Group>();
  shin_r_->name = "tp_shin_r";
  shin_r_->position.set(0.0, -0.44, 0.0);
  leg_r_->add(shin_r_);
  shin_r_->add(
      createRigSphere(0.072, {0.0, 0.0, -0.025}, mat_vest, "tp_knee_pad_r", 10, 8),
      createRigCylinderY(0.066, 0.056, 0.34, {0.0, -0.17, 0.0}, mat_olive_dark, "tp_shin_r_mesh", 10),
      createRigBox({0.0, -0.455, -0.038}, {0.062, 0.052, 0.112}, mat_boot, "tp_boot_r"),
      createRigBox({0.0, -0.502, -0.038}, {0.064, 0.010, 0.114}, mat_vest, "tp_boot_sole_r"));

  // World-space props root (always visible in both 1P and 3P).
  world_props_root_ = fs::make<fs::Group>();
  world_props_root_->name = "third_person_world_props";
  scene_->add(world_props_root_);

  root_->updateMatrixWorld(true);
}

void ThirdPersonCharacterRig::update(const ThirdPersonPoseInput& pose, double dt_s) {
  if (!root_ || !pelvis_ || !torso_ || !head_ || !backpack_ ||
      !arm_l_ || !forearm_l_ || !arm_r_ || !forearm_r_ || !hand_weapon_socket_ ||
      !leg_l_ || !shin_l_ || !leg_r_ || !shin_r_) {
    return;
  }

  // Root transform and visibility.
  root_->position.set(pose.position.x, pose.position.y, pose.position.z);
  root_->rotation.set(0.0, pose.yaw_rad, 0.0);
  root_->visible = pose.visible;

  // Base locomotion parameters.
  const double speed_norm = std::clamp(pose.horiz_speed_mps / 6.2, 0.0, 1.25);
  const double stride = std::min(speed_norm, 1.10);
  const double phase = pose.walk_phase_rad;
  const double leg_swing = std::sin(phase) * 0.68 * stride;
  const double arm_swing = std::sin(phase) * 0.50 * stride;
  const double step_bob = std::abs(std::sin(phase)) * 0.045 * stride;

  const double crouch = (pose.stance == Stance::Crouching)
                            ? 1.0
                            : ((pose.stance == Stance::Prone) ? 0.65 : 0.0);
  const double ads = pose.aiming_ads ? 1.0 : 0.0;
  const double airborne = pose.grounded ? 0.0 : 1.0;

  // Step 15: one glint/flicker clock, carried on the root so each rig instance keeps its own
  // phase without touching the header.
  double& gear_clock = root_->userData["step15_gear_clock_s"];
  gear_clock += std::clamp(dt_s, 0.0, 0.05);

  // Step 12 tactical modifiers: lateral lean, prone, sprint-slide and weapon mount.
  const bool prone = (pose.stance == Stance::Prone);
  const double lean = std::clamp(pose.lean_amount, -1.0, 1.0);
  const double slide = pose.sliding ? 1.0 : 0.0;
  const double mounted = pose.weapon_mounted ? 1.0 : 0.0;
  // Mounted and prone braces kill the walk bob so the sight picture stays nailed down.
  const double bob_scale = mounted > 0.0 ? 0.15 : 1.0;

  // Base articulated targets.
  double pelvis_y = 0.955 + step_bob * bob_scale - 0.32 * crouch - 0.08 * airborne;
  double pelvis_x = 0.0;
  double pelvis_rot_x = -0.18 * crouch;
  double pelvis_rot_y = 0.0;
  double pelvis_rot_z = 0.0;

  double torso_rot_x = std::clamp(-pose.pitch_rad * 0.35, -0.35, 0.35) -
                       0.22 * crouch - 0.08 * stride;
  double torso_rot_y = 0.0;
  double torso_rot_z = 0.0;

  double head_rot_x = std::clamp(-pose.pitch_rad * 0.45, -0.45, 0.45) + 0.22 * crouch;
  double head_rot_y = 0.0;
  double head_rot_z = 0.0;

  double leg_l_x = leg_swing;
  double leg_r_x = -leg_swing;
  double shin_l_x = -std::max(0.0, std::cos(phase)) * 0.78 * stride - 0.15 * crouch;
  double shin_r_x = -std::max(0.0, -std::cos(phase)) * 0.78 * stride - 0.15 * crouch;
  if (crouch > 0.0) {
    leg_l_x += 0.45 * crouch;
    leg_r_x += 0.45 * crouch;
    shin_l_x -= 0.55 * crouch;
    shin_r_x -= 0.55 * crouch;
  }

  // Base weapon-ready arms.
  double arm_l_x = 0.52 * (1.0 - 0.35 * ads) + 0.25 * speed_norm + arm_swing * 0.25;
  double arm_l_y = 0.0;
  double arm_l_z = 0.15 + 0.22 * ads;
  double forearm_l_x = 1.08 - 0.15 * ads;

  double arm_r_x = 0.45 * (1.0 - 0.35 * ads) - arm_swing * 0.15;
  double arm_r_y = 0.0;
  double arm_r_z = -0.12 - 0.18 * ads;
  double forearm_r_x = 1.18 - 0.20 * ads;

  double weapon_roll = 0.0;
  double weapon_pitch_add = 0.0;

  // Live character action animations.
  const auto& anim = pose.action_anim;
  if (anim.action == gameplay::CharacterAnimAction::PickupFloorWeapon) {
    const double t = anim.normalizedProgress();
    const double bend = std::sin(kPi * t);
    const double lift_blend = std::clamp((t - 0.42) / 0.16, 0.0, 1.0);
    const double reach_down = bend * (1.0 - lift_blend);
    const double lift_up = bend * lift_blend;

    pelvis_y -= 0.42 * bend;
    pelvis_rot_x -= 0.28 * bend;
    torso_rot_x -= 0.68 * bend;
    torso_rot_y += -0.14 * bend;
    head_rot_x -= 0.30 * bend;

    leg_l_x += 0.86 * bend;
    shin_l_x -= 1.28 * bend;
    leg_r_x += 0.58 * bend;
    shin_r_x -= 1.05 * bend;

    // Right arm reaches straight down toward floor weapon, then lifts to chest.
    arm_r_x += 1.12 * reach_down - 0.55 * lift_up;
    arm_r_z += 0.10 * reach_down;
    forearm_r_x += 0.18 * reach_down - 1.15 * lift_up;
    arm_l_x += -0.38 * bend;
    weapon_pitch_add += -0.35 * bend;
  } else if (anim.action == gameplay::CharacterAnimAction::VaultFence) {
    const double t = anim.normalizedProgress();
    const double arc = std::sin(kPi * t);

    pelvis_y += 0.22 * arc;
    pelvis_rot_z += 0.12 * arc;
    torso_rot_x -= 0.45 * arc;
    torso_rot_z += 0.24 * arc;
    head_rot_x += 0.16 * arc;

    // Plant left arm forward/down onto the barrier top.
    arm_l_x += 1.05 * arc;
    arm_l_z += 0.16 * arc;
    forearm_l_x += 0.25 * arc;

    // Tuck and sweep both legs cleanly over the fence.
    leg_l_x += 1.15 * arc;
    shin_l_x -= 1.35 * arc;
    leg_r_x += 0.95 * arc;
    shin_r_x -= 1.18 * arc;

    // Right arm holds weapon tight across the chest.
    arm_r_x += 0.28 * arc;
    forearm_r_x += 0.22 * arc;
    weapon_roll += 0.24 * arc;
  } else if (anim.action == gameplay::CharacterAnimAction::ReloadPreview) {
    const double t = anim.normalizedProgress();
    const double env = std::sin(kPi * t);

    weapon_roll += 0.44 * env;
    weapon_pitch_add += -0.22 * env;
    torso_rot_y += -0.12 * env;

    // Raise left hand inward toward magazine well and back.
    arm_l_x += 0.95 * env;
    arm_l_z += 0.52 * env;
    forearm_l_x += 1.05 * env;
  }

  // Step 12 tactical poses. Pivot convention in this rig: a positive X rotation tips a
  // limb forward/down toward -Z (the facing direction), a negative one lifts it up.
  const double active_lean = prone ? 0.0 : lean;

  if (prone) {
    // Prone: the spine goes horizontal so the chest lies on the deck and the boots trail
    // behind. This rig treats a negative X rotation as a forward tip (compare the crouch
    // lean above), so the authored magnitudes of a 1.38 rad forward pelvis pitch and a
    // 1.15 rad head lift are applied as -1.38 and +1.15 to keep the operator face-forward.
    constexpr double kProneForwardPitchRad = 1.38;
    constexpr double kProneHeadLiftRad = 1.15;

    pelvis_y = 0.26;
    pelvis_rot_x = -kProneForwardPitchRad;
    pelvis_rot_z = 0.0;
    torso_rot_x = 0.0;
    torso_rot_y = 0.0;
    head_rot_x = kProneHeadLiftRad +
                 std::clamp(-pose.pitch_rad * 0.25, -0.20, 0.20);

    // The pelvis pitch already lays the thighs along the deck, so no extra fold is needed:
    // a large negative thigh rotation here would swing the boots back up in front.
    leg_l_x = 0.05;
    leg_r_x = -0.04;
    shin_l_x = -0.08;
    shin_r_x = -0.08;

    // Elbows planted, both hands forward on the weapon.
    arm_l_x += 0.30;
    arm_r_x += 0.20;
    forearm_l_x = 0.95;
    forearm_r_x = 1.05;
  }

  if (slide > 0.0) {
    // Sprint-slide: hips dropped, torso 0.32 rad reclined backward (positive X tips the
    // chest back in this rig), leading leg kicked forward, trailing knee tucked beneath.
    constexpr double kSlideReclineRad = 0.32;

    pelvis_y = 0.48;
    pelvis_rot_x = 0.16;
    torso_rot_x = kSlideReclineRad;
    head_rot_x += 0.18;

    leg_l_x = 1.28;
    shin_l_x = -0.36;
    leg_r_x = 0.34;
    shin_r_x = -1.88;

    arm_l_x += 0.18;
    arm_r_x += 0.10;
    weapon_roll += 0.20;
  }

  if (mounted > 0.0) {
    // Weapon mounted on cover or a bipod: both arms braced tightly forward, minimal sway.
    const double brace = 0.85;
    arm_l_x += (0.78 - arm_l_x) * brace;
    arm_l_z += (0.34 - arm_l_z) * brace;
    forearm_l_x += (0.86 - forearm_l_x) * brace;
    arm_r_x += (0.62 - arm_r_x) * brace;
    arm_r_z += (-0.30 - arm_r_z) * brace;
    forearm_r_x += (0.92 - forearm_r_x) * brace;
  }

  // Lateral lean shifts the torso sideways and rolls torso/head into the peek.
  const double lean_offset_x = active_lean * 0.16;
  torso_rot_z += -active_lean * 0.28;
  head_rot_z += -active_lean * 0.12;

  // Step 14: auto-peek vertical rise over a window sill. `cover_peek_y_m` is ramped in
  // and out by the cover solver, so lifting the whole pelvis chain by the clamped amount
  // raises the operator's eyes clear of the sill while the crouch fold below the waist is
  // preserved. It never exceeds the 0.45 m authored sill clearance.
  const double peek_rise_m = std::clamp(pose.cover_peek_y_m, 0.0, 0.45);
  pelvis_y += peek_rise_m;

  // Step 14: blind-fire (3P). The head stays tucked low behind the concrete and only the
  // arms plus the weapon reach past the cover edge, so nothing vulnerable is exposed.
  if (pose.blind_fire_active) {
    const double side = std::clamp(pose.blind_fire_side, -1.0, 1.0);
    const bool over_sill = std::abs(side) < 0.25;

    // Duck the helmet down behind the parapet and keep the visor off the skyline.
    head_rot_x = -0.35;
    head_rot_z = 0.0;

    if (over_sill) {
      // Over the top of a window sill / parapet: both arms punch straight overhead and
      // the weapon is thrown up above the cover line while the head stays down.
      arm_l_x = 2.15;
      arm_r_x = 2.15;
      arm_l_y = 0.0;
      arm_r_y = 0.0;
      arm_l_z = 0.12;
      arm_r_z = -0.12;
      forearm_l_x = 0.18;
      forearm_r_x = 0.16;
      head_rot_y = 0.0;

      // Muzzle dips just past the cover lip with a tactical overhead cant.
      weapon_pitch_add -= 0.30;
      weapon_roll += -0.45;
    } else {
      // Around a left/right corner jamb: a subtle torso twist carries both arms sideways
      // past the corner and the weapon is angled around the aperture.
      torso_rot_y += side * 0.26;
      arm_l_x = 1.62;
      arm_r_x = 1.62;
      arm_l_y = 0.0;
      arm_r_y = 0.0;
      arm_l_z = side * 0.85;
      arm_r_z = side * 0.85;
      forearm_l_x = 0.44;
      forearm_r_x = 0.40;
      head_rot_y = side * 0.12;

      // Cant the receiver hard into the corner so the barrel clears the jamb.
      weapon_roll += -side * 0.55;
    }
  }

  // ---------------------------------------------------------------------------
  // Step 15: vertical traversal postures. These are full-body poses, so they run after the
  // locomotion, action-animation, prone/slide/mount and blind-fire passes and simply replace
  // the limbs the traversal dictates instead of layering on top of a walk cycle.
  // ---------------------------------------------------------------------------

  if (pose.on_ladder) {
    // Ladder climb: torso stays upright and square to the rungs, both hands reach overhead
    // alternately, and the knees cycle rhythmically to catch the next rung. The rig's pivot
    // convention reads a rotation near pi as "straight up", so the reaching arms sit just
    // under that while the opposite knee drives forward and folds.
    const double crank = pose.walk_phase_rad;
    const double reach_l = std::sin(crank);
    const double reach_r = std::sin(crank + kPi);

    pelvis_y += 0.04 * std::sin(crank * 2.0);
    pelvis_rot_x = -0.10;
    pelvis_rot_z = 0.05 * reach_l;
    torso_rot_x = -0.06;
    torso_rot_y = 0.10 * reach_l;
    torso_rot_z = -0.04 * reach_l;
    head_rot_x = 0.28;
    head_rot_y = -0.12 * reach_l;
    head_rot_z = 0.0;

    // Alternating overhead hand-over-hand pull on the rungs.
    arm_l_x = 2.42 + 0.34 * reach_l;
    arm_l_y = 0.0;
    arm_l_z = 0.16;
    forearm_l_x = 0.86 - 0.30 * reach_l;

    arm_r_x = 2.42 + 0.34 * reach_r;
    arm_r_y = 0.0;
    arm_r_z = -0.16;
    forearm_r_x = 0.86 - 0.30 * reach_r;

    // Knees cycle in counter-phase to the hands, toes pushing off each rung.
    leg_l_x = 0.92 + 0.42 * reach_r;
    shin_l_x = -1.42 - 0.26 * reach_r;
    leg_r_x = 0.92 + 0.42 * reach_l;
    shin_r_x = -1.42 - 0.26 * reach_l;

    weapon_roll += 0.28;
    weapon_pitch_add += 0.34;
  } else if (pose.on_zipline) {
    // Zipline ride: the left arm is thrown overhead onto the trolley handle and carries the
    // body weight, the right arm hangs lower with the pistol/SMG aiming forward, and both
    // legs trail behind along the cable's slipstream.
    const double sway = std::sin(gear_clock * 2.3);
    const double cable_jitter = std::sin(gear_clock * 17.0);

    pelvis_y += 0.06 + 0.014 * sway;
    pelvis_rot_x = 0.16 + 0.02 * cable_jitter;
    pelvis_rot_z = 0.10 + 0.03 * sway;
    torso_rot_x = 0.10 + 0.015 * cable_jitter;
    torso_rot_y = -0.22;
    torso_rot_z = -0.14 - 0.03 * sway;
    head_rot_x = -0.08;
    head_rot_y = 0.16;
    head_rot_z = 0.06;

    // Left arm clamped overhead on the handle bar.
    arm_l_x = 2.74 + 0.05 * sway;
    arm_l_y = 0.0;
    arm_l_z = 0.28;
    forearm_l_x = 0.34;

    // Right arm lowered and extended: one-handed firing posture.
    arm_r_x = 1.32 + 0.03 * cable_jitter;
    arm_r_y = 0.0;
    arm_r_z = -0.20;
    forearm_r_x = 0.30;

    // Legs trail slightly backward behind the harness.
    leg_l_x = -0.30 + 0.05 * sway;
    shin_l_x = -0.22;
    leg_r_x = -0.44 + 0.05 * sway;
    shin_r_x = -0.14;

    weapon_roll += 0.18;
    weapon_pitch_add += 0.06 + 0.02 * cable_jitter;
  }

  // Apply articulated joint transforms.
  torso_->position.set(lean_offset_x, 0.10, 0.0);
  pelvis_->position.set(pelvis_x, pelvis_y, 0.0);
  pelvis_->rotation.set(pelvis_rot_x, pelvis_rot_y, pelvis_rot_z);

  torso_->rotation.set(torso_rot_x, torso_rot_y, torso_rot_z);
  head_->rotation.set(head_rot_x, head_rot_y, head_rot_z);

  arm_l_->rotation.set(arm_l_x, arm_l_y, arm_l_z);
  forearm_l_->rotation.set(forearm_l_x, 0.0, 0.0);

  arm_r_->rotation.set(arm_r_x, arm_r_y, arm_r_z);
  forearm_r_->rotation.set(forearm_r_x, 0.0, 0.0);

  // Stabilize hand weapon socket against cumulative arm and torso pitch.
  const double socket_pitch = -(torso_rot_x + arm_r_x + forearm_r_x) +
                              std::clamp(pose.pitch_rad * 0.45, -0.45, 0.45) +
                              weapon_pitch_add;
  // Step 15: a canted backup sight rolls the whole grip socket ~0.75 rad (~43 degrees) so the
  // 45-degree micro red-dot stands upright in the optical plane once the cheek weld is made.
  const double canted_socket_roll =
      (pose.canted_sight && pose.aiming_ads) ? 0.75 : 0.0;
  hand_weapon_socket_->rotation.set(socket_pitch, 0.0, weapon_roll + canted_socket_roll);

  // Step 15: 3P tactical gear toggles. Emissive meshes only - no `fs::Light` is created,
  // parented, or flipped at runtime, so the shader light count never changes and no program
  // is recompiled. Everything is gated on `pose.visible` so an off-screen operator draws
  // nothing at all.
  const bool gear_visible = pose.visible;
  if (tactical_flashlight_cone_) {
    tactical_flashlight_cone_->visible = gear_visible && pose.flashlight_on;
    if (tactical_flashlight_cone_->visible) {
      // A slow lumen breathing plus a hair of hand tremor keeps the cone alive.
      const double breathe = 1.0 + 0.05 * std::sin(gear_clock * 4.1);
      tactical_flashlight_cone_->scale.set(breathe, breathe, 1.0);
      if (tactical_flashlight_cone_->material) {
        tactical_flashlight_cone_->material->opacity =
            0.20 + 0.035 * std::sin(gear_clock * 6.7) + 0.012 * std::sin(gear_clock * 31.0);
      }
    }
  }
  if (tactical_laser_beam_) {
    tactical_laser_beam_->visible = gear_visible && pose.laser_on;
  }
  if (scope_glint_star_) {
    scope_glint_star_->visible = gear_visible && pose.scoping_glint;
    if (scope_glint_star_->visible) {
      // Squash and stretch the diamond so it reads as a live specular flare.
      const double flare = 1.0 + 0.22 * std::sin(gear_clock * 7.3);
      scope_glint_star_->scale.set(flare, 1.0 / flare, flare);
      scope_glint_star_->rotation.set(0.0, 0.0, gear_clock * 1.6);
    }
  }

  leg_l_->rotation.set(leg_l_x, 0.0, 0.0);
  shin_l_->rotation.set(shin_l_x, 0.0, 0.0);
  leg_r_->rotation.set(leg_r_x, 0.0, 0.0);
  shin_r_->rotation.set(shin_r_x, 0.0, 0.0);

  // Sync mounted weapon visuals with pose.carried_weapons.
  const std::size_t entry_count = pose.carried_weapons.size();
  if (weapon_slot_groups_.size() > entry_count) {
    for (std::size_t i = entry_count; i < weapon_slot_groups_.size(); ++i) {
      if (weapon_slot_groups_[i].group) {
        weapon_slot_groups_[i].group->removeFromParent();
      }
    }
    weapon_slot_groups_.resize(entry_count);
  } else if (weapon_slot_groups_.size() < entry_count) {
    weapon_slot_groups_.resize(entry_count);
  }

  for (std::size_t i = 0; i < entry_count; ++i) {
    const gameplay::CarriedWeaponEntry& entry = pose.carried_weapons[i];
    MountedWeaponVisual& slot_vis = weapon_slot_groups_[i];
    if (!slot_vis.group || slot_vis.weapon_id != entry.weapon_id) {
      if (slot_vis.group) {
        slot_vis.group->removeFromParent();
      }
      slot_vis.weapon_id = entry.weapon_id;
      slot_vis.group = buildMiniWeaponModel(entry.weapon_id);
    }
    slot_vis.group->visible = true;

    if (entry.mount_slot == gameplay::WeaponMountSlot::ActiveHands) {
      if (slot_vis.group->parent != hand_weapon_socket_.get()) {
        slot_vis.group->removeFromParent();
        hand_weapon_socket_->add(slot_vis.group);
      }
      // Grip origin sits at socket origin; barrel points forward (-Z).
      slot_vis.group->position.set(0.0, 0.0, 0.0);
      slot_vis.group->rotation.set(0.0, 0.0, 0.0);
    } else {
      if (slot_vis.group->parent != torso_.get()) {
        slot_vis.group->removeFromParent();
        torso_->add(slot_vis.group);
      }
      const gameplay::WeaponMountTransform xf =
          gameplay::defaultMountTransform(entry.mount_slot);
      slot_vis.group->position.set(xf.local_offset.x, xf.local_offset.y, xf.local_offset.z);
      slot_vis.group->rotation.set(xf.local_euler_rad.x,
                                   xf.local_euler_rad.y,
                                   xf.local_euler_rad.z);
    }
  }

  root_->updateMatrixWorld(true);
}

void ThirdPersonCharacterRig::syncGroundWeapons(
    const gameplay::GroundWeaponRegistry& reg,
    double elapsed_s) {
  if (!world_props_root_) {
    return;
  }

  const auto& items = reg.items();
  const std::size_t target_count = items.size();

  if (ground_weapon_groups_.size() > target_count) {
    for (std::size_t i = target_count; i < ground_weapon_groups_.size(); ++i) {
      if (ground_weapon_groups_[i]) {
        ground_weapon_groups_[i]->removeFromParent();
      }
    }
    ground_weapon_groups_.resize(target_count);
  }

  while (ground_weapon_groups_.size() < target_count) {
    auto group = fs::make<fs::Group>();
    group->name = "ground_weapon_group_" + std::to_string(ground_weapon_groups_.size());

    // Weapon model lying flat on floor surface.
    auto weapon_wrapper = fs::make<fs::Group>();
    weapon_wrapper->name = "ground_weapon_model";
    weapon_wrapper->position.set(0.0, 0.045, 0.0);
    weapon_wrapper->rotation.set(0.0, 0.0, kHalfPi);
    group->add(weapon_wrapper);

    // Subtle pulsing amber pickup halo ring lying flat in XZ plane.
    auto halo_mat = fs::basic({
        .color = fs::Color(0xffb830),
        .transparent = true,
        .opacity = 0.42,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Additive,
        .name = "ground_weapon_pickup_halo",
    });
    auto halo_geo = fs::torusGeometry(0.34, 0.022, 8, 24);
    auto halo_mesh = fs::make<fs::Mesh>(halo_geo, halo_mat);
    halo_mesh->name = "ground_weapon_halo_ring";
    halo_mesh->position.set(0.0, 0.05, 0.0);
    halo_mesh->rotation.set(kHalfPi, 0.0, 0.0);
    halo_mesh->castShadow = false;
    halo_mesh->receiveShadow = false;
    group->add(halo_mesh);

    world_props_root_->add(group);
    ground_weapon_groups_.push_back(std::move(group));
  }

  for (std::size_t i = 0; i < target_count; ++i) {
    const gameplay::GroundWeaponItem& item = items[i];
    auto& group = ground_weapon_groups_[i];

    const auto prev_id_it = group->userData.find("weapon_id");
    const double prev_id =
        (prev_id_it != group->userData.end()) ? prev_id_it->second : -1.0;
    if (std::abs(prev_id - static_cast<double>(item.weapon_id)) > 0.5) {
      if (!group->children.empty() && group->children[0]) {
        auto wrapper = group->children[0];
        wrapper->clear();
        wrapper->add(buildMiniWeaponModel(item.weapon_id));
        group->userData["weapon_id"] = static_cast<double>(item.weapon_id);
      }
    }

    group->position.set(item.position.x, item.position.y, item.position.z);
    group->rotation.set(0.0, item.yaw_rad, 0.0);
    group->visible = !item.picked_up;

    if (group->children.size() >= 2u && group->children[1]) {
      const double pulse = 0.5 + 0.5 * std::sin(elapsed_s * 3.8 + static_cast<double>(i) * 1.1);
      const double halo_scale = 0.94 + 0.14 * pulse;
      group->children[1]->scale.set(halo_scale, halo_scale, halo_scale);
      if (auto halo_mesh = std::dynamic_pointer_cast<fs::Mesh>(group->children[1])) {
        if (halo_mesh->material) {
          halo_mesh->material->opacity = 0.28 + 0.24 * pulse;
        }
      }
    }
  }

  world_props_root_->updateMatrixWorld(true);
}

void ThirdPersonCharacterRig::syncVaultFences(
    const std::vector<gameplay::VaultableFence>& fences) {
  if (!world_props_root_) {
    return;
  }

  const std::size_t target_count = fences.size();
  if (fence_groups_.size() > target_count) {
    for (std::size_t i = target_count; i < fence_groups_.size(); ++i) {
      if (fence_groups_[i]) {
        fence_groups_[i]->removeFromParent();
      }
    }
    fence_groups_.resize(target_count);
  }

  while (fence_groups_.size() < target_count) {
    auto fence_group = buildTacticalFenceGroup();
    fence_group->name = "vault_fence_" + std::to_string(fence_groups_.size());
    world_props_root_->add(fence_group);
    fence_groups_.push_back(std::move(fence_group));
  }

  for (std::size_t i = 0; i < target_count; ++i) {
    const gameplay::VaultableFence& fence = fences[i];
    auto& fence_group = fence_groups_[i];
    fence_group->position.set(fence.center.x, fence.center.y, fence.center.z);
    fence_group->rotation.set(0.0, 0.0, 0.0);
    fence_group->scale.set(std::max(0.05, fence.half_extents.x / 2.2),
                           std::max(0.05, fence.half_extents.y / 0.52),
                           std::max(0.05, fence.half_extents.z / 0.14));
    fence_group->visible = true;
  }

  world_props_root_->updateMatrixWorld(true);
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
