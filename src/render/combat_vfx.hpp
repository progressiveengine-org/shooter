// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

namespace shooter::render {

struct ImpactDecal {
  Vec3 position{};
  Vec3 normal{0.0, 1.0, 0.0};
  MaterialSurfaceId material = MaterialSurfaceId::Generic;
  double size_m = 0.08;
  double age_s = 0.0;
  double lifetime_s = 30.0;
};

struct VfxParticle {
  Vec3 position{};
  Vec3 velocity{};
  double size_m = 0.04;
  double age_s = 0.0;
  double lifetime_s = 0.6;
  std::uint32_t color_hex = 0xffcc66u;
  bool gravity = true;
};

struct TimedTracer {
  Vec3 start{};
  Vec3 end{};
  double age_s = 0.0;
  double lifetime_s = 0.14;
  std::uint32_t color_hex = 0xffe699u;
};

struct DynamicFlashLight {
  Vec3 position{};
  std::uint32_t color_hex = 0xffcc88u;
  double peak_intensity = 4.0;
  double distance_m = 14.0;
  double age_s = 0.0;
  double lifetime_s = 0.06;
};

/**
 * Clean-room combat VFX manager (bullet impact decals, instanced sparks/debris/casings,
 * decaying bullet tracers, and muzzle/explosion dynamic point lights) built on
 * Progressive Engine's `InstancedMesh` and `PointLight`.
 */
class CombatVfxSystem {
 public:
  static constexpr std::size_t kMaxDecals = 256;
  static constexpr std::size_t kMaxParticles = 512;
  static constexpr std::size_t kMaxTracers = 128;

  void clear() noexcept;

  void spawnMuzzleFlash(const Vec3& muzzle_pos, const Vec3& dir);
  void spawnImpact(const Vec3& point, const Vec3& normal, MaterialSurfaceId material);
  void spawnRicochet(const Vec3& point, const Vec3& reflect_dir, MaterialSurfaceId material);
  void spawnExplosion(const Vec3& position, double radius_m);
  void addTracer(const Vec3& start, const Vec3& end, std::uint32_t color_hex = 0xffe699u);

  void step(double dt_s) noexcept;

  [[nodiscard]] std::size_t decalCount() const noexcept { return decals_.size(); }
  [[nodiscard]] std::size_t particleCount() const noexcept { return particles_.size(); }
  [[nodiscard]] std::size_t tracerCount() const noexcept { return tracers_.size(); }
  [[nodiscard]] bool flashLightActive() const noexcept { return !flashes_.empty(); }

#if SH_HAS_PROGRESSIVE_ENGINE
  void attachToScene(fs::Scene& scene);
  void syncToScene();
#endif

 private:
  std::vector<ImpactDecal> decals_;
  std::size_t decal_write_cursor_ = 0;
  std::vector<VfxParticle> particles_;
  std::vector<TimedTracer> tracers_;
  std::vector<DynamicFlashLight> flashes_;
  std::uint64_t rng_state_ = 0x9E3779B97F4A7C15ULL;

  double nextSigned01() noexcept;

#if SH_HAS_PROGRESSIVE_ENGINE
  std::shared_ptr<fs::Group> vfx_group_;
  std::shared_ptr<fs::InstancedMesh> decal_instanced_;
  std::shared_ptr<fs::InstancedMesh> particle_instanced_;
  std::shared_ptr<fs::LineSegments> tracer_lines_;
  fs::LightPtr flash_light_;
  bool attached_ = false;
#endif
};

}  // namespace shooter::render
