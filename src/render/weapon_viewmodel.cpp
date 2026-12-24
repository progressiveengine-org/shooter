// SPDX-License-Identifier: AGPL-3.0-only

#include "render/weapon_viewmodel.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#ifndef __EMSCRIPTEN__
#include <fstream>
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#endif

namespace shooter::render {

#if SH_HAS_PROGRESSIVE_ENGINE

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = kPi * 0.5;
constexpr double kBrassPoolSize = 16.0;

std::shared_ptr<fs::Mesh> createBoxMesh(const fs::Vector3& center,
                                       const fs::Vector3& half,
                                       const fs::MaterialPtr& mat,
                                       const std::string& name) {
  auto geo = fs::boxGeometry(half.x * 2.0, half.y * 2.0, half.z * 2.0);
  auto mesh = fs::make<fs::Mesh>(geo, mat);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = false;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> createCylinderAlongZ(double radius,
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
  mesh->castShadow = false;
  mesh->receiveShadow = false;
  return mesh;
}

}  // namespace

void WeaponViewmodelRig::init(const std::shared_ptr<fs::Scene>& scene) {
  scene_ = scene;
  bolt_hierarchy_ = fs::gltf::BuiltHierarchy{};
  bolt_node_a_.reset();
  bolt_node_b_.reset();
  scope_node_.reset();
  trigger_node_.reset();
  bullet_node_.reset();
  bolt_a_rest_pos_ = {};
  bolt_b_rest_pos_ = {};
  trigger_rest_pos_ = {};
  bolt_glb_loaded_ = false;

  bolt_rifle_fallback_group_.reset();
  bolt_rifle_glb_wrapper_.reset();
  carbine_group_.reset();
  pistol_group_.reset();
  att_suppressor_.reset();
  att_red_dot_.reset();
  att_scope_proc_.reset();
  att_grip_.reset();
  att_ext_mag_.reset();
  muzzle_flash_mesh_.reset();
  brass_group_.reset();
  root_group_.reset();
  weapon_pivot_.reset();
  brass_pool_.clear();
  next_brass_idx_ = 0;

  recoil_kick_z_ = 0.0;
  recoil_pitch_ = 0.0;
  cam_punch_pitch_ = 0.0;
  cam_punch_roll_ = 0.0;
  muzzle_flash_timer_s_ = 0.0;
  smooth_ads_ = 0.0;
  smooth_safe_lower_ = 0.0;
  smooth_lag_x_ = 0.0;
  smooth_lag_y_ = 0.0;
  last_bolt_eject_done_ = false;
  last_ejection_world_pos_ = {};
  last_right_dir_ = {1.0, 0.0, 0.0};
  last_up_dir_ = {0.0, 1.0, 0.0};
  last_fwd_dir_ = {0.0, 0.0, -1.0};

  if (!scene_) {
    return;
  }

  root_group_ = fs::make<fs::Group>();
  root_group_->name = "weapon_viewmodel_root";
  scene_->add(root_group_);

  weapon_pivot_ = fs::make<fs::Group>();
  weapon_pivot_->name = "weapon_viewmodel_pivot";
  root_group_->add(weapon_pivot_);

  brass_group_ = fs::make<fs::Group>();
  brass_group_->name = "weapon_brass_ejection_pool";
  scene_->add(brass_group_);

  buildProceduralWeapons();
}

void WeaponViewmodelRig::buildProceduralWeapons() {
  if (!weapon_pivot_ || !brass_group_ || !scene_) {
    return;
  }

  auto mat_dark_steel = fs::phong({
      .color = fs::Color(0x22272f),
      .specular = fs::Color(0x8a929c),
      .shininess = 42.0,
      .name = "wpn_dark_steel",
  });
  auto mat_polymer = fs::lambert({
      .color = fs::Color(0x1a1e24),
      .name = "wpn_polymer",
  });
  auto mat_barrel = fs::phong({
      .color = fs::Color(0x14171c),
      .specular = fs::Color(0x7a828c),
      .shininess = 55.0,
      .name = "wpn_barrel_steel",
  });
  auto mat_wood = fs::lambert({
      .color = fs::Color(0x6b431f),
      .name = "wpn_walnut_wood",
  });
  auto mat_accent = fs::lambert({
      .color = fs::Color(0x8b6324),
      .name = "wpn_brass_accent",
  });

  // 1) Fallback procedural Bolt-Action Rifle (7.62 mm).
  bolt_rifle_fallback_group_ = fs::make<fs::Group>();
  bolt_rifle_fallback_group_->name = "wpn_bolt_rifle_fallback";
  bolt_rifle_fallback_group_->add(
      createBoxMesh({0.0, -0.015, 0.17}, {0.022, 0.044, 0.13}, mat_wood, "bolt_buttstock"),
      createBoxMesh({0.0, -0.004, -0.18}, {0.020, 0.026, 0.20}, mat_wood, "bolt_fore_end"),
      createBoxMesh({0.0, 0.018, -0.05}, {0.023, 0.024, 0.11}, mat_dark_steel, "bolt_receiver"),
      createBoxMesh({0.0, 0.055, -0.02}, {0.012, 0.012, 0.09}, mat_dark_steel, "bolt_scope_mount"),
      createBoxMesh({0.0, 0.080, -0.02}, {0.016, 0.016, 0.12}, mat_polymer, "bolt_scope_tube"),
      createCylinderAlongZ(0.0105, 0.44, {0.0, 0.022, -0.38}, mat_barrel, "bolt_barrel"),
      createBoxMesh({0.036, 0.030, 0.005}, {0.024, 0.007, 0.007}, mat_dark_steel, "bolt_handle"),
      createBoxMesh({0.0, -0.056, 0.01}, {0.004, 0.012, 0.008}, mat_dark_steel, "bolt_trigger"),
      createCylinderAlongZ(0.0135, 0.055, {0.0, 0.022, -0.605}, mat_barrel, "bolt_muzzle_brake"));
  weapon_pivot_->add(bolt_rifle_fallback_group_);

  // 2) Real articulated glTF wrapper for `bolt_action_rifle_7_62.glb`.
  // Rotates +pi/2 around Y so the rifle's +X barrel axis points along camera -Z.
  bolt_rifle_glb_wrapper_ = fs::make<fs::Group>();
  bolt_rifle_glb_wrapper_->name = "wpn_bolt_rifle_glb_wrapper";
  bolt_rifle_glb_wrapper_->rotation.set(0.0, kHalfPi, 0.0);
  bolt_rifle_glb_wrapper_->visible = false;
  weapon_pivot_->add(bolt_rifle_glb_wrapper_);

  // 3) Modular Carbine 5.56.
  carbine_group_ = fs::make<fs::Group>();
  carbine_group_->name = "wpn_carbine_556";
  carbine_group_->add(
      createBoxMesh({0.0, 0.015, -0.04}, {0.023, 0.030, 0.125}, mat_dark_steel, "carbine_upper_receiver"),
      createBoxMesh({0.0, -0.020, 0.015}, {0.020, 0.022, 0.085}, mat_polymer, "carbine_lower_receiver"),
      createBoxMesh({0.0, 0.020, -0.25}, {0.022, 0.024, 0.115}, mat_polymer, "carbine_handguard"),
      createBoxMesh({0.0, 0.047, -0.25}, {0.018, 0.005, 0.110}, mat_dark_steel, "carbine_top_rail"),
      createCylinderAlongZ(0.010, 0.30, {0.0, 0.022, -0.42}, mat_barrel, "carbine_barrel"),
      createCylinderAlongZ(0.013, 0.045, {0.0, 0.022, -0.565}, mat_barrel, "carbine_muzzle_brake"),
      createCylinderAlongZ(0.016, 0.14, {0.0, 0.014, 0.16}, mat_dark_steel, "carbine_buffer_tube"),
      createBoxMesh({0.0, 0.002, 0.255}, {0.020, 0.044, 0.022}, mat_polymer, "carbine_stock"),
      createBoxMesh({0.0, -0.078, -0.052}, {0.014, 0.058, 0.029}, mat_polymer, "carbine_magazine"),
      createBoxMesh({0.0, -0.068, 0.055}, {0.015, 0.050, 0.021}, mat_polymer, "carbine_pistol_grip"),
      createBoxMesh({0.0, 0.060, 0.045}, {0.014, 0.014, 0.010}, mat_dark_steel, "carbine_rear_sight"),
      createBoxMesh({0.0, 0.060, -0.345}, {0.010, 0.015, 0.008}, mat_dark_steel, "carbine_front_sight"));
  weapon_pivot_->add(carbine_group_);

  // 4) Modular Pistol 9mm.
  pistol_group_ = fs::make<fs::Group>();
  pistol_group_->name = "wpn_pistol_9mm";
  pistol_group_->visible = false;
  pistol_group_->add(
      createBoxMesh({0.0, 0.036, -0.11}, {0.016, 0.018, 0.105}, mat_dark_steel, "pistol_slide"),
      createBoxMesh({0.0, 0.008, -0.085}, {0.014, 0.014, 0.080}, mat_polymer, "pistol_frame"),
      createCylinderAlongZ(0.007, 0.035, {0.0, 0.033, -0.222}, mat_barrel, "pistol_barrel"),
      createBoxMesh({0.0, -0.056, 0.006}, {0.015, 0.056, 0.022}, mat_polymer, "pistol_grip"),
      createBoxMesh({0.0, -0.112, 0.012}, {0.017, 0.007, 0.026}, mat_dark_steel, "pistol_mag_base"),
      createBoxMesh({0.0, -0.022, -0.045}, {0.012, 0.006, 0.032}, mat_polymer, "pistol_trigger_guard"),
      createBoxMesh({0.0, 0.056, -0.198}, {0.0025, 0.004, 0.003}, mat_accent, "pistol_front_sight"),
      createBoxMesh({0.0, 0.056, -0.018}, {0.008, 0.004, 0.004}, mat_accent, "pistol_rear_sight"));
  weapon_pivot_->add(pistol_group_);

  // 5) Modular attachment nodes.
  att_suppressor_ = fs::make<fs::Group>();
  att_suppressor_->name = "attachment_suppressor";
  att_suppressor_->add(
      createCylinderAlongZ(0.0175, 0.16, {0.0, 0.0, -0.08}, mat_barrel, "suppressor_can", 14),
      createCylinderAlongZ(0.0195, 0.018, {0.0, 0.0, -0.006}, mat_dark_steel, "suppressor_collar", 14));
  att_suppressor_->visible = false;
  weapon_pivot_->add(att_suppressor_);

  att_red_dot_ = fs::make<fs::Group>();
  att_red_dot_->name = "attachment_red_dot";
  att_red_dot_->add(
      createBoxMesh({0.0, 0.018, 0.0}, {0.017, 0.016, 0.024}, mat_dark_steel, "red_dot_housing"),
      createBoxMesh({0.0, 0.021, -0.024}, {0.012, 0.010, 0.0015}, fs::basic({.color = fs::Color(0xff3b30), .name = "red_dot_lens"}), "red_dot_lens"));
  att_red_dot_->visible = false;
  weapon_pivot_->add(att_red_dot_);

  att_scope_proc_ = fs::make<fs::Group>();
  att_scope_proc_->name = "attachment_scope_4x";
  att_scope_proc_->add(
      createCylinderAlongZ(0.017, 0.22, {0.0, 0.020, 0.0}, mat_polymer, "scope_proc_tube", 14),
      createCylinderAlongZ(0.023, 0.045, {0.0, 0.020, -0.115}, mat_polymer, "scope_proc_bell", 14),
      createCylinderAlongZ(0.020, 0.035, {0.0, 0.020, 0.110}, mat_polymer, "scope_proc_eyepiece", 14),
      createBoxMesh({0.0, 0.002, -0.04}, {0.012, 0.014, 0.010}, mat_dark_steel, "scope_proc_ring_a"),
      createBoxMesh({0.0, 0.002, 0.045}, {0.012, 0.014, 0.010}, mat_dark_steel, "scope_proc_ring_b"));
  att_scope_proc_->visible = false;
  weapon_pivot_->add(att_scope_proc_);

  att_grip_ = fs::make<fs::Group>();
  att_grip_->name = "attachment_vertical_grip";
  att_grip_->add(
      createBoxMesh({0.0, -0.045, 0.0}, {0.012, 0.045, 0.014}, mat_polymer, "vgrip_body"),
      createBoxMesh({0.0, -0.088, 0.0}, {0.016, 0.008, 0.018}, mat_dark_steel, "vgrip_cap"));
  att_grip_->visible = false;
  weapon_pivot_->add(att_grip_);

  att_ext_mag_ = fs::make<fs::Group>();
  att_ext_mag_->name = "attachment_extended_mag";
  att_ext_mag_->add(
      createBoxMesh({0.0, -0.070, 0.0}, {0.015, 0.075, 0.031}, mat_polymer, "ext_mag_body"),
      createBoxMesh({0.0, -0.148, 0.0}, {0.017, 0.008, 0.034}, mat_dark_steel, "ext_mag_base"));
  att_ext_mag_->visible = false;
  weapon_pivot_->add(att_ext_mag_);

  // 6) Muzzle flash mesh.
  auto flash_mat = fs::basic({
      .color = fs::Color(0xffcf66),
      .transparent = true,
      .opacity = 0.92,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .name = "weapon_muzzle_flash",
  });
  auto flash_geo = fs::coneGeometry(0.045, 0.18, 8);
  flash_geo->rotateX(-kHalfPi);
  muzzle_flash_mesh_ = fs::make<fs::Mesh>(flash_geo, flash_mat);
  muzzle_flash_mesh_->name = "weapon_muzzle_flash";
  muzzle_flash_mesh_->visible = false;
  muzzle_flash_mesh_->castShadow = false;
  muzzle_flash_mesh_->receiveShadow = false;
  weapon_pivot_->add(muzzle_flash_mesh_);

  // 7) World-space spinning brass shell casing pool.
  auto brass_mat = fs::phong({
      .color = fs::Color(0xd8a840),
      .specular = fs::Color(0xfff2c2),
      .shininess = 95.0,
      .name = "ejected_brass_casing",
  });
  auto brass_geo = fs::cylinderGeometry(0.0055, 0.0062, 0.032, 8, 1, false);
  const std::size_t pool_count = static_cast<std::size_t>(kBrassPoolSize);
  brass_pool_.resize(pool_count);
  for (std::size_t i = 0; i < pool_count; ++i) {
    BrassCasing casing{};
    casing.mesh = fs::make<fs::Mesh>(brass_geo, brass_mat);
    casing.mesh->name = "brass_casing_" + std::to_string(i);
    casing.mesh->castShadow = false;
    casing.mesh->receiveShadow = false;
    casing.mesh->visible = false;
    casing.active = false;
    brass_group_->add(casing.mesh);
    brass_pool_[i] = std::move(casing);
  }
}

bool WeaponViewmodelRig::loadBoltRifleGlbBytes(const fs::Bytes& glb_bytes, std::string* why) {
  if (!bolt_rifle_glb_wrapper_ || glb_bytes.empty() || !fs::gltf::isGlb(glb_bytes)) {
    if (why != nullptr) {
      *why = "invalid or empty GLB bytes";
    }
    return false;
  }

  fs::gltf::HierarchyModel hmodel{};
  if (!fs::gltf::parseGlbHierarchy(glb_bytes, hmodel, why)) {
    return false;
  }

  fs::gltf::BuiltHierarchy built = fs::gltf::buildHierarchy(hmodel);
  if (!built.root) {
    if (why != nullptr) {
      *why = "buildHierarchy produced no root node";
    }
    return false;
  }

  if (bolt_hierarchy_.root) {
    bolt_rifle_glb_wrapper_->remove(bolt_hierarchy_.root);
  }

  bolt_hierarchy_ = std::move(built);
  bolt_node_a_.reset();
  bolt_node_b_.reset();
  scope_node_.reset();
  trigger_node_.reset();
  bullet_node_.reset();

  auto find_node = [&](const char* name) -> std::shared_ptr<fs::Group> {
    const auto it = bolt_hierarchy_.nodes.find(name);
    return (it != bolt_hierarchy_.nodes.end()) ? it->second : nullptr;
  };

  bolt_node_a_ = find_node("bolt_action_rifle_7_62_bolt_a");
  bolt_node_b_ = find_node("bolt_action_rifle_7_62_bolt_b");
  scope_node_ = find_node("bolt_action_rifle_7_62_scope");
  trigger_node_ = find_node("bolt_action_rifle_7_62_trigger");
  bullet_node_ = find_node("bolt_action_rifle_7_62_bullet_54mm");

  if (bolt_node_a_) {
    bolt_a_rest_pos_ = bolt_node_a_->position;
  }
  if (bolt_node_b_) {
    bolt_b_rest_pos_ = bolt_node_b_->position;
  }
  if (trigger_node_) {
    trigger_rest_pos_ = trigger_node_->position;
  }

  // Align the receiver/scope sweet spot near the wrapper origin while keeping the
  // barrel extending forward along -Z and the buttstock toward the camera.
  bolt_hierarchy_.root->position.set(0.22, 0.025, 0.0);
  bolt_hierarchy_.root->name = "bolt_action_rifle_7_62_gltf_root";
  bolt_rifle_glb_wrapper_->add(bolt_hierarchy_.root);
  bolt_rifle_glb_wrapper_->visible = true;
  if (bolt_rifle_fallback_group_) {
    bolt_rifle_fallback_group_->visible = false;
  }

  bolt_glb_loaded_ = true;
  return true;
}

bool WeaponViewmodelRig::loadBoltRifleGlbFile(const std::string& path, std::string* why) {
#ifdef __EMSCRIPTEN__
  (void)path;
  if (why != nullptr) {
    *why = "disk file loading is not available in webassembly build";
  }
  return false;
#else
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (why != nullptr) {
      *why = "could not open GLB file: " + path;
    }
    return false;
  }
  file.seekg(0, std::ios::end);
  const std::streamoff file_size = file.tellg();
  if (file_size <= 0) {
    if (why != nullptr) {
      *why = "GLB file is empty: " + path;
    }
    return false;
  }
  file.seekg(0, std::ios::beg);
  fs::Bytes bytes(static_cast<std::size_t>(file_size));
  file.read(reinterpret_cast<char*>(bytes.data()), file_size);
  if (!file) {
    if (why != nullptr) {
      *why = "failed reading GLB file: " + path;
    }
    return false;
  }
  return loadBoltRifleGlbBytes(bytes, why);
#endif
}

void WeaponViewmodelRig::triggerShot(bool eject_brass_now) {
  recoil_kick_z_ = std::min(0.09, recoil_kick_z_ + 0.052);
  recoil_pitch_ = std::min(0.18, recoil_pitch_ + 0.095);
  cam_punch_pitch_ = std::min(0.065, cam_punch_pitch_ + 0.042);
  const double roll_sign = (cam_punch_roll_ >= 0.0) ? -1.0 : 1.0;
  cam_punch_roll_ = std::clamp(cam_punch_roll_ + roll_sign * 0.014, -0.035, 0.035);
  muzzle_flash_timer_s_ = 0.052;
  if (eject_brass_now) {
    spawnBrassNow();
  }
}

void WeaponViewmodelRig::triggerBrassEject() {
  spawnBrassNow();
}

void WeaponViewmodelRig::spawnBrassNow() {
  if (brass_pool_.empty() || !brass_group_) {
    return;
  }

  BrassCasing& c = brass_pool_[next_brass_idx_ % brass_pool_.size()];
  next_brass_idx_ = (next_brass_idx_ + 1u) % brass_pool_.size();

  const fs::Vector3 right{last_right_dir_.x, last_right_dir_.y, last_right_dir_.z};
  const fs::Vector3 up{last_up_dir_.x, last_up_dir_.y, last_up_dir_.z};
  const fs::Vector3 fwd{last_fwd_dir_.x, last_fwd_dir_.y, last_fwd_dir_.z};
  const fs::Vector3 eye{
      root_group_ ? root_group_->position.x : 0.0,
      root_group_ ? root_group_->position.y : 1.62,
      root_group_ ? root_group_->position.z : 0.0,
  };

  const double jitter = ((next_brass_idx_ % 5u) - 2.0) * 0.12;
  const fs::Vector3 spawn_pos =
      eye + right * 0.16 - up * 0.075 - fwd * 0.24;
  c.pos = spawn_pos;
  c.vel = right * (2.15 + jitter) + up * (1.45 + jitter * 0.5) - fwd * 0.38;
  c.ang_vel = fs::Vector3(12.0 + jitter * 20.0, 7.5 + jitter * 14.0, 4.0 + jitter * 8.0);
  c.age_s = 0.0;
  c.life_s = 1.8;
  c.active = true;
  last_ejection_world_pos_ = c.pos;

  if (c.mesh) {
    c.mesh->visible = true;
    c.mesh->position.set(c.pos.x, c.pos.y, c.pos.z);
    c.mesh->rotation.set(0.0, 0.0, 0.0);
    c.mesh->scale.set(1.0, 1.0, 1.0);
  }
}

std::size_t WeaponViewmodelRig::activeBrassCount() const noexcept {
  std::size_t count = 0u;
  for (const BrassCasing& c : brass_pool_) {
    if (c.active) {
      ++count;
    }
  }
  return count;
}

void WeaponViewmodelRig::update(const fs::Camera& camera,
                                const WeaponViewmodelState& st,
                                double dt_s) {
  if (!scene_ || !root_group_ || !weapon_pivot_) {
    return;
  }

  const double dt = std::clamp(dt_s, 0.0, 0.05);

  // Sync root transform to camera world pose.
  root_group_->position.copy(camera.position);
  root_group_->quaternion.copy(camera.quaternion);

  const fs::Vector3 r_vec = fs::Vector3(1.0, 0.0, 0.0).applyQuaternion(camera.quaternion);
  const fs::Vector3 u_vec = fs::Vector3(0.0, 1.0, 0.0).applyQuaternion(camera.quaternion);
  const fs::Vector3 f_vec = fs::Vector3(0.0, 0.0, -1.0).applyQuaternion(camera.quaternion);
  last_right_dir_ = r_vec;
  last_up_dir_ = u_vec;
  last_fwd_dir_ = f_vec;

  // Exponential smoothing for ADS, safe-zone low-ready posture, and look lag.
  const double ads_target = std::clamp(st.ads_alpha, 0.0, 1.0);
  const double safe_target = st.in_safe_zone ? 1.0 : 0.0;
  const double lag_x_target = std::clamp(st.look_lag_x, -1.0, 1.0);
  const double lag_y_target = std::clamp(st.look_lag_y, -1.0, 1.0);
  if (dt > 1e-6) {
    smooth_ads_ += (ads_target - smooth_ads_) * (1.0 - std::exp(-18.0 * dt));
    smooth_safe_lower_ += (safe_target - smooth_safe_lower_) * (1.0 - std::exp(-10.0 * dt));
    smooth_lag_x_ += (lag_x_target - smooth_lag_x_) * (1.0 - std::exp(-14.0 * dt));
    smooth_lag_y_ += (lag_y_target - smooth_lag_y_) * (1.0 - std::exp(-14.0 * dt));
    recoil_kick_z_ *= std::exp(-14.0 * dt);
    recoil_pitch_ *= std::exp(-12.0 * dt);
    cam_punch_pitch_ *= std::exp(-16.0 * dt);
    cam_punch_roll_ *= std::exp(-14.0 * dt);
    muzzle_flash_timer_s_ = std::max(0.0, muzzle_flash_timer_s_ - dt);
  } else {
    smooth_ads_ = ads_target;
    smooth_safe_lower_ = safe_target;
  }

  // Hide weapon pivot cleanly when full-screen scope overlay takes over.
  weapon_pivot_->visible = !st.hide_for_scope_overlay;

  // Toggle active weapon visual group.
  const bool use_glb_bolt =
      (st.weapon_id == 4 && bolt_glb_loaded_ && bolt_rifle_glb_wrapper_ != nullptr);
  const bool is_pistol = (st.weapon_id == 2);
  const bool is_carbine = (st.weapon_id != 4 && st.weapon_id != 2);

  if (bolt_rifle_glb_wrapper_) {
    bolt_rifle_glb_wrapper_->visible = use_glb_bolt;
  }
  if (bolt_rifle_fallback_group_) {
    bolt_rifle_fallback_group_->visible = (st.weapon_id == 4 && !use_glb_bolt);
  }
  if (carbine_group_) {
    carbine_group_->visible = is_carbine;
  }
  if (pistol_group_) {
    pistol_group_->visible = is_pistol;
  }

  // Tactical low-ready and reload / jam-clear offsets.
  const double reload_u = std::clamp(st.reload_progress, 0.0, 1.0);
  const double reload_env = std::sin(kPi * reload_u);
  const double jam_u = std::clamp(st.jam_clear_progress, 0.0, 1.0);
  const double jam_env = std::sin(kPi * jam_u);

  // Hip -> ADS interpolation.
  const double hip_x = 0.20;
  const double hip_y = -0.20;
  const double hip_z = -0.45;
  const double ads_x = 0.0;
  const double ads_y = -0.105;
  const double ads_z = -0.34;

  double px = hip_x + (ads_x - hip_x) * smooth_ads_;
  double py = hip_y + (ads_y - hip_y) * smooth_ads_;
  double pz = hip_z + (ads_z - hip_z) * smooth_ads_;

  // Walk bob (figure-8) attenuated during ADS.
  const double speed_norm = std::clamp(st.move_speed_norm, 0.0, 1.0);
  const double bob_scale = speed_norm * (1.0 - 0.8 * smooth_ads_);
  const double bob_x = std::sin(st.walk_bob_phase) * 0.012 * bob_scale;
  const double bob_y = std::sin(st.walk_bob_phase * 2.0) * 0.008 * bob_scale -
                       0.005 * bob_scale;
  px += bob_x;
  py += bob_y;

  // Sway & look lag.
  const double sway_scale = 1.0 - 0.72 * smooth_ads_;
  px += std::clamp(st.sway_yaw_rad, -0.15, 0.15) * 0.09 * sway_scale;
  py -= std::clamp(st.sway_pitch_rad, -0.15, 0.15) * 0.09 * sway_scale;
  px += smooth_lag_x_ * 0.035 * sway_scale;
  py += smooth_lag_y_ * 0.035 * sway_scale;

  // Safe-zone low-ready: lower muzzle gently by -0.10 m.
  py -= 0.10 * smooth_safe_lower_;

  // Reload dip and jam-clear shifts.
  py -= 0.14 * reload_env;
  px += 0.028 * reload_env;
  pz += recoil_kick_z_;

  weapon_pivot_->position.set(px, py, pz);

  // Pitch, yaw, roll (positive X pitch raises the -Z barrel; negative lowers muzzle).
  const double pitch_rad =
      recoil_pitch_ -
      0.35 * smooth_safe_lower_ -
      0.22 * reload_env +
      0.20 * jam_env +
      bob_y * 2.2 +
      smooth_lag_y_ * 0.16;
  const double yaw_rad =
      -0.055 * (1.0 - smooth_ads_) +
      std::clamp(st.sway_yaw_rad, -0.15, 0.15) * 0.45 +
      smooth_lag_x_ * 0.20;
  const double roll_rad =
      0.52 * reload_env -
      0.58 * jam_env +
      0.04 * smooth_safe_lower_ +
      cam_punch_roll_ * 0.65 +
      bob_x * 3.0;
  weapon_pivot_->rotation.set(pitch_rad, yaw_rad, roll_rad);

  // Modular attachments.
  if (att_suppressor_) {
    att_suppressor_->visible = st.has_suppressor;
    const double sz = is_pistol ? -0.225 : (use_glb_bolt ? -0.82 : -0.565);
    att_suppressor_->position.set(0.0, is_pistol ? 0.033 : 0.022, sz);
  }
  if (att_red_dot_) {
    att_red_dot_->visible = st.has_red_dot && !(st.has_scope_4x && use_glb_bolt);
    if (is_pistol) {
      att_red_dot_->position.set(0.0, 0.056, -0.11);
    } else if (use_glb_bolt) {
      att_red_dot_->position.set(0.0, 0.062, -0.16);
    } else {
      att_red_dot_->position.set(0.0, 0.060, -0.07);
    }
  }
  if (att_scope_proc_) {
    att_scope_proc_->visible = st.has_scope_4x && !use_glb_bolt;
    att_scope_proc_->position.set(0.0, 0.050, is_pistol ? -0.06 : -0.09);
  }
  if (att_grip_) {
    att_grip_->visible = st.has_vertical_grip && !is_pistol;
    att_grip_->position.set(0.0, -0.005, use_glb_bolt ? -0.45 : -0.26);
  }
  if (att_ext_mag_) {
    att_ext_mag_->visible = st.has_ext_mag;
    att_ext_mag_->position.set(0.0, is_pistol ? -0.015 : -0.012, is_pistol ? -0.04 : -0.052);
  }

  // Real glTF scope visibility on `bolt_action_rifle_7_62.glb`.
  if (scope_node_) {
    scope_node_->visible = st.has_scope_4x;
  }

  // Articulated glTF bolt animation:
  // - [0.00, 0.25]: lift bolt handle up (~55 deg)
  // - [0.25, 0.55]: pull bolt back (-0.085 m along local -X)
  // - [0.55, 0.80]: push bolt forward
  // - [0.80, 1.00]: lock bolt handle down
  const double bp = std::clamp(st.bolt_cycle_progress, 0.0, 1.0);
  double lift_u = 0.0;
  double pull_u = 0.0;
  if (bp > 0.0 && bp < 0.25) {
    lift_u = bp / 0.25;
    pull_u = 0.0;
  } else if (bp >= 0.25 && bp < 0.55) {
    lift_u = 1.0;
    pull_u = (bp - 0.25) / 0.30;
  } else if (bp >= 0.55 && bp < 0.80) {
    lift_u = 1.0;
    pull_u = 1.0 - (bp - 0.55) / 0.25;
  } else if (bp >= 0.80 && bp < 1.0) {
    lift_u = 1.0 - (bp - 0.80) / 0.20;
    pull_u = 0.0;
  }
  lift_u = std::clamp(lift_u, 0.0, 1.0);
  pull_u = std::clamp(pull_u, 0.0, 1.0);
  const double lift_rad = lift_u * (55.0 * kPi / 180.0);
  const double pull_x = -0.085 * pull_u;

  if (bolt_node_a_) {
    bolt_node_a_->position.set(
        bolt_a_rest_pos_.x + pull_x, bolt_a_rest_pos_.y, bolt_a_rest_pos_.z);
    bolt_node_a_->rotation.set(-lift_rad, 0.0, 0.0);
  }
  if (bolt_node_b_) {
    bolt_node_b_->position.set(
        bolt_b_rest_pos_.x + pull_x, bolt_b_rest_pos_.y, bolt_b_rest_pos_.z);
    bolt_node_b_->rotation.set(-lift_rad, 0.0, 0.0);
  }
  if (bp >= 0.45 && bp < 0.999 && !last_bolt_eject_done_) {
    spawnBrassNow();
    last_bolt_eject_done_ = true;
  }
  if (bp < 0.15 || bp >= 0.999) {
    last_bolt_eject_done_ = false;
  }

  if (trigger_node_) {
    const double trig_pull = st.trigger_pulled ? -0.012 : 0.0;
    trigger_node_->position.set(
        trigger_rest_pos_.x, trigger_rest_pos_.y, trigger_rest_pos_.z + trig_pull);
  }
  if (bullet_node_) {
    bullet_node_->visible = st.has_round_in_chamber;
  }

  // Muzzle flash mesh.
  if (muzzle_flash_mesh_) {
    const bool flash_visible = (muzzle_flash_timer_s_ > 0.0 && !st.hide_for_scope_overlay);
    muzzle_flash_mesh_->visible = flash_visible;
    if (flash_visible) {
      const double frac = std::clamp(muzzle_flash_timer_s_ / 0.052, 0.0, 1.0);
      const double fscale = 0.75 + 0.55 * frac;
      muzzle_flash_mesh_->position.set(
          0.0,
          is_pistol ? 0.033 : (use_glb_bolt ? 0.03 : 0.022),
          is_pistol ? -0.235 : (use_glb_bolt ? (st.has_suppressor ? -0.90 : -0.83)
                                             : (st.has_suppressor ? -0.67 : -0.58)));
      muzzle_flash_mesh_->scale.set(fscale, fscale, fscale * 1.45);
      muzzle_flash_mesh_->rotation.set(
          0.0, 0.0, st.walk_bob_phase * 5.0 + muzzle_flash_timer_s_ * 45.0);
    }
  }

  // Update weapon hierarchy matrices.
  root_group_->updateMatrixWorld(true);

  // Step world-space spinning brass casings under gravity with floor bounce.
  const double floor_y = std::max(0.02, root_group_->position.y - 1.62 + 0.02);
  for (BrassCasing& c : brass_pool_) {
    if (!c.active) {
      continue;
    }
    c.age_s += dt;
    if (c.age_s >= c.life_s) {
      c.active = false;
      if (c.mesh) {
        c.mesh->visible = false;
      }
      continue;
    }

    c.vel.y -= 9.8 * dt;
    c.pos.addScaledVector(c.vel, dt);
    if (c.pos.y <= floor_y && c.vel.y < 0.0) {
      c.pos.y = floor_y;
      if (std::abs(c.vel.y) > 0.65) {
        c.vel.y = -c.vel.y * 0.42;
        c.vel.x *= 0.72;
        c.vel.z *= 0.72;
        c.ang_vel.multiplyScalar(0.62);
      } else {
        c.vel.set(0.0, 0.0, 0.0);
        c.ang_vel.set(0.0, 0.0, 0.0);
      }
    }

    if (c.mesh) {
      c.mesh->position.set(c.pos.x, c.pos.y, c.pos.z);
      if (dt > 1e-6) {
        c.mesh->rotation.x += c.ang_vel.x * dt;
        c.mesh->rotation.y += c.ang_vel.y * dt;
        c.mesh->rotation.z += c.ang_vel.z * dt;
      }
      const double fade_t = std::clamp((c.age_s - 1.35) / 0.45, 0.0, 1.0);
      const double s = 1.0 - 0.45 * fade_t;
      c.mesh->scale.set(s, s, s);
    }
  }
  brass_group_->updateMatrixWorld(true);
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
