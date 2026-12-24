// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"

namespace fs {
using GroupPtr = std::shared_ptr<Group>;
using InstancedMeshPtr = std::shared_ptr<InstancedMesh>;
using LineSegmentsPtr = std::shared_ptr<LineSegments>;
}  // namespace fs
#endif

#include "render/combat_vfx.hpp"

namespace shooter::render {

namespace {

constexpr double kDecalSurfaceOffsetM = 0.004;

std::uint32_t decalColorForMaterial(MaterialSurfaceId material) noexcept {
  switch (material) {
    case MaterialSurfaceId::Concrete:
    case MaterialSurfaceId::BrickMasonry:
      return 0x2b2e32u;  // dark charcoal
    case MaterialSurfaceId::WoodTimber:
      return 0x6e4629u;  // brown timber
    case MaterialSurfaceId::SteelRha:
    case MaterialSurfaceId::ArmorCeramic:
      return 0xcbd5e1u;  // bright metallic scorch
    case MaterialSurfaceId::GlassSodaLime:
      return 0xd6f4fau;  // pale shattered glass
    case MaterialSurfaceId::SoftTissue:
      return 0xb01e28u;  // crimson tissue
    case MaterialSurfaceId::SoilAsphalt:
      return 0x23262bu;  // dark asphalt
    case MaterialSurfaceId::Generic:
    default:
      return 0x3a3f47u;
  }
}

double decalSizeForMaterial(MaterialSurfaceId material) noexcept {
  switch (material) {
    case MaterialSurfaceId::Concrete:
    case MaterialSurfaceId::BrickMasonry:
      return 0.085;
    case MaterialSurfaceId::WoodTimber:
      return 0.090;
    case MaterialSurfaceId::SteelRha:
    case MaterialSurfaceId::ArmorCeramic:
      return 0.075;
    case MaterialSurfaceId::GlassSodaLime:
      return 0.105;
    case MaterialSurfaceId::SoftTissue:
      return 0.120;
    case MaterialSurfaceId::SoilAsphalt:
      return 0.090;
    case MaterialSurfaceId::Generic:
    default:
      return 0.080;
  }
}

void buildTangentBasis(const Vec3& normal, Vec3& out_t1, Vec3& out_t2) noexcept {
  const Vec3 ref = (std::abs(normal.y) < 0.9) ? Vec3{0.0, 1.0, 0.0} : Vec3{1.0, 0.0, 0.0};
  out_t1 = normalized(cross(normal, ref), {1.0, 0.0, 0.0});
  out_t2 = normalized(cross(normal, out_t1), {0.0, 0.0, 1.0});
}

}  // namespace

double CombatVfxSystem::nextSigned01() noexcept {
  rng_state_ += 0x9E3779B97F4A7C15ULL;
  std::uint64_t z = rng_state_;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  z ^= (z >> 31);
  const double u = static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
  return u * 2.0 - 1.0;
}

void CombatVfxSystem::clear() noexcept {
  decals_.clear();
  decal_write_cursor_ = 0;
  particles_.clear();
  tracers_.clear();
  flashes_.clear();
#if SH_HAS_PROGRESSIVE_ENGINE
  if (attached_) {
    syncToScene();
  }
#endif
}

void CombatVfxSystem::spawnMuzzleFlash(const Vec3& muzzle_pos, const Vec3& dir) {
  const Vec3 n = normalized(dir, {0.0, 0.0, -1.0});
  Vec3 right = normalized(cross(n, Vec3{0.0, 1.0, 0.0}), {1.0, 0.0, 0.0});
  Vec3 up = normalized(cross(right, n), {0.0, 1.0, 0.0});

  // Muzzle sparks coned forward along the barrel direction.
  constexpr int kSparks = 5;
  for (int i = 0; i < kSparks; ++i) {
    if (particles_.size() >= kMaxParticles) {
      particles_.erase(particles_.begin());
    }
    VfxParticle p{};
    const double forward = 8.0 + 4.5 * (0.5 + 0.5 * nextSigned01());
    const double lateral_r = 1.8 * nextSigned01();
    const double lateral_u = 1.2 * (0.5 + 0.5 * nextSigned01());
    p.position = muzzle_pos + n * (0.04 + 0.06 * (0.5 + 0.5 * nextSigned01())) +
                 right * (0.02 * nextSigned01()) + up * (0.02 * nextSigned01());
    p.velocity = n * forward + right * lateral_r + up * lateral_u;
    p.size_m = 0.022 + 0.018 * (0.5 + 0.5 * nextSigned01());
    p.age_s = 0.0;
    p.lifetime_s = 0.07 + 0.07 * (0.5 + 0.5 * nextSigned01());
    p.color_hex = (i % 2 == 0) ? 0xffd270u : 0xff9b30u;
    p.gravity = true;
    particles_.push_back(p);
  }

  // Ejected brass shell casing tumbling out to the right of the receiver.
  if (particles_.size() >= kMaxParticles) {
    particles_.erase(particles_.begin());
  }
  {
    VfxParticle shell{};
    shell.position = muzzle_pos - n * 0.18 + right * 0.10 - up * 0.06;
    shell.velocity = right * (2.0 + 0.8 * nextSigned01()) +
                     up * (1.5 + 0.5 * nextSigned01()) -
                     n * 0.45;
    shell.size_m = 0.024;
    shell.age_s = 0.0;
    shell.lifetime_s = 1.15;
    shell.color_hex = 0xe6b84cu;  // brass
    shell.gravity = true;
    particles_.push_back(shell);
  }

  // Short-lived dynamic muzzle flash light.
  if (flashes_.size() >= 16u) {
    flashes_.erase(flashes_.begin());
  }
  DynamicFlashLight flash{};
  flash.position = muzzle_pos + n * 0.25;
  flash.color_hex = 0xffc86bu;
  flash.peak_intensity = 5.5;
  flash.distance_m = 12.0;
  flash.age_s = 0.0;
  flash.lifetime_s = 0.055;
  flashes_.push_back(flash);
}

void CombatVfxSystem::spawnImpact(const Vec3& point,
                                  const Vec3& normal,
                                  MaterialSurfaceId material) {
  const Vec3 n = normalized(normal, {0.0, 1.0, 0.0});

  // Ring-buffer decal slot.
  ImpactDecal d{};
  d.position = point;
  d.normal = n;
  d.material = material;
  d.size_m = decalSizeForMaterial(material);
  d.age_s = 0.0;
  d.lifetime_s = 30.0;
  if (decals_.size() < kMaxDecals) {
    decals_.push_back(d);
  } else {
    decals_[decal_write_cursor_ % kMaxDecals] = d;
    decal_write_cursor_ = (decal_write_cursor_ + 1u) % kMaxDecals;
  }

  Vec3 t1{};
  Vec3 t2{};
  buildTangentBasis(n, t1, t2);

  std::uint32_t debris_hex = 0x9ca3afu;
  double speed_min = 2.5;
  double speed_max = 6.0;
  double life_min = 0.30;
  double life_max = 0.65;
  int debris_count = 9;

  switch (material) {
    case MaterialSurfaceId::Concrete:
    case MaterialSurfaceId::BrickMasonry:
      debris_hex = (material == MaterialSurfaceId::BrickMasonry) ? 0x8a6348u : 0xa8a29eu;
      debris_count = 10;
      break;
    case MaterialSurfaceId::WoodTimber:
      debris_hex = 0xb87a45u;
      debris_count = 9;
      break;
    case MaterialSurfaceId::SteelRha:
    case MaterialSurfaceId::ArmorCeramic:
      debris_hex = 0xffe08au;
      speed_min = 4.0;
      speed_max = 9.0;
      life_min = 0.18;
      life_max = 0.42;
      debris_count = 12;
      break;
    case MaterialSurfaceId::GlassSodaLime:
      debris_hex = 0xc8f0ffu;
      speed_min = 3.0;
      speed_max = 7.0;
      life_min = 0.28;
      life_max = 0.55;
      debris_count = 12;
      break;
    case MaterialSurfaceId::SoftTissue:
      debris_hex = 0xb81e28u;
      speed_min = 1.8;
      speed_max = 4.5;
      life_min = 0.22;
      life_max = 0.45;
      debris_count = 8;
      break;
    case MaterialSurfaceId::SoilAsphalt:
      debris_hex = 0x4a4e54u;
      debris_count = 9;
      break;
    case MaterialSurfaceId::Generic:
    default:
      debris_hex = 0x9ca3afu;
      debris_count = 8;
      break;
  }

  for (int i = 0; i < debris_count; ++i) {
    if (particles_.size() >= kMaxParticles) {
      particles_.erase(particles_.begin());
    }
    const double angle = (2.0 * 3.14159265358979323846 * static_cast<double>(i)) /
                         static_cast<double>(debris_count) +
                         0.4 * nextSigned01();
    const double elevation = 0.15 + 0.85 * (0.5 + 0.5 * nextSigned01());
    const double lateral = std::sqrt(std::max(0.0, 1.0 - elevation * elevation));
    const double speed = speed_min + (speed_max - speed_min) * (0.5 + 0.5 * nextSigned01());
    const Vec3 dir = t1 * (std::cos(angle) * lateral) +
                     t2 * (std::sin(angle) * lateral) +
                     n * elevation;
    VfxParticle p{};
    p.position = point + n * 0.02;
    p.velocity = dir * speed;
    p.size_m = 0.018 + 0.024 * (0.5 + 0.5 * nextSigned01());
    p.age_s = 0.0;
    p.lifetime_s = life_min + (life_max - life_min) * (0.5 + 0.5 * nextSigned01());
    p.color_hex = debris_hex;
    p.gravity = true;
    particles_.push_back(p);
  }

  // Subtle impact spark light.
  if (flashes_.size() >= 16u) {
    flashes_.erase(flashes_.begin());
  }
  DynamicFlashLight flash{};
  flash.position = point + n * 0.05;
  flash.color_hex = (material == MaterialSurfaceId::SteelRha) ? 0xfff0b0u : 0xffb866u;
  flash.peak_intensity = (material == MaterialSurfaceId::SteelRha) ? 2.2 : 1.4;
  flash.distance_m = 5.5;
  flash.age_s = 0.0;
  flash.lifetime_s = 0.042;
  flashes_.push_back(flash);
}

void CombatVfxSystem::spawnRicochet(const Vec3& point,
                                    const Vec3& reflect_dir,
                                    MaterialSurfaceId material) {
  const Vec3 dir = normalized(reflect_dir, {0.0, 1.0, 0.0});
  Vec3 t1{};
  Vec3 t2{};
  buildTangentBasis(dir, t1, t2);

  int spark_count = 12;
  if (material == MaterialSurfaceId::SteelRha ||
      material == MaterialSurfaceId::ArmorCeramic) {
    spark_count = 14;
  } else if (material != MaterialSurfaceId::Concrete &&
             material != MaterialSurfaceId::BrickMasonry) {
    spark_count = 10;
  }

  for (int i = 0; i < spark_count; ++i) {
    if (particles_.size() >= kMaxParticles) {
      particles_.erase(particles_.begin());
    }
    const double angle = (2.0 * 3.14159265358979323846 * static_cast<double>(i)) /
                         static_cast<double>(spark_count) +
                         0.35 * nextSigned01();
    const double spread = 0.14 + 0.38 * (0.5 + 0.5 * nextSigned01());
    const double lateral = std::sqrt(std::max(0.0, 1.0 - spread * spread));
    const Vec3 vdir = dir * spread + t1 * (std::cos(angle) * lateral) +
                      t2 * (std::sin(angle) * lateral);
    const double speed = 7.5 + 7.5 * (0.5 + 0.5 * nextSigned01());

    VfxParticle p{};
    p.position = point + dir * 0.02;
    p.velocity = normalized(vdir, dir) * speed;
    p.size_m = 0.014 + 0.014 * (0.5 + 0.5 * nextSigned01());
    p.age_s = 0.0;
    p.lifetime_s = 0.14 + 0.16 * (0.5 + 0.5 * nextSigned01());
    p.color_hex = (i % 3 == 0) ? 0xfff6dcu : ((i % 3 == 1) ? 0xffc15cu : 0xff7f24u);
    p.gravity = true;
    particles_.push_back(p);
  }

  // Short hot ricochet flash light.
  if (flashes_.size() >= 16u) {
    flashes_.erase(flashes_.begin());
  }
  DynamicFlashLight flash{};
  flash.position = point + dir * 0.05;
  flash.color_hex = 0xffdf94u;
  flash.peak_intensity = 4.2;
  flash.distance_m = 9.0;
  flash.age_s = 0.0;
  flash.lifetime_s = 0.07;
  flashes_.push_back(flash);
}

void CombatVfxSystem::spawnExplosion(const Vec3& position, double radius_m) {
  const double clamped_r = std::clamp(radius_m, 1.0, 24.0);

  // Ground scorch decal if explosion happens near the floor.
  if (position.y <= 0.75) {
    ImpactDecal scorch{};
    scorch.position = {position.x, 0.002, position.z};
    scorch.normal = {0.0, 1.0, 0.0};
    scorch.material = MaterialSurfaceId::Generic;
    scorch.size_m = std::min(1.8, std::max(0.6, clamped_r * 0.25));
    scorch.age_s = 0.0;
    scorch.lifetime_s = 45.0;
    if (decals_.size() < kMaxDecals) {
      decals_.push_back(scorch);
    } else {
      decals_[decal_write_cursor_ % kMaxDecals] = scorch;
      decal_write_cursor_ = (decal_write_cursor_ + 1u) % kMaxDecals;
    }
  }

  Vec3 t1{};
  Vec3 t2{};
  const Vec3 up_ref{0.0, 1.0, 0.0};
  buildTangentBasis(up_ref, t1, t2);

  const double scale = std::clamp(clamped_r / 8.0, 0.5, 2.0);

  // Phase 1: bright fiery flash particles.
  constexpr int kFireCount = 14;
  for (int i = 0; i < kFireCount; ++i) {
    if (particles_.size() >= kMaxParticles) {
      particles_.erase(particles_.begin());
    }
    const double az = 2.0 * 3.14159265358979323846 * (0.5 + 0.5 * nextSigned01());
    const double el = 0.05 + 1.15 * (0.5 + 0.5 * nextSigned01());
    const double horiz = std::sqrt(std::max(0.0, 1.0 - 0.5 * el * el));
    const Vec3 dir = t1 * (std::cos(az) * horiz) + t2 * (std::sin(az) * horiz) +
                     Vec3{0.0, std::sin(el), 0.0};
    VfxParticle p{};
    p.position = position + normalized(dir) * (0.08 * scale);
    p.velocity = normalized(dir) * ((4.5 + 7.5 * (0.5 + 0.5 * nextSigned01())) * scale);
    p.size_m = (0.08 + 0.10 * (0.5 + 0.5 * nextSigned01())) * scale;
    p.age_s = 0.0;
    p.lifetime_s = 0.18 + 0.20 * (0.5 + 0.5 * nextSigned01());
    p.color_hex = (i % 3 == 0) ? 0xffe899u : ((i % 3 == 1) ? 0xffb347u : 0xff6a1fu);
    p.gravity = true;
    particles_.push_back(p);
  }

  // Phase 2: expanding smoke cloud.
  constexpr int kSmokeCount = 14;
  for (int i = 0; i < kSmokeCount; ++i) {
    if (particles_.size() >= kMaxParticles) {
      particles_.erase(particles_.begin());
    }
    const double az = 2.0 * 3.14159265358979323846 * (0.5 + 0.5 * nextSigned01());
    const double el = 0.05 + 0.75 * (0.5 + 0.5 * nextSigned01());
    const Vec3 dir = Vec3{std::cos(az), el, std::sin(az)};
    VfxParticle p{};
    p.position = position + normalized(dir) * (0.12 * scale);
    p.velocity = normalized(dir) * ((1.6 + 3.2 * (0.5 + 0.5 * nextSigned01())) * scale) +
                 Vec3{0.0, 0.6 * (0.5 + 0.5 * nextSigned01()), 0.0};
    p.size_m = (0.22 + 0.26 * (0.5 + 0.5 * nextSigned01())) * scale;
    p.age_s = 0.0;
    p.lifetime_s = 0.85 + 0.65 * (0.5 + 0.5 * nextSigned01());
    p.color_hex = (i % 2 == 0) ? 0x4a4e55u : 0x353940u;
    p.gravity = false;
    particles_.push_back(p);
  }

  // Phase 3: ballistic debris chunks.
  constexpr int kDebrisCount = 10;
  for (int i = 0; i < kDebrisCount; ++i) {
    if (particles_.size() >= kMaxParticles) {
      particles_.erase(particles_.begin());
    }
    const double az = 2.0 * 3.14159265358979323846 * (0.5 + 0.5 * nextSigned01());
    const double el = 0.20 + 0.85 * (0.5 + 0.5 * nextSigned01());
    const Vec3 dir = {std::cos(az), el, std::sin(az)};
    VfxParticle p{};
    p.position = position + normalized(dir) * 0.05;
    p.velocity = normalized(dir) * ((5.5 + 5.5 * (0.5 + 0.5 * nextSigned01())) * scale);
    p.size_m = 0.032 + 0.038 * (0.5 + 0.5 * nextSigned01());
    p.age_s = 0.0;
    p.lifetime_s = 0.50 + 0.45 * (0.5 + 0.5 * nextSigned01());
    p.color_hex = 0x2c2e32u;
    p.gravity = true;
    particles_.push_back(p);
  }

  // Bright explosion dynamic light.
  if (flashes_.size() >= 16u) {
    flashes_.erase(flashes_.begin());
  }
  DynamicFlashLight flash{};
  flash.position = position + Vec3{0.0, 0.35, 0.0};
  flash.color_hex = 0xff9a3cu;
  flash.peak_intensity = 12.0;
  flash.distance_m = std::max(14.0, clamped_r * 2.5);
  flash.age_s = 0.0;
  flash.lifetime_s = 0.22;
  flashes_.push_back(flash);
}

void CombatVfxSystem::addTracer(const Vec3& start,
                                const Vec3& end,
                                std::uint32_t color_hex) {
  if (tracers_.size() >= kMaxTracers) {
    tracers_.erase(tracers_.begin());
  }
  TimedTracer t{};
  t.start = start;
  t.end = end;
  t.age_s = 0.0;
  t.lifetime_s = 0.14;
  t.color_hex = color_hex;
  tracers_.push_back(t);
}

void CombatVfxSystem::step(double dt_s) noexcept {
  if (dt_s <= 0.0) {
    return;
  }

  // 1) Decals age and expire.
  for (auto& d : decals_) {
    d.age_s += dt_s;
  }
  decals_.erase(
      std::remove_if(decals_.begin(),
                     decals_.end(),
                     [](const ImpactDecal& d) { return d.age_s >= d.lifetime_s; }),
      decals_.end());
  if (!decals_.empty()) {
    decal_write_cursor_ %= decals_.size();
  } else {
    decal_write_cursor_ = 0;
  }

  // 2) Particles integrate gravity and bounce softly on the floor, then expire.
  for (auto& p : particles_) {
    p.age_s += dt_s;
    if (p.gravity) {
      p.velocity.y -= kGravityMps2 * dt_s;
    }
    p.position += p.velocity * dt_s;
    if (p.position.y < 0.015 && p.velocity.y < 0.0) {
      p.position.y = 0.015;
      if (p.velocity.y < -1.2) {
        p.velocity.y = -p.velocity.y * 0.35;
        p.velocity.x *= 0.65;
        p.velocity.z *= 0.65;
      } else {
        p.velocity = {0.0, 0.0, 0.0};
        p.gravity = false;
      }
    }
  }
  particles_.erase(
      std::remove_if(particles_.begin(),
                     particles_.end(),
                     [](const VfxParticle& p) {
                       return p.age_s >= p.lifetime_s || p.position.y < -1.0;
                     }),
      particles_.end());

  // 3) Timed tracers expire.
  for (auto& t : tracers_) {
    t.age_s += dt_s;
  }
  tracers_.erase(
      std::remove_if(tracers_.begin(),
                     tracers_.end(),
                     [](const TimedTracer& t) { return t.age_s >= t.lifetime_s; }),
      tracers_.end());

  // 4) Dynamic point-light flashes expire.
  for (auto& f : flashes_) {
    f.age_s += dt_s;
  }
  flashes_.erase(
      std::remove_if(flashes_.begin(),
                     flashes_.end(),
                     [](const DynamicFlashLight& f) { return f.age_s >= f.lifetime_s; }),
      flashes_.end());
}

#if SH_HAS_PROGRESSIVE_ENGINE

void CombatVfxSystem::attachToScene(fs::Scene& scene) {
  if (attached_ && vfx_group_) {
    return;
  }

  vfx_group_ = fs::make<fs::Group>();
  vfx_group_->name = "combat_vfx_group";

  // Impact decals: thin box along local Z (normal direction) to avoid z-fighting.
  {
    auto decal_geo = fs::boxGeometry(1.0, 1.0, 0.008);
    auto decal_mat = fs::basic({
        .color = fs::Color(0xffffffu),
        .side = fs::Side::Double,
        .name = "impact_decals",
    });
    decal_instanced_ =
        fs::make<fs::InstancedMesh>(decal_geo, decal_mat, static_cast<int>(kMaxDecals));
    decal_instanced_->name = "impact_decals";
    decal_instanced_->count = 0;
    decal_instanced_->visible = false;
    decal_instanced_->frustumCulled = false;
    decal_instanced_->castShadow = false;
    decal_instanced_->receiveShadow = false;
    if (decal_instanced_->instanceMatrix) {
      decal_instanced_->instanceMatrix->setDynamic();
    }
    // Allocate instanceColor buffer upfront as dynamic.
    decal_instanced_->setColorAt(0, fs::Color(0xffffffu));
    if (decal_instanced_->instanceColor) {
      decal_instanced_->instanceColor->setDynamic();
    }
    vfx_group_->add(decal_instanced_);
  }

  // Instanced particles: unit cube scaled per particle (sparks, brass shell, smoke, debris).
  {
    auto part_geo = fs::boxGeometry(1.0, 1.0, 1.0);
    auto part_mat = fs::basic({
        .color = fs::Color(0xffffffu),
        .name = "vfx_particles",
    });
    particle_instanced_ =
        fs::make<fs::InstancedMesh>(part_geo, part_mat, static_cast<int>(kMaxParticles));
    particle_instanced_->name = "vfx_particles";
    particle_instanced_->count = 0;
    particle_instanced_->visible = false;
    particle_instanced_->frustumCulled = false;
    particle_instanced_->castShadow = false;
    particle_instanced_->receiveShadow = false;
    if (particle_instanced_->instanceMatrix) {
      particle_instanced_->instanceMatrix->setDynamic();
    }
    particle_instanced_->setColorAt(0, fs::Color(0xffffffu));
    if (particle_instanced_->instanceColor) {
      particle_instanced_->instanceColor->setDynamic();
    }
    vfx_group_->add(particle_instanced_);
  }

  // Timed tracer line segments with per-tracer vertex colors.
  {
    auto tracer_geo = fs::make<fs::BufferGeometry>();
    auto pos_attr = fs::attr(std::vector<float>{}, 3);
    pos_attr->setDynamic();
    auto col_attr = fs::attr(std::vector<float>{}, 3);
    col_attr->setDynamic();
    tracer_geo->setAttribute("position", std::move(pos_attr));
    tracer_geo->setAttribute("color", std::move(col_attr));
    auto tracer_mat = fs::lineBasic({
        .color = fs::Color(0xffffffu),
        .vertexColors = true,
        .fog = false,
        .name = "vfx_timed_tracers",
    });
    tracer_lines_ = fs::make<fs::LineSegments>(tracer_geo, tracer_mat);
    tracer_lines_->name = "vfx_timed_tracers";
    tracer_lines_->frustumCulled = false;
    tracer_lines_->visible = false;
    vfx_group_->add(tracer_lines_);
  }

  // Single dynamic point light for muzzle flashes and explosions.
  {
    flash_light_ = fs::pointLight(fs::Color(0xffcc88u), 0.0, 14.0, 2.0);
    flash_light_->name = "vfx_dynamic_flash_light";
    flash_light_->intensity = 0.0;
    flash_light_->visible = false;
    vfx_group_->add(flash_light_);
  }

  scene.add(vfx_group_);
  attached_ = true;
  syncToScene();
}

void CombatVfxSystem::syncToScene() {
  if (!attached_ || !vfx_group_) {
    return;
  }

  // 1) Decals: oriented along impact normal and offset 0.004 m off the surface.
  if (decal_instanced_) {
    const std::size_t count = std::min(decals_.size(), kMaxDecals);
    decal_instanced_->count = static_cast<int>(count);
    decal_instanced_->visible = count > 0u;
    if (count > 0u) {
      for (std::size_t i = 0; i < count; ++i) {
        const ImpactDecal& d = decals_[i];
        const Vec3 n = normalized(d.normal, {0.0, 1.0, 0.0});
        const Vec3 center = d.position + n * kDecalSurfaceOffsetM;

        fs::Quaternion q;
        q.setFromUnitVectors(
            fs::Vector3(0.0, 0.0, 1.0), fs::Vector3(n.x, n.y, n.z));
        const double life_t =
            std::clamp(d.age_s / std::max(1e-6, d.lifetime_s), 0.0, 1.0);
        const double size = std::max(0.02, d.size_m * (1.0 - 0.15 * life_t));

        fs::Matrix4 mat;
        mat.compose(
            fs::Vector3(center.x, center.y, center.z),
            q,
            fs::Vector3(size, size, 1.0));
        decal_instanced_->setMatrixAt(static_cast<int>(i), mat);

        const double fade =
            (life_t > 0.85) ? std::max(0.25, (1.0 - life_t) / 0.15) : 1.0;
        fs::Color col(decalColorForMaterial(d.material));
        col.r *= fade;
        col.g *= fade;
        col.b *= fade;
        decal_instanced_->setColorAt(static_cast<int>(i), col);
      }
      if (decal_instanced_->instanceMatrix) {
        decal_instanced_->instanceMatrix->needsUpdate();
      }
      if (decal_instanced_->instanceColor) {
        decal_instanced_->instanceColor->needsUpdate();
      }
    }
  }

  // 2) Instanced particles.
  if (particle_instanced_) {
    const std::size_t count = std::min(particles_.size(), kMaxParticles);
    particle_instanced_->count = static_cast<int>(count);
    particle_instanced_->visible = count > 0u;
    if (count > 0u) {
      for (std::size_t i = 0; i < count; ++i) {
        const VfxParticle& p = particles_[i];
        const double life_t =
            std::clamp(p.age_s / std::max(1e-6, p.lifetime_s), 0.0, 1.0);
        const double scale =
            std::max(0.005, p.size_m * (0.35 + 0.65 * (1.0 - life_t)));

        fs::Matrix4 mat;
        mat.makeTranslation(p.position.x, p.position.y, p.position.z);
        mat.scale(fs::Vector3(scale, scale, scale));
        particle_instanced_->setMatrixAt(static_cast<int>(i), mat);

        const double fade = std::max(0.15, 1.0 - life_t * 0.85);
        fs::Color col(p.color_hex);
        col.r *= fade;
        col.g *= fade;
        col.b *= fade;
        particle_instanced_->setColorAt(static_cast<int>(i), col);
      }
      if (particle_instanced_->instanceMatrix) {
        particle_instanced_->instanceMatrix->needsUpdate();
      }
      if (particle_instanced_->instanceColor) {
        particle_instanced_->instanceColor->needsUpdate();
      }
    }
  }

  // 3) Timed tracer segments with per-vertex RGB colors.
  if (tracer_lines_ && tracer_lines_->geometry) {
    std::vector<float> pos;
    std::vector<float> col;
    pos.reserve(tracers_.size() * 6u);
    col.reserve(tracers_.size() * 6u);
    for (const TimedTracer& t : tracers_) {
      pos.push_back(static_cast<float>(t.start.x));
      pos.push_back(static_cast<float>(t.start.y));
      pos.push_back(static_cast<float>(t.start.z));
      pos.push_back(static_cast<float>(t.end.x));
      pos.push_back(static_cast<float>(t.end.y));
      pos.push_back(static_cast<float>(t.end.z));
      const fs::Color c(t.color_hex);
      const float cr = static_cast<float>(c.r);
      const float cg = static_cast<float>(c.g);
      const float cb = static_cast<float>(c.b);
      col.push_back(cr);
      col.push_back(cg);
      col.push_back(cb);
      col.push_back(cr);
      col.push_back(cg);
      col.push_back(cb);
    }
    const bool has_tracers = !pos.empty();
    auto pos_attr = fs::attr(std::move(pos), 3);
    pos_attr->setDynamic();
    auto col_attr = fs::attr(std::move(col), 3);
    col_attr->setDynamic();
    tracer_lines_->geometry->setAttribute("position", std::move(pos_attr));
    tracer_lines_->geometry->setAttribute("color", std::move(col_attr));
    tracer_lines_->geometry->boundingBox.reset();
    tracer_lines_->geometry->boundingSphere.reset();
    tracer_lines_->geometry->invalidateLayout();
    tracer_lines_->visible = has_tracers;
  }

  // 4) Dynamic flash light decays toward zero with the strongest active flash.
  if (flash_light_) {
    double best_intensity = 0.0;
    const DynamicFlashLight* best = nullptr;
    for (const DynamicFlashLight& f : flashes_) {
      const double t =
          std::clamp(f.age_s / std::max(1e-6, f.lifetime_s), 0.0, 1.0);
      const double decay = (1.0 - t) * (1.0 - t);
      const double intensity = f.peak_intensity * decay;
      if (intensity > best_intensity) {
        best_intensity = intensity;
        best = &f;
      }
    }
    if (best != nullptr && best_intensity > 1e-3) {
      flash_light_->position.set(best->position.x, best->position.y, best->position.z);
      flash_light_->color.setHex(best->color_hex);
      flash_light_->intensity = best_intensity;
      flash_light_->distance = best->distance_m;
      flash_light_->visible = true;
    } else {
      flash_light_->intensity = 0.0;
      flash_light_->visible = false;
    }
  }
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
