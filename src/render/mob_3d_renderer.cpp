// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Step-16 3D Mob silhouettes, dynamic Lairs, ability projectiles, beams and
 * jumpable seismic shockwave rings.
 *
 * Everything here is built from plain `fs::Mesh` nodes (Lambert / Phong /
 * Basic additive and emissive materials) plus the shared
 * `fs::vfx::BeamArcPool` and `fs::vfx::ShockwaveRingPool`.  No `fs::Light` is
 * ever created or toggled from this renderer, so the WebGL 2 / OpenGL ES 3
 * uniform blocks and shader permutations never change at runtime.
 */
#include "render/mob_3d_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#endif

namespace shooter::render {

#if SH_HAS_PROGRESSIVE_ENGINE

namespace {

using MeshPtr = std::shared_ptr<fs::Mesh>;
using GroupPtr = std::shared_ptr<fs::Group>;
using MaterialPtr = std::shared_ptr<fs::Material>;
using GeometryPtr = std::shared_ptr<fs::BufferGeometry>;
using ObjectPtr = std::shared_ptr<fs::Object3D>;

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;
constexpr double kTwoPi = 2.0 * kPi;

/// Corpses stay on the floor for 3.5 s, then their rig is pruned.
constexpr double kDeathPruneAgeS = 3.5;

/// Highest count of pooled lair nests / debris / globs / pools that may exist.
constexpr std::size_t kMaxSeismicRings = 16u;

// --- Mob kind palette -------------------------------------------------------

[[nodiscard]] const char* rigTag(gameplay::MobKind kind) noexcept {
  switch (kind) {
    case gameplay::MobKind::Phantom:
      return "phantom";
    case gameplay::MobKind::Kinetic:
      return "kinetic";
    case gameplay::MobKind::PsyWeaver:
      return "psy_weaver";
    case gameplay::MobKind::VoltPack:
      return "volt_pack";
    case gameplay::MobKind::AcidHusk:
      return "acid_husk";
    case gameplay::MobKind::AegisBreacher:
      return "aegis_breacher";
    case gameplay::MobKind::GravBehemoth:
      return "grav_behemoth";
  }
  return "unknown";
}

/// Authored silhouette height per kind (metres), used to normalise per-instance scale.
[[nodiscard]] double rigBaseHeight(gameplay::MobKind kind) noexcept {
  switch (kind) {
    case gameplay::MobKind::Phantom:
      return 1.95;
    case gameplay::MobKind::Kinetic:
      return 1.75;
    case gameplay::MobKind::PsyWeaver:
      return 1.90;
    case gameplay::MobKind::VoltPack:
      return 0.95;
    case gameplay::MobKind::AcidHusk:
      return 1.85;
    case gameplay::MobKind::AegisBreacher:
      return 1.92;
    case gameplay::MobKind::GravBehemoth:
      return 2.85;
  }
  return 1.80;
}

/// Signature weakpoint / eye colour per kind (also reused by the HUD-less nest cores).
[[nodiscard]] std::uint32_t rigGlowHex(gameplay::MobKind kind) noexcept {
  switch (kind) {
    case gameplay::MobKind::Phantom:
      return 0xd8fbffu;  // cyan-white eyes
    case gameplay::MobKind::Kinetic:
      return 0xa855f7u;  // violet central eye
    case gameplay::MobKind::PsyWeaver:
      return 0xe879f9u;  // magenta psionic crown
    case gameplay::MobKind::VoltPack:
      return 0x38bdf8u;  // electric-blue Tesla spikes
    case gameplay::MobKind::AcidHusk:
      return 0x4ade80u;  // neon-green spore sacs
    case gameplay::MobKind::AegisBreacher:
      return 0x67e8f9u;  // cyan visor slit
    case gameplay::MobKind::GravBehemoth:
      return 0xffb020u;  // amber-cyan shoulder cores
  }
  return 0x22d3eeu;
}

[[nodiscard]] std::uint32_t dimHex(std::uint32_t hex, double factor) noexcept {
  const double f = std::clamp(factor, 0.0, 1.0);
  const std::uint32_t r = (hex >> 16) & 0xffu;
  const std::uint32_t g = (hex >> 8) & 0xffu;
  const std::uint32_t b = hex & 0xffu;
  const auto shade = [f](std::uint32_t c) {
    return static_cast<std::uint32_t>(std::clamp(static_cast<double>(c) * f, 0.0, 255.0));
  };
  return (shade(r) << 16) | (shade(g) << 8) | shade(b);
}

// --- Small math helpers -----------------------------------------------------

[[nodiscard]] bool finiteVec(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] double smoothStep01(double t) noexcept {
  const double x = std::clamp(t, 0.0, 1.0);
  return x * x * (3.0 - 2.0 * x);
}

[[nodiscard]] double pulseWave(double now_s, double rate, double phase) noexcept {
  return 0.5 + 0.5 * std::sin(now_s * rate + phase);
}

[[nodiscard]] std::uint32_t nextArcSeed(std::uint32_t seed) noexcept {
  return seed * 1664525u + 1013904223u;
}

// --- Material factories -----------------------------------------------------

[[nodiscard]] MaterialPtr lambertMat(std::uint32_t hex,
                                        const std::string& name,
                                        bool transparent = false,
                                        double opacity = 1.0) {
  return fs::lambert({
      .color = fs::Color(hex),
      .transparent = transparent,
      .opacity = opacity,
      .name = name,
  });
}

[[nodiscard]] MaterialPtr phongMat(std::uint32_t hex,
                                      std::uint32_t specular_hex,
                                      double shininess,
                                      const std::string& name,
                                      bool transparent = false,
                                      double opacity = 1.0,
                                      bool flat_shaded = false) {
  return fs::phong({
      .color = fs::Color(hex),
      .transparent = transparent,
      .opacity = opacity,
      .flatShading = flat_shaded,
      .specular = fs::Color(specular_hex),
      .shininess = shininess,
      .name = name,
  });
}

/// Additive, fog-free, depth-write-free emissive glow used for eyes, cores and auras.
[[nodiscard]] MaterialPtr glowMat(std::uint32_t hex,
                                      const std::string& name,
                                      double opacity,
                                      double emissive_intensity = 1.6) {
  return fs::basic({
      .color = fs::Color(hex),
      .transparent = true,
      .opacity = opacity,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(hex),
      .emissiveIntensity = emissive_intensity,
      .name = name,
  });
}

// --- Geometry factories (transforms baked in, pivots stay local) ------------

[[nodiscard]] GeometryPtr boxG(double w,
                                   double h,
                                   double d,
                                   double x,
                                   double y,
                                   double z,
                                   double rx = 0.0,
                                   double ry = 0.0,
                                   double rz = 0.0) {
  auto geo = fs::boxGeometry(w, h, d);
  if (rx != 0.0) {
    geo->rotateX(rx);
  }
  if (ry != 0.0) {
    geo->rotateY(ry);
  }
  if (rz != 0.0) {
    geo->rotateZ(rz);
  }
  geo->translate(x, y, z);
  geo->computeBoundingSphere();
  return geo;
}

[[nodiscard]] GeometryPtr sphereG(double r,
                                      double x,
                                      double y,
                                      double z,
                                      double sx = 1.0,
                                      double sy = 1.0,
                                      double sz = 1.0,
                                      int width_segments = 14,
                                      int height_segments = 10) {
  auto geo = fs::sphereGeometry(r, width_segments, height_segments);
  geo->scale(sx, sy, sz);
  geo->translate(x, y, z);
  geo->computeBoundingSphere();
  return geo;
}

[[nodiscard]] GeometryPtr icosaG(double r,
                                     double x,
                                     double y,
                                     double z,
                                     double sx = 1.0,
                                     double sy = 1.0,
                                     double sz = 1.0,
                                     int detail = 0) {
  auto geo = fs::icosahedronGeometry(r, detail);
  geo->scale(sx, sy, sz);
  geo->translate(x, y, z);
  geo->computeBoundingSphere();
  return geo;
}

[[nodiscard]] GeometryPtr coneG(double r,
                                    double h,
                                    double x,
                                    double y,
                                    double z,
                                    double rx = 0.0,
                                    double ry = 0.0,
                                    double rz = 0.0,
                                    int segments = 12) {
  auto geo = fs::coneGeometry(r, h, segments, 1, false);
  if (rx != 0.0) {
    geo->rotateX(rx);
  }
  if (ry != 0.0) {
    geo->rotateY(ry);
  }
  if (rz != 0.0) {
    geo->rotateZ(rz);
  }
  geo->translate(x, y, z);
  geo->computeBoundingSphere();
  return geo;
}

[[nodiscard]] GeometryPtr cylG(double radius_top,
                                   double radius_bottom,
                                   double h,
                                   double x,
                                   double y,
                                   double z,
                                   double rx = 0.0,
                                   double rz = 0.0,
                                   int segments = 12) {
  auto geo = fs::cylinderGeometry(radius_top, radius_bottom, h, segments, 1, false);
  if (rx != 0.0) {
    geo->rotateX(rx);
  }
  if (rz != 0.0) {
    geo->rotateZ(rz);
  }
  geo->translate(x, y, z);
  geo->computeBoundingSphere();
  return geo;
}

[[nodiscard]] GeometryPtr torusG(double r,
                                     double tube,
                                     double x,
                                     double y,
                                     double z,
                                     bool horizontal = true,
                                     int radial_segments = 8,
                                     int tubular_segments = 28) {
  auto geo = fs::torusGeometry(r, tube, radial_segments, tubular_segments);
  if (horizontal) {
    geo->rotateX(kHalfPi);
  }
  geo->translate(x, y, z);
  geo->computeBoundingSphere();
  return geo;
}

MeshPtr addMesh(const ObjectPtr& parent,
                                  const GeometryPtr& geometry,
                                  const MaterialPtr& material,
                                  const std::string& name,
                                  bool cast_shadow = true) {
  auto mesh = fs::make<fs::Mesh>(geometry, material);
  mesh->name = name;
  mesh->castShadow = cast_shadow;
  mesh->receiveShadow = false;
  mesh->frustumCulled = false;
  if (parent) {
    parent->add(mesh);
  }
  return mesh;
}

/// Raw-reference overload for callers that already own the parent by reference.
MeshPtr addMesh(fs::Object3D& parent,
                const GeometryPtr& geometry,
                const MaterialPtr& material,
                const std::string& name,
                bool cast_shadow = true) {
  auto mesh = fs::make<fs::Mesh>(geometry, material);
  mesh->name = name;
  mesh->castShadow = cast_shadow;
  mesh->receiveShadow = false;
  mesh->frustumCulled = false;
  parent.add(mesh);
  return mesh;
}

/// Appends an extra glowing lobe to an existing glow cluster (shared material).
MeshPtr addGlowLobe(const MeshPtr& cluster,
                                      const GeometryPtr& geometry,
                                      const std::string& name) {
  if (!cluster) {
    return nullptr;
  }
  auto mesh = fs::make<fs::Mesh>(geometry, cluster->material);
  mesh->name = name;
  mesh->castShadow = false;
  mesh->receiveShadow = false;
  mesh->frustumCulled = false;
  cluster->add(mesh);
  return mesh;
}

MeshPtr addAuraLobe(const MeshPtr& cluster,
                                      const GeometryPtr& geometry,
                                      const std::string& name) {
  return addGlowLobe(cluster, geometry, name);
}

void tintEmissiveRecursive(fs::Object3D& obj, double r, double g, double b) {
  if (obj.isMesh()) {
    if (auto* mesh = dynamic_cast<fs::Mesh*>(&obj); mesh != nullptr && mesh->material) {
      mesh->material->emissive.setRGB(r, g, b);
    }
  }
  for (const auto& child : obj.children) {
    if (child) {
      tintEmissiveRecursive(*child, r, g, b);
    }
  }
}

// --- Authoring scratch ------------------------------------------------------

struct RigParts {
  GroupPtr root;
  GroupPtr body;
  GroupPtr limb_l;
  GroupPtr limb_r;
  MeshPtr weakpoint;
  MeshPtr aura;
  std::vector<MaterialPtr> cloak;
};

// ---------------------------------------------------------------------------
// Phantom: sleek dark hunched stalker, twin scythe forearms, cyan-white eyes,
// whole silhouette translucent so it only reads through Thermal / flashlight.
// ---------------------------------------------------------------------------
void buildPhantomRig(RigParts& p) {
  const auto mat_shroud = lambertMat(0x0c1119u, "phantom_shroud_cloak", true, 1.0);
  const auto mat_plate = lambertMat(0x131a25u, "phantom_hood_cloak", true, 1.0);
  const auto mat_scythe = phongMat(0x1d2635u, 0x9fb4d6u, 52.0, "phantom_scythe_cloak", true,
                                   1.0, true);
  p.cloak.push_back(mat_shroud);
  p.cloak.push_back(mat_plate);
  p.cloak.push_back(mat_scythe);

  // Hunched torso, rear hump, long flared shroud and swept-back hood.
  addMesh(p.body, sphereG(0.33, 0.0, 1.12, 0.03, 0.88, 1.18, 0.94), mat_shroud, "phantom_torso");
  addMesh(p.body, sphereG(0.30, 0.0, 1.34, 0.18, 1.02, 0.82, 1.02), mat_plate, "phantom_hump");
  addMesh(p.body, coneG(0.47, 1.38, 0.0, 0.68, 0.02, 0.0, 0.0, 0.0, 14), mat_shroud,
          "phantom_shroud_skirt");
  addMesh(p.body, coneG(0.22, 0.46, 0.0, 1.56, -0.03, 0.24), mat_plate, "phantom_hood");
  addMesh(p.body, boxG(0.20, 0.15, 0.11, 0.0, 1.55, -0.17, -0.18), mat_plate, "phantom_face_mask");

  // Back-swept spine ridge: razor silhouette from every angle.
  for (int i = 0; i < 4; ++i) {
    const double t = static_cast<double>(i);
    addMesh(p.body,
            coneG(0.055, 0.26 - 0.03 * t, 0.0, 1.28 + 0.09 * t, 0.26 + 0.035 * t, -0.55),
            mat_scythe,
            "phantom_spine_" + std::to_string(i));
  }

  // Twin scythe forearms: authored around the shoulder pivot the sync drives.
  p.limb_l->position.set(0.31, 1.34, 0.02);
  p.limb_r->position.set(-0.31, 1.34, 0.02);
  for (int side = 0; side < 2; ++side) {
    const GroupPtr& limb = (side == 0) ? p.limb_l : p.limb_r;
    const double s = (side == 0) ? 1.0 : -1.0;
    addMesh(limb, boxG(0.075, 0.085, 0.46, 0.02 * s, -0.14, -0.22, -0.42), mat_scythe,
            "phantom_scythe_upper");
    addMesh(limb, coneG(0.062, 0.78, 0.05 * s, -0.34, -0.60, -kHalfPi + 0.10, 0.0, 0.0, 10),
            mat_scythe, "phantom_scythe_blade");
    addMesh(limb, coneG(0.030, 0.30, 0.02 * s, -0.24, -0.20, -kHalfPi + 0.55, 0.0, 0.0, 8),
            mat_scythe, "phantom_scythe_hook");
  }

  // Glowing cyan-white eye pair (weakpoint cluster, pivoting about the eye line).
  const auto eye_mat = glowMat(0xd8fbffu, "phantom_eye_glow", 1.0, 2.4);
  p.weakpoint = addMesh(p.body, sphereG(0.048, 0.0, 0.0, 0.0), eye_mat, "phantom_eye_l");
  p.weakpoint->position.set(0.072, 1.60, -0.20);
  addGlowLobe(p.weakpoint, sphereG(0.048, -0.144, 0.0, 0.0), "phantom_eye_r");
  addGlowLobe(p.weakpoint, torusG(0.070, 0.010, 0.0, 0.0, -0.03, false, 6, 18), "phantom_eye_halo_l");
  addGlowLobe(p.weakpoint, torusG(0.070, 0.010, -0.144, 0.0, -0.03, false, 6, 18),
              "phantom_eye_halo_r");

  // Low cold wisp ring dragged along the floor.
  p.aura = addMesh(p.body, torusG(0.44, 0.018, 0.0, 0.0, 0.0), glowMat(0x22d3eeu,
                                                                       "phantom_wisp_aura", 0.20, 0.9),
                   "phantom_wisp_aura", false);
  p.aura->position.set(0.0, 0.07, 0.0);
}

// ---------------------------------------------------------------------------
// Kinetic: levitating faceted dark crystal core + 3 orbiting concrete shards +
// glowing violet central eye.
// ---------------------------------------------------------------------------
void buildKineticRig(RigParts& p) {
  const auto mat_crystal = phongMat(0x18202eu, 0xa855f7u, 68.0, "kinetic_faceted_core", false, 1.0,
                                    true);
  const auto mat_shard = phongMat(0x6f7885u, 0xd6dde6u, 20.0, "kinetic_concrete_shard", false, 1.0,
                                  true);
  const auto mat_band = phongMat(0x2a3444u, 0x93a4bd, 44.0, "kinetic_core_band", false, 1.0, true);

  addMesh(p.body, icosaG(0.31, 0.0, 1.32, 0.0, 0.92, 1.34, 0.92, 1), mat_crystal,
          "kinetic_faceted_core");
  addMesh(p.body, torusG(0.40, 0.022, 0.0, 1.32, 0.0), mat_band, "kinetic_core_band_a");
  addMesh(p.body, torusG(0.30, 0.018, 0.0, 1.32, 0.0), mat_band, "kinetic_core_band_b");

  // Two shards orbit on their own limb pivots; the third rides the `aura` slot.
  // Each shard is authored about the origin, so the sync's orbit radius is exact.
  p.limb_l->position.set(0.66, 1.32, 0.0);
  p.limb_r->position.set(-0.33, 1.32, 0.57);
  addMesh(p.limb_l, boxG(0.34, 0.22, 0.17, 0.0, 0.0, 0.0, 0.42, 0.72, 0.28), mat_shard,
          "kinetic_shard_a");
  addMesh(p.limb_r, boxG(0.27, 0.26, 0.19, 0.0, 0.0, 0.0, -0.36, 0.94, -0.44), mat_shard,
          "kinetic_shard_b");
  p.aura = addMesh(p.body, boxG(0.32, 0.17, 0.22, 0.0, 0.0, 0.0, 0.86, 0.34, 0.18), mat_shard,
                   "kinetic_shard_c");
  p.aura->position.set(-0.33, 1.32, -0.57);

  // Glowing violet central eye.
  const auto eye_mat = glowMat(0xa855f7u, "kinetic_central_eye", 1.0, 2.6);
  p.weakpoint = addMesh(p.body, sphereG(0.135, 0.0, 0.0, 0.0), eye_mat, "kinetic_central_eye");
  p.weakpoint->position.set(0.0, 1.34, -0.31);
  addGlowLobe(p.weakpoint, torusG(0.19, 0.018, 0.0, 0.0, 0.02, false, 6, 22), "kinetic_eye_iris");
  addGlowLobe(p.weakpoint, sphereG(0.060, 0.0, 0.0, -0.05), "kinetic_eye_pupil");
}

// ---------------------------------------------------------------------------
// PsyWeaver: tall gaunt dark-robed caster, elongated channeling arms, oversized
// glowing magenta psionic crown and a pulsing psychic ring.
// ---------------------------------------------------------------------------
void buildPsyWeaverRig(RigParts& p) {
  const auto mat_robe = lambertMat(0x140e1cu, "psy_weaver_robe");
  const auto mat_trim = phongMat(0x2c1e3cu, 0xe879f9u, 38.0, "psy_weaver_trim", false, 1.0, true);

  addMesh(p.body, coneG(0.40, 1.46, 0.0, 0.76, 0.0, 0.0, 0.0, 0.0, 14), mat_robe,
          "psy_weaver_robe_skirt");
  addMesh(p.body, boxG(0.34, 0.42, 0.24, 0.0, 1.32, 0.0), mat_robe, "psy_weaver_torso");
  addMesh(p.body, boxG(0.66, 0.10, 0.22, 0.0, 1.52, 0.0), mat_trim, "psy_weaver_shoulder_bar");
  addMesh(p.body, coneG(0.10, 0.26, 0.33, 1.56, 0.0, 0.0, 0.0, -0.35), mat_trim,
          "psy_weaver_pauldron_l");
  addMesh(p.body, coneG(0.10, 0.26, -0.33, 1.56, 0.0, 0.0, 0.0, 0.35), mat_trim,
          "psy_weaver_pauldron_r");
  // Tattered ribbon banners for a gaunt, unmistakable caster silhouette.
  for (int i = 0; i < 4; ++i) {
    const double a = kTwoPi * static_cast<double>(i) / 4.0;
    addMesh(p.body, boxG(0.05, 0.72, 0.02, std::cos(a) * 0.30, 0.86, std::sin(a) * 0.30, 0.0, a, 0.0),
            mat_robe, "psy_weaver_banner_" + std::to_string(i));
  }

  // Elongated channeling arms, authored around the shoulder pivots.
  p.limb_l->position.set(0.29, 1.46, 0.0);
  p.limb_r->position.set(-0.29, 1.46, 0.0);
  for (int side = 0; side < 2; ++side) {
    const GroupPtr& limb = (side == 0) ? p.limb_l : p.limb_r;
    const double s = (side == 0) ? 1.0 : -1.0;
    addMesh(limb, boxG(0.075, 0.075, 0.80, 0.03 * s, 0.06, -0.36, 0.22), mat_robe,
            "psy_weaver_arm_upper");
    addMesh(limb, sphereG(0.078, 0.05 * s, 0.20, -0.74), mat_trim, "psy_weaver_hand");
    for (int f = 0; f < 3; ++f) {
      addMesh(limb,
              coneG(0.018, 0.18, 0.05 * s + (static_cast<double>(f) - 1.0) * 0.045, 0.20, -0.86,
                    -kHalfPi + 0.2),
              mat_trim, "psy_weaver_finger_" + std::to_string(side) + "_" + std::to_string(f));
    }
  }

  // Oversized psionic crown / head (cluster pivots about the head centre).
  const auto crown_mat = glowMat(0xe879f9u, "psy_weaver_psionic_crown", 1.0, 2.4);
  p.weakpoint = addMesh(p.body, sphereG(0.165, 0.0, 0.0, 0.0), crown_mat, "psy_weaver_crown_head");
  p.weakpoint->position.set(0.0, 1.74, -0.02);
  addGlowLobe(p.weakpoint, torusG(0.215, 0.020, 0.0, 0.03, 0.0), "psy_weaver_crown_band");
  for (int i = 0; i < 5; ++i) {
    const double a = -0.9 + 0.45 * static_cast<double>(i);
    addGlowLobe(p.weakpoint,
                coneG(0.035, 0.34 - 0.03 * std::abs(static_cast<double>(i) - 2.0), std::sin(a) * 0.17,
                      0.26, std::cos(a) * 0.17, std::cos(a) * 0.35, 0.0, -std::sin(a) * 0.35, 6),
                "psy_weaver_crown_spike_" + std::to_string(i));
  }

  // Pulsing psychic suppression ring (positioned by the sync each frame).
  p.aura = addMesh(p.body, torusG(0.60, 0.028, 0.0, 0.0, 0.0, true, 6, 30),
                   glowMat(0xe879f9u, "psy_weaver_psychic_ring", 0.55, 1.8),
                   "psy_weaver_psychic_ring", false);
  p.aura->position.set(0.0, 1.18, 0.0);
  addAuraLobe(p.aura, torusG(0.44, 0.016, 0.0, 0.0, 0.0, true, 6, 24), "psy_weaver_psychic_ring_inner");
}

// ---------------------------------------------------------------------------
// VoltPack: low quadruped cyber-hound chassis, four animated legs and glowing
// electric-blue dorsal Tesla spikes.
// ---------------------------------------------------------------------------
void buildVoltPackRig(RigParts& p) {
  const auto mat_chassis = phongMat(0x1a2430u, 0x7dd3fc, 56.0, "volt_pack_chassis", false, 1.0, true);
  const auto mat_plate = phongMat(0x2b3746u, 0xa9c6e8, 40.0, "volt_pack_armor_plate", false, 1.0,
                                  true);

  // Elongated horizontal torso and hound head.
  addMesh(p.body, boxG(0.30, 0.24, 0.68, 0.0, 0.60, 0.0), mat_chassis, "volt_pack_chassis");
  addMesh(p.body, boxG(0.26, 0.14, 0.50, 0.0, 0.74, 0.02), mat_plate, "volt_pack_dorsal_plate");
  addMesh(p.body, boxG(0.16, 0.15, 0.26, 0.0, 0.66, -0.44, 0.12), mat_chassis, "volt_pack_head");
  addMesh(p.body, boxG(0.13, 0.07, 0.16, 0.0, 0.56, -0.55), mat_plate, "volt_pack_jaw");
  addMesh(p.body, coneG(0.045, 0.20, 0.07, 0.70, -0.40, -kHalfPi), mat_plate, "volt_pack_ear_l");
  addMesh(p.body, coneG(0.045, 0.20, -0.07, 0.70, -0.40, -kHalfPi), mat_plate, "volt_pack_ear_r");
  addMesh(p.body, boxG(0.06, 0.06, 0.34, 0.0, 0.68, 0.48, -0.25), mat_plate, "volt_pack_tail");

  // Four articulated legs: front pair on `limb_l`, rear pair on `limb_r`.
  p.limb_l->position.set(0.17, 0.52, -0.24);
  p.limb_r->position.set(0.17, 0.52, 0.22);
  for (int side = 0; side < 2; ++side) {
    const GroupPtr& limb = (side == 0) ? p.limb_l : p.limb_r;
    for (int leg = 0; leg < 2; ++leg) {
      const double s = (leg == 0) ? 1.0 : -1.0;
      addMesh(limb, boxG(0.055, 0.34, 0.055, 0.055 * s, -0.17, 0.0, 0.0, 0.0, 0.18 * s), mat_chassis,
              "volt_pack_leg_upper");
      addMesh(limb, boxG(0.065, 0.24, 0.065, 0.055 * s + 0.03 * s, -0.40, -0.02, 0.32, 0.0, 0.0),
              mat_plate, "volt_pack_leg_lower");
      addMesh(limb, boxG(0.11, 0.05, 0.19, 0.055 * s, -0.53, -0.05), mat_plate, "volt_pack_paw");
    }
  }

  // Dorsal Tesla spike row (weakpoint cluster, pulsing upward off the back).
  const auto spike_mat = glowMat(0x38bdf8u, "volt_pack_tesla_spikes", 1.0, 2.6);
  p.weakpoint = addMesh(p.body, coneG(0.055, 0.32, 0.0, 0.14, 0.0, 0.0, 0.0, 0.0, 8), spike_mat,
                        "volt_pack_tesla_spike_0");
  p.weakpoint->position.set(0.0, 0.74, -0.10);
  addGlowLobe(p.weakpoint, coneG(0.048, 0.28, 0.0, 0.06, 0.16, 0.0, 0.0, 0.0, 8),
              "volt_pack_tesla_spike_1");
  addGlowLobe(p.weakpoint, coneG(0.040, 0.24, 0.0, 0.04, 0.32, 0.0, 0.0, 0.0, 8),
              "volt_pack_tesla_spike_2");
  addGlowLobe(p.weakpoint, coneG(0.032, 0.19, 0.0, 0.02, 0.46, 0.0, 0.0, 0.0, 8),
              "volt_pack_tesla_spike_3");
  addGlowLobe(p.weakpoint, sphereG(0.075, 0.0, 0.0, 0.0), "volt_pack_tesla_base");

  // Low EMP aura ring hugging the deck.
  p.aura = addMesh(p.body, torusG(0.42, 0.020, 0.0, 0.0, 0.0, true, 6, 26),
                   glowMat(0x38bdf8u, "volt_pack_emp_aura", 0.30, 1.4), "volt_pack_emp_aura", false);
  p.aura->position.set(0.0, 0.05, 0.0);
}

// ---------------------------------------------------------------------------
// AcidHusk: heavy hunched toxic brute with bulbous neon-green dorsal and chest
// spore sacs plus a toxic mist aura ring.
// ---------------------------------------------------------------------------
void buildAcidHuskRig(RigParts& p) {
  const auto mat_hide = lambertMat(0x1c2614u, "acid_husk_hide");
  const auto mat_bone = phongMat(0x3c4a26u, 0x9fbf6a, 24.0, "acid_husk_bone_plate", false, 1.0, true);

  addMesh(p.body, sphereG(0.44, 0.0, 1.10, 0.0, 1.00, 1.06, 0.94), mat_hide, "acid_husk_torso");
  addMesh(p.body, sphereG(0.36, 0.0, 1.42, 0.14, 1.06, 0.86, 0.96), mat_hide, "acid_husk_hump");
  addMesh(p.body, boxG(0.24, 0.18, 0.16, 0.0, 1.48, 0.30, -0.22), mat_bone, "acid_husk_spine_plate");
  addMesh(p.body, sphereG(0.19, 0.0, 1.38, -0.36, 0.95, 0.90, 1.0), mat_hide, "acid_husk_head");
  addMesh(p.body, boxG(0.20, 0.09, 0.20, 0.0, 1.26, -0.40), mat_bone, "acid_husk_jaw");
  addMesh(p.body, boxG(0.56, 0.14, 0.40, 0.0, 1.34, 0.02, 0.12), mat_bone, "acid_husk_shoulder_plate");
  // Squat, splayed legs.
  addMesh(p.body, boxG(0.19, 0.52, 0.20, 0.24, 0.32, 0.0, 0.0, 0.0, 0.12), mat_hide,
          "acid_husk_leg_l");
  addMesh(p.body, boxG(0.19, 0.52, 0.20, -0.24, 0.32, 0.0, 0.0, 0.0, -0.12), mat_hide,
          "acid_husk_leg_r");

  // Thick clawed arms, authored around the shoulder pivots.
  p.limb_l->position.set(0.44, 1.34, 0.0);
  p.limb_r->position.set(-0.44, 1.30, 0.0);
  for (int side = 0; side < 2; ++side) {
    const GroupPtr& limb = (side == 0) ? p.limb_l : p.limb_r;
    const double s = (side == 0) ? 1.0 : -1.0;
    addMesh(limb, boxG(0.17, 0.50, 0.17, 0.03 * s, -0.26, 0.0, 0.0, 0.0, 0.10 * s), mat_hide,
            "acid_husk_arm_upper");
    addMesh(limb, boxG(0.20, 0.44, 0.20, 0.06 * s, -0.68, -0.05, 0.22, 0.0, 0.0),
            (side == 0) ? mat_bone : mat_hide, "acid_husk_arm_lower");
    addMesh(limb, sphereG(0.13, 0.08 * s, -0.90, -0.08), mat_hide, "acid_husk_fist");
    for (int f = 0; f < 3; ++f) {
      addMesh(limb,
              coneG(0.028, 0.17, 0.08 * s + (static_cast<double>(f) - 1.0) * 0.06, -0.96, -0.16,
                    -kHalfPi + 0.35),
              mat_bone, "acid_husk_claw_" + std::to_string(side) + "_" + std::to_string(f));
    }
  }

  // Bulbous neon-green spore sacs (weakpoint cluster, swelling about the hump).
  const auto sac_mat = glowMat(0x4ade80u, "acid_husk_spore_sacs", 0.92, 1.9);
  p.weakpoint = addMesh(p.body, sphereG(0.175, 0.0, 0.22, 0.0), sac_mat, "acid_husk_sac_dorsal");
  p.weakpoint->position.set(0.0, 1.38, 0.16);
  addGlowLobe(p.weakpoint, sphereG(0.140, 0.17, -0.10, 0.26), "acid_husk_sac_back_l");
  addGlowLobe(p.weakpoint, sphereG(0.140, -0.17, -0.10, 0.26), "acid_husk_sac_back_r");
  addGlowLobe(p.weakpoint, sphereG(0.125, 0.0, -0.24, -0.32), "acid_husk_sac_chest");
  addGlowLobe(p.weakpoint, sphereG(0.095, 0.0, -0.40, -0.14), "acid_husk_sac_belly");

  // Toxic mist aura ring.
  p.aura = addMesh(p.body, torusG(0.68, 0.062, 0.0, 0.0, 0.0, true, 7, 30),
                   glowMat(0x4ade80u, "acid_husk_toxic_mist", 0.24, 1.2), "acid_husk_toxic_mist",
                   false);
  p.aura->position.set(0.0, 0.42, 0.0);
}

// ---------------------------------------------------------------------------
// AegisBreacher: heavy dark-armored tactical silhouette behind a wide front
// ballistic shield at -Z with a cyan visor slit and a strobing top lamp bar.
// ---------------------------------------------------------------------------
void buildAegisBreacherRig(RigParts& p) {
  const auto mat_armor = phongMat(0x2b323cu, 0xa8b6c8u, 46.0, "aegis_breacher_armor", false, 1.0,
                                  true);
  const auto mat_plate = phongMat(0x1d2430u, 0x8ea0b6u, 30.0, "aegis_breacher_plate", false, 1.0,
                                  true);
  const auto mat_steel = phongMat(0x39424eu, 0xcfd9e6u, 72.0, "aegis_breacher_shield_steel", false,
                                  1.0, true);

  addMesh(p.body, boxG(0.44, 0.48, 0.28, 0.0, 1.26, 0.0), mat_armor, "aegis_breacher_torso");
  addMesh(p.body, boxG(0.52, 0.14, 0.34, 0.0, 1.48, 0.0), mat_plate, "aegis_breacher_shoulder_rig");
  addMesh(p.body, boxG(0.30, 0.20, 0.24, 0.0, 1.60, 0.24), mat_plate, "aegis_breacher_backpack");
  addMesh(p.body, boxG(0.24, 0.22, 0.26, 0.0, 1.62, 0.0), mat_armor, "aegis_breacher_helmet");
  addMesh(p.body, boxG(0.30, 0.08, 0.30, 0.0, 1.74, 0.0), mat_plate, "aegis_breacher_helmet_crown");
  addMesh(p.body, boxG(0.36, 0.22, 0.30, 0.0, 0.98, 0.0), mat_armor, "aegis_breacher_pelvis");
  addMesh(p.body, boxG(0.16, 0.52, 0.18, 0.15, 0.46, 0.0), mat_armor, "aegis_breacher_leg_l");
  addMesh(p.body, boxG(0.16, 0.52, 0.18, -0.15, 0.46, 0.0), mat_armor, "aegis_breacher_leg_r");
  addMesh(p.body, boxG(0.19, 0.09, 0.28, 0.15, 0.16, -0.03), mat_plate, "aegis_breacher_boot_l");
  addMesh(p.body, boxG(0.19, 0.09, 0.28, -0.15, 0.16, -0.03), mat_plate, "aegis_breacher_boot_r");

  // Arms braced forward into the shield.
  p.limb_l->position.set(0.31, 1.42, 0.0);
  p.limb_r->position.set(-0.31, 1.42, 0.0);
  for (int side = 0; side < 2; ++side) {
    const GroupPtr& limb = (side == 0) ? p.limb_l : p.limb_r;
    const double s = (side == 0) ? 1.0 : -1.0;
    addMesh(limb, boxG(0.14, 0.20, 0.34, 0.0, -0.10, -0.16, 0.30), mat_armor,
            "aegis_breacher_arm_upper");
    addMesh(limb, boxG(0.13, 0.13, 0.40, 0.02 * s, -0.24, -0.42, 0.10), mat_plate,
            "aegis_breacher_arm_fore");
    addMesh(limb, boxG(0.15, 0.15, 0.14, 0.03 * s, -0.26, -0.62), mat_armor,
            "aegis_breacher_glove");
  }

  // Wide front ballistic shield sitting at -Z (the arena facing axis).
  p.aura = addMesh(p.body, boxG(0.62, 0.88, 0.055, 0.0, 1.06, -0.46, 0.06), mat_steel,
                   "aegis_breacher_ballistic_shield");
  addMesh(p.aura, boxG(0.16, 0.80, 0.05, 0.36, 0.0, 0.02, 0.0, 0.0, -0.18), mat_plate,
          "aegis_breacher_shield_wing_l");
  addMesh(p.aura, boxG(0.16, 0.80, 0.05, -0.36, 0.0, 0.02, 0.0, 0.0, 0.18), mat_plate,
          "aegis_breacher_shield_wing_r");
  addMesh(p.aura, boxG(0.42, 0.11, 0.07, 0.0, 0.30, -0.01), mat_plate,
          "aegis_breacher_shield_brow");

  // Cyan narrow visor slit (weakpoint), authored about the visor line.
  const auto visor_mat = glowMat(0x67e8f9u, "aegis_breacher_visor_slit", 1.0, 2.6);
  p.weakpoint = addMesh(p.body, boxG(0.20, 0.028, 0.03, 0.0, 0.0, 0.0), visor_mat,
                        "aegis_breacher_visor_slit");
  p.weakpoint->position.set(0.0, 1.64, -0.135);
  addGlowLobe(p.weakpoint, boxG(0.055, 0.05, 0.02, 0.09, 0.0, 0.0), "aegis_breacher_visor_glint_l");
  addGlowLobe(p.weakpoint, boxG(0.055, 0.05, 0.02, -0.09, 0.0, 0.0), "aegis_breacher_visor_glint_r");

  // Bright strobe lamp bar across the top of the shield: its own material so the
  // visor slit never flickers with it.
  const auto strobe_mat = glowMat(0xffffffu, "aegis_breacher_strobe_glow", 0.9, 3.0);
  auto strobe = fs::make<fs::Mesh>(boxG(0.42, 0.05, 0.04, 0.0, 0.0, 0.0), strobe_mat);
  strobe->name = "aegis_breacher_strobe_bar";
  strobe->position.set(0.0, 1.86, -0.44);
  strobe->castShadow = false;
  strobe->receiveShadow = false;
  strobe->frustumCulled = false;
  p.body->add(strobe);
}

// ---------------------------------------------------------------------------
// GravBehemoth: towering apex boss, wide armored shoulders, massive piston arms,
// two bright shoulder energy cores and a floating gravitational halo.
// ---------------------------------------------------------------------------
void buildGravBehemothRig(RigParts& p) {
  const auto mat_hull = phongMat(0x2a3140u, 0xbfd0e6u, 52.0, "grav_behemoth_hull", false, 1.0, true);
  const auto mat_armor = phongMat(0x3a4353u, 0xdce8f7u, 38.0, "grav_behemoth_armor", false, 1.0,
                                  true);
  const auto mat_piston = phongMat(0x59636fu, 0xe6eef8u, 96.0, "grav_behemoth_piston_steel", false,
                                   1.0, true);

  addMesh(p.body, boxG(0.50, 0.36, 0.38, 0.0, 1.34, 0.0), mat_armor, "grav_behemoth_pelvis");
  addMesh(p.body, boxG(0.24, 0.66, 0.28, 0.26, 0.74, 0.0, 0.0, 0.0, 0.05), mat_hull,
          "grav_behemoth_leg_l");
  addMesh(p.body, boxG(0.24, 0.66, 0.28, -0.26, 0.74, 0.0, 0.0, 0.0, -0.05), mat_hull,
          "grav_behemoth_leg_r");
  addMesh(p.body, boxG(0.30, 0.16, 0.44, 0.26, 0.34, -0.04), mat_armor, "grav_behemoth_foot_l");
  addMesh(p.body, boxG(0.30, 0.16, 0.44, -0.26, 0.34, -0.04), mat_armor, "grav_behemoth_foot_r");
  addMesh(p.body, boxG(0.62, 0.58, 0.42, 0.0, 1.98, 0.0), mat_hull, "grav_behemoth_torso");
  addMesh(p.body, boxG(0.48, 0.20, 0.30, 0.0, 2.10, -0.20), mat_armor, "grav_behemoth_chest_plate");
  addMesh(p.body, boxG(0.36, 0.28, 0.36, 0.56, 2.36, 0.0, 0.0, 0.0, 0.10), mat_armor,
          "grav_behemoth_shoulder_l");
  addMesh(p.body, boxG(0.36, 0.28, 0.36, -0.56, 2.36, 0.0, 0.0, 0.0, -0.10), mat_armor,
          "grav_behemoth_shoulder_r");
  addMesh(p.body, boxG(0.22, 0.18, 0.22, 0.0, 2.42, 0.0), mat_piston, "grav_behemoth_neck");
  addMesh(p.body, boxG(0.26, 0.22, 0.30, 0.0, 2.60, -0.02, 0.10), mat_hull, "grav_behemoth_head");
  addMesh(p.body, boxG(0.10, 0.06, 0.20, 0.0, 2.72, -0.16), mat_armor, "grav_behemoth_brow");

  // Massive piston arms, authored around the shoulder pivots.
  p.limb_l->position.set(0.64, 2.30, 0.0);
  p.limb_r->position.set(-0.64, 2.30, 0.0);
  for (int side = 0; side < 2; ++side) {
    const GroupPtr& limb = (side == 0) ? p.limb_l : p.limb_r;
    const double s = (side == 0) ? 1.0 : -1.0;
    addMesh(limb, cylG(0.115, 0.13, 0.54, 0.02 * s, -0.28, 0.0, 0.0, 0.0, 12), mat_piston,
            "grav_behemoth_piston_upper");
    addMesh(limb, cylG(0.135, 0.115, 0.46, 0.06 * s, -0.76, -0.03, 0.0, 0.0, 12), mat_armor,
            "grav_behemoth_piston_lower");
    addMesh(limb, boxG(0.26, 0.28, 0.28, 0.09 * s, -1.06, -0.05), mat_hull, "grav_behemoth_fist");
    for (int k = 0; k < 3; ++k) {
      addMesh(limb,
              coneG(0.042, 0.16, 0.09 * s + (static_cast<double>(k) - 1.0) * 0.08, -1.18, -0.12,
                    -kHalfPi + 0.1),
              mat_piston, "grav_behemoth_knuckle_" + std::to_string(side) + "_" + std::to_string(k));
    }
  }

  // Twin shoulder energy cores (weakpoint cluster pivoting between the shoulders).
  const auto core_mat = glowMat(0xffb020u, "grav_behemoth_energy_cores", 1.0, 3.0);
  p.weakpoint = addMesh(p.body, sphereG(0.145, 0.50, 0.0, -0.04), core_mat,
                        "grav_behemoth_core_l");
  p.weakpoint->position.set(0.0, 2.50, 0.0);
  addGlowLobe(p.weakpoint, sphereG(0.145, -0.50, 0.0, -0.04), "grav_behemoth_core_r");
  addGlowLobe(p.weakpoint, torusG(0.20, 0.024, 0.50, 0.0, -0.04, false, 6, 22),
              "grav_behemoth_core_ring_l");
  addGlowLobe(p.weakpoint, torusG(0.20, 0.024, -0.50, 0.0, -0.04, false, 6, 22),
              "grav_behemoth_core_ring_r");
  addGlowLobe(p.weakpoint, sphereG(0.06, 0.50, 0.0, -0.14), "grav_behemoth_core_cyan_pip_l");
  addGlowLobe(p.weakpoint, sphereG(0.06, -0.50, 0.0, -0.14), "grav_behemoth_core_cyan_pip_r");

  // Floating gravitational halo (positioned by the sync above the head).
  p.aura = addMesh(p.body, torusG(0.98, 0.042, 0.0, 0.0, 0.0, true, 8, 34),
                   glowMat(0x7dd3fcu, "grav_behemoth_grav_halo", 0.62, 2.0),
                   "grav_behemoth_grav_halo", false);
  p.aura->position.set(0.0, 3.06, 0.0);
  addAuraLobe(p.aura, torusG(0.74, 0.020, 0.0, 0.10, 0.0, true, 6, 28),
              "grav_behemoth_grav_halo_inner");
  addAuraLobe(p.aura, sphereG(0.055, 0.98, 0.0, 0.0), "grav_behemoth_halo_node_a");
  addAuraLobe(p.aura, sphereG(0.055, -0.98, 0.0, 0.0), "grav_behemoth_halo_node_b");
  addAuraLobe(p.aura, sphereG(0.055, 0.0, 0.0, 0.98), "grav_behemoth_halo_node_c");
  addAuraLobe(p.aura, sphereG(0.055, 0.0, 0.0, -0.98), "grav_behemoth_halo_node_d");
}
void populateLairNest(fs::Group& grp, gameplay::MobKind primary, gameplay::MobKind secondary) {
  grp.clear();

  const std::uint32_t core_hex = rigGlowHex(primary);
  const std::uint32_t mix_hex = rigGlowHex(secondary);

  const auto mat_mound = lambertMat(0x231a2bu, "mob_lair_mound");
  const auto mat_rib = phongMat(0x3a2b4au, mix_hex, 28.0, "mob_lair_jagged_rib", false, 1.0, true);
  const auto mat_core = glowMat(core_hex, "mob_lair_crystal_core", 0.95, 2.2);
  const auto mat_vein = glowMat(dimHex(mix_hex, 0.7), "mob_lair_crystal_vein", 0.55, 1.4);

  addMesh(grp, sphereG(1.55, 0.0, 0.10, 0.0, 1.0, 0.62, 1.0, 18, 12), mat_mound, "mob_lair_mound");

  const auto core = addMesh(grp, icosaG(0.62, 0.0, 1.05, 0.0, 0.85, 1.30, 0.85, 1), mat_core,
                            "mob_lair_crystal_core");
  addGlowLobe(core, torusG(0.72, 0.035, 0.0, 0.0, 0.0, true, 6, 26), "mob_lair_core_ring");
  addGlowLobe(core, sphereG(0.20, 0.0, 0.62, 0.0), "mob_lair_core_tip");

  auto ribs = fs::make<fs::Group>();
  ribs->name = "mob_lair_jagged_ribs";
  grp.add(ribs);
  for (int i = 0; i < 9; ++i) {
    const double a = kTwoPi * static_cast<double>(i) / 9.0;
    const double tilt = 0.42 + 0.16 * std::sin(a * 3.0);
    addMesh(ribs,
            coneG(0.10, 0.95 + 0.30 * std::cos(a * 2.0), std::sin(a) * 0.95, 0.52,
                  std::cos(a) * 0.95, std::cos(a) * tilt, 0.0, -std::sin(a) * tilt, 6),
            mat_rib,
            "mob_lair_rib_" + std::to_string(i));
  }

  auto tendrils = fs::make<fs::Group>();
  tendrils->name = "mob_lair_tendrils";
  grp.add(tendrils);
  for (int i = 0; i < 7; ++i) {
    const double a = kTwoPi * static_cast<double>(i) / 7.0 + 0.3;
    addMesh(tendrils,
            cylG(0.022, 0.055, 1.15, std::sin(a) * 1.05, 0.44, std::cos(a) * 1.05,
                 std::cos(a) * 0.55, 0.0, 6),
            mat_vein,
            "mob_lair_tendril_" + std::to_string(i));
  }
}

[[nodiscard]] std::uint32_t lairCoreHex(gameplay::MobKind primary) noexcept {
  return rigGlowHex(primary);
}

}  // namespace

// ---------------------------------------------------------------------------
// Mob3DRenderer
// ---------------------------------------------------------------------------

void Mob3DRenderer::init(const std::shared_ptr<fs::Scene>& scene) {
  if (!scene) {
    return;
  }
  // Idempotent: re-initialising against the very same scene keeps every pooled
  // rig, nest and VFX buffers alive (the arena builder calls this on each path).
  if (root_ && scene_ == scene) {
    return;
  }
  if (root_) {
    root_->removeFromParent();
    root_.reset();
  }
  scene_ = scene;
  mob_rigs_.clear();
  lair_groups_.clear();
  lair_glb_refs_.clear();
  debris_meshes_.clear();
  acid_glob_meshes_.clear();
  acid_pool_meshes_.clear();

  root_ = fs::make<fs::Group>();
  root_->name = "step16_mob_lairs_root";
  root_->frustumCulled = false;
  root_->userData["last_wave_id"] = 0.0;
  scene->add(root_);

  beam_pool_.init(scene, 512u);
  shockwave_pool_.init(scene, kMaxSeismicRings);
}

void Mob3DRenderer::clear() {
  for (auto& entry : mob_rigs_) {
    if (entry.second.root) {
      entry.second.root->removeFromParent();
    }
  }
  mob_rigs_.clear();
  for (auto& group : lair_groups_) {
    if (group) {
      group->removeFromParent();
    }
  }
  lair_groups_.clear();
  lair_glb_refs_.clear();
  for (auto& mesh : debris_meshes_) {
    if (mesh) {
      mesh->removeFromParent();
    }
  }
  debris_meshes_.clear();
  for (auto& mesh : acid_glob_meshes_) {
    if (mesh) {
      mesh->removeFromParent();
    }
  }
  acid_glob_meshes_.clear();
  for (auto& mesh : acid_pool_meshes_) {
    if (mesh) {
      mesh->removeFromParent();
    }
  }
  acid_pool_meshes_.clear();

  if (root_) {
    root_->clear();
    root_->removeFromParent();
    root_.reset();
  }
  beam_pool_.beginFrame();
  beam_pool_.commit();
  shockwave_pool_.clear();
  scene_.reset();
}

void Mob3DRenderer::spawnShockwaveRing(const Vec3& center,
                                       double end_radius_m,
                                       std::uint32_t color_hex,
                                       double duration_s) {
  if (!shockwave_pool_.isInitialized() || !finiteVec(center)) {
    return;
  }
  fs::vfx::ShockwaveRingDesc desc{};
  desc.center.set(center.x, center.y + 0.06, center.z);
  desc.start_radius_m = 0.62;
  desc.end_radius_m = (std::isfinite(end_radius_m) && end_radius_m > 1.0) ? end_radius_m : 1.0;
  desc.thickness_m = 0.45;
  desc.duration_s =
      (std::isfinite(duration_s) && duration_s > 0.05) ? std::min(duration_s, 6.0) : 1.1;
  desc.color_hex = color_hex;
  shockwave_pool_.spawn(desc);
}

bool Mob3DRenderer::registerMobGlbBytes(gameplay::MobKind kind,
                                        const fs::Bytes& glb_bytes,
                                        std::string* why) {
  if (glb_bytes.empty()) {
    if (why != nullptr) {
      *why = "empty mob GLB payload";
    }
    return false;
  }
  fs::gltf::HierarchyModel model;
  if (!fs::gltf::parseGlbHierarchy(glb_bytes, model, why)) {
    return false;
  }
  auto maker = [](const fs::MaterialParams& plain,
                  const fs::gltf::Material& gm) -> fs::MaterialPtr {
    fs::MaterialParams p = plain;
    p.shininess = std::clamp((1.0 - gm.roughness) * 110.0, 10.0, 120.0);
    return fs::phong(p);
  };
  fs::gltf::BuiltHierarchy built = fs::gltf::buildHierarchy(model, maker);
  if (!built.root) {
    if (why != nullptr) {
      *why = "buildHierarchy returned null root for mob GLB";
    }
    return false;
  }
  glb_templates_[static_cast<std::uint8_t>(kind)] = std::move(built);
  return true;
}

std::size_t Mob3DRenderer::loadMobModelsFromDir(const std::string& mobs_dir) {
  if (mobs_dir.empty()) {
    return 0u;
  }
  namespace fs_path = std::filesystem;
  std::error_code ec;
  if (!fs_path::exists(mobs_dir, ec)) {
    return 0u;
  }
  struct MobFileSpec {
    gameplay::MobKind kind;
    const char* filename;
  };
  static constexpr MobFileSpec kMobFiles[] = {
      {gameplay::MobKind::Phantom, "phantom.glb"},
      {gameplay::MobKind::Kinetic, "kinetic.glb"},
      {gameplay::MobKind::PsyWeaver, "psy_weaver.glb"},
      {gameplay::MobKind::VoltPack, "volt_pack.glb"},
      {gameplay::MobKind::AcidHusk, "acid_husk.glb"},
      {gameplay::MobKind::AegisBreacher, "aegis_breacher.glb"},
      {gameplay::MobKind::GravBehemoth, "grav_behemoth.glb"},
  };
  std::size_t loaded = 0u;
  for (const auto& spec : kMobFiles) {
    const fs_path::path p = fs_path::path(mobs_dir) / spec.filename;
    if (!fs_path::is_regular_file(p, ec)) {
      continue;
    }
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) {
      continue;
    }
    const auto sz = in.tellg();
    if (sz <= 0) {
      continue;
    }
    fs::Bytes bytes(static_cast<std::size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), sz)) {
      continue;
    }
    if (registerMobGlbBytes(spec.kind, bytes, nullptr)) {
      ++loaded;
    }
  }
  const fs_path::path lair_path = fs_path::path(mobs_dir) / "anomaly_lair.glb";
  if (fs_path::is_regular_file(lair_path, ec)) {
    std::ifstream in(lair_path, std::ios::binary | std::ios::ate);
    if (in) {
      const auto sz = in.tellg();
      if (sz > 0) {
        fs::Bytes bytes(static_cast<std::size_t>(sz));
        in.seekg(0, std::ios::beg);
        if (in.read(reinterpret_cast<char*>(bytes.data()), sz) &&
            registerLairGlbBytes(bytes, nullptr)) {
          ++loaded;
        }
      }
    }
  }
  return loaded;
}

bool Mob3DRenderer::hasMobGlb(gameplay::MobKind kind) const noexcept {
  return glb_templates_.find(static_cast<std::uint8_t>(kind)) != glb_templates_.end();
}

bool Mob3DRenderer::registerLairGlbBytes(const fs::Bytes& glb_bytes,
                                         std::string* why) {
  if (glb_bytes.empty()) {
    if (why != nullptr) {
      *why = "empty lair GLB payload";
    }
    return false;
  }
  fs::gltf::HierarchyModel model;
  if (!fs::gltf::parseGlbHierarchy(glb_bytes, model, why)) {
    return false;
  }
  auto maker = [](const fs::MaterialParams& plain,
                  const fs::gltf::Material& gm) -> fs::MaterialPtr {
    fs::MaterialParams p = plain;
    p.shininess = std::clamp((1.0 - gm.roughness) * 110.0, 10.0, 120.0);
    return fs::phong(p);
  };
  fs::gltf::BuiltHierarchy built = fs::gltf::buildHierarchy(model, maker);
  if (!built.root) {
    if (why != nullptr) {
      *why = "buildHierarchy returned null root for lair GLB";
    }
    return false;
  }
  lair_glb_template_ = std::move(built);
  return true;
}

bool Mob3DRenderer::hasLairGlb() const noexcept {
  return lair_glb_template_.root != nullptr;
}

Mob3DRenderer::MobVisualRig Mob3DRenderer::buildMobRig(gameplay::MobKind kind) {
  const auto glb_it = glb_templates_.find(static_cast<std::uint8_t>(kind));
  if (glb_it != glb_templates_.end() && glb_it->second.root) {
    fs::gltf::BuiltHierarchy cloned = fs::gltf::cloneHierarchy(
        glb_it->second, [](const std::string&) { return true; });
    if (cloned.root) {
      MobVisualRig rig{};
      rig.kind = kind;
      rig.uses_glb = true;
      rig.root = fs::make<fs::Group>();
      rig.root->name = std::string("mob_rig_") + rigTag(kind);
      rig.root->rotation.order(fs::Euler::YXZ);
      rig.root->frustumCulled = false;
      rig.root->userData["kind"] = static_cast<double>(static_cast<int>(kind));
      rig.root->userData["base_height_m"] = rigBaseHeight(kind);
      rig.root->userData["uses_glb"] = 1.0;

      rig.body = fs::make<fs::Group>();
      rig.body->name = "mob_body";
      rig.body->rotation.order(fs::Euler::YXZ);
      rig.body->add(cloned.root);
      rig.root->add(rig.body);

      if (auto it = cloned.nodes.find("limb_l"); it != cloned.nodes.end() && it->second) {
        rig.limb_l = it->second;
      } else {
        rig.limb_l = fs::make<fs::Group>();
        rig.limb_l->name = "mob_limb_l";
        rig.body->add(rig.limb_l);
      }
      if (auto it = cloned.nodes.find("limb_r"); it != cloned.nodes.end() && it->second) {
        rig.limb_r = it->second;
      } else {
        rig.limb_r = fs::make<fs::Group>();
        rig.limb_r->name = "mob_limb_r";
        rig.body->add(rig.limb_r);
      }
      if (auto it = cloned.nodes.find("weakpoint_glow"); it != cloned.nodes.end() && it->second) {
        rig.glb_weakpoint_group = it->second;
      }
      if (auto it = cloned.nodes.find("grav_halo"); it != cloned.nodes.end() && it->second) {
        rig.glb_halo_group = it->second;
        rig.glb_halo_base_y = rig.glb_halo_group->position.y;
      }
      if (auto it = cloned.nodes.find("orbit_shard_c"); it != cloned.nodes.end() && it->second) {
        rig.glb_shard3_group = it->second;
      }
      if (auto it = cloned.nodes.find("leg_rl"); it != cloned.nodes.end() && it->second) {
        rig.glb_leg_rl = it->second;
      }
      if (auto it = cloned.nodes.find("leg_rr"); it != cloned.nodes.end() && it->second) {
        rig.glb_leg_rr = it->second;
      }

      // Snapshot every cloned GLB material's authored emissive baseline so live
      // hit-flash and boss-phase shifts never zero out baked emissive maps.
      // Iterative stack traversal avoids GCC 14 -std=c++26 generic-lambda ICE.
      struct WalkFrame {
        const fs::Object3D* obj = nullptr;
        bool in_wp = false;
        bool in_halo = false;
      };
      const fs::Object3D* wp_ptr = rig.glb_weakpoint_group.get();
      const fs::Object3D* halo_ptr = rig.glb_halo_group.get();
      std::vector<WalkFrame> stack;
      stack.push_back(WalkFrame{cloned.root.get(), false, false});
      while (!stack.empty()) {
        const WalkFrame cur = stack.back();
        stack.pop_back();
        if (cur.obj == nullptr) {
          continue;
        }
        const bool next_wp = cur.in_wp || (cur.obj == wp_ptr);
        const bool next_halo = cur.in_halo || (cur.obj == halo_ptr);
        if (cur.obj->isMesh()) {
          if (const auto* mesh = dynamic_cast<const fs::Mesh*>(cur.obj);
              mesh != nullptr && mesh->material) {
            const fs::Material* raw = mesh->material.get();
            bool seen = false;
            for (auto& existing : rig.glb_materials) {
              if (existing.material.get() == raw) {
                existing.is_weakpoint = existing.is_weakpoint || next_wp;
                existing.is_halo = existing.is_halo || next_halo;
                seen = true;
                break;
              }
            }
            if (!seen) {
              MobVisualRig::GlbMaterialSlot slot{};
              slot.material = mesh->material;
              slot.base_r = mesh->material->emissive.r;
              slot.base_g = mesh->material->emissive.g;
              slot.base_b = mesh->material->emissive.b;
              slot.base_intensity = mesh->material->emissiveIntensity;
              slot.is_weakpoint = next_wp;
              slot.is_halo = next_halo;
              rig.glb_materials.push_back(std::move(slot));
            }
          }
        }
        for (const auto& child : cur.obj->children) {
          if (child) {
            stack.push_back(WalkFrame{child.get(), next_wp, next_halo});
          }
        }
      }

      // Register Phantom GLB shroud/skeleton materials into cloak_materials so
      // optical cloak alpha and F9 FLIR thermal reveal behave identically to
      // procedural rigs while keeping glowing cyan eyes/core bright.
      if (kind == gameplay::MobKind::Phantom) {
        for (const auto& slot : rig.glb_materials) {
          if (!slot.material || slot.is_weakpoint) {
            continue;
          }
          const std::string& mn = slot.material->name;
          if (mn.find("glow") != std::string::npos || mn.find("aura") != std::string::npos) {
            continue;
          }
          if (mn.rfind("phantom_", 0) != 0) {
            slot.material->name = "phantom_" + mn;
          }
          slot.material->transparent = true;
          rig.cloak_materials.push_back(slot.material);
        }
        auto aura_mat = glowMat(0x22d3eeu, "phantom_phase_aura_mat", 0.20, 1.1);
        rig.shield_or_aura = fs::make<fs::Mesh>(
            torusG(0.48, 0.025, 0.0, 0.0, 0.0, true, 6, 26), aura_mat);
        rig.shield_or_aura->name = "phantom_phase_aura";
        rig.shield_or_aura->frustumCulled = false;
        rig.body->add(rig.shield_or_aura);
      } else if (kind == gameplay::MobKind::AcidHusk) {
        auto aura_mat = glowMat(0x4ade80u, "acid_husk_toxic_aura_mat", 0.24, 1.0);
        rig.shield_or_aura = fs::make<fs::Mesh>(
            torusG(0.76, 0.045, 0.0, 0.0, 0.0, true, 8, 22), aura_mat);
        rig.shield_or_aura->name = "acid_husk_toxic_aura";
        rig.shield_or_aura->frustumCulled = false;
        rig.body->add(rig.shield_or_aura);
      } else if (kind == gameplay::MobKind::VoltPack) {
        auto aura_mat = glowMat(0x38bdf8u, "volt_pack_emp_aura_mat", 0.24, 1.2);
        rig.shield_or_aura = fs::make<fs::Mesh>(
            torusG(0.46, 0.022, 0.0, 0.0, 0.0, true, 6, 26), aura_mat);
        rig.shield_or_aura->name = "volt_pack_emp_aura";
        rig.shield_or_aura->frustumCulled = false;
        rig.body->add(rig.shield_or_aura);
      }
      return rig;
    }
  }

  RigParts parts{};
  parts.root = fs::make<fs::Group>();
  parts.root->name = std::string("mob_rig_") + rigTag(kind);
  parts.root->rotation.order(fs::Euler::YXZ);
  parts.root->frustumCulled = false;
  parts.body = fs::make<fs::Group>();
  parts.body->name = "mob_body";
  parts.body->rotation.order(fs::Euler::YXZ);
  parts.limb_l = fs::make<fs::Group>();
  parts.limb_l->name = "mob_limb_l";
  parts.limb_r = fs::make<fs::Group>();
  parts.limb_r->name = "mob_limb_r";
  parts.root->add(parts.body);
  parts.body->add(parts.limb_l, parts.limb_r);

  switch (kind) {
    case gameplay::MobKind::Phantom:
      buildPhantomRig(parts);
      break;
    case gameplay::MobKind::Kinetic:
      buildKineticRig(parts);
      break;
    case gameplay::MobKind::PsyWeaver:
      buildPsyWeaverRig(parts);
      break;
    case gameplay::MobKind::VoltPack:
      buildVoltPackRig(parts);
      break;
    case gameplay::MobKind::AcidHusk:
      buildAcidHuskRig(parts);
      break;
    case gameplay::MobKind::AegisBreacher:
      buildAegisBreacherRig(parts);
      break;
    case gameplay::MobKind::GravBehemoth:
      buildGravBehemothRig(parts);
      break;
  }

  parts.root->userData["kind"] = static_cast<double>(static_cast<int>(kind));
  parts.root->userData["base_height_m"] = rigBaseHeight(kind);

  MobVisualRig rig{};
  rig.kind = kind;
  rig.root = parts.root;
  rig.body = parts.body;
  rig.limb_l = parts.limb_l;
  rig.limb_r = parts.limb_r;
  rig.weakpoint_glow = parts.weakpoint;
  rig.shield_or_aura = parts.aura;
  rig.cloak_materials = std::move(parts.cloak);
  return rig;
}

void Mob3DRenderer::sync(const gameplay::MobsAndLairsSystem& sys,
                         bool thermal_active,
                         double elapsed_s,
                         double dt_s) {
  if (!root_) {
    return;
  }
  const double now = std::isfinite(elapsed_s) ? elapsed_s : 0.0;
  const double dt = std::isfinite(dt_s) ? std::clamp(dt_s, 0.0, 0.1) : kFixedDt;
  const double blend = (dt > 0.0) ? std::clamp(dt * 10.0, 0.0, 1.0) : 1.0;

  // -------------------------------------------------------------------------
  // 1) Mob silhouettes: create rigs on demand, animate, then prune.
  // -------------------------------------------------------------------------
  std::vector<std::uint32_t> live_ids;
  std::vector<std::uint32_t> expired_ids;
  const auto& mobs = sys.mobs();
  live_ids.reserve(mobs.size());

  for (const gameplay::MobInstance& mob : mobs) {
    if (mob.mob_id == 0u) {
      continue;
    }
    live_ids.push_back(mob.mob_id);

    auto it = mob_rigs_.find(mob.mob_id);
    if (it == mob_rigs_.end()) {
      if (!mob.alive) {
        continue;  // never build a rig for a mob that died before it was drawn
      }
      MobVisualRig fresh = buildMobRig(mob.kind);
      if (!fresh.root) {
        continue;
      }
      fresh.root->name = std::string("mob_rig_") + rigTag(mob.kind) + "_" +
                         std::to_string(mob.mob_id);
      root_->add(fresh.root);
      it = mob_rigs_.emplace(mob.mob_id, std::move(fresh)).first;
    } else if (it->second.kind != mob.kind || it->second.uses_glb != hasMobGlb(mob.kind)) {
      // Rebuild when kind mismatches or when an async-fetched GLB model arrives.
      if (it->second.root) {
        it->second.root->removeFromParent();
      }
      MobVisualRig rebuilt = buildMobRig(mob.kind);
      if (!rebuilt.root) {
        mob_rigs_.erase(it);
        continue;
      }
      rebuilt.root->name = std::string("mob_rig_") + rigTag(mob.kind) + "_" +
                           std::to_string(mob.mob_id);
      root_->add(rebuilt.root);
      it->second = std::move(rebuilt);
    }

    MobVisualRig& rig = it->second;
    if (!rig.root) {
      continue;
    }

    const Vec3 pos = finiteVec(mob.position) ? mob.position : Vec3{};
    const double yaw = std::isfinite(mob.yaw_rad) ? mob.yaw_rad : 0.0;
    const double phase = std::isfinite(mob.anim_phase_rad) ? mob.anim_phase_rad : now * 4.0;
    const bool dead = !mob.alive;
    const double death_age = std::isfinite(mob.death_age_s) ? std::clamp(mob.death_age_s, 0.0, 9.0)
                                                            : 0.0;
    const double stagger = (std::isfinite(mob.stagger_remaining_s) && mob.stagger_remaining_s > 0.0)
                               ? std::clamp(mob.stagger_remaining_s / 0.45, 0.0, 1.0)
                               : ((mob.state == gameplay::MobBehaviorState::Staggered) ? 1.0 : 0.0);
    const bool channeling = (mob.state == gameplay::MobBehaviorState::ChannelAbility);
    const bool attacking = (mob.state == gameplay::MobBehaviorState::Attack);
    const double flash = std::isfinite(mob.hit_flash_s) ? std::clamp(mob.hit_flash_s / 0.18, 0.0, 1.0)
                                                        : 0.0;
    const double authored_h = (std::isfinite(mob.height_m) && mob.height_m > 0.2) ? mob.height_m : 1.8;
    const double rig_scale = std::clamp(authored_h / rigBaseHeight(mob.kind), 0.72, 1.45);

    rig.root->position.set(pos.x, pos.y, pos.z);
    rig.root->scale.set(rig_scale, rig_scale, rig_scale);
    rig.root->visible = true;

    // Hit flash tints every body material; for sculpted GLB rigs we blend
    // additively over each material's authored emissive baseline so baked glow
    // maps (eyes, acid veins, cores, halo) stay bright when `flash == 0`.
    const double flash_r = flash * 0.95;
    const double flash_g = flash * 0.22;
    const double flash_b = flash * 0.12;
    if (rig.uses_glb) {
      for (const auto& slot : rig.glb_materials) {
        if (!slot.material) {
          continue;
        }
        slot.material->emissive.setRGB(
            std::min(2.5, slot.base_r + flash_r),
            std::min(2.5, slot.base_g + flash_g),
            std::min(2.5, slot.base_b + flash_b));
        slot.material->emissiveIntensity = slot.base_intensity + flash * 0.85;
      }
    } else {
      for (const auto& child : rig.body->children) {
        if (!child || child == rig.weakpoint_glow || child == rig.shield_or_aura) {
          continue;
        }
        tintEmissiveRecursive(*child, flash_r, flash_g, flash_b);
      }
    }

    switch (mob.kind) {
      case gameplay::MobKind::Phantom: {
        const double sway = std::sin(phase);
        if (rig.uses_glb) {
          rig.body->position.set(0.0, 0.028 + 0.024 * std::sin(now * 2.1 + phase * 0.35), 0.0);
          rig.body->rotation.set(0.06 + 0.035 * std::sin(now * 1.1), 0.025 * std::sin(now * 0.7),
                                 0.03 * std::sin(now * 1.3));
          // Preserve glTF shoulder & hip pivots on sculpted Phantom rig.
          const double lunge = attacking ? -0.48 : 0.0;
          rig.limb_l->rotation.set(lunge + sway * 0.34, 0.08, 0.06);
          rig.limb_r->rotation.set(lunge - sway * 0.34, -0.08, -0.06);
          if (rig.glb_leg_rl) {
            rig.glb_leg_rl->rotation.set(-sway * 0.32, 0.0, 0.0);
          }
          if (rig.glb_leg_rr) {
            rig.glb_leg_rr->rotation.set(sway * 0.32, 0.0, 0.0);
          }
        } else {
          rig.body->position.set(0.0, 0.035 + 0.030 * std::sin(now * 2.1 + phase * 0.35), 0.0);
          rig.body->rotation.set(0.22 + 0.04 * std::sin(now * 1.1), 0.02 * std::sin(now * 0.7),
                                 0.035 * std::sin(now * 1.3));
          rig.limb_l->rotation.set(-0.55 + sway * 0.42, 0.14, 0.10);
          rig.limb_r->rotation.set(-0.55 - sway * 0.42, -0.14, -0.10);
          rig.limb_l->position.set(0.31 + 0.03 * sway, 1.34, 0.02);
          rig.limb_r->position.set(-0.31 - 0.03 * sway, 1.34, 0.02);
        }

        // Cloak opacity tracks `cloak_alpha`; Thermal forces a hot, near-solid FLIR body.
        for (const auto& material : rig.cloak_materials) {
          if (!material) {
            continue;
          }
          double opacity = thermal_active
                               ? 0.96
                               : std::clamp(material->opacity + (std::clamp(mob.cloak_alpha, 0.12, 1.0) -
                                                                 material->opacity) *
                                                                    blend,
                                            0.12, 1.0);
          material->opacity = opacity;
          if (thermal_active) {
            material->emissive.setHex(0xffaa22u);
            material->emissiveIntensity = 1.9;
          } else if (!rig.uses_glb) {
            material->emissive.setRGB(flash_r, flash_g, flash_b);
            material->emissiveIntensity = 1.0;
          }
        }

        const double eye_pulse = 0.85 + 0.35 * pulseWave(now, 4.4, phase);
        if (rig.uses_glb && rig.glb_weakpoint_group) {
          const double cs = 0.94 + 0.12 * eye_pulse;
          rig.glb_weakpoint_group->scale.set(cs, cs, cs);
          for (const auto& slot : rig.glb_materials) {
            if (slot.material && slot.is_weakpoint) {
              if (thermal_active) {
                slot.material->emissive.setHex(0xffaa22u);
                slot.material->emissiveIntensity = 2.4 + 1.2 * eye_pulse;
              } else {
                slot.material->emissive.setRGB(
                    std::max(0.18, slot.base_r),
                    std::max(0.85, slot.base_g),
                    std::max(0.98, slot.base_b));
                slot.material->emissiveIntensity =
                    std::max(1.8, slot.base_intensity) * (0.90 + 0.55 * eye_pulse) + flash * 0.7;
              }
            }
          }
        }
        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          rig.weakpoint_glow->material->color.setHex(thermal_active ? 0xffd9a0u : 0xd8fbffu);
          rig.weakpoint_glow->material->emissive.setHex(thermal_active ? 0xffaa22u : 0xd8fbffu);
          rig.weakpoint_glow->material->opacity = thermal_active ? 1.0 : (0.55 + 0.45 * eye_pulse);
          rig.weakpoint_glow->material->emissiveIntensity = 2.0 + 1.6 * eye_pulse;
          rig.weakpoint_glow->position.set(0.072, 1.60, -0.20);
        }
        if (rig.shield_or_aura && rig.shield_or_aura->material) {
          rig.shield_or_aura->material->color.setHex(0x22d3eeu);
          rig.shield_or_aura->material->emissive.setHex(0x22d3eeu);
          rig.shield_or_aura->material->opacity = thermal_active ? 0.10 : (0.16 + 0.10 * eye_pulse);
          rig.shield_or_aura->position.set(0.0, 0.07, 0.0);
          rig.shield_or_aura->scale.set(1.0 + 0.10 * eye_pulse, 1.0, 1.0 + 0.10 * eye_pulse);
          rig.shield_or_aura->rotation.set(0.0, now * 1.1, 0.0);
        }
        break;
      }
      case gameplay::MobKind::Kinetic: {
        // Levitating core: slow bob; procedural shell spins, sculpted GLB keeps
        // its cyclops eye locked forward while its gyroscope rings and 3 concrete
        // shards swirl around it and pull in tight when charging a throw.
        const double hover = 0.10 * std::sin(now * 1.7) + 0.04 * std::sin(now * 3.3);
        rig.body->position.set(0.0, hover, 0.0);
        if (rig.uses_glb) {
          rig.body->rotation.set(0.06 * std::sin(now * 1.1), 0.10 * std::sin(now * 0.7),
                                 0.05 * std::cos(now * 0.9));
        } else {
          rig.body->rotation.set(0.05 * std::sin(now * 0.9), now * (channeling ? 3.1 : 0.85), 0.0);
        }

        // Three shards orbit; they pull in tight while charging a throw.
        const double orbit_r = channeling ? 0.44 : 0.68;
        const double orbit_rate = channeling ? 4.4 : 1.9;
        const double base_a = now * orbit_rate;
        for (int slot = 0; slot < 2; ++slot) {
          const GroupPtr& limb = (slot == 0) ? rig.limb_l : rig.limb_r;
          if (!limb) {
            continue;
          }
          const double a = base_a + static_cast<double>(slot) * 2.0944;
          limb->position.set(std::cos(a) * orbit_r, 1.32 + 0.10 * std::sin(a * 2.0 + now),
                             std::sin(a) * orbit_r);
          limb->rotation.set(0.35 * std::sin(now * 1.4 + a), a * 0.7, 0.28 * std::cos(now + a));
        }
        if (rig.glb_shard3_group) {
          const double a = base_a + 4.1888;
          rig.glb_shard3_group->position.set(
              std::cos(a) * orbit_r, 1.32 + 0.12 * std::sin(a * 2.0 - now), std::sin(a) * orbit_r);
          rig.glb_shard3_group->rotation.set(
              0.30 * std::cos(now + a), a * 0.8, 0.35 * std::sin(now * 1.2 + a));
        }
        if (rig.glb_halo_group) {
          rig.glb_halo_group->rotation.set(
              0.24 * std::sin(now * 1.3),
              now * (channeling ? 4.4 : 1.4),
              0.20 * std::cos(now * 1.1));
        }
        if (rig.shield_or_aura) {
          const double a = base_a + 4.1888;
          rig.shield_or_aura->position.set(std::cos(a) * orbit_r,
                                           1.32 + 0.12 * std::sin(a * 2.0 - now) + hover,
                                           std::sin(a) * orbit_r);
          rig.shield_or_aura->rotation.set(0.30 * std::cos(now + a), a * 0.8,
                                           0.35 * std::sin(now * 1.2 + a));
        }

        const double eye_pulse = 0.8 + 0.4 * pulseWave(now, channeling ? 9.0 : 5.2, phase);
        if (rig.glb_weakpoint_group) {
          const double s = 0.92 + 0.18 * eye_pulse;
          rig.glb_weakpoint_group->scale.set(s, s, s);
          for (const auto& slot : rig.glb_materials) {
            if (slot.material && slot.is_weakpoint) {
              slot.material->emissiveIntensity =
                  slot.base_intensity * (0.90 + 1.05 * eye_pulse) + flash * 0.7;
            }
          }
        }
        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          rig.weakpoint_glow->material->color.setHex(0xa855f7u);
          rig.weakpoint_glow->material->emissive.setHex(0xa855f7u);
          rig.weakpoint_glow->material->opacity = 0.70 + 0.30 * eye_pulse;
          rig.weakpoint_glow->material->emissiveIntensity = 1.8 + 2.0 * eye_pulse;
          rig.weakpoint_glow->position.set(0.0, 1.34, -0.31);
          rig.weakpoint_glow->scale.set(0.85 + 0.25 * eye_pulse, 0.85 + 0.25 * eye_pulse,
                                        0.85 + 0.25 * eye_pulse);
        }
        break;
      }
      case gameplay::MobKind::PsyWeaver: {
        const double channel = channeling ? 1.0 : 0.0;
        const double crown_pulse = 0.85 + 0.30 * pulseWave(now, channeling ? 7.5 : 3.4, phase);
        const double ring_pulse = 0.5 + 0.5 * pulseWave(now, channeling ? 5.0 : 2.2, phase * 0.6);
        if (rig.uses_glb) {
          rig.body->position.set(0.0, 0.045 * std::sin(now * 1.5), 0.0);
          rig.body->rotation.set(0.04 * std::sin(now * 1.9), 0.05 * std::sin(now * 0.8),
                                 0.045 * std::sin(now * 1.3));
          // Preserve glTF shoulder pivots; lift gaunt channeling arms upward during psychic lock.
          const double lift = 0.34 * channel + 0.09 * std::sin(now * 3.4);
          rig.limb_l->rotation.set(lift, 0.12 + 0.05 * std::sin(now * 2.2), 0.10 * channel);
          rig.limb_r->rotation.set(lift - 0.06 * std::sin(now * 2.6),
                                   -0.12 - 0.05 * std::sin(now * 2.2), -0.10 * channel);
          if (rig.glb_weakpoint_group) {
            const double cs = 0.96 + 0.12 * crown_pulse;
            rig.glb_weakpoint_group->scale.set(cs, cs * 1.04, cs);
            rig.glb_weakpoint_group->rotation.set(0.04 * std::sin(now * 2.4), 0.0,
                                                  0.05 * std::sin(now * 1.8));
          }
          if (rig.glb_halo_group) {
            rig.glb_halo_group->position.y = rig.glb_halo_base_y + 0.10 * std::sin(now * 1.8);
            rig.glb_halo_group->rotation.set(
                0.10 * std::sin(now * 1.4),
                now * (channeling ? 3.2 : 1.15),
                0.08 * std::cos(now * 1.2));
            const double rs = 0.94 + 0.18 * ring_pulse;
            rig.glb_halo_group->scale.set(rs, 1.0, rs);
          }
          for (const auto& slot : rig.glb_materials) {
            if (!slot.material) {
              continue;
            }
            if (slot.is_weakpoint) {
              slot.material->emissiveIntensity =
                  slot.base_intensity * (0.90 + 0.95 * crown_pulse) + flash * 0.7;
            } else if (slot.is_halo) {
              slot.material->emissiveIntensity =
                  slot.base_intensity * (0.75 + 1.15 * ring_pulse) + flash * 0.5;
            }
          }
        } else {
          rig.body->position.set(0.0, 0.02 * std::sin(now * 1.5), 0.0);
          rig.body->rotation.set(0.04 * std::sin(now * 1.9), 0.05 * std::sin(now * 0.8),
                                 0.05 * std::sin(now * 1.3));
          const double raise = -0.85 * (0.45 + 0.55 * channel) + 0.10 * std::sin(now * 3.4);
          rig.limb_l->rotation.set(raise, 0.16 + 0.05 * std::sin(now * 2.2), 0.18);
          rig.limb_r->rotation.set(raise - 0.06 * std::sin(now * 2.6),
                                   -0.16 - 0.05 * std::sin(now * 2.2), -0.18);
          rig.limb_l->position.set(0.29, 1.46 + 0.01 * std::sin(now * 3.0), 0.0);
          rig.limb_r->position.set(-0.29, 1.46 - 0.01 * std::sin(now * 3.0), 0.0);
        }

        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          rig.weakpoint_glow->material->color.setHex(0xe879f9u);
          rig.weakpoint_glow->material->emissive.setHex(0xe879f9u);
          rig.weakpoint_glow->material->opacity = 0.80 + 0.20 * crown_pulse;
          rig.weakpoint_glow->material->emissiveIntensity = 1.9 + 1.8 * crown_pulse;
          rig.weakpoint_glow->position.set(0.0, 1.74 + 0.02 * crown_pulse, -0.02);
          rig.weakpoint_glow->scale.set(crown_pulse, crown_pulse * 1.02, crown_pulse);
          rig.weakpoint_glow->rotation.set(0.0, now * 0.9, 0.0);
        }
        if (rig.shield_or_aura && rig.shield_or_aura->material) {
          rig.shield_or_aura->material->color.setHex(0xe879f9u);
          rig.shield_or_aura->material->emissive.setHex(0xe879f9u);
          rig.shield_or_aura->material->opacity = 0.28 + 0.42 * ring_pulse;
          rig.shield_or_aura->material->emissiveIntensity = 1.0 + 1.6 * ring_pulse;
          rig.shield_or_aura->position.set(0.0, 1.24 + 0.12 * std::sin(now * 1.6), 0.0);
          rig.shield_or_aura->rotation.set(0.0, now * (channeling ? 2.6 : 1.1), 0.0);
          const double s = 0.92 + 0.22 * ring_pulse;
          rig.shield_or_aura->scale.set(s, 1.0, s);
        }
        break;
      }
      case gameplay::MobKind::VoltPack: {
        // Four-beat predator gallop: independent front & rear legs on sculpted GLB,
        // or paired front/rear pivots on the procedural fallback.
        const double g_phase = phase * 1.75;
        const double gallop = std::sin(g_phase);
        const double gallop_rear = std::sin(phase * 1.65 + 1.05);
        const double spark = pulseWave(now, attacking ? 11.0 : 6.0, phase);
        if (rig.uses_glb) {
          rig.body->position.set(0.0, 0.042 * std::abs(gallop), 0.018 * gallop);
          rig.body->rotation.set(-0.075 * gallop, 0.028 * std::sin(now * 1.7),
                                 0.035 * std::sin(phase * 0.85));
          // Preserve glTF shoulder/hip pivots; drive asymmetric 4-beat gallop stride.
          rig.limb_l->rotation.set(std::sin(g_phase) * 0.68, 0.0, 0.0);
          rig.limb_r->rotation.set(std::sin(g_phase + 0.55) * 0.68, 0.0, 0.0);
          if (rig.glb_leg_rl) {
            rig.glb_leg_rl->rotation.set(std::sin(g_phase + kPi) * 0.72, 0.0, 0.0);
          }
          if (rig.glb_leg_rr) {
            rig.glb_leg_rr->rotation.set(std::sin(g_phase + kPi + 0.54) * 0.72, 0.0, 0.0);
          }
          if (rig.glb_weakpoint_group) {
            const double sx = 0.96 + 0.12 * spark;
            const double sy = 0.92 + 0.24 * spark;
            rig.glb_weakpoint_group->scale.set(sx, sy, sx);
          }
          for (const auto& slot : rig.glb_materials) {
            if (slot.material && slot.is_weakpoint) {
              slot.material->emissiveIntensity =
                  slot.base_intensity * (0.90 + 1.25 * spark) + flash * 0.85;
            }
          }
        } else {
          const double gallop_proc = std::sin(phase * 1.65);
          rig.body->position.set(0.0, 0.045 * std::abs(gallop_proc),
                                 0.02 * gallop_proc);
          rig.body->rotation.set(-0.07 * gallop_proc, 0.03 * std::sin(now * 1.7),
                                 0.04 * std::sin(phase * 0.8));
          rig.limb_l->rotation.set(gallop_proc * 0.72, 0.05 * std::sin(now * 2.4), 0.0);
          rig.limb_r->rotation.set(-gallop_rear * 0.78, -0.05 * std::sin(now * 2.4), 0.0);
          rig.limb_l->position.set(0.17, 0.52, -0.24);
          rig.limb_r->position.set(0.17, 0.52, 0.22);
        }

        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          rig.weakpoint_glow->material->color.setHex(0x38bdf8u);
          rig.weakpoint_glow->material->emissive.setHex(0x38bdf8u);
          rig.weakpoint_glow->material->opacity = 0.65 + 0.35 * spark;
          rig.weakpoint_glow->material->emissiveIntensity = 1.6 + 2.4 * spark;
          rig.weakpoint_glow->position.set(0.0, 0.74, -0.10);
          rig.weakpoint_glow->scale.set(1.0 + 0.12 * spark, 0.9 + 0.28 * spark, 1.0 + 0.12 * spark);
        }
        if (rig.shield_or_aura && rig.shield_or_aura->material) {
          rig.shield_or_aura->material->color.setHex(0x38bdf8u);
          rig.shield_or_aura->material->emissive.setHex(0x38bdf8u);
          rig.shield_or_aura->material->opacity = 0.18 + 0.24 * spark;
          rig.shield_or_aura->material->emissiveIntensity = 0.9 + 1.2 * spark;
          rig.shield_or_aura->position.set(0.0, 0.05, 0.0);
          rig.shield_or_aura->rotation.set(0.0, now * 1.8, 0.0);
          const double s = 1.0 + 0.16 * spark;
          rig.shield_or_aura->scale.set(s, 1.0, s);
        }
        break;
      }
      case gameplay::MobKind::AcidHusk: {
        const double lurch = std::sin(phase * 0.9);
        if (rig.uses_glb) {
          rig.body->position.set(0.025 * lurch, 0.025 * std::abs(std::sin(phase * 0.9)), 0.0);
          rig.body->rotation.set(0.05 + 0.03 * std::sin(now * 1.4), 0.04 * std::sin(now * 0.7),
                                 0.055 * lurch);
          rig.limb_l->rotation.set(0.28 * lurch + 0.08 * std::sin(now * 2.0), 0.0, 0.05);
          rig.limb_r->rotation.set(-0.26 * lurch - 0.08 * std::sin(now * 2.0), 0.0, -0.05);
        } else {
          rig.body->position.set(0.03 * lurch, -0.04 + 0.035 * std::sin(now * 1.8), 0.02 * std::sin(now * 1.1));
          rig.body->rotation.set(0.16 + 0.05 * std::sin(now * 1.2), 0.05 * std::sin(now * 0.6),
                                 0.075 * lurch);
          rig.limb_l->rotation.set(0.30 * lurch + 0.10 * std::sin(now * 2.1), 0.10, 0.16);
          rig.limb_r->rotation.set(-0.30 * lurch - 0.10 * std::sin(now * 2.1), -0.10, -0.16);
          rig.limb_l->position.set(0.44, 1.34 + 0.02 * std::sin(now * 1.9), 0.0);
          rig.limb_r->position.set(-0.44, 1.30 - 0.02 * std::sin(now * 1.9), 0.0);
        }

        const double swell = pulseWave(now, attacking ? 6.4 : 3.4, phase);
        if (rig.glb_weakpoint_group) {
          const double s_xy = 1.0 + 0.10 * swell;
          const double s_z = 1.0 + 0.13 * swell;
          rig.glb_weakpoint_group->scale.set(s_xy, s_z, s_xy);
          for (const auto& slot : rig.glb_materials) {
            if (slot.material && slot.is_weakpoint) {
              slot.material->emissiveIntensity =
                  slot.base_intensity * (0.85 + 0.65 * swell) + flash * 0.6;
            }
          }
        }
        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          rig.weakpoint_glow->material->color.setHex(0x4ade80u);
          rig.weakpoint_glow->material->emissive.setHex(0x4ade80u);
          rig.weakpoint_glow->material->opacity = 0.62 + 0.34 * swell;
          rig.weakpoint_glow->material->emissiveIntensity = 1.4 + 2.0 * swell;
          rig.weakpoint_glow->position.set(0.0, 1.38, 0.16);
          rig.weakpoint_glow->scale.set(1.0 + 0.16 * swell, 1.0 + 0.22 * swell, 1.0 + 0.16 * swell);
        }
        if (rig.shield_or_aura && rig.shield_or_aura->material) {
          rig.shield_or_aura->material->color.setHex(0x4ade80u);
          rig.shield_or_aura->material->emissive.setHex(0x4ade80u);
          rig.shield_or_aura->material->opacity = 0.16 + 0.18 * swell;
          rig.shield_or_aura->material->emissiveIntensity = 0.8 + 1.0 * swell;
          rig.shield_or_aura->position.set(0.0, 0.42 + 0.04 * swell, 0.0);
          rig.shield_or_aura->rotation.set(0.0, -now * 0.7, 0.0);
          const double s = 0.94 + 0.14 * swell;
          rig.shield_or_aura->scale.set(s, 1.0, s);
        }
        break;
      }
      case gameplay::MobKind::AegisBreacher: {
        const double march = std::sin(phase);
        if (rig.uses_glb) {
          rig.body->position.set(0.0, 0.025 * std::abs(march), 0.0);
          rig.body->rotation.set(0.025, 0.018 * std::sin(now * 0.6), 0.022 * march);
          // Preserve authored glTF shoulder and hip pivots; drive rotation only.
          rig.limb_l->rotation.set(0.04 * march, 0.02, 0.015);
          rig.limb_r->rotation.set(-0.05 * march + (attacking ? -0.10 : 0.0), -0.02, -0.015);
          if (rig.glb_leg_rl) {
            rig.glb_leg_rl->rotation.set(0.32 * march, 0.0, 0.0);
          }
          if (rig.glb_leg_rr) {
            rig.glb_leg_rr->rotation.set(-0.32 * march, 0.0, 0.0);
          }
        } else {
          rig.body->position.set(0.0, 0.02 * std::abs(march), 0.0);
          rig.body->rotation.set(0.03, 0.02 * std::sin(now * 0.6), 0.02 * march);
          rig.limb_l->rotation.set(-0.18 + 0.06 * march, 0.08, 0.05);
          rig.limb_r->rotation.set(-0.18 - 0.06 * march, -0.08, -0.05);
          rig.limb_l->position.set(0.31, 1.42, 0.0);
          rig.limb_r->position.set(-0.31, 1.42, 0.0);
        }

        const double visor_pulse = 0.8 + 0.2 * pulseWave(now, 3.0, phase);
        if (rig.uses_glb) {
          for (const auto& slot : rig.glb_materials) {
            if (slot.material && slot.is_weakpoint) {
              slot.material->emissiveIntensity =
                  slot.base_intensity * (0.90 + 0.65 * visor_pulse) + flash * 0.85;
            }
          }
        }
        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          rig.weakpoint_glow->material->color.setHex(0x67e8f9u);
          rig.weakpoint_glow->material->emissive.setHex(0x67e8f9u);
          rig.weakpoint_glow->material->opacity = 0.75 + 0.25 * visor_pulse;
          rig.weakpoint_glow->material->emissiveIntensity = 1.8 + 1.4 * visor_pulse;
          rig.weakpoint_glow->position.set(0.0, 1.64, -0.135);
          rig.weakpoint_glow->scale.set(1.0, 1.0, 1.0);
          rig.weakpoint_glow->rotation.set(0.0, 0.0, 0.0);
        }
        // Bright strobing lamp bar across the top of the shield (procedural or GLB).
        if (rig.body) {
          if (fs::Object3D* strobe_obj = rig.body->getObjectByName("aegis_breacher_strobe_bar");
              strobe_obj != nullptr) {
            const double period = attacking ? 0.42 : 1.60;
            const double phase_t = std::fmod(now + static_cast<double>(mob.mob_id) * 0.13, period);
            const double on = (phase_t < period * 0.24) ? 1.0 : 0.06;
            std::vector<fs::Object3D*> strobe_stack;
            strobe_stack.push_back(strobe_obj);
            while (!strobe_stack.empty()) {
              fs::Object3D* cur = strobe_stack.back();
              strobe_stack.pop_back();
              if (cur == nullptr) {
                continue;
              }
              if (auto* strobe = dynamic_cast<fs::Mesh*>(cur);
                  strobe != nullptr && strobe->material) {
                if (!rig.uses_glb) {
                  strobe->material->opacity = on;
                }
                strobe->material->emissiveIntensity = 0.85 + 3.4 * on;
                strobe->material->color.setHex(on > 0.5 ? 0xffffffu : 0x9fd8e6u);
                strobe->material->emissive.setHex(on > 0.5 ? 0xffffffu : 0x9fd8e6u);
              }
              for (const auto& ch : cur->children) {
                if (ch) {
                  strobe_stack.push_back(ch.get());
                }
              }
            }
          }
        }
        if (rig.shield_or_aura) {
          // Shield stays rigid in front of the torso: no per-frame churn.
          rig.shield_or_aura->position.set(0.0, 0.0, 0.0);
          rig.shield_or_aura->rotation.set(0.0, 0.0, 0.0);
          rig.shield_or_aura->scale.set(1.0, 1.0, 1.0);
        }
        break;
      }
      case gameplay::MobKind::GravBehemoth: {
        const std::uint8_t boss_phase = (mob.boss_phase >= 1u && mob.boss_phase <= 3u) ? mob.boss_phase
                                                                                     : static_cast<std::uint8_t>(1u);
        const double heavy = std::sin(now * 1.2);
        const double piston = std::sin(now * (boss_phase >= 3u ? 2.6 : 1.6));
        if (rig.uses_glb) {
          rig.body->position.set(0.0, 0.040 * std::abs(heavy), 0.0);
          rig.body->rotation.set(0.025 * heavy, 0.025 * std::sin(now * 0.45),
                                 0.035 * std::sin(now * 0.8));
          // Preserve authored glTF shoulder pivots; drive rotation only.
          rig.limb_l->rotation.set(-0.08 + 0.22 * piston, 0.04, 0.04);
          rig.limb_r->rotation.set(-0.08 - 0.22 * piston, -0.04, -0.04);
        } else {
          rig.body->position.set(0.0, 0.055 * heavy, 0.0);
          rig.body->rotation.set(0.02 * heavy, 0.02 * std::sin(now * 0.4),
                                 0.045 * std::sin(now * 0.8));
          rig.limb_l->rotation.set(-0.10 + 0.20 * piston, 0.06, 0.05);
          rig.limb_r->rotation.set(-0.10 - 0.20 * piston, -0.06, -0.05);
          rig.limb_l->position.set(0.64, 2.30 + 0.02 * piston, 0.0);
          rig.limb_r->position.set(-0.64, 2.30 - 0.02 * piston, 0.0);
        }

        // Cores pulse progressively faster and shift crimson-orange in Phase 3.
        const double core_rate = (boss_phase >= 3u) ? 9.0 : ((boss_phase == 2u) ? 6.0 : 3.6);
        const double core_pulse = pulseWave(now, core_rate, phase);
        if (rig.uses_glb) {
          if (rig.glb_weakpoint_group) {
            const double s = 0.96 + 0.14 * core_pulse;
            rig.glb_weakpoint_group->scale.set(s, s, s);
          }
          if (rig.glb_halo_group) {
            rig.glb_halo_group->position.y = rig.glb_halo_base_y + 0.10 * std::sin(now * 2.2);
            rig.glb_halo_group->rotation.set(
                0.06 * std::sin(now * 1.4),
                now * (boss_phase >= 3u ? 2.4 : 1.35),
                0.05 * std::cos(now * 1.1));
            const double hs = 1.0 + 0.05 * core_pulse;
            rig.glb_halo_group->scale.set(hs, 1.0, hs);
          }
          for (const auto& slot : rig.glb_materials) {
            if (!slot.material) {
              continue;
            }
            if (slot.is_weakpoint) {
              if (boss_phase >= 3u) {
                slot.material->emissive.setHex(0xff3b1fu);
                slot.material->emissiveIntensity = 1.55 + 1.65 * core_pulse;
              } else {
                slot.material->emissive.setRGB(
                    std::max(0.95, slot.base_r),
                    std::max(0.68, slot.base_g),
                    std::max(0.14, slot.base_b));
                slot.material->emissiveIntensity = slot.base_intensity * (0.90 + 0.70 * core_pulse);
              }
            } else if (slot.is_halo) {
              if (boss_phase >= 3u) {
                slot.material->emissive.setHex(0xffb020u);
                slot.material->emissiveIntensity = 1.30 + 1.15 * core_pulse;
              } else {
                slot.material->emissive.setRGB(
                    slot.base_r, slot.base_g, slot.base_b);
                slot.material->emissiveIntensity = slot.base_intensity * (0.85 + 0.55 * core_pulse);
              }
            }
          }
        }
        if (rig.weakpoint_glow && rig.weakpoint_glow->material) {
          if (boss_phase >= 3u) {
            rig.weakpoint_glow->material->color.setHex(0xff3b1fu);
            rig.weakpoint_glow->material->emissive.setHex(0xff3b1fu);
          } else {
            rig.weakpoint_glow->material->color.setHex(0xffb020u);
            rig.weakpoint_glow->material->emissive.setHex(0xffb020u);
          }
          rig.weakpoint_glow->material->opacity = 0.78 + 0.22 * core_pulse;
          rig.weakpoint_glow->material->emissiveIntensity = 2.0 + 2.6 * core_pulse;
          rig.weakpoint_glow->position.set(0.0, 2.50, 0.0);
          const double s = 0.94 + 0.20 * core_pulse;
          rig.weakpoint_glow->scale.set(s, s, s);
        }
        if (rig.shield_or_aura && rig.shield_or_aura->material) {
          const std::uint32_t halo_hex = (boss_phase >= 3u) ? 0xffb020u : 0x7dd3fcu;
          rig.shield_or_aura->material->color.setHex(halo_hex);
          rig.shield_or_aura->material->emissive.setHex(halo_hex);
          rig.shield_or_aura->material->opacity = 0.40 + 0.30 * core_pulse;
          rig.shield_or_aura->material->emissiveIntensity = 1.2 + 1.4 * core_pulse;
          rig.shield_or_aura->position.set(0.0, 3.10 + 0.10 * std::sin(now * 2.2), 0.0);
          rig.shield_or_aura->rotation.set(0.0, now * 1.35, 0.0);
          const double s = 1.0 + 0.06 * core_pulse;
          rig.shield_or_aura->scale.set(s, 1.0, s);
        }
        break;
      }
    }

    // Stagger recoil / death collapse share the root transform.
    if (dead) {
      const double t = std::clamp(death_age / 0.85, 0.0, 1.0);
      const double ease = smoothStep01(t);
      rig.root->rotation.set(-1.30 * ease, yaw, 0.42 * ease);
      rig.root->position.set(pos.x, pos.y - 0.08 * ease * rig_scale, pos.z);
      rig.root->scale.set(rig_scale, rig_scale * (1.0 - 0.16 * ease), rig_scale);
      rig.body->position.set(0.0, rig.body->position.y * (1.0 - ease), 0.0);
      rig.body->rotation.set(rig.body->rotation.x * (1.0 - ease), rig.body->rotation.y,
                             rig.body->rotation.z * (1.0 - ease));
      if (death_age > kDeathPruneAgeS - 1e-6) {
        rig.root->visible = false;
        expired_ids.push_back(mob.mob_id);
      }
    } else {
      rig.root->rotation.set(stagger * 0.20, yaw, -stagger * 0.14 + 0.10 * stagger * std::sin(now * 9.0));
      if (stagger > 0.01) {
        rig.body->rotation.x -= stagger * 0.24;
      }
    }
  }

  // Prune rigs of mobs that vanished from the system or finished their corpse timer.
  for (auto it = mob_rigs_.begin(); it != mob_rigs_.end();) {
    const std::uint32_t id = it->first;
    const bool still_listed = std::find(live_ids.begin(), live_ids.end(), id) != live_ids.end();
    const bool corpse_expired = std::find(expired_ids.begin(), expired_ids.end(), id) !=
                                expired_ids.end();
    if (!still_listed || corpse_expired) {
      if (it->second.root) {
        it->second.root->removeFromParent();
      }
      it = mob_rigs_.erase(it);
    } else {
      ++it;
    }
  }

  // -------------------------------------------------------------------------
  // 2) Lair nests: pulsing crystal / tendril mounds that collapse when destroyed.
  // -------------------------------------------------------------------------
  const auto& lairs = sys.lairs();
  while (lair_groups_.size() < lairs.size()) {
    const std::size_t index = lair_groups_.size();
    auto group = fs::make<fs::Group>();
    group->name = "mob_lair_nest_" + std::to_string(index);
    group->visible = false;
    group->frustumCulled = false;
    group->userData["collapse"] = 0.0;
    group->userData["lair_sig"] = -1.0;
    root_->add(group);
    lair_groups_.push_back(std::move(group));
    lair_glb_refs_.emplace_back();
  }
  if (lair_glb_refs_.size() < lair_groups_.size()) {
    lair_glb_refs_.resize(lair_groups_.size());
  }

  for (std::size_t i = 0; i < lairs.size(); ++i) {
    const gameplay::MobLair& lair = lairs[i];
    auto& group = lair_groups_[i];
    if (!group) {
      continue;
    }
    const bool use_lair_glb = hasLairGlb();
    const int signature = static_cast<int>(lair.primary_kind) * 16 +
                          static_cast<int>(lair.secondary_kind) +
                          (use_lair_glb ? 1024 : 0);
    const auto sig_it = group->userData.find("lair_sig");
    const auto id_it = group->userData.find("lair_id");
    const bool same_id = (id_it != group->userData.end()) &&
                         (std::abs(id_it->second - static_cast<double>(lair.lair_id)) < 0.5);
    const bool needs_build = (sig_it == group->userData.end()) ||
                             (std::abs(sig_it->second - static_cast<double>(signature)) > 0.5) ||
                             !same_id || group->children.empty();
    LairGlbRefs& refs = lair_glb_refs_[i];
    if (needs_build) {
      refs = LairGlbRefs{};
      if (use_lair_glb) {
        group->clear();
        fs::gltf::BuiltHierarchy cloned = fs::gltf::cloneHierarchy(
            lair_glb_template_, [](const std::string&) { return true; });
        if (cloned.root) {
          group->add(cloned.root);
          refs.uses_glb = true;
          if (auto it = cloned.nodes.find("lair_core"); it != cloned.nodes.end() && it->second) {
            refs.core_group = it->second;
            refs.core_base_y = refs.core_group->position.y;
          }
          if (auto it = cloned.nodes.find("lair_ribs"); it != cloned.nodes.end() && it->second) {
            refs.ribs_group = it->second;
          }
          if (auto it = cloned.nodes.find("lair_tendrils"); it != cloned.nodes.end() && it->second) {
            refs.tendrils_group = it->second;
          }

          // Iteratively collect cloned GLB materials by subtree role for live color tinting.
          struct LairWalk {
            const fs::Object3D* obj = nullptr;
            bool in_core = false;
            bool in_tendrils = false;
          };
          const fs::Object3D* core_ptr = refs.core_group.get();
          const fs::Object3D* tendril_ptr = refs.tendrils_group.get();
          std::vector<LairWalk> stack;
          stack.push_back(LairWalk{cloned.root.get(), false, false});
          auto append_unique = [](std::vector<std::shared_ptr<fs::Material>>& dst,
                                  const std::shared_ptr<fs::Material>& mat) {
            for (const auto& existing : dst) {
              if (existing.get() == mat.get()) {
                return;
              }
            }
            dst.push_back(mat);
          };
          while (!stack.empty()) {
            const LairWalk cur = stack.back();
            stack.pop_back();
            if (cur.obj == nullptr) {
              continue;
            }
            const bool next_core = cur.in_core || (cur.obj == core_ptr);
            const bool next_tendrils = cur.in_tendrils || (cur.obj == tendril_ptr);
            if (cur.obj->isMesh()) {
              if (const auto* mesh = dynamic_cast<const fs::Mesh*>(cur.obj);
                  mesh != nullptr && mesh->material) {
                if (next_core) {
                  append_unique(refs.core_materials, mesh->material);
                } else if (next_tendrils) {
                  append_unique(refs.tendril_materials, mesh->material);
                } else if (mesh->material->emissiveMap != nullptr) {
                  append_unique(refs.biomass_materials, mesh->material);
                }
              }
            }
            for (const auto& child : cur.obj->children) {
              if (child) {
                stack.push_back(LairWalk{child.get(), next_core, next_tendrils});
              }
            }
          }

          const std::uint32_t core_hex = lairCoreHex(lair.primary_kind);
          const std::uint32_t mix_hex = dimHex(rigGlowHex(lair.secondary_kind), 0.92);
          const std::uint32_t vein_hex = dimHex(core_hex, 0.72);
          for (const auto& mat : refs.core_materials) {
            if (mat) {
              mat->color.setHex(core_hex);
              mat->emissive.setHex(core_hex);
            }
          }
          for (const auto& mat : refs.tendril_materials) {
            if (mat) {
              mat->color.setHex(mix_hex);
              mat->emissive.setHex(mix_hex);
            }
          }
          for (const auto& mat : refs.biomass_materials) {
            if (mat) {
              mat->emissive.setHex(vein_hex);
            }
          }
          group->userData["uses_glb"] = 1.0;
        }
      }
      if (!refs.uses_glb) {
        populateLairNest(*group, lair.primary_kind, lair.secondary_kind);
        group->userData["uses_glb"] = 0.0;
      }
      group->userData["lair_sig"] = static_cast<double>(signature);
      group->userData["lair_id"] = static_cast<double>(lair.lair_id);
      group->userData["collapse"] = lair.destroyed ? 1.0 : 0.0;
    }

    const Vec3 lp = finiteVec(lair.position) ? lair.position : Vec3{};
    double collapse = (group->userData.find("collapse") != group->userData.end())
                          ? std::clamp(group->userData["collapse"], 0.0, 1.0)
                          : 0.0;
    if (lair.destroyed) {
      collapse = std::min(1.0, collapse + (dt > 0.0 ? dt / 1.10 : 1.0));
    } else {
      collapse = std::max(0.0, collapse - dt * 5.0);
    }
    group->userData["collapse"] = collapse;
    const double alive_scale = 1.0 - 0.94 * smoothStep01(collapse);

    const double breathe = pulseWave(now, 1.9, static_cast<double>(i) * 1.7);
    group->position.set(lp.x, lp.y, lp.z);
    group->visible = (alive_scale > 0.06);
    group->userData["destroyed"] = lair.destroyed ? 1.0 : 0.0;

    if (refs.uses_glb) {
      // Keep shattered concrete & root crater firmly anchored in the floor.
      group->rotation.set(0.0, static_cast<double>(i) * 2.1, 0.0);
      group->scale.set(1.0 + 0.015 * breathe, std::max(0.04, alive_scale), 1.0 + 0.015 * breathe);

      if (refs.core_group) {
        const double cs = 0.92 + 0.16 * breathe;
        refs.core_group->position.y =
            refs.core_base_y + 0.08 * std::sin(now * 2.1 + static_cast<double>(i));
        refs.core_group->scale.set(cs, cs * 1.05, cs);
        refs.core_group->rotation.set(0.07 * std::sin(now * 1.1), now * 0.85,
                                      0.07 * std::cos(now * 1.3));
      }
      if (refs.ribs_group) {
        const double rs = 0.97 + 0.06 * breathe;
        refs.ribs_group->scale.set(rs, 1.0 + 0.04 * breathe, rs);
      }
      const double glow_damp = std::max(0.15, alive_scale);
      for (const auto& mat : refs.core_materials) {
        if (mat) {
          mat->emissiveIntensity = (1.35 + 1.85 * breathe) * glow_damp;
        }
      }
      for (const auto& mat : refs.tendril_materials) {
        if (mat) {
          mat->emissiveIntensity = (0.95 + 1.15 * breathe) * glow_damp;
        }
      }
      for (const auto& mat : refs.biomass_materials) {
        if (mat) {
          mat->emissiveIntensity = (0.45 + 0.50 * breathe) * glow_damp;
        }
      }
    } else {
      group->rotation.set(0.0, now * 0.18 + static_cast<double>(i) * 1.1, 0.0);
      group->scale.set(1.0 + 0.02 * breathe, std::max(0.04, alive_scale), 1.0 + 0.02 * breathe);
      if (group->children.size() >= 4u) {
        if (auto core = group->children[1]) {
          const double core_pulse = 0.80 + 0.35 * breathe;
          core->scale.set(core_pulse, core_pulse * 1.05, core_pulse);
          core->rotation.set(0.0, now * 0.9, 0.12 * std::sin(now * 1.3));
          if (core->isMesh()) {
            if (auto* core_mesh = dynamic_cast<fs::Mesh*>(core.get());
                core_mesh != nullptr && core_mesh->material) {
              core_mesh->material->opacity = (0.55 + 0.40 * breathe) * std::max(0.15, alive_scale);
              core_mesh->material->emissiveIntensity = 1.4 + 2.0 * breathe;
            }
          }
        }
        if (auto ribs = group->children[2]) {
          ribs->rotation.set(0.0, -now * 0.35, 0.0);
          const double rib_scale = 0.94 + 0.10 * breathe;
          ribs->scale.set(rib_scale, 1.0 + 0.06 * breathe, rib_scale);
        }
        if (auto tendrils = group->children[3]) {
          tendrils->rotation.set(0.0, now * 0.55, 0.05 * std::sin(now * 1.7));
        }
      }
    }
  }
  // Pooled slots beyond the live lair list are inert, and still report a state
  // so external queries never read stale nest data.
  for (std::size_t i = lairs.size(); i < lair_groups_.size(); ++i) {
    if (!lair_groups_[i]) {
      continue;
    }
    lair_groups_[i]->visible = false;
    lair_groups_[i]->userData["destroyed"] = 1.0;
    lair_groups_[i]->userData["collapse"] = 1.0;
  }

  // -------------------------------------------------------------------------
  // 3) Telekinetic debris: rotating concrete chunks glowing violet while held.
  // -------------------------------------------------------------------------
  const auto& debris = sys.kineticDebris();
  while (debris_meshes_.size() < debris.size()) {
    const auto mat = phongMat(0x6f7885u, 0xd6dde6u, 22.0, "kinetic_debris_chunk", false, 1.0, true);
    mat->emissive.setHex(0xa855f7u);
    mat->emissiveIntensity = 0.0;
    auto mesh = addMesh(root_, boxG(0.40, 0.30, 0.34, 0.0, 0.0, 0.0, 0.5, 0.4, 0.3), mat,
                        "kinetic_debris_" + std::to_string(debris_meshes_.size()));
    mesh->visible = false;
    debris_meshes_.push_back(std::move(mesh));
  }
  for (std::size_t i = 0; i < debris.size(); ++i) {
    const gameplay::KineticDebrisProjectile& chunk = debris[i];
    auto& mesh = debris_meshes_[i];
    if (!mesh) {
      continue;
    }
    if (!chunk.active || !finiteVec(chunk.position)) {
      mesh->visible = false;
      continue;
    }
    const double charge = std::isfinite(chunk.charge_progress)
                              ? std::clamp(chunk.charge_progress, 0.0, 1.0)
                              : 0.0;
    mesh->visible = true;
    mesh->position.set(chunk.position.x, chunk.position.y, chunk.position.z);
    mesh->rotation.set(now * 1.4 + static_cast<double>(i) * 0.9,
                       now * (chunk.launched ? 6.0 : 1.9) + static_cast<double>(i) * 1.3,
                       now * 0.7 + static_cast<double>(i) * 0.4);
    const double hp_scale = std::clamp(static_cast<double>(chunk.hp) / 25.0, 0.35, 1.25);
    mesh->scale.set(hp_scale, hp_scale, hp_scale);
    if (mesh->material) {
      mesh->material->emissive.setHex(0xa855f7u);
      mesh->material->emissiveIntensity = chunk.launched ? 0.12 : (0.35 + 1.25 * charge);
    }
  }
  for (std::size_t i = debris.size(); i < debris_meshes_.size(); ++i) {
    if (debris_meshes_[i]) {
      debris_meshes_[i]->visible = false;
    }
  }

  // -------------------------------------------------------------------------
  // 4) Acid globs in flight + bubbling acid pools on the deck.
  // -------------------------------------------------------------------------
  const auto& globs = sys.acidGlobs();
  while (acid_glob_meshes_.size() < globs.size()) {
    const auto mat = glowMat(0x4ade80u, "acid_glob", 0.85, 1.4);
    auto mesh = addMesh(root_, sphereG(0.13, 0.0, 0.0, 0.0, 1.0, 0.9, 1.0, 10, 8), mat,
                        "acid_glob_" + std::to_string(acid_glob_meshes_.size()));
    mesh->visible = false;
    acid_glob_meshes_.push_back(std::move(mesh));
  }
  for (std::size_t i = 0; i < globs.size(); ++i) {
    const gameplay::AcidGlobProjectile& glob = globs[i];
    auto& mesh = acid_glob_meshes_[i];
    if (!mesh) {
      continue;
    }
    if (!glob.active || !finiteVec(glob.position)) {
      mesh->visible = false;
      continue;
    }
    const double wobble = 1.0 + 0.18 * std::sin(now * 9.0 + static_cast<double>(i) * 1.7);
    mesh->visible = true;
    mesh->position.set(glob.position.x, glob.position.y, glob.position.z);
    mesh->scale.set(wobble, wobble * 1.15, wobble);
    mesh->rotation.set(now * 2.0, now * 3.0, 0.0);
  }
  for (std::size_t i = globs.size(); i < acid_glob_meshes_.size(); ++i) {
    if (acid_glob_meshes_[i]) {
      acid_glob_meshes_[i]->visible = false;
    }
  }

  const auto& pools = sys.acidPools();
  while (acid_pool_meshes_.size() < pools.size()) {
    const auto mat = fs::basic({
        .color = fs::Color(0x4ade80u),
        .transparent = true,
        .opacity = 0.42,
        .side = fs::Side::Double,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Normal,
        .emissive = fs::Color(0x4ade80u),
        .emissiveIntensity = 0.7,
        .name = "acid_pool_disc",
    });
    auto mesh = addMesh(root_, cylG(1.0, 1.0, 0.03, 0.0, 0.0, 0.0, 0.0, 0.0, 28), mat,
                        "acid_pool_" + std::to_string(acid_pool_meshes_.size()));
    mesh->castShadow = false;
    mesh->visible = false;
    acid_pool_meshes_.push_back(std::move(mesh));
  }
  for (std::size_t i = 0; i < pools.size(); ++i) {
    const gameplay::AcidPoolZone& pool = pools[i];
    auto& mesh = acid_pool_meshes_[i];
    if (!mesh) {
      continue;
    }
    if (!finiteVec(pool.center) || !(pool.remaining_s > 0.0)) {
      mesh->visible = false;
      continue;
    }
    const double radius = (std::isfinite(pool.radius_m) && pool.radius_m > 0.1) ? pool.radius_m : 1.2;
    const double life = (std::isfinite(pool.max_lifetime_s) && pool.max_lifetime_s > 0.1)
                            ? std::clamp(pool.remaining_s / pool.max_lifetime_s, 0.0, 1.0)
                            : 1.0;
    const double bubble = 0.94 + 0.06 * std::sin(now * 4.2 + static_cast<double>(i) * 2.1);
    mesh->visible = true;
    mesh->position.set(pool.center.x, pool.center.y + 0.035, pool.center.z);
    mesh->scale.set(radius * bubble, 1.0, radius * bubble);
    mesh->rotation.set(0.0, now * 0.25 + static_cast<double>(i), 0.0);
    if (mesh->material) {
      mesh->material->opacity = (0.22 + 0.26 * life) * (0.80 + 0.20 * bubble);
      mesh->material->emissiveIntensity = 0.4 + 0.8 * life;
    }
  }
  for (std::size_t i = pools.size(); i < acid_pool_meshes_.size(); ++i) {
    if (acid_pool_meshes_[i]) {
      acid_pool_meshes_[i]->visible = false;
    }
  }

  // -------------------------------------------------------------------------
  // 5) Ability beams: every system beam plus faint lair leech tethers.
  // -------------------------------------------------------------------------
  beam_pool_.beginFrame();
  std::uint32_t arc_seed = 0x51ed270bu;
  for (const gameplay::MobBeamVfxEvent& beam : sys.activeBeams()) {
    if (!finiteVec(beam.start) || !finiteVec(beam.end) || !(beam.remaining_s > 0.0)) {
      continue;
    }
    fs::vfx::BeamArcDesc desc{};
    desc.start.set(beam.start.x, beam.start.y, beam.start.z);
    desc.end.set(beam.end.x, beam.end.y, beam.end.z);
    desc.color_hex = beam.color_hex;
    desc.jitter_m = std::isfinite(beam.jitter_m) ? std::clamp(beam.jitter_m, 0.0, 0.9) : 0.22;
    desc.segments = (desc.jitter_m > 0.05) ? 12 : 4;
    desc.seed = arc_seed;
    arc_seed = nextArcSeed(arc_seed);
    beam_pool_.pushArc(desc);
  }

  for (std::size_t i = 0; i < lairs.size(); ++i) {
    const gameplay::MobLair& lair = lairs[i];
    if (lair.destroyed || !finiteVec(lair.position)) {
      continue;
    }
    const std::uint32_t core_hex = lairCoreHex(lair.primary_kind);
    const fs::Vector3 core(lair.position.x, lair.position.y + 1.35, lair.position.z);
    int links = 0;
    for (const gameplay::MobInstance& mob : mobs) {
      if (links >= 2) {
        break;
      }
      if (!mob.alive || mob.lair_id != lair.lair_id || !finiteVec(mob.position)) {
        continue;
      }
      fs::vfx::BeamArcDesc tether{};
      tether.start = core;
      tether.end.set(mob.position.x, mob.position.y + std::max(0.4, mob.height_m * 0.72),
                     mob.position.z);
      tether.color_hex = dimHex(core_hex, 0.55);
      tether.jitter_m = 0.16;
      tether.segments = 7;
      tether.seed = arc_seed;
      arc_seed = nextArcSeed(arc_seed);
      beam_pool_.pushArc(tether);
      ++links;
    }
    if (links == 0) {
      // Nest with no nearby spawn: leaking energy spine keeps the nest drama alive.
      fs::vfx::BeamArcDesc spine{};
      spine.start = core;
      spine.end.set(core.x, core.y + 1.9, core.z);
      spine.color_hex = dimHex(core_hex, 0.42);
      spine.jitter_m = 0.24;
      spine.segments = 6;
      spine.seed = arc_seed;
      arc_seed = nextArcSeed(arc_seed);
      beam_pool_.pushArc(spine);
    }
  }
  beam_pool_.commit();

  // -------------------------------------------------------------------------
  // 6) Seismic shockwave rings: one pooled ring per newly seen wave id.
  // -------------------------------------------------------------------------
  double last_wave_id = 0.0;
  const auto wave_it = root_->userData.find("last_wave_id");
  if (wave_it != root_->userData.end()) {
    last_wave_id = wave_it->second;
  }
  double highest_wave_id = last_wave_id;
  for (const gameplay::SeismicShockwaveEvent& wave : sys.shockwaves()) {
    if (!wave.active || !finiteVec(wave.center)) {
      continue;
    }
    const double wave_id = static_cast<double>(wave.wave_id);
    // Every id above the last authored one spawns exactly one pooled ring, even
    // when a single frame carries several out-of-order wave ids.
    if (wave_id <= last_wave_id) {
      continue;
    }
    highest_wave_id = std::max(highest_wave_id, wave_id);
    const double end_r = (std::isfinite(wave.max_radius_m) && wave.max_radius_m > 1.0)
                             ? wave.max_radius_m
                             : 12.0;
    const double speed = (std::isfinite(wave.speed_mps) && wave.speed_mps > 0.5) ? wave.speed_mps
                                                                                : 13.0;
    const double travelled = std::max(0.0, end_r - std::max(0.4, wave.current_radius_m));
    spawnShockwaveRing(wave.center, end_r, 0xf59e0bu,
                       std::clamp(travelled / speed, 0.25, 3.0));
  }
  root_->userData["last_wave_id"] = highest_wave_id;
  shockwave_pool_.step(dt);
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
