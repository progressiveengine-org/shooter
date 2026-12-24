// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "core/shooter_types.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/skinning.h"
#endif

namespace shooter::adapters {

/**
 * Clean-room calibrated impact ballistics adapter mirroring material-simulator's
 * SI material & terminal-ballistics schema (De Marre / Recht-Ipson / obliquity
 * critical ricochet / ceramic SAPI dwell / energy conservation) without duplicating
 * material-simulator's full database. Swaps seamlessly to upstream `pe_physics_mat`.
 */
struct ArmorSurfaceProfile {
  MaterialSurfaceId surface = MaterialSurfaceId::Generic;
  double density_kg_m3 = 2400.0;
  double yield_strength_pa = 30e6;
  double rha_mass_efficiency = 0.25;
  double critical_ricochet_deg = 70.0;
  bool ceramic_dwell = false;
};

class CalibratedBallisticsAdapter final : public IImpactBallistics {
 public:
  [[nodiscard]] static ArmorSurfaceProfile profileFor(MaterialSurfaceId id) noexcept;

  [[nodiscard]] BallisticImpactOutcome evaluateImpact(
      const BallisticImpactQuery& query) const noexcept override;
};

/**
 * Clean-room 20-joint humanoid rig bridge matching `body-simulator`'s canonical
 * `RigJointId` hierarchy (PelvisRoot, Lumbar, Thorax, Cervical, Cranium, Mandible,
 * Shoulder/UpperArm/Forearm/Hand L/R, Thigh/LowerLeg/Foot L/R).
 *
 * Bridges articulated character poses into BOTH:
 * 1. Server-side 12-capsule `ICharacterProxy` hitboxes (for Lag Compensation)
 * 2. Progressive Engine `fs::Skeleton::setProceduralBoneMatrices()` (for hybrid GPU skinning)
 */
struct ArticulatedPose20 {
  static constexpr std::size_t kJointCount = 20;
  Vec3 root_position{};
  double yaw_rad = 0.0;
  double spine_pitch_rad = 0.0;
  double head_pitch_rad = 0.0;
  double walk_phase_rad = 0.0;
  double walk_speed_norm = 0.0;  // [0, 1]
  double aim_elevation_rad = 0.0;
  double recoil_kick_rad = 0.0;
  Stance stance = Stance::Standing;
};

class BodySimRigAdapter final : public ICharacterProxy {
 public:
  void setArticulatedPose(const ArticulatedPose20& pose) noexcept { pose_ = pose; }
  [[nodiscard]] const ArticulatedPose20& articulatedPose() const noexcept { return pose_; }

  /** Evaluates world-space joint positions for all 20 canonical joints. */
  [[nodiscard]] std::array<Vec3, ArticulatedPose20::kJointCount> computeJointPositions(
      const CharacterProxyState& state) const noexcept;

  void buildHitboxes(const CharacterProxyState& state,
                     std::vector<HitboxCapsule>& out_capsules) const override;
  [[nodiscard]] Vec3 eyePosition(const CharacterProxyState& state) const noexcept override;

#if SH_HAS_PROGRESSIVE_ENGINE
  /**
   * Injects evaluated joint transforms directly into a Progressive Engine `fs::Skeleton`
   * (mapping either 4-bone simplified rigs or full 20-joint `body-simulator` rigs).
   */
  void applyToPeSkeleton(const CharacterProxyState& state, fs::Skeleton& skeleton) const;
#endif

 private:
  ArticulatedPose20 pose_{};
};

}  // namespace shooter::adapters
