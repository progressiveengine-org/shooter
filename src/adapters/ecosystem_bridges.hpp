// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/dev_sandbox_and_anim.hpp"

#ifndef SH_HAS_BODY_SIMULATOR
#define SH_HAS_BODY_SIMULATOR 0
#endif

#ifndef SH_HAS_MATERIAL_SIMULATOR
#define SH_HAS_MATERIAL_SIMULATOR 0
#endif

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

  /**
   * Computes world-space anchor position for a `WeaponMountSlot` (ActiveHands,
   * BackLeft, BackRight, BackpackSide, ChestRig) directly from the 20-joint skeleton
   * so `body-simulator` rigs and `shooter` holsters share one exact contract.
   */
  [[nodiscard]] Vec3 computeWeaponMountWorldPos(
      const CharacterProxyState& state,
      gameplay::WeaponMountSlot slot) const noexcept;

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

struct EcosystemLinkStatus {
  bool has_progressive_engine = false;
  bool has_body_simulator = false;
  bool has_material_simulator = false;
  const char* body_bridge_mode = "CLEAN_ROOM_PROXY_20";
  const char* material_bridge_mode = "CALIBRATED_SI_ADAPTER";
};

/** Reports active compile-time sibling repository integration hooks (`SH_WITH_BODY_SIM` / `SH_WITH_MATERIAL_SIM`). */
[[nodiscard]] EcosystemLinkStatus queryEcosystemLinkStatus() noexcept;

}  // namespace shooter::adapters
