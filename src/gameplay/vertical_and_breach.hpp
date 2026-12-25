// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/cover_and_aperture.hpp"
#include "gameplay/gadgets_and_recon.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

struct LadderProp {
  std::uint32_t id = 0;
  Vec3 bottom_pos{};
  double height_m = 4.0;
  Vec3 facing_normal{0.0, 0.0, 1.0};
  double width_m = 0.72;
  double climb_speed_mps = 3.2;
  std::string label = "STEEL LADDER";
};

struct ZiplineProp {
  std::uint32_t id = 0;
  Vec3 start_pos{};
  Vec3 end_pos{};
  double speed_mps = 12.5;
  double sag_m = 0.55;
  std::string label = "TACTICAL ZIPLINE";
};

enum class VerticalMoveMode : std::uint8_t {
  None = 0,
  ClimbingLadder = 1,
  RidingZipline = 2,
};

enum class OptiwandMode : std::uint8_t {
  Inactive = 0,
  UnderDoor = 1,
  AroundCorner = 2,
};

struct OptiwandMarkedTarget {
  std::uint64_t tag_id = 0;
  Vec3 position{};
  std::string label;       // e.g. "HOSTILE", "TURRET", "CAMERA", "TRIPWIRE"
  bool is_gadget = false;
  double remaining_s = 12.0;
};

struct OptiwandState {
  OptiwandMode mode = OptiwandMode::Inactive;
  Vec3 camera_eye{};
  double camera_yaw_rad = 0.0;
  double camera_pitch_rad = 0.0;
  std::uint32_t door_id = 0;
  std::string status_label;
  std::vector<OptiwandMarkedTarget> marked_targets;
};

struct DoorBreachOutcome {
  bool breached = false;
  std::uint32_t door_id = 0;
  Vec3 door_pos{};
  std::vector<EntityId> staggered_entities;
  std::string log_message;
};

struct VerticalBreachState {
  VerticalMoveMode mode = VerticalMoveMode::None;
  std::uint32_t active_id = 0;
  double progress_t = 0.0;
  bool zipline_reverse = false;
  bool one_handed_fire_allowed = false;  // Pistol (2) or SMG (6) while riding zipline
  Vec3 override_position{};
  Vec3 override_velocity{};
  std::string interact_prompt;
  OptiwandState optiwand{};
};

/**
 * Returns true if `weapon_id` can be fired one-handed while descending a zipline
 * (Pistol 9mm = 2, SMG 9mm = 6).
 */
[[nodiscard]] bool isOneHandedZiplineWeapon(std::uint16_t weapon_id) noexcept;

/**
 * Coordinates Step-15 Vertical Traversal (Ladders & Ziplines backed by
 * `pe_spatial/vertical_traversal`), Optiwand / Snake Cam peeking (under closed
 * doors & around cover corners with persistent hostile/gadget tagging), and
 * violent Door Kick Breaching (`Shift + E`).
 */
class VerticalAndBreachController {
 public:
  void clear();

  std::uint32_t addLadder(const Vec3& bottom_pos,
                          double height_m,
                          double yaw_rad,
                          std::string label = "STEEL LADDER");

  std::uint32_t addZipline(const Vec3& start_pos,
                           const Vec3& end_pos,
                           double speed_mps = 12.5,
                           double sag_m = 0.55,
                           std::string label = "TACTICAL ZIPLINE");

  /** Spawns 2 multi-floor steel ladders and 2 tactical ziplines suited to the arena. */
  void spawnDefaultVerticalRig(const Vec3& spawn_pos,
                               const std::vector<double>& floor_ys);

  /** Attempts to attach to the nearest ladder or zipline when pressing `[E]`. */
  bool tryAttachOrDismount(const Vec3& player_pos,
                           std::uint16_t active_weapon_id,
                           std::string* out_log = nullptr);

  void forceDismount() noexcept;

  /** Toggles Optiwand / Snake Cam (`[U]`) under a nearby closed door or around cover. */
  bool toggleOptiwand(const Vec3& player_pos,
                      const Vec3& eye_pos,
                      double yaw_rad,
                      const CoverApertureCombatState& cover,
                      const InteractiveWorldSystem* iw,
                      const spatial::Bvh3D& bvh,
                      std::string* out_log = nullptr);

  void closeOptiwand() noexcept;

  /**
   * Executes a violent Door Kick Breach (`Shift + E`) on the nearest closed door,
   * forcing it open and staggering hostile bots behind it.
   */
  DoorBreachOutcome executeDoorBreach(const Vec3& actor_pos,
                                      double actor_yaw_rad,
                                      InteractiveWorldSystem& iw,
                                      const net::AuthoritativeCellWorld* world = nullptr,
                                      EntityId actor_entity_id = kInvalidEntityId);

  /**
   * Advances active ladder climb / zipline descent, updates contextual interact
   * prompts, updates Optiwand camera probe and BVH target scanning, and ticks
   * down remaining durations on tagged targets.
   */
  void step(double dt_s,
            const Vec3& player_pos,
            double yaw_rad,
            double pitch_rad,
            double move_forward_input,
            bool jump_pressed,
            std::uint16_t active_weapon_id,
            const CoverApertureCombatState& cover,
            const spatial::Bvh3D& bvh,
            const InteractiveWorldSystem* iw = nullptr,
            const net::AuthoritativeCellWorld* world = nullptr,
            const SecurityAndEventsSystem* sec = nullptr,
            const GadgetsAndReconSystem* gadgets = nullptr,
            EntityId local_player_id = kInvalidEntityId);

  [[nodiscard]] const VerticalBreachState& state() const noexcept { return state_; }
  [[nodiscard]] const std::vector<LadderProp>& ladders() const noexcept { return ladders_; }
  [[nodiscard]] const std::vector<ZiplineProp>& ziplines() const noexcept { return ziplines_; }

 private:
  std::uint32_t next_ladder_id_ = 1;
  std::uint32_t next_zipline_id_ = 1;
  std::vector<LadderProp> ladders_;
  std::vector<ZiplineProp> ziplines_;
  VerticalBreachState state_{};

  void scanOptiwandTargets(const spatial::Bvh3D& bvh,
                           const net::AuthoritativeCellWorld* world,
                           const SecurityAndEventsSystem* sec,
                           const GadgetsAndReconSystem* gadgets,
                           EntityId local_player_id);
};

/** Step 17 alias for vertical ladder/zipline registration in open-world biome arenas. */
using VerticalTraversalSystem = VerticalAndBreachController;

}  // namespace shooter::gameplay
