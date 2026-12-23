// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"

namespace shooter::net {

/**
 * Default lightweight 12-capsule humanoid proxy (head, neck, torso, limbs)
 * implementing `ICharacterProxy` until body-simulator rigs are bound.
 */
class DefaultCharacterProxy final : public ICharacterProxy {
 public:
  void buildHitboxes(const CharacterProxyState& state,
                     std::vector<HitboxCapsule>& out_capsules) const override;
  [[nodiscard]] Vec3 eyePosition(const CharacterProxyState& state) const noexcept override;
};

struct SegmentCapsuleHit {
  bool hit = false;
  double t = 1.0;  // Fraction in [0, 1] along segment [seg_a, seg_b].
  Vec3 point{};
  Vec3 normal{0.0, 1.0, 0.0};
};

[[nodiscard]] SegmentCapsuleHit intersectSegmentCapsule(const Vec3& seg_a,
                                                        const Vec3& seg_b,
                                                        const Capsule3& capsule) noexcept;

/**
 * Server-side circular buffer storing character hitbox snapshots across recent
 * fixed ticks for deterministic Lag Compensation (hitbox rewind under RTT).
 */
class HitboxHistory {
 public:
  static constexpr std::size_t kMaxHistoryTicks = 64;  // >1.0s at 60 Hz.

  struct EntitySnapshot {
    EntityId entity_id = kInvalidEntityId;
    bool alive = false;
    std::vector<HitboxCapsule> capsules;
  };

  struct TickFrame {
    Tick tick = 0;
    double server_time_s = 0.0;
    std::vector<EntitySnapshot> entities;
  };

  void clear() noexcept;
  void recordTick(Tick tick,
                  double server_time_s,
                  const std::vector<CharacterProxyState>& characters,
                  const ICharacterProxy& proxy);

  /**
   * Rewinds all entities (except `ignore_entity_id`) to `target_time_s` via
   * linear capsule endpoint interpolation between bracketing recorded frames,
   * and returns the closest hit along `[seg_a, seg_b]`.
   */
  [[nodiscard]] RayHit queryRewoundSegment(double target_time_s,
                                           const Vec3& seg_a,
                                           const Vec3& seg_b,
                                           EntityId ignore_entity_id,
                                           double* out_damage_multiplier = nullptr) const noexcept;

  /**
   * Extracts interpolated hitboxes at `target_time_s` for debug visualization
   * ("server ghost" overlay in the 3D sandbox).
   */
  void sampleHitboxesAt(double target_time_s,
                        EntityId entity_id,
                        std::vector<HitboxCapsule>& out_capsules) const;

  [[nodiscard]] std::size_t recordedFrames() const noexcept { return count_; }

 private:
  std::array<TickFrame, kMaxHistoryTicks> ring_{};
  std::size_t head_ = 0;
  std::size_t count_ = 0;

  [[nodiscard]] const TickFrame* frameAtAge(std::size_t age_from_newest) const noexcept;
};

}  // namespace shooter::net
