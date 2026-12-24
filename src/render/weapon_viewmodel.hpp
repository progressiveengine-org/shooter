// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#endif

namespace shooter::render {

/**
 * Per-frame animation and attachment state driving the first-person 3D weapon
 * visual proxy (pure weapon + attachments rig without arms/body anatomy so
 * external embodiment rigs can attach via grip sockets later).
 */
struct WeaponViewmodelState {
  std::uint16_t weapon_id = 4;  // 4=bolt, 1=carbine, 2=pistol, 3=dmr, 5=shotgun, 6=smg, 7=launcher40
  double ads_alpha = 0.0;
  double bolt_cycle_progress = 0.0;  // [0, 1] bolt lift/pull/return animation
  double reload_progress = 0.0;      // [0, 1]
  double jam_clear_progress = 0.0;   // [0, 1]
  double walk_bob_phase = 0.0;
  double move_speed_norm = 0.0;
  double sway_yaw_rad = 0.0;
  double sway_pitch_rad = 0.0;
  double look_lag_x = 0.0;
  double look_lag_y = 0.0;
  bool trigger_pulled = false;
  bool has_round_in_chamber = true;
  bool has_scope_4x = false;
  bool has_red_dot = false;
  bool has_suppressor = false;
  bool has_vertical_grip = false;
  bool has_ext_mag = false;
  bool has_laser_sight = false;
  bool laser_enabled = false;
  double laser_beam_length_m = 60.0;
  bool in_safe_zone = false;
  bool hide_for_scope_overlay = false;  // true when full-screen 4x scope lens takes over

  // Step 11: 3D Gunsmith workbench inspect rotation & floor bounce height for brass.
  bool gunsmith_inspect = false;
  double inspect_yaw_rad = 0.45;
  double inspect_pitch_rad = 0.12;
  double inspect_zoom = 1.0;
  double floor_y_m = 0.0;

  // Step 14: Close-wall weapon collision tuck, cover bracing & blind-fire thrust.
  double wall_tuck_alpha = 0.0;      // [0..1] pulls/tilts barrel back when pressed against wall
  bool blind_fire_active = false;
  double blind_fire_side = 0.0;      // -1 left, 0 over sill, +1 right
  bool cover_braced = false;

  // Step 15: 45-degree canted backup sight, barrel thermal heat & one-handed zipline ride.
  double canted_alpha = 0.0;         // [0..1] 45-degree rifle roll to backup micro red-dot
  double barrel_heat = 0.0;          // [0..1] subtle suppressor/barrel heat glow
  bool one_handed_ride = false;      // one-handed pistol/SMG posture on zipline
};

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * First-person modular 3D weapon viewmodel rig supporting both:
 * 1. Articulated CC0 Poly Haven `bolt_action_rifle_7_62.glb` hierarchy with live
 *    per-node animation (`bolt_a`, `bolt_b`, `scope`, `trigger`, `bullet_54mm`)
 * 2. Detailed modular procedural Carbine 5.56 / Pistol 9mm / fallback Bolt Rifle
 *    meshes with attachable suppressor, red-dot, 4x scope, extended mag, and grip
 * 3. World-space spinning brass shell casing ejection pool and dynamic muzzle flash
 */
class WeaponViewmodelRig {
 public:
  void init(const std::shared_ptr<fs::Scene>& scene);

  /** Loads the articulated Poly Haven `bolt_action_rifle_7_62.glb` from raw GLB bytes. */
  bool loadBoltRifleGlbBytes(const fs::Bytes& glb_bytes, std::string* why = nullptr);

  /** Native convenience helper reading `bolt_action_rifle_7_62.glb` from disk. */
  bool loadBoltRifleGlbFile(const std::string& path, std::string* why = nullptr);

  void triggerShot(bool eject_brass_now = true);
  void triggerBrassEject();

  /** Updates weapon placement relative to `camera`, node animations, and brass shells. */
  void update(const fs::Camera& camera, const WeaponViewmodelState& st, double dt_s);

  [[nodiscard]] bool hasLoadedBoltRifleGlb() const noexcept { return bolt_glb_loaded_; }
  [[nodiscard]] bool hasArticulatedBoltNodes() const noexcept {
    return bolt_node_a_ != nullptr || bolt_node_b_ != nullptr;
  }
  [[nodiscard]] bool hasScopeNode() const noexcept { return scope_node_ != nullptr; }
  [[nodiscard]] double cameraPunchPitchRad() const noexcept { return cam_punch_pitch_; }
  [[nodiscard]] double cameraPunchRollRad() const noexcept { return cam_punch_roll_; }
  [[nodiscard]] std::size_t activeBrassCount() const noexcept;

 private:
  struct BrassCasing {
    std::shared_ptr<fs::Mesh> mesh;
    fs::Vector3 pos{};
    fs::Vector3 vel{};
    fs::Vector3 ang_vel{};
    double age_s = 0.0;
    double life_s = 0.0;
    bool active = false;
  };

  std::shared_ptr<fs::Scene> scene_;
  std::shared_ptr<fs::Group> root_group_;
  std::shared_ptr<fs::Group> weapon_pivot_;

  // Per-weapon visual roots (toggled by weapon_id).
  std::shared_ptr<fs::Group> bolt_rifle_fallback_group_;
  std::shared_ptr<fs::Group> bolt_rifle_glb_wrapper_;
  std::shared_ptr<fs::Group> carbine_group_;
  std::shared_ptr<fs::Group> pistol_group_;
  std::shared_ptr<fs::Group> shotgun_group_;
  std::shared_ptr<fs::Mesh> shotgun_pump_mesh_;
  std::shared_ptr<fs::Group> smg_group_;
  std::shared_ptr<fs::Group> launcher_group_;

  // Real articulated glTF nodes from `bolt_action_rifle_7_62.glb`.
  fs::gltf::BuiltHierarchy bolt_hierarchy_{};
  std::shared_ptr<fs::Group> bolt_node_a_;
  std::shared_ptr<fs::Group> bolt_node_b_;
  std::shared_ptr<fs::Group> scope_node_;
  std::shared_ptr<fs::Group> trigger_node_;
  std::shared_ptr<fs::Group> bullet_node_;
  fs::Vector3 bolt_a_rest_pos_{};
  fs::Vector3 bolt_b_rest_pos_{};
  fs::Vector3 trigger_rest_pos_{};
  bool bolt_glb_loaded_ = false;

  // Modular attachment sub-nodes shared on procedural/rifle rails.
  std::shared_ptr<fs::Group> att_suppressor_;
  std::shared_ptr<fs::Group> att_red_dot_;
  std::shared_ptr<fs::Group> att_scope_proc_;
  std::shared_ptr<fs::Group> att_grip_;
  std::shared_ptr<fs::Group> att_ext_mag_;
  std::shared_ptr<fs::Mesh> red_dot_reticle_mesh_;
  std::shared_ptr<fs::Mesh> laser_beam_mesh_;
  std::shared_ptr<fs::Mesh> laser_dot_mesh_;

  std::shared_ptr<fs::Mesh> muzzle_flash_mesh_;
  std::shared_ptr<fs::Group> brass_group_;
  std::vector<BrassCasing> brass_pool_;
  std::size_t next_brass_idx_ = 0;

  double recoil_kick_z_ = 0.0;
  double recoil_pitch_ = 0.0;
  double cam_punch_pitch_ = 0.0;
  double cam_punch_roll_ = 0.0;
  double muzzle_flash_timer_s_ = 0.0;
  double smooth_ads_ = 0.0;
  double smooth_safe_lower_ = 0.0;
  double smooth_lag_x_ = 0.0;
  double smooth_lag_y_ = 0.0;
  bool last_bolt_eject_done_ = false;
  fs::Vector3 last_ejection_world_pos_{};
  fs::Vector3 last_right_dir_{1.0, 0.0, 0.0};
  fs::Vector3 last_up_dir_{0.0, 1.0, 0.0};
  fs::Vector3 last_fwd_dir_{0.0, 0.0, -1.0};

  void buildProceduralWeapons();
  void spawnBrassNow();
};

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
