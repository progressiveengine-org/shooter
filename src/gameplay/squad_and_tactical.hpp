// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

enum class PingKind : std::uint8_t {
  Enemy = 0,
  Move = 1,
  Loot = 2,
  Danger = 3,
};

struct SquadPing {
  std::uint32_t ping_id = 0;
  EntityId author_id = kInvalidEntityId;
  std::uint8_t squad_id = 0;
  PingKind kind = PingKind::Enemy;
  Vec3 position{};
  double age_s = 0.0;
  double lifetime_s = 10.0;
  std::string label;
};

struct SquadMemberStatus {
  EntityId entity_id = kInvalidEntityId;
  std::string callsign;
  float health = 100.0f;
  float max_health = 100.0f;
  float armor = 50.0f;
  float max_armor = 50.0f;
  Vec3 position{};
  bool alive = true;
  bool is_leader = false;
  double distance_m = 0.0;
};

/**
 * Squad roster and BVH-raycasted 3D tactical ping tracker (purely multiplayer
 * coordination; does not own character animation or trauma physiology).
 */
class SquadCoordinator {
 public:
  void clear();
  void setMember(const SquadMemberStatus& member);
  void updateMemberFromState(const CharacterProxyState& st, const Vec3& viewer_pos);

  /** Casts a ray along `look_dir` against `bvh` and places a squad 3D ping. */
  SquadPing placePingRaycast(EntityId author_id,
                             std::uint8_t squad_id,
                             PingKind kind,
                             const Vec3& eye_pos,
                             const Vec3& look_dir,
                             const spatial::Bvh3D& bvh,
                             double max_range_m = 180.0);

  void step(double dt_s);

  [[nodiscard]] const std::vector<SquadMemberStatus>& members() const noexcept { return members_; }
  [[nodiscard]] const std::vector<SquadPing>& pings() const noexcept { return pings_; }

 private:
  std::uint32_t next_ping_id_ = 1;
  std::vector<SquadMemberStatus> members_;
  std::vector<SquadPing> pings_;
};

// ---------------------------------------------------------------------------
// Tactical Utility: Smoke Clouds, Flashbangs & Suppression Telemetry
// ---------------------------------------------------------------------------

struct SmokeCloud {
  std::uint32_t id = 0;
  Vec3 center{};
  double current_radius_m = 0.5;
  double max_radius_m = 4.5;
  double age_s = 0.0;
  double duration_s = 14.0;
};

struct FlashbangResult {
  double blind_intensity = 0.0;   // [0, 1] visual whiteout
  double ear_ring_intensity = 0.0;  // [0, 1] audio concussion
};

/**
 * Manages active smoke volumes (blocking AI/tactical LOS), flashbang angular +
 * BVH-occluded concussion evaluation, and near-miss bullet suppression decay.
 */
class TacticalUtilitySystem {
 public:
  void clear();

  std::uint32_t deploySmoke(const Vec3& position,
                            double max_radius_m = 4.5,
                            double duration_s = 14.0);

  /**
   * Evaluates flashbang effect on a viewer at `viewer_eye` looking along
   * `viewer_forward` with BVH wall occlusion against `bvh`.
   */
  [[nodiscard]] static FlashbangResult evaluateFlashbang(
      const Vec3& flash_pos,
      const Vec3& viewer_eye,
      const Vec3& viewer_forward,
      const spatial::Bvh3D& bvh,
      double max_radius_m = 16.0) noexcept;

  /**
   * Returns true if segment [a, b] intersects any active opaque smoke cloud.
   * Useful for AI line-of-sight concealment checks.
   */
  [[nodiscard]] bool isLineOccludedBySmoke(const Vec3& a, const Vec3& b) const noexcept;

  /** Registers a nearby bullet flyby to accumulate suppression intensity. */
  void registerNearMiss(const Vec3& seg_a,
                        const Vec3& seg_b,
                        const Vec3& listener_eye,
                        double near_miss_radius_m = 3.0) noexcept;

  void applyFlash(const FlashbangResult& res) noexcept;
  void step(double dt_s) noexcept;

  [[nodiscard]] const std::vector<SmokeCloud>& smokeClouds() const noexcept { return clouds_; }
  [[nodiscard]] double flashAlpha() const noexcept { return flash_alpha_; }
  [[nodiscard]] double suppressionAlpha() const noexcept { return suppression_alpha_; }

 private:
  std::uint32_t next_smoke_id_ = 1;
  std::vector<SmokeCloud> clouds_;
  double flash_alpha_ = 0.0;
  double suppression_alpha_ = 0.0;
};

}  // namespace shooter::gameplay
