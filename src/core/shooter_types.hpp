// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace shooter {

using EntityId = std::uint64_t;
using Tick = std::uint32_t;

inline constexpr EntityId kInvalidEntityId = 0;
inline constexpr std::uint32_t kDefaultTickHz = 60;
inline constexpr double kFixedDt = 1.0 / static_cast<double>(kDefaultTickHz);
inline constexpr double kGravityMps2 = 9.80665;

struct Vec3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;

  [[nodiscard]] constexpr Vec3 operator+(const Vec3& o) const noexcept {
    return {x + o.x, y + o.y, z + o.z};
  }
  [[nodiscard]] constexpr Vec3 operator-(const Vec3& o) const noexcept {
    return {x - o.x, y - o.y, z - o.z};
  }
  [[nodiscard]] constexpr Vec3 operator-() const noexcept { return {-x, -y, -z}; }
  [[nodiscard]] constexpr Vec3 operator*(double s) const noexcept {
    return {x * s, y * s, z * s};
  }
  [[nodiscard]] constexpr Vec3 operator/(double s) const noexcept {
    const double inv = 1.0 / s;
    return {x * inv, y * inv, z * inv};
  }
  constexpr Vec3& operator+=(const Vec3& o) noexcept {
    x += o.x;
    y += o.y;
    z += o.z;
    return *this;
  }
  constexpr Vec3& operator-=(const Vec3& o) noexcept {
    x -= o.x;
    y -= o.y;
    z -= o.z;
    return *this;
  }
  constexpr Vec3& operator*=(double s) noexcept {
    x *= s;
    y *= s;
    z *= s;
    return *this;
  }

  [[nodiscard]] constexpr double operator[](int i) const noexcept {
    return i == 0 ? x : (i == 1 ? y : z);
  }
  [[nodiscard]] constexpr double& operator[](int i) noexcept {
    return i == 0 ? x : (i == 1 ? y : z);
  }
};

[[nodiscard]] constexpr Vec3 operator*(double s, const Vec3& v) noexcept {
  return v * s;
}

[[nodiscard]] constexpr double dot(const Vec3& a, const Vec3& b) noexcept {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

[[nodiscard]] constexpr Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
  return {
      a.y * b.z - a.z * b.y,
      a.z * b.x - a.x * b.z,
      a.x * b.y - a.y * b.x,
  };
}

[[nodiscard]] constexpr double lengthSq(const Vec3& v) noexcept { return dot(v, v); }

[[nodiscard]] inline double length(const Vec3& v) noexcept {
  return std::sqrt(lengthSq(v));
}

[[nodiscard]] inline double distance(const Vec3& a, const Vec3& b) noexcept {
  return length(a - b);
}

[[nodiscard]] inline Vec3 normalized(const Vec3& v, const Vec3& fallback = {0.0, 0.0, -1.0}) noexcept {
  const double len_sq = lengthSq(v);
  if (len_sq <= 1e-24) {
    return fallback;
  }
  return v * (1.0 / std::sqrt(len_sq));
}

[[nodiscard]] constexpr Vec3 lerp(const Vec3& a, const Vec3& b, double t) noexcept {
  return a + (b - a) * t;
}

/**
 * Right-handed Y-up look vector matching Progressive Engine Camera:
 * yaw = 0 looks along -Z, positive yaw turns left (+yaw around +Y),
 * positive pitch looks up (+Y).
 */
[[nodiscard]] inline Vec3 lookDirection(double yaw_rad, double pitch_rad) noexcept {
  const double cp = std::cos(pitch_rad);
  const double sp = std::sin(pitch_rad);
  const double sy = std::sin(yaw_rad);
  const double cy = std::cos(yaw_rad);
  return {-sy * cp, sp, -cy * cp};
}

struct Aabb3 {
  Vec3 min{
      std::numeric_limits<double>::infinity(),
      std::numeric_limits<double>::infinity(),
      std::numeric_limits<double>::infinity(),
  };
  Vec3 max{
      -std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity(),
  };

  constexpr void expand(const Vec3& p) noexcept {
    min.x = std::min(min.x, p.x);
    min.y = std::min(min.y, p.y);
    min.z = std::min(min.z, p.z);
    max.x = std::max(max.x, p.x);
    max.y = std::max(max.y, p.y);
    max.z = std::max(max.z, p.z);
  }

  constexpr void expand(const Aabb3& b) noexcept {
    expand(b.min);
    expand(b.max);
  }

  [[nodiscard]] constexpr bool valid() const noexcept {
    return min.x <= max.x && min.y <= max.y && min.z <= max.z;
  }

  [[nodiscard]] constexpr Vec3 centroid() const noexcept { return (min + max) * 0.5; }

  [[nodiscard]] constexpr Vec3 extent() const noexcept { return max - min; }

  [[nodiscard]] constexpr double surfaceArea() const noexcept {
    if (!valid()) return 0.0;
    const Vec3 e = extent();
    return 2.0 * (e.x * e.y + e.y * e.z + e.z * e.x);
  }

  [[nodiscard]] constexpr bool overlaps(const Aabb3& o) const noexcept {
    return min.x <= o.max.x && max.x >= o.min.x &&
           min.y <= o.max.y && max.y >= o.min.y &&
           min.z <= o.max.z && max.z >= o.min.z;
  }
};

struct Capsule3 {
  Vec3 a{};
  Vec3 b{};
  double radius = 0.1;
};

namespace CollisionLayer {
inline constexpr std::uint32_t kNone = 0u;
inline constexpr std::uint32_t kWorldStatic = 1u << 0;
inline constexpr std::uint32_t kPenetrableCover = 1u << 1;
inline constexpr std::uint32_t kDrivable = 1u << 2;
inline constexpr std::uint32_t kHitbox = 1u << 3;
inline constexpr std::uint32_t kProjectile = 1u << 4;
inline constexpr std::uint32_t kSoundOcclusion = 1u << 5;
inline constexpr std::uint32_t kTrigger = 1u << 6;
inline constexpr std::uint32_t kAll = 0xFFFFFFFFu;
}  // namespace CollisionLayer

/**
 * Surface identifier bridging shooter geometry to future pe_materials /
 * material-simulator constitutive profiles without duplicating material science.
 */
enum class MaterialSurfaceId : std::uint16_t {
  Generic = 0,
  Concrete = 1,
  BrickMasonry = 2,
  SteelRha = 3,
  WoodTimber = 4,
  GlassSodaLime = 5,
  SoilAsphalt = 6,
  ArmorCeramic = 7,
  SoftTissue = 8,
};

/**
 * Lightweight anatomical zone tag bridging server-side hitbox proxies to
 * body-simulator trauma and damage models.
 */
enum class HitZone : std::uint8_t {
  None = 0,
  Head = 1,
  Neck = 2,
  TorsoUpper = 3,
  TorsoLower = 4,
  UpperArmL = 5,
  UpperArmR = 6,
  ForearmL = 7,
  ForearmR = 8,
  ThighL = 9,
  ThighR = 10,
  ShinL = 11,
  ShinR = 12,
};

struct RayQuery {
  Vec3 origin{};
  Vec3 dir{0.0, 0.0, -1.0};  // Must be unit length.
  double t_min = 0.0;
  double t_max = 1000.0;
  std::uint32_t layer_mask = CollisionLayer::kAll;
  bool backface_cull = false;
};

struct RayHit {
  bool hit = false;
  double t = std::numeric_limits<double>::infinity();
  Vec3 point{};
  Vec3 normal{0.0, 1.0, 0.0};
  std::uint32_t tri_index = 0;
  EntityId object_id = kInvalidEntityId;
  std::uint32_t layer_mask = CollisionLayer::kNone;
  MaterialSurfaceId material = MaterialSurfaceId::Generic;
  HitZone hit_zone = HitZone::None;
  bool front_face = true;
};

namespace InputButton {
inline constexpr std::uint16_t kNone = 0u;
inline constexpr std::uint16_t kFire = 1u << 0;
inline constexpr std::uint16_t kAds = 1u << 1;
inline constexpr std::uint16_t kReload = 1u << 2;
inline constexpr std::uint16_t kJump = 1u << 3;
inline constexpr std::uint16_t kCrouch = 1u << 4;
inline constexpr std::uint16_t kSprint = 1u << 5;
inline constexpr std::uint16_t kThrowGrenade = 1u << 6;
inline constexpr std::uint16_t kSwitchPrimary = 1u << 7;
inline constexpr std::uint16_t kSwitchSecondary = 1u << 8;
inline constexpr std::uint16_t kToggleFireMode = 1u << 9;
}  // namespace InputButton

struct InputCmd {
  Tick tick = 0;
  std::uint32_t sequence = 0;
  float move_forward = 0.0f;  // [-1, 1]
  float move_right = 0.0f;    // [-1, 1]
  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;
  std::uint16_t buttons = InputButton::kNone;
  std::uint16_t client_rtt_ms = 0;
};

/**
 * Clean-room adapter interface to material-simulator / future pe_physics_mat.
 * Shooter invokes this at surface impact points instead of re-implementing
 * material databases or hydrocode ballistics.
 */
struct BallisticImpactQuery {
  std::uint16_t caliber_id = 0;
  double projectile_mass_kg = 0.004;
  double impact_speed_mps = 850.0;
  Vec3 incoming_dir{0.0, 0.0, -1.0};
  Vec3 surface_normal{0.0, 1.0, 0.0};
  MaterialSurfaceId surface_material = MaterialSurfaceId::Generic;
  double estimated_thickness_m = 0.15;
};

struct BallisticImpactOutcome {
  bool ricocheted = false;
  bool penetrated = false;
  double residual_speed_mps = 0.0;
  Vec3 outgoing_dir{0.0, 0.0, -1.0};
  double energy_deposited_j = 0.0;
};

class IImpactBallistics {
 public:
  virtual ~IImpactBallistics() = default;
  [[nodiscard]] virtual BallisticImpactOutcome evaluateImpact(
      const BallisticImpactQuery& query) const noexcept = 0;
};

enum class Stance : std::uint8_t {
  Standing = 0,
  Crouching = 1,
  Prone = 2,
};

struct HitboxCapsule {
  Capsule3 capsule{};
  HitZone zone = HitZone::TorsoUpper;
  double damage_multiplier = 1.0;
};

/**
 * Replaceable character proxy state bridging server-side MMO simulation
 * and future DirectEmbodimentController / skeleton from body-simulator.
 */
struct CharacterProxyState {
  EntityId entity_id = kInvalidEntityId;
  Vec3 position{};  // Ground-contact foot origin (Y-up).
  Vec3 velocity{};
  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;
  Stance stance = Stance::Standing;
  bool grounded = true;
  float health = 100.0f;
  float armor = 50.0f;
  bool alive = true;
  std::uint8_t team_id = 0;
};

class ICharacterProxy {
 public:
  virtual ~ICharacterProxy() = default;
  virtual void buildHitboxes(const CharacterProxyState& state,
                             std::vector<HitboxCapsule>& out_capsules) const = 0;
  [[nodiscard]] virtual Vec3 eyePosition(const CharacterProxyState& state) const noexcept = 0;
};

}  // namespace shooter
