// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Step-18 3D wildlife, ground sign and carcass presentation.
 *
 * Every species is an authored `fs::Group` pivot hierarchy (body, neck, head,
 * tail, four legs, two wings, eight spider legs) drawn with plain `fs::Mesh`
 * nodes and Lambert / Phong / additive-Basic materials.  Geometry is authored
 * once per part key into a shared bank so all animals of a kind share the same
 * GPU buffers, while materials are per instance so the FLIR pass, hit flashes
 * and carcass cooling stay independent for every animal.
 *
 * No `fs::Light` is ever created here: FLIR heat, harvest beacons and optical
 * tag chevrons are all emissive tints, so the WebGL 2 / OpenGL ES 3 uniform
 * blocks and shader permutations never change at runtime.
 *
 * Orientation: `root.rotation.y = animal.yaw_rad` follows the project look
 * convention (yaw 0 faces -Z), and every species is authored nose-toward -Z.
 * The BrownBear is authored nose-toward +Z and its `model` frame carries the
 * half turn, so the authored `body->rotation.x = -0.95 * rear_up_ratio` rears
 * the chest up instead of folding it down.
 */
#include "render/wildlife_3d_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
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
using AnimalRig = Wildlife3DRenderer::AnimalRig;
using MaterialTint = Wildlife3DRenderer::MaterialTint;

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;

/// Pooled ground-sign decals: far more than any one screen can show.
constexpr std::size_t kMaxTrackMeshes = 96u;
/// Pooled harvest beacons on unharvested carcasses.
constexpr std::size_t kMaxCarcassRings = 24u;
/// Dead bodies cool toward ambient over this window on the FLIR palette.
constexpr double kCarcassCoolS = 300.0;
/// `hit_flash_s` counts down from this value (kept level with gameplay).
constexpr double kHitFlashWindowS = 0.55;
/// Authored top-of-silhouette height per species (metres).  Each matches the
/// gameplay profile's `height_m`, so `base_scale` lands on 1.0 and the 1.12x
/// pack-alpha dog multiplier is the only extra scale in play.
constexpr double kDeerAuthoredHeightM = 1.05;
constexpr double kRamAuthoredHeightM = 0.95;
constexpr double kCapercaillieAuthoredHeightM = 0.55;
constexpr double kDogAuthoredHeightM = 0.72;
constexpr double kWolfAuthoredHeightM = 0.85;
constexpr double kBoarAuthoredHeightM = 0.95;
constexpr double kBearAuthoredHeightM = 2.15;
constexpr double kSpiderAuthoredHeightM = 0.48;
/// Bear hip heights: each leg is authored as long as its pivot is high, so the
/// paws land exactly on y = 0.
constexpr double kBearBodyPivotY = 1.00;
constexpr double kBearFrontLegPivotY = 0.60;
constexpr double kBearRearLegPivotY = 0.62;

[[nodiscard]] bool finiteVec(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] double clamp01(double v) noexcept { return std::clamp(v, 0.0, 1.0); }

[[nodiscard]] double pulseWave(double now_s, double rate, double phase) noexcept {
  return 0.5 + 0.5 * std::sin(now_s * rate + phase);
}

[[nodiscard]] fs::Color mixColor(const fs::Color& a, const fs::Color& b, double t) noexcept {
  const double k = clamp01(t);
  return fs::Color(a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k);
}

[[nodiscard]] const char* rigTag(gameplay::WildlifeKind kind) noexcept {
  switch (kind) {
    case gameplay::WildlifeKind::RoeDeer:
      return "roe_deer";
    case gameplay::WildlifeKind::WildRam:
      return "wild_ram";
    case gameplay::WildlifeKind::Capercaillie:
      return "capercaillie";
    case gameplay::WildlifeKind::FeralDog:
      return "feral_dog";
    case gameplay::WildlifeKind::Wolf:
      return "wolf";
    case gameplay::WildlifeKind::WildBoar:
      return "wild_boar";
    case gameplay::WildlifeKind::BrownBear:
      return "brown_bear";
    case gameplay::WildlifeKind::ForestSpider:
      return "forest_spider";
  }
  return "unknown";
}

[[nodiscard]] double authoredHeight(gameplay::WildlifeKind kind) noexcept {
  switch (kind) {
    case gameplay::WildlifeKind::RoeDeer:
      return kDeerAuthoredHeightM;
    case gameplay::WildlifeKind::WildRam:
      return kRamAuthoredHeightM;
    case gameplay::WildlifeKind::Capercaillie:
      return kCapercaillieAuthoredHeightM;
    case gameplay::WildlifeKind::FeralDog:
      return kDogAuthoredHeightM;
    case gameplay::WildlifeKind::Wolf:
      return kWolfAuthoredHeightM;
    case gameplay::WildlifeKind::WildBoar:
      return kBoarAuthoredHeightM;
    case gameplay::WildlifeKind::BrownBear:
      return kBearAuthoredHeightM;
    case gameplay::WildlifeKind::ForestSpider:
      return kSpiderAuthoredHeightM;
  }
  return 1.0;
}

/// Footprint scale per species, sizing the ground-sign decals.
[[nodiscard]] double trackFootScale(gameplay::WildlifeKind kind) noexcept {
  switch (kind) {
    case gameplay::WildlifeKind::RoeDeer:
      return 1.0;
    case gameplay::WildlifeKind::WildRam:
      return 1.05;
    case gameplay::WildlifeKind::Capercaillie:
      return 0.66;
    case gameplay::WildlifeKind::FeralDog:
      return 0.86;
    case gameplay::WildlifeKind::Wolf:
      return 0.98;
    case gameplay::WildlifeKind::WildBoar:
      return 1.12;
    case gameplay::WildlifeKind::BrownBear:
      return 1.55;
    case gameplay::WildlifeKind::ForestSpider:
      return 0.72;
  }
  return 1.0;
}

// ---------------------------------------------------------------------------
// Shared geometry bank: one authored BufferGeometry per part key.
// ---------------------------------------------------------------------------

struct GeoBank {
  std::unordered_map<std::string, GeometryPtr>* cache = nullptr;

  [[nodiscard]] GeometryPtr fetch(const std::string& key) const {
    if (cache == nullptr) {
      return nullptr;
    }
    const auto it = cache->find(key);
    return (it != cache->end()) ? it->second : nullptr;
  }

  [[nodiscard]] GeometryPtr store(const std::string& key, const GeometryPtr& geo) const {
    if (cache != nullptr && geo) {
      (*cache)[key] = geo;
    }
    return geo;
  }

  [[nodiscard]] GeometryPtr box(const std::string& key,
                                double w,
                                double h,
                                double d,
                                double x,
                                double y,
                                double z,
                                double rx = 0.0,
                                double ry = 0.0,
                                double rz = 0.0) const {
    if (GeometryPtr hit = fetch(key); hit) {
      return hit;
    }
    GeometryPtr geo = fs::boxGeometry(w, h, d);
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
    return store(key, geo);
  }

  [[nodiscard]] GeometryPtr sphere(const std::string& key,
                                   double radius,
                                   double x,
                                   double y,
                                   double z,
                                   double sx = 1.0,
                                   double sy = 1.0,
                                   double sz = 1.0,
                                   int width_segments = 14,
                                   int height_segments = 10) const {
    if (GeometryPtr hit = fetch(key); hit) {
      return hit;
    }
    GeometryPtr geo = fs::sphereGeometry(radius, width_segments, height_segments);
    geo->scale(sx, sy, sz);
    geo->translate(x, y, z);
    geo->computeBoundingSphere();
    return store(key, geo);
  }

  [[nodiscard]] GeometryPtr cyl(const std::string& key,
                                double radius_top,
                                double radius_bottom,
                                double h,
                                double x,
                                double y,
                                double z,
                                double rx = 0.0,
                                double ry = 0.0,
                                double rz = 0.0,
                                int segments = 10) const {
    if (GeometryPtr hit = fetch(key); hit) {
      return hit;
    }
    GeometryPtr geo = fs::cylinderGeometry(radius_top, radius_bottom, h, segments, 1, false);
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
    return store(key, geo);
  }

  [[nodiscard]] GeometryPtr cone(const std::string& key,
                                 double radius,
                                 double h,
                                 double x,
                                 double y,
                                 double z,
                                 double rx = 0.0,
                                 double ry = 0.0,
                                 double rz = 0.0,
                                 int segments = 10) const {
    if (GeometryPtr hit = fetch(key); hit) {
      return hit;
    }
    GeometryPtr geo = fs::coneGeometry(radius, h, segments, 1, false);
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
    return store(key, geo);
  }

  [[nodiscard]] GeometryPtr torus(const std::string& key,
                                  double radius,
                                  double tube,
                                  double x,
                                  double y,
                                  double z,
                                  double rx = 0.0,
                                  double ry = 0.0,
                                  double rz = 0.0,
                                  double arc = kPi * 2.0,
                                  int radial_segments = 8,
                                  int tubular_segments = 26) const {
    if (GeometryPtr hit = fetch(key); hit) {
      return hit;
    }
    GeometryPtr geo =
        fs::torusGeometry(radius, tube, radial_segments, tubular_segments, arc, 0.0, kPi * 2.0);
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
    return store(key, geo);
  }
};

// ---------------------------------------------------------------------------
// Authoring helpers
// ---------------------------------------------------------------------------

MeshPtr addPart(const GroupPtr& parent,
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

GroupPtr makeGroup(const GroupPtr& parent,
                   const std::string& name,
                   double x,
                   double y,
                   double z) {
  auto group = fs::make<fs::Group>();
  group->name = name;
  group->frustumCulled = false;
  group->rotation.order(fs::Euler::YXZ);
  group->position.set(x, y, z);
  if (parent) {
    parent->add(group);
  }
  return group;
}

void registerTint(AnimalRig& rig, const MaterialPtr& material, bool flesh, bool eye) {
  if (!material) {
    return;
  }
  MaterialTint tint{};
  tint.material = material;
  tint.base_color = material->color;
  tint.base_emissive = material->emissive;
  tint.base_emissive_intensity = material->emissiveIntensity;
  tint.base_opacity = material->opacity;
  tint.flesh = flesh;
  tint.eye = eye;
  rig.tints.push_back(std::move(tint));
}

MaterialPtr tintedLambert(AnimalRig& rig,
                          std::uint32_t hex,
                          const std::string& name,
                          bool flesh = true) {
  MaterialPtr mat = fs::lambert({
      .color = fs::Color(hex),
      .name = name,
  });
  registerTint(rig, mat, flesh, false);
  return mat;
}

MaterialPtr tintedPhong(AnimalRig& rig,
                        std::uint32_t hex,
                        std::uint32_t specular_hex,
                        double shininess,
                        const std::string& name,
                        bool flesh = true,
                        bool flat_shaded = false) {
  MaterialPtr mat = fs::phong({
      .color = fs::Color(hex),
      .flatShading = flat_shaded,
      .specular = fs::Color(specular_hex),
      .shininess = shininess,
      .name = name,
  });
  registerTint(rig, mat, flesh, false);
  return mat;
}

/// Additive, fog-free, depth-write-free glow (eyes, chelicerae, tag chevrons).
MaterialPtr tintedGlow(AnimalRig& rig,
                       std::uint32_t hex,
                       const std::string& name,
                       double opacity,
                       double emissive_intensity,
                       bool eye) {
  MaterialPtr mat = fs::basic({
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
  registerTint(rig, mat, /*flesh=*/false, eye);
  return mat;
}

/**
 * One articulated quadruped leg hanging from a hip / shoulder pivot.  Authored
 * so the pivot sits `length` metres above the ground, i.e. the hoof lands on y=0.
 */
void buildQuadLeg(GeoBank& bank,
                  const GroupPtr& pivot,
                  const std::string& key,
                  double length,
                  double r_top,
                  double r_bottom,
                  const MaterialPtr& mat_upper,
                  const MaterialPtr& mat_lower,
                  const MaterialPtr& mat_hoof,
                  double hoof_width) {
  if (!pivot) {
    return;
  }
  const double upper_h = length * 0.50;
  const double lower_h = length * 0.42;
  const double hoof_h = length * 0.08;
  addPart(pivot,
          bank.cyl(key + "_upper", r_top * 1.15, r_top, upper_h, 0.0, -upper_h * 0.5, 0.0, 0.0, 0.0,
                   0.0, 8),
          mat_upper, key + "_upper_mesh");
  addPart(pivot,
          bank.cyl(key + "_lower", r_bottom * 1.10, r_bottom, lower_h, 0.0,
                   -(upper_h + lower_h * 0.5), 0.0, 0.0, 0.0, 0.0, 7),
          mat_lower, key + "_lower_mesh");
  addPart(pivot,
          bank.box(key + "_hoof", hoof_width, hoof_h, hoof_width * 1.55, 0.0,
                   -(upper_h + lower_h + hoof_h * 0.5), -hoof_width * 0.16),
          mat_hoof, key + "_hoof_mesh");
}

/// Diamond chevron floating above an optically tagged animal.  Kept out of the
/// FLIR tint list so a thermal pass never recolours the tag.
void buildTagMarker(GeoBank& bank, AnimalRig& rig) {
  MaterialPtr marker = fs::basic({
      .color = fs::Color(0x34d399u),
      .transparent = true,
      .opacity = 0.86,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0x34d399u),
      .emissiveIntensity = 2.2,
      .name = "wildlife_tag_chevron",
  });
  MaterialPtr core = fs::basic({
      .color = fs::Color(0xffb020u),
      .transparent = true,
      .opacity = 0.92,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0xffb020u),
      .emissiveIntensity = 2.6,
      .name = "wildlife_tag_chevron_core",
  });
  rig.tag_materials.clear();
  rig.tag_materials.push_back(marker);
  rig.tag_materials.push_back(core);
  addPart(rig.tag_marker,
          bank.box("wildlife_tag_diamond", 0.15, 0.15, 0.022, 0.0, 0.0, 0.0, 0.0, 0.0, kPi * 0.25),
          marker, "wildlife_tag_diamond_mesh");
  addPart(rig.tag_marker,
          bank.box("wildlife_tag_diamond_core", 0.072, 0.072, 0.03, 0.0, 0.0, 0.0, 0.0, 0.0,
                   kPi * 0.25),
          core, "wildlife_tag_core_mesh");
  addPart(rig.tag_marker, bank.box("wildlife_tag_stem", 0.018, 0.20, 0.018, 0.0, -0.16, 0.0),
          marker, "wildlife_tag_stem_mesh", false);
}

// ---------------------------------------------------------------------------
// RoeDeer: slender warm-tan torso, white rump patch, forked pale antlers.
// ---------------------------------------------------------------------------
void buildRoeDeerRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr coat = tintedLambert(rig, 0x9a6a3cu, "wildlife_deer_coat");
  const MaterialPtr dark = tintedLambert(rig, 0x6b4526u, "wildlife_deer_hide_dark");
  const MaterialPtr rump = tintedLambert(rig, 0xf1e9dcu, "wildlife_deer_rump_patch");
  const MaterialPtr antler = tintedLambert(rig, 0xd8c7a4u, "wildlife_deer_antler", false);
  const MaterialPtr eye = tintedGlow(rig, 0x140d07u, "wildlife_deer_eye", 0.95, 0.30, true);

  addPart(rig.body, bank.sphere("wdeer_torso", 0.28, 0.0, 0.68, 0.02, 0.60, 0.72, 1.50, 16, 12),
          coat, "wildlife_deer_torso");
  addPart(rig.body, bank.sphere("wdeer_chest", 0.19, 0.0, 0.64, -0.28, 0.86, 0.94, 0.90), coat,
          "wildlife_deer_chest");
  addPart(rig.body, bank.sphere("wdeer_rump", 0.15, 0.0, 0.76, 0.42, 0.92, 0.86, 0.62), rump,
          "wildlife_deer_rump_patch");
  addPart(rig.body, bank.sphere("wdeer_belly", 0.17, 0.0, 0.54, -0.02, 0.80, 0.50, 1.30), dark,
          "wildlife_deer_belly");

  rig.neck = makeGroup(rig.body, "wildlife_neck", 0.0, 0.82, -0.30);
  rig.neck->rotation.x = -0.46;
  addPart(rig.neck, bank.cyl("wdeer_neck", 0.048, 0.070, 0.26, 0.0, 0.13, 0.0, 0.0, 0.0, 0.0, 9),
          coat, "wildlife_deer_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.27, -0.02);
  rig.head_base_pitch = 0.40;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.sphere("wdeer_skull", 0.088, 0.0, 0.02, -0.05, 0.92, 0.90, 1.25), coat,
          "wildlife_deer_skull");
  addPart(rig.head, bank.box("wdeer_muzzle", 0.070, 0.062, 0.15, 0.0, -0.014, -0.135), dark,
          "wildlife_deer_muzzle");
  addPart(rig.head,
          bank.cone("wdeer_ear_l", 0.036, 0.11, 0.062, 0.070, 0.020, -0.24, 0.0, -0.40), coat,
          "wildlife_deer_ear_l");
  addPart(rig.head,
          bank.cone("wdeer_ear_r", 0.036, 0.11, -0.062, 0.070, 0.020, -0.24, 0.0, 0.40), coat,
          "wildlife_deer_ear_r");
  addPart(rig.head, bank.sphere("wdeer_eye_l", 0.020, 0.058, 0.020, -0.078), eye,
          "wildlife_deer_eye_l", false);
  addPart(rig.head, bank.sphere("wdeer_eye_r", 0.020, -0.058, 0.020, -0.078), eye,
          "wildlife_deer_eye_r", false);

  // Forked pale antlers: one main beam with two tines per side.
  rig.horns = makeGroup(rig.head, "wildlife_horns", 0.0, 0.092, 0.015);
  for (int side = 0; side < 2; ++side) {
    const double s = (side == 0) ? 1.0 : -1.0;
    const std::string k = (side == 0) ? "l" : "r";
    addPart(rig.horns,
            bank.cyl("wdeer_antler_beam_" + k, 0.010, 0.020, 0.19, 0.045 * s, 0.090, 0.02, 0.10, 0.0,
                     -0.34 * s, 6),
            antler, "wildlife_deer_antler_beam_" + k);
    addPart(rig.horns,
            bank.cyl("wdeer_antler_tine_a_" + k, 0.006, 0.013, 0.13, 0.088 * s, 0.175, -0.01, -0.36,
                     0.0, -0.50 * s, 5),
            antler, "wildlife_deer_antler_tine_a_" + k);
    addPart(rig.horns,
            bank.cyl("wdeer_antler_tine_b_" + k, 0.005, 0.011, 0.10, 0.070 * s, 0.140, 0.070, 0.44,
                     0.0, -0.30 * s, 5),
            antler, "wildlife_deer_antler_tine_b_" + k);
  }

  rig.tail = makeGroup(rig.body, "wildlife_tail", 0.0, 0.82, 0.46);
  rig.tail_base_pitch = -0.42;
  rig.tail->rotation.x = rig.tail_base_pitch;
  addPart(rig.tail, bank.cyl("wdeer_tail", 0.020, 0.036, 0.10, 0.0, -0.05, 0.0, 0.0, 0.0, 0.0, 6),
          rump, "wildlife_deer_tail_mesh");

  rig.leg_fl = makeGroup(rig.model, "leg_fl", 0.115, 0.58, -0.26);
  rig.leg_fr = makeGroup(rig.model, "leg_fr", -0.115, 0.58, -0.26);
  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.125, 0.58, 0.30);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.125, 0.58, 0.30);
  buildQuadLeg(bank, rig.leg_fl, "wdeer_leg_fl", 0.58, 0.036, 0.024, coat, dark, dark, 0.070);
  buildQuadLeg(bank, rig.leg_fr, "wdeer_leg_fr", 0.58, 0.036, 0.024, coat, dark, dark, 0.070);
  buildQuadLeg(bank, rig.leg_rl, "wdeer_leg_rl", 0.58, 0.040, 0.026, coat, dark, dark, 0.070);
  buildQuadLeg(bank, rig.leg_rr, "wdeer_leg_rr", 0.58, 0.040, 0.026, coat, dark, dark, 0.070);

  rig.body_base_y = 0.0;
  rig.body_drop = 0.16;
  rig.tag_base_y = 1.26;
}

// ---------------------------------------------------------------------------
// WildRam: stocky mountain grey-brown browser with sweeping curled horns.
// ---------------------------------------------------------------------------
void buildWildRamRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr wool = tintedLambert(rig, 0x8a7358u, "wildlife_ram_wool");
  const MaterialPtr dark = tintedLambert(rig, 0x554330u, "wildlife_ram_wool_dark");
  const MaterialPtr horn =
      tintedPhong(rig, 0xc2ae86u, 0xf3e8cfu, 34.0, "wildlife_ram_horn", false, true);
  const MaterialPtr eye = tintedGlow(rig, 0x140f08u, "wildlife_ram_eye", 0.95, 0.30, true);

  addPart(rig.body, bank.sphere("wram_torso", 0.32, 0.0, 0.64, 0.02, 0.76, 0.68, 1.34, 16, 12),
          wool, "wildlife_ram_torso");
  addPart(rig.body, bank.sphere("wram_shoulder", 0.26, 0.0, 0.70, -0.26, 0.92, 0.80, 0.86), wool,
          "wildlife_ram_shoulder");
  addPart(rig.body, bank.sphere("wram_belly", 0.22, 0.0, 0.52, 0.02, 0.86, 0.50, 1.20), dark,
          "wildlife_ram_belly");

  rig.neck = makeGroup(rig.body, "wildlife_neck", 0.0, 0.74, -0.34);
  rig.neck->rotation.x = -0.28;
  addPart(rig.neck, bank.cyl("wram_neck", 0.100, 0.130, 0.20, 0.0, 0.10, 0.0, 0.0, 0.0, 0.0, 9),
          wool, "wildlife_ram_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.21, -0.02);
  rig.head_base_pitch = -0.10;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.box("wram_skull", 0.16, 0.15, 0.20, 0.0, 0.02, -0.03), wool,
          "wildlife_ram_skull");
  addPart(rig.head, bank.box("wram_muzzle", 0.105, 0.10, 0.16, 0.0, -0.036, -0.175), dark,
          "wildlife_ram_muzzle");
  addPart(rig.head, bank.cone("wram_ear_l", 0.040, 0.11, 0.092, 0.055, -0.02, -0.20, 0.0, -0.70),
          dark, "wildlife_ram_ear_l");
  addPart(rig.head, bank.cone("wram_ear_r", 0.040, 0.11, -0.092, 0.055, -0.02, -0.20, 0.0, 0.70),
          dark, "wildlife_ram_ear_r");
  addPart(rig.head, bank.sphere("wram_eye_l", 0.018, 0.075, 0.030, -0.10), eye,
          "wildlife_ram_eye_l", false);
  addPart(rig.head, bank.sphere("wram_eye_r", 0.018, -0.075, 0.030, -0.10), eye,
          "wildlife_ram_eye_r", false);

  // Signature curling horns: a side-view spiral sweeping back off each temple.
  rig.horns = makeGroup(rig.head, "wildlife_horns", 0.0, 0.055, 0.02);
  for (int side = 0; side < 2; ++side) {
    const double s = (side == 0) ? 1.0 : -1.0;
    const std::string k = (side == 0) ? "l" : "r";
    // A torus turned 90 degrees about Y puts the sweep in the sagittal plane,
    // so the horn rolls back and around the ear rather than flaring sideways.
    addPart(rig.horns,
            bank.torus("wram_horn_curl_" + k, 0.125, 0.032, 0.088 * s, 0.030, 0.030, 0.0, kHalfPi,
                       0.0, 4.8, 8, 20),
            horn, "wildlife_ram_horn_curl_" + k);
    addPart(rig.horns,
            bank.cone("wram_horn_tip_" + k, 0.030, 0.13, 0.132 * s, 0.055, -0.115, 0.62, 0.0,
                      -0.42 * s, 7),
            horn, "wildlife_ram_horn_tip_" + k);
  }

  rig.tail = makeGroup(rig.body, "wildlife_tail", 0.0, 0.74, 0.40);
  rig.tail_base_pitch = -0.60;
  rig.tail->rotation.x = rig.tail_base_pitch;
  addPart(rig.tail, bank.cone("wram_tail", 0.042, 0.13, 0.0, -0.06, 0.0, kPi, 0.0, 0.0, 6), dark,
          "wildlife_ram_tail_mesh");

  rig.leg_fl = makeGroup(rig.model, "leg_fl", 0.145, 0.52, -0.28);
  rig.leg_fr = makeGroup(rig.model, "leg_fr", -0.145, 0.52, -0.28);
  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.150, 0.52, 0.28);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.150, 0.52, 0.28);
  buildQuadLeg(bank, rig.leg_fl, "wram_leg_fl", 0.52, 0.048, 0.032, wool, dark, dark, 0.082);
  buildQuadLeg(bank, rig.leg_fr, "wram_leg_fr", 0.52, 0.048, 0.032, wool, dark, dark, 0.082);
  buildQuadLeg(bank, rig.leg_rl, "wram_leg_rl", 0.52, 0.050, 0.034, wool, dark, dark, 0.082);
  buildQuadLeg(bank, rig.leg_rr, "wram_leg_rr", 0.52, 0.050, 0.034, wool, dark, dark, 0.082);

  rig.body_base_y = 0.0;
  rig.body_drop = 0.12;
  rig.tag_base_y = 1.16;
}

// ---------------------------------------------------------------------------
// Capercaillie: plump bronze-slate game bird, fanned tail, articulate wings.
// ---------------------------------------------------------------------------
void buildCapercaillieRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr plumage =
      tintedPhong(rig, 0x2b2f36u, 0x9a7a44u, 28.0, "wildlife_capercaillie_plumage", true, true);
  const MaterialPtr breast = tintedLambert(rig, 0x1d2a26u, "wildlife_capercaillie_breast");
  const MaterialPtr feather =
      tintedPhong(rig, 0x23282eu, 0x6f5a34u, 18.0, "wildlife_capercaillie_tail", true, true);
  const MaterialPtr wattle =
      tintedGlow(rig, 0xb91c1cu, "wildlife_capercaillie_brow", 0.92, 1.5, true);
  const MaterialPtr beak = tintedLambert(rig, 0xd8c697u, "wildlife_capercaillie_beak", false);
  const MaterialPtr eye = tintedGlow(rig, 0x1a1206u, "wildlife_capercaillie_eye", 0.95, 0.35, true);

  addPart(rig.body, bank.sphere("wcap_body", 0.20, 0.0, 0.30, 0.02, 0.94, 1.00, 1.30, 16, 12),
          plumage, "wildlife_capercaillie_body");
  addPart(rig.body, bank.sphere("wcap_breast", 0.145, 0.0, 0.28, -0.15, 1.00, 0.98, 1.02), breast,
          "wildlife_capercaillie_breast_mesh");

  rig.neck = makeGroup(rig.body, "wildlife_neck", 0.0, 0.38, -0.10);
  rig.neck->rotation.x = -0.52;
  addPart(rig.neck, bank.cyl("wcap_neck", 0.052, 0.070, 0.11, 0.0, 0.05, 0.0, 0.0, 0.0, 0.0, 8),
          plumage, "wildlife_capercaillie_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.11, -0.01);
  rig.head_base_pitch = 0.52;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.sphere("wcap_skull", 0.072, 0.0, 0.01, -0.02, 0.95, 0.90, 1.05), plumage,
          "wildlife_capercaillie_skull");
  addPart(rig.head, bank.cone("wcap_beak", 0.026, 0.10, 0.0, -0.006, -0.10, -kHalfPi, 0.0, 0.0, 7),
          beak, "wildlife_capercaillie_beak_mesh");
  // The crimson eye-brow wattle: the unmistakable capercaillie tell.
  addPart(rig.head, bank.sphere("wcap_brow_l", 0.032, 0.052, 0.038, -0.048, 1.15, 0.70, 1.55),
          wattle, "wildlife_capercaillie_brow_l", false);
  addPart(rig.head, bank.sphere("wcap_brow_r", 0.032, -0.052, 0.038, -0.048, 1.15, 0.70, 1.55),
          wattle, "wildlife_capercaillie_brow_r", false);
  addPart(rig.head, bank.sphere("wcap_eye_l", 0.017, 0.062, 0.012, -0.072), eye,
          "wildlife_capercaillie_eye_l", false);
  addPart(rig.head, bank.sphere("wcap_eye_r", 0.017, -0.062, 0.012, -0.072), eye,
          "wildlife_capercaillie_eye_r", false);

  // Fanned tail feathers: seven flattened blades sweeping up and back.
  rig.tail = makeGroup(rig.body, "wildlife_tail", 0.0, 0.36, 0.20);
  rig.tail_base_pitch = -0.50;
  rig.tail->rotation.x = rig.tail_base_pitch;
  for (int i = 0; i < 7; ++i) {
    const double t = (static_cast<double>(i) - 3.0) / 3.0;
    const std::string k = std::to_string(i);
    addPart(rig.tail,
            bank.box("wcap_tail_fan_" + k, 0.055, 0.016, 0.30, t * 0.11, 0.0, 0.15, 0.0, 0.0,
                     t * 0.42),
            feather, "wildlife_capercaillie_tail_fan_" + k);
  }

  rig.wing_l = makeGroup(rig.model, "wing_l", 0.155, 0.32, -0.02);
  rig.wing_r = makeGroup(rig.model, "wing_r", -0.155, 0.32, -0.02);
  addPart(rig.wing_l, bank.box("wcap_wing_l", 0.30, 0.024, 0.21, 0.17, 0.0, 0.0), plumage,
          "wildlife_capercaillie_wing_l_mesh");
  addPart(rig.wing_r, bank.box("wcap_wing_r", 0.30, 0.024, 0.21, -0.17, 0.0, 0.0), plumage,
          "wildlife_capercaillie_wing_r_mesh");
  addPart(rig.wing_l, bank.box("wcap_wing_l_tip", 0.14, 0.018, 0.15, 0.36, -0.004, 0.03), feather,
          "wildlife_capercaillie_wing_l_tip", false);
  addPart(rig.wing_r, bank.box("wcap_wing_r_tip", 0.14, 0.018, 0.15, -0.36, -0.004, 0.03), feather,
          "wildlife_capercaillie_wing_r_tip", false);

  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.075, 0.16, 0.04);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.075, 0.16, 0.04);
  buildQuadLeg(bank, rig.leg_rl, "wcap_leg_rl", 0.16, 0.020, 0.015, plumage, beak, beak, 0.050);
  buildQuadLeg(bank, rig.leg_rr, "wcap_leg_rr", 0.16, 0.020, 0.015, plumage, beak, beak, 0.050);

  rig.body_base_y = 0.0;
  rig.body_drop = 0.10;
  rig.tag_base_y = 0.84;
}

// ---------------------------------------------------------------------------
// FeralDog: lean patchy-brown hound, pointed ears, lowered tail, alpha crest.
// ---------------------------------------------------------------------------
void buildFeralDogRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr fur = tintedLambert(rig, 0x6b5238u, "wildlife_dog_fur");
  const MaterialPtr patch = tintedLambert(rig, 0x47351fu, "wildlife_dog_patch");
  const MaterialPtr pale = tintedLambert(rig, 0xa2896au, "wildlife_dog_pale");
  const MaterialPtr mane = tintedLambert(rig, 0x2a1f14u, "wildlife_dog_alpha_mane");
  const MaterialPtr eye = tintedGlow(rig, 0x1b1207u, "wildlife_dog_eye", 0.95, 0.40, true);

  addPart(rig.body, bank.sphere("wdog_torso", 0.20, 0.0, 0.52, 0.02, 0.68, 0.74, 1.70, 16, 12),
          fur, "wildlife_dog_torso");
  addPart(rig.body, bank.sphere("wdog_haunch", 0.16, 0.0, 0.52, 0.26, 0.90, 0.92, 0.86), patch,
          "wildlife_dog_haunch");
  addPart(rig.body, bank.sphere("wdog_belly", 0.135, 0.0, 0.45, -0.02, 0.86, 0.52, 1.35), pale,
          "wildlife_dog_belly");

  rig.neck = makeGroup(rig.body, "wildlife_neck", 0.0, 0.62, -0.24);
  rig.neck->rotation.x = -0.50;
  addPart(rig.neck, bank.cyl("wdog_neck", 0.070, 0.090, 0.17, 0.0, 0.08, 0.0, 0.0, 0.0, 0.0, 9),
          fur, "wildlife_dog_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.18, -0.01);
  rig.head_base_pitch = 0.48;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.box("wdog_skull", 0.125, 0.115, 0.17, 0.0, 0.01, -0.03), fur,
          "wildlife_dog_skull");
  addPart(rig.head, bank.box("wdog_snout", 0.075, 0.065, 0.14, 0.0, -0.030, -0.165), patch,
          "wildlife_dog_snout");
  addPart(rig.head, bank.cone("wdog_ear_l", 0.032, 0.105, 0.055, 0.100, 0.015, -0.10, 0.0, -0.24),
          patch, "wildlife_dog_ear_l");
  addPart(rig.head, bank.cone("wdog_ear_r", 0.032, 0.105, -0.055, 0.100, 0.015, -0.10, 0.0, 0.24),
          patch, "wildlife_dog_ear_r");
  addPart(rig.head, bank.sphere("wdog_eye_l", 0.016, 0.048, 0.032, -0.098), eye,
          "wildlife_dog_eye_l", false);
  addPart(rig.head, bank.sphere("wdog_eye_r", 0.016, -0.048, 0.032, -0.098), eye,
          "wildlife_dog_eye_r", false);

  // Pack-alpha crest ridge along the neck and spine; only alphas show it.
  rig.mane = makeGroup(rig.body, "wildlife_mane", 0.0, 0.0, 0.0);
  addPart(rig.mane, bank.box("wdog_mane_ridge", 0.078, 0.090, 0.44, 0.0, 0.655, -0.06, -0.06), mane,
          "wildlife_dog_mane_ridge");
  rig.mane->visible = false;

  rig.tail = makeGroup(rig.body, "wildlife_tail", 0.0, 0.54, 0.30);
  rig.tail_base_pitch = -0.95;
  rig.tail->rotation.x = rig.tail_base_pitch;
  addPart(rig.tail, bank.cyl("wdog_tail", 0.026, 0.042, 0.26, 0.0, -0.13, 0.0, 0.0, 0.0, 0.0, 7),
          fur, "wildlife_dog_tail_mesh");

  rig.leg_fl = makeGroup(rig.model, "leg_fl", 0.095, 0.46, -0.22);
  rig.leg_fr = makeGroup(rig.model, "leg_fr", -0.095, 0.46, -0.22);
  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.105, 0.46, 0.24);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.105, 0.46, 0.24);
  buildQuadLeg(bank, rig.leg_fl, "wdog_leg_fl", 0.46, 0.030, 0.021, fur, patch, pale, 0.060);
  buildQuadLeg(bank, rig.leg_fr, "wdog_leg_fr", 0.46, 0.030, 0.021, fur, patch, pale, 0.060);
  buildQuadLeg(bank, rig.leg_rl, "wdog_leg_rl", 0.46, 0.034, 0.023, fur, patch, pale, 0.060);
  buildQuadLeg(bank, rig.leg_rr, "wdog_leg_rr", 0.46, 0.034, 0.023, fur, patch, pale, 0.060);

  rig.body_base_y = 0.0;
  rig.body_drop = 0.14;
  rig.tag_base_y = 0.94;
}

// ---------------------------------------------------------------------------
// Wolf: large silver-grey timber wolf, bushy tail, glowing amber eyes.
// ---------------------------------------------------------------------------
void buildWolfRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr coat = tintedLambert(rig, 0x8b8f96u, "wildlife_wolf_coat");
  const MaterialPtr back = tintedLambert(rig, 0x4a4f58u, "wildlife_wolf_back");
  const MaterialPtr ruff = tintedLambert(rig, 0xb9bcc2u, "wildlife_wolf_ruff");
  const MaterialPtr eye = tintedGlow(rig, 0xffb020u, "wildlife_wolf_eye", 1.0, 2.4, true);

  addPart(rig.body, bank.sphere("wwolf_torso", 0.235, 0.0, 0.64, 0.02, 0.66, 0.70, 1.78, 16, 12),
          coat, "wildlife_wolf_torso");
  addPart(rig.body, bank.sphere("wwolf_back", 0.215, 0.0, 0.74, 0.02, 0.78, 0.46, 1.60), back,
          "wildlife_wolf_back_mesh");
  addPart(rig.body, bank.sphere("wwolf_haunch", 0.185, 0.0, 0.62, 0.30, 0.94, 0.92, 0.88), coat,
          "wildlife_wolf_haunch");

  rig.neck = makeGroup(rig.body, "wildlife_neck", 0.0, 0.72, -0.28);
  rig.neck->rotation.x = -0.46;
  addPart(rig.neck, bank.cyl("wwolf_neck", 0.135, 0.150, 0.21, 0.0, 0.10, 0.0, 0.0, 0.0, 0.0, 10),
          ruff, "wildlife_wolf_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.22, -0.02);
  rig.head_base_pitch = 0.46;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.box("wwolf_skull", 0.145, 0.135, 0.19, 0.0, 0.01, -0.03), coat,
          "wildlife_wolf_skull");
  addPart(rig.head, bank.box("wwolf_muzzle", 0.088, 0.082, 0.17, 0.0, -0.040, -0.175), back,
          "wildlife_wolf_muzzle");
  addPart(rig.head, bank.cone("wwolf_ear_l", 0.040, 0.115, 0.062, 0.118, 0.010, -0.10, 0.0, -0.20),
          back, "wildlife_wolf_ear_l");
  addPart(rig.head, bank.cone("wwolf_ear_r", 0.040, 0.115, -0.062, 0.118, 0.010, -0.10, 0.0, 0.20),
          back, "wildlife_wolf_ear_r");
  addPart(rig.head, bank.sphere("wwolf_eye_l", 0.020, 0.056, 0.042, -0.103), eye,
          "wildlife_wolf_eye_l", false);
  addPart(rig.head, bank.sphere("wwolf_eye_r", 0.020, -0.056, 0.042, -0.103), eye,
          "wildlife_wolf_eye_r", false);

  // Bushy two-lobe tail.
  rig.tail = makeGroup(rig.body, "wildlife_tail", 0.0, 0.68, 0.36);
  rig.tail_base_pitch = -0.30;
  rig.tail->rotation.x = rig.tail_base_pitch;
  addPart(rig.tail, bank.sphere("wwolf_tail_a", 0.105, 0.0, -0.09, 0.03, 1.00, 1.00, 1.35), coat,
          "wildlife_wolf_tail_a");
  addPart(rig.tail, bank.sphere("wwolf_tail_b", 0.085, 0.0, -0.25, 0.05, 0.92, 0.92, 1.20), ruff,
          "wildlife_wolf_tail_b");

  rig.leg_fl = makeGroup(rig.model, "leg_fl", 0.115, 0.54, -0.26);
  rig.leg_fr = makeGroup(rig.model, "leg_fr", -0.115, 0.54, -0.26);
  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.125, 0.54, 0.28);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.125, 0.54, 0.28);
  buildQuadLeg(bank, rig.leg_fl, "wwolf_leg_fl", 0.54, 0.038, 0.026, coat, back, back, 0.076);
  buildQuadLeg(bank, rig.leg_fr, "wwolf_leg_fr", 0.54, 0.038, 0.026, coat, back, back, 0.076);
  buildQuadLeg(bank, rig.leg_rl, "wwolf_leg_rl", 0.54, 0.042, 0.028, coat, back, back, 0.076);
  buildQuadLeg(bank, rig.leg_rr, "wwolf_leg_rr", 0.54, 0.042, 0.028, coat, back, back, 0.076);

  rig.body_base_y = 0.0;
  rig.body_drop = 0.15;
  rig.tag_base_y = 1.12;
}

// ---------------------------------------------------------------------------
// WildBoar: low barrel chest, sloped shoulders, blocky snout, ivory tusks.
// ---------------------------------------------------------------------------
void buildWildBoarRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr bristle =
      tintedPhong(rig, 0x3a2f26u, 0x6b5a44u, 16.0, "wildlife_boar_bristle", true, true);
  const MaterialPtr hide = tintedLambert(rig, 0x241d16u, "wildlife_boar_hide");
  const MaterialPtr ridge = tintedLambert(rig, 0x191410u, "wildlife_boar_dorsal_ridge");
  const MaterialPtr tusk = tintedPhong(rig, 0xf2ead6u, 0xffffffu, 62.0, "wildlife_boar_tusk", false);
  const MaterialPtr eye = tintedGlow(rig, 0xff9d3cu, "wildlife_boar_eye", 0.9, 1.4, true);

  addPart(rig.body, bank.sphere("wboar_barrel", 0.30, 0.0, 0.54, 0.04, 0.86, 0.62, 1.42, 16, 12),
          bristle, "wildlife_boar_barrel");
  // Sloped shoulders: a taller mass sitting well forward of the hips.
  addPart(rig.body, bank.sphere("wboar_shoulder", 0.26, 0.0, 0.64, -0.24, 0.92, 0.78, 0.86),
          bristle, "wildlife_boar_shoulder");
  addPart(rig.body, bank.box("wboar_dorsal_ridge", 0.10, 0.075, 0.52, 0.0, 0.80, -0.08, 0.14),
          ridge, "wildlife_boar_dorsal_ridge_mesh");

  rig.neck = makeGroup(rig.body, "wildlife_neck", 0.0, 0.56, -0.40);
  rig.neck->rotation.x = -0.18;
  addPart(rig.neck, bank.cyl("wboar_neck", 0.130, 0.160, 0.15, 0.0, 0.07, 0.0, 0.0, 0.0, 0.0, 10),
          bristle, "wildlife_boar_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.16, -0.02);
  rig.head_base_pitch = 0.16;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.box("wboar_skull", 0.20, 0.175, 0.20, 0.0, 0.0, -0.04), bristle,
          "wildlife_boar_skull");
  // Blocky truncated snout: the boar tell.
  addPart(rig.head, bank.box("wboar_snout", 0.135, 0.115, 0.17, 0.0, -0.035, -0.20), hide,
          "wildlife_boar_snout");
  addPart(rig.head, bank.box("wboar_snout_disc", 0.115, 0.095, 0.03, 0.0, -0.045, -0.295), ridge,
          "wildlife_boar_snout_disc");
  addPart(rig.head, bank.cone("wboar_ear_l", 0.048, 0.115, 0.085, 0.090, 0.030, -0.06, 0.0, -0.30),
          hide, "wildlife_boar_ear_l");
  addPart(rig.head, bank.cone("wboar_ear_r", 0.048, 0.115, -0.085, 0.090, 0.030, -0.06, 0.0, 0.30),
          hide, "wildlife_boar_ear_r");
  addPart(rig.head, bank.sphere("wboar_eye_l", 0.019, 0.088, 0.042, -0.105), eye,
          "wildlife_boar_eye_l", false);
  addPart(rig.head, bank.sphere("wboar_eye_r", 0.019, -0.088, 0.042, -0.105), eye,
          "wildlife_boar_eye_r", false);

  // Two gleaming ivory tusks curling up out of the lower jaw.
  rig.tusks = makeGroup(rig.head, "wildlife_tusks", 0.0, -0.055, -0.19);
  for (int side = 0; side < 2; ++side) {
    const double s = (side == 0) ? 1.0 : -1.0;
    const std::string k = (side == 0) ? "l" : "r";
    addPart(rig.tusks,
            bank.cone("wboar_tusk_" + k, 0.026, 0.16, 0.070 * s, 0.048, -0.030, -0.50, 0.0,
                      -0.30 * s, 7),
            tusk, "wildlife_boar_tusk_" + k);
  }

  rig.tail = makeGroup(rig.body, "wildlife_tail", 0.0, 0.58, 0.42);
  rig.tail_base_pitch = -0.38;
  rig.tail->rotation.x = rig.tail_base_pitch;
  addPart(rig.tail, bank.cyl("wboar_tail", 0.018, 0.026, 0.17, 0.0, -0.08, 0.0, 0.0, 0.0, 0.0, 6),
          hide, "wildlife_boar_tail_mesh");

  rig.leg_fl = makeGroup(rig.model, "leg_fl", 0.165, 0.36, -0.26);
  rig.leg_fr = makeGroup(rig.model, "leg_fr", -0.165, 0.36, -0.26);
  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.170, 0.36, 0.28);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.170, 0.36, 0.28);
  buildQuadLeg(bank, rig.leg_fl, "wboar_leg_fl", 0.36, 0.048, 0.036, bristle, hide, hide, 0.086);
  buildQuadLeg(bank, rig.leg_fr, "wboar_leg_fr", 0.36, 0.048, 0.036, bristle, hide, hide, 0.086);
  buildQuadLeg(bank, rig.leg_rl, "wboar_leg_rl", 0.36, 0.050, 0.038, bristle, hide, hide, 0.086);
  buildQuadLeg(bank, rig.leg_rr, "wboar_leg_rr", 0.36, 0.050, 0.038, bristle, hide, hide, 0.086);

  rig.body_base_y = 0.0;
  rig.body_drop = 0.10;
  rig.tag_base_y = 1.06;
}

// ---------------------------------------------------------------------------
// BrownBear: massive dark-umber apex predator that rears up when threatening.
// Authored nose-toward +Z; `model` carries the half turn, which is what makes
// the authored `body->rotation.x = -0.95 * rear_up_ratio` rear the chest UP.
// ---------------------------------------------------------------------------
void buildBrownBearRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr fur = tintedLambert(rig, 0x3b2a1eu, "wildlife_bear_fur");
  const MaterialPtr hump = tintedLambert(rig, 0x2b1d14u, "wildlife_bear_shoulder_hump");
  const MaterialPtr muzzle = tintedLambert(rig, 0x5b4632u, "wildlife_bear_muzzle");
  const MaterialPtr claw = tintedPhong(rig, 0xd9cdb4u, 0xffffffu, 40.0, "wildlife_bear_claw", false);
  const MaterialPtr eye = tintedGlow(rig, 0xffc266u, "wildlife_bear_eye", 1.0, 1.8, true);

  rig.model->rotation.y = kPi;
  const GroupPtr& body = rig.body;
  body->position.set(0.0, kBearBodyPivotY, 0.0);
  rig.body_base_y = kBearBodyPivotY;

  addPart(body, bank.sphere("wbear_torso", 0.42, 0.0, 0.02, 0.04, 0.95, 0.86, 1.34, 18, 12), fur,
          "wildlife_bear_torso");
  addPart(body, bank.sphere("wbear_hump", 0.34, 0.0, 0.21, 0.34, 1.02, 0.82, 0.92), hump,
          "wildlife_bear_shoulder_hump");
  addPart(body, bank.sphere("wbear_haunch", 0.33, 0.0, -0.02, -0.36, 0.98, 0.96, 0.92), fur,
          "wildlife_bear_haunch");

  rig.neck = makeGroup(body, "wildlife_neck", 0.0, 0.14, 0.56);
  rig.neck->rotation.x = 0.36;
  addPart(rig.neck, bank.cyl("wbear_neck", 0.190, 0.230, 0.24, 0.0, 0.09, 0.0, 0.0, 0.0, 0.0, 10),
          fur, "wildlife_bear_neck_mesh");

  rig.head = makeGroup(rig.neck, "wildlife_head", 0.0, 0.24, 0.02);
  rig.head_base_pitch = -0.36;
  rig.head->rotation.x = rig.head_base_pitch;
  addPart(rig.head, bank.sphere("wbear_skull", 0.185, 0.0, 0.02, 0.03, 0.96, 0.92, 1.02), fur,
          "wildlife_bear_skull");
  addPart(rig.head, bank.box("wbear_muzzle", 0.135, 0.115, 0.18, 0.0, -0.045, 0.17), muzzle,
          "wildlife_bear_muzzle_mesh");
  addPart(rig.head, bank.sphere("wbear_ear_l", 0.072, 0.145, 0.135, -0.01, 1.0, 1.0, 0.62), fur,
          "wildlife_bear_ear_l");
  addPart(rig.head, bank.sphere("wbear_ear_r", 0.072, -0.145, 0.135, -0.01, 1.0, 1.0, 0.62), fur,
          "wildlife_bear_ear_r");
  addPart(rig.head, bank.sphere("wbear_eye_l", 0.024, 0.078, 0.055, 0.135), eye,
          "wildlife_bear_eye_l", false);
  addPart(rig.head, bank.sphere("wbear_eye_r", 0.024, -0.078, 0.055, 0.135), eye,
          "wildlife_bear_eye_r", false);

  rig.tail = makeGroup(body, "wildlife_tail", 0.0, 0.02, -0.30);
  rig.tail_base_pitch = 0.25;
  rig.tail->rotation.x = rig.tail_base_pitch;
  addPart(rig.tail, bank.sphere("wbear_tail", 0.070, 0.0, -0.02, -0.04, 1.0, 1.0, 0.72), hump,
          "wildlife_bear_tail_mesh");

  // Thick paws: authored at model level, so the planted hind legs never leave
  // the floor while the animator lifts the front paws during a rear-up.
  rig.leg_fl = makeGroup(rig.model, "leg_fl", 0.30, kBearFrontLegPivotY, 0.46);
  rig.leg_fr = makeGroup(rig.model, "leg_fr", -0.30, kBearFrontLegPivotY, 0.46);
  rig.leg_rl = makeGroup(rig.model, "leg_rl", 0.31, kBearRearLegPivotY, -0.38);
  rig.leg_rr = makeGroup(rig.model, "leg_rr", -0.31, kBearRearLegPivotY, -0.38);
  buildQuadLeg(bank, rig.leg_fl, "wbear_leg_fl", kBearFrontLegPivotY, 0.105, 0.085, fur, hump,
               claw, 0.185);
  buildQuadLeg(bank, rig.leg_fr, "wbear_leg_fr", kBearFrontLegPivotY, 0.105, 0.085, fur, hump,
               claw, 0.185);
  buildQuadLeg(bank, rig.leg_rl, "wbear_leg_rl", kBearRearLegPivotY, 0.115, 0.092, fur, hump, claw,
               0.175);
  buildQuadLeg(bank, rig.leg_rr, "wbear_leg_rr", kBearRearLegPivotY, 0.115, 0.092, fur, hump, claw,
               0.175);

  rig.body_drop = 0.24;
  rig.tag_base_y = 2.00;
}

// ---------------------------------------------------------------------------
// ForestSpider: low chitin cephalothorax, banded abdomen, eight skittering legs,
// glowing venom-green chelicerae.
// ---------------------------------------------------------------------------
void buildForestSpiderRig(GeoBank& bank, AnimalRig& rig) {
  const MaterialPtr chitin =
      tintedPhong(rig, 0x1b1f24u, 0x6f8fa8u, 42.0, "wildlife_spider_chitin", true, true);
  const MaterialPtr band =
      tintedPhong(rig, 0x3a4a52u, 0x9ec4d8u, 30.0, "wildlife_spider_band", true, true);
  const MaterialPtr venom = tintedGlow(rig, 0x7dff5eu, "wildlife_spider_venom", 1.0, 2.8, true);
  const MaterialPtr eye = tintedGlow(rig, 0x9dff7au, "wildlife_spider_eye", 1.0, 2.2, true);

  addPart(rig.body,
          bank.sphere("wspider_cephalo", 0.125, 0.0, 0.235, -0.08, 1.20, 0.82, 1.12, 14, 10),
          chitin, "wildlife_spider_cephalothorax");
  addPart(rig.body,
          bank.sphere("wspider_abdomen", 0.170, 0.0, 0.30, 0.17, 1.05, 1.04, 1.24, 16, 12), chitin,
          "wildlife_spider_abdomen");
  // Banded abdomen: two dark chitin belts ringing the body axis (the torus is
  // already authored in the XY plane, so no rotation is needed).
  addPart(rig.body, bank.torus("wspider_band_a", 0.172, 0.020, 0.0, 0.30, 0.24), band,
          "wildlife_spider_band_a");
  addPart(rig.body, bank.torus("wspider_band_b", 0.172, 0.018, 0.0, 0.30, 0.10), band,
          "wildlife_spider_band_b");

  rig.head = makeGroup(rig.body, "wildlife_head", 0.0, 0.245, -0.20);
  rig.head_base_pitch = 0.0;
  addPart(rig.head, bank.sphere("wspider_eye_l", 0.020, 0.045, 0.020, -0.030), eye,
          "wildlife_spider_eye_l", false);
  addPart(rig.head, bank.sphere("wspider_eye_r", 0.020, -0.045, 0.020, -0.030), eye,
          "wildlife_spider_eye_r", false);
  addPart(rig.head, bank.sphere("wspider_eye_m", 0.014, 0.0, 0.040, -0.040), eye,
          "wildlife_spider_eye_m", false);
  // Venom-green chelicerae: the ambush tell that survives the FLIR pass.
  rig.tusks = makeGroup(rig.head, "wildlife_chelicerae", 0.0, -0.020, -0.045);
  for (int side = 0; side < 2; ++side) {
    const double s = (side == 0) ? 1.0 : -1.0;
    const std::string k = (side == 0) ? "l" : "r";
    addPart(rig.tusks,
            bank.cone("wspider_chelicera_" + k, 0.026, 0.10, 0.032 * s, -0.045, -0.050,
                      -kHalfPi + 0.28, 0.0, 0.0, 6),
            venom, "wildlife_spider_chelicera_" + k, false);
  }

  // Eight skittering legs: four left, four right, each a femur box sweeping out
  // and up from the hip plus a tibia box dropping to a small foot pad.
  rig.spider_legs.clear();
  for (int side = 0; side < 2; ++side) {
    const double s = (side == 0) ? 1.0 : -1.0;
    const std::string ks = (side == 0) ? "l" : "r";
    for (int i = 0; i < 4; ++i) {
      const std::string ki = std::to_string(i);
      const double z = -0.14 + static_cast<double>(i) * 0.10;
      GroupPtr hip = makeGroup(rig.model, "spider_leg_" + ks + ki, 0.075 * s, 0.235, z);
      addPart(hip,
              bank.box("wspider_femur_" + ks, 0.28, 0.030, 0.030, 0.135 * s, 0.045, 0.0, 0.0, 0.0,
                       0.34 * s),
              chitin, "wildlife_spider_femur_" + ks + ki);
      addPart(hip,
              bank.box("wspider_tibia_" + ks, 0.36, 0.024, 0.024, 0.290 * s, -0.075, 0.0, 0.0, 0.0,
                       -1.26 * s),
              chitin, "wildlife_spider_tibia_" + ks + ki);
      addPart(hip,
              bank.cone("wspider_foot_" + ks, 0.016, 0.070, 0.350 * s, -0.230, 0.0, kPi, 0.0, 0.0,
                        6),
              band, "wildlife_spider_foot_" + ks + ki, false);
      rig.spider_legs.push_back(std::move(hip));
    }
  }

  rig.body_base_y = 0.0;
  rig.body_drop = 0.08;
  rig.tag_base_y = 0.72;
}

// ---------------------------------------------------------------------------
// Animation helper
// ---------------------------------------------------------------------------

/// Diagonal four-beat gait shared by every quadruped.
void animateQuadLegs(const AnimalRig& rig, double phase, double amplitude) {
  const double a = std::clamp(amplitude, 0.0, 1.3);
  if (rig.leg_fl) {
    rig.leg_fl->rotation.set(std::sin(phase) * a, 0.0, 0.0);
  }
  if (rig.leg_rr) {
    rig.leg_rr->rotation.set(std::sin(phase + 0.30) * a, 0.0, 0.0);
  }
  if (rig.leg_fr) {
    rig.leg_fr->rotation.set(std::sin(phase + kPi) * a, 0.0, 0.0);
  }
  if (rig.leg_rl) {
    rig.leg_rl->rotation.set(std::sin(phase + kPi + 0.30) * a, 0.0, 0.0);
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Rig construction
// ---------------------------------------------------------------------------

bool Wildlife3DRenderer::registerWildlifeGlbBytes(gameplay::WildlifeKind kind,
                                                  const fs::Bytes& glb_bytes,
                                                  std::string* why) {
  if (glb_bytes.empty()) {
    if (why != nullptr) {
      *why = "empty wildlife GLB payload";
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
    p.shininess = std::clamp((1.0 - gm.roughness) * 90.0, 8.0, 110.0);
    return fs::phong(p);
  };
  fs::gltf::BuiltHierarchy built = fs::gltf::buildHierarchy(model, maker);
  if (!built.root) {
    if (why != nullptr) {
      *why = "buildHierarchy returned null root for wildlife GLB";
    }
    return false;
  }
  glb_templates_[static_cast<std::uint8_t>(kind)] = std::move(built);
  return true;
}

std::size_t Wildlife3DRenderer::loadWildlifeModelsFromDir(const std::string& wildlife_dir) {
  if (wildlife_dir.empty()) {
    return 0u;
  }
  namespace fs_path = std::filesystem;
  std::error_code ec;
  if (!fs_path::exists(wildlife_dir, ec)) {
    return 0u;
  }
  struct WildlifeFileSpec {
    gameplay::WildlifeKind kind;
    const char* filename;
  };
  static constexpr WildlifeFileSpec kWildlifeFiles[] = {
      {gameplay::WildlifeKind::RoeDeer, "roe_deer.glb"},
      {gameplay::WildlifeKind::WildRam, "mountain_ram.glb"},
      {gameplay::WildlifeKind::Capercaillie, "capercaillie.glb"},
      {gameplay::WildlifeKind::FeralDog, "feral_dog.glb"},
      {gameplay::WildlifeKind::Wolf, "wolf.glb"},
      {gameplay::WildlifeKind::WildBoar, "wild_boar.glb"},
      {gameplay::WildlifeKind::BrownBear, "brown_bear.glb"},
      {gameplay::WildlifeKind::ForestSpider, "forest_spider.glb"},
  };
  std::size_t loaded = 0u;
  for (const auto& spec : kWildlifeFiles) {
    const fs_path::path p = fs_path::path(wildlife_dir) / spec.filename;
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
    if (registerWildlifeGlbBytes(spec.kind, bytes, nullptr)) {
      ++loaded;
    }
  }
  return loaded;
}

bool Wildlife3DRenderer::hasWildlifeGlb(gameplay::WildlifeKind kind) const noexcept {
  return glb_templates_.find(static_cast<std::uint8_t>(kind)) != glb_templates_.end();
}

Wildlife3DRenderer::AnimalRig Wildlife3DRenderer::buildAnimalRig(
    gameplay::WildlifeKind kind, std::uint32_t animal_id) {
  AnimalRig rig{};
  rig.kind = kind;

  rig.root = fs::make<fs::Group>();
  rig.root->name =
      std::string("wildlife_rig_") + rigTag(kind) + "_" + std::to_string(animal_id);
  rig.root->rotation.order(fs::Euler::YXZ);
  rig.root->frustumCulled = false;
  rig.root->userData["kind"] = static_cast<double>(static_cast<int>(kind));
  rig.root->userData["animal_id"] = static_cast<double>(animal_id);

  rig.model = makeGroup(rig.root, "wildlife_model", 0.0, 0.0, 0.0);
  rig.body = makeGroup(rig.model, "wildlife_body", 0.0, 0.0, 0.0);
  rig.tag_marker = makeGroup(rig.model, "wildlife_tag_marker", 0.0, 1.0, 0.0);
  rig.tag_marker->visible = false;

  GeoBank bank{&geometry_cache_};

  const auto glb_it = glb_templates_.find(static_cast<std::uint8_t>(kind));
  if (glb_it != glb_templates_.end() && glb_it->second.root) {
    fs::gltf::BuiltHierarchy cloned = fs::gltf::cloneHierarchy(
        glb_it->second, [](const std::string&) { return true; });
    if (cloned.root) {
      rig.uses_glb = true;
      rig.root->userData["uses_glb"] = 1.0;
      // BrownBear rear-up expects `body->rotation.x = -0.95 * rear` to lift the
      // chest upward while facing world -Z, matching the procedural bear rig.
      if (kind == gameplay::WildlifeKind::BrownBear) {
        rig.model->rotation.y = kPi;
        cloned.root->rotation.y = kPi;
      }
      rig.body->add(cloned.root);

      auto bind_node = [&](const char* name) -> GroupPtr {
        const auto it = cloned.nodes.find(name);
        return (it != cloned.nodes.end()) ? it->second : nullptr;
      };
      rig.neck = bind_node("animal_neck");
      rig.head = bind_node("animal_head");
      rig.tail = bind_node("animal_tail");
      if (rig.tail) {
        rig.tail->name = "wildlife_tail";
      }
      rig.mane = bind_node("animal_mane");
      rig.tusks = bind_node("animal_tusks");
      rig.horns = bind_node("animal_horns");
      rig.leg_fl = bind_node("leg_fl");
      rig.leg_fr = bind_node("leg_fr");
      rig.leg_rl = bind_node("leg_rl");
      rig.leg_rr = bind_node("leg_rr");
      rig.wing_l = bind_node("wing_l");
      rig.wing_r = bind_node("wing_r");

      if (kind == gameplay::WildlifeKind::ForestSpider) {
        for (int idx = 0; idx < 8; ++idx) {
          GroupPtr sleg = bind_node(("spider_leg_" + std::to_string(idx)).c_str());
          if (sleg) {
            const char side_ch = (idx < 4) ? 'l' : 'r';
            sleg->name = std::string("spider_leg_") + side_ch + std::to_string(idx % 4);
            rig.spider_legs.push_back(std::move(sleg));
          }
        }
      }

      // Iterative stack walk to register all cloned GLB materials for FLIR & hit-flash.
      std::vector<const fs::Object3D*> stack;
      stack.push_back(cloned.root.get());
      while (!stack.empty()) {
        const fs::Object3D* cur = stack.back();
        stack.pop_back();
        if (cur == nullptr) {
          continue;
        }
        if (cur->isMesh()) {
          if (const auto* mesh = dynamic_cast<const fs::Mesh*>(cur);
              mesh != nullptr && mesh->material) {
            const fs::Material* raw = mesh->material.get();
            bool seen = false;
            for (const auto& existing : rig.tints) {
              if (existing.material.get() == raw) {
                seen = true;
                break;
              }
            }
            if (!seen) {
              const std::string& mn = mesh->material->name;
              const bool is_eye = (mn.find("_eye") != std::string::npos) ||
                                  (mn == "wildlife_spider_venom");
              const bool is_non_flesh =
                  (mn.find("_bone") != std::string::npos) ||
                  (mn.find("_horn") != std::string::npos) ||
                  (mn.find("_tusk") != std::string::npos) ||
                  (mn.find("_antler") != std::string::npos) ||
                  (mn.find("_claw") != std::string::npos) ||
                  (mn.find("_hoof") != std::string::npos) ||
                  (mn.find("_beak") != std::string::npos);
              MaterialTint tint{};
              tint.material = mesh->material;
              tint.base_color.copy(mesh->material->color);
              tint.base_emissive.copy(mesh->material->emissive);
              tint.base_emissive_intensity = mesh->material->emissiveIntensity;
              tint.base_opacity = mesh->material->opacity;
              tint.flesh = !is_non_flesh;
              tint.eye = is_eye;
              rig.tints.push_back(std::move(tint));
            }
          }
        }
        for (const auto& child : cur->children) {
          if (child) {
            stack.push_back(child.get());
          }
        }
      }

      rig.body_base_y = 0.0;
      rig.body_drop = (kind == gameplay::WildlifeKind::ForestSpider) ? 0.08 : 0.22;
      rig.head_base_pitch = 0.0;
      rig.tail_base_pitch = 0.0;
      rig.tag_base_y = authoredHeight(kind) + 0.35;
      buildTagMarker(bank, rig);
      rig.tag_marker->position.y = rig.tag_base_y;
      return rig;
    }
  }

  switch (kind) {
    case gameplay::WildlifeKind::RoeDeer:
      buildRoeDeerRig(bank, rig);
      break;
    case gameplay::WildlifeKind::WildRam:
      buildWildRamRig(bank, rig);
      break;
    case gameplay::WildlifeKind::Capercaillie:
      buildCapercaillieRig(bank, rig);
      break;
    case gameplay::WildlifeKind::FeralDog:
      buildFeralDogRig(bank, rig);
      break;
    case gameplay::WildlifeKind::Wolf:
      buildWolfRig(bank, rig);
      break;
    case gameplay::WildlifeKind::WildBoar:
      buildWildBoarRig(bank, rig);
      break;
    case gameplay::WildlifeKind::BrownBear:
      buildBrownBearRig(bank, rig);
      break;
    case gameplay::WildlifeKind::ForestSpider:
      buildForestSpiderRig(bank, rig);
      break;
  }

  buildTagMarker(bank, rig);
  rig.tag_marker->position.y = rig.tag_base_y;
  return rig;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void Wildlife3DRenderer::init(const std::shared_ptr<fs::Scene>& scene) {
  if (!scene) {
    return;
  }
  // Idempotent: re-initialising against the very same scene keeps every pooled
  // rig, decal and beacon alive (the arena builder may call this repeatedly).
  if (root_ && scene_ == scene) {
    return;
  }
  if (root_) {
    root_->removeFromParent();
    root_.reset();
  }
  scene_ = scene;
  animal_rigs_.clear();
  track_meshes_.clear();
  carcass_rings_.clear();
  geometry_cache_.clear();
  visible_track_count_ = 0;
  visible_blood_track_count_ = 0;
  visible_carcass_ring_count_ = 0;

  root_ = fs::make<fs::Group>();
  root_->name = "step18_wildlife_root";
  root_->frustumCulled = false;
  scene->add(root_);
}

void Wildlife3DRenderer::clear() {
  for (auto& entry : animal_rigs_) {
    if (entry.second.root) {
      entry.second.root->removeFromParent();
    }
  }
  animal_rigs_.clear();
  for (auto& mesh : track_meshes_) {
    if (mesh) {
      mesh->removeFromParent();
    }
  }
  track_meshes_.clear();
  for (auto& mesh : carcass_rings_) {
    if (mesh) {
      mesh->removeFromParent();
    }
  }
  carcass_rings_.clear();
  geometry_cache_.clear();
  visible_track_count_ = 0;
  visible_blood_track_count_ = 0;
  visible_carcass_ring_count_ = 0;
  if (root_) {
    root_->clear();
    root_->removeFromParent();
    root_.reset();
  }
  scene_.reset();
}

const fs::Object3D* Wildlife3DRenderer::animalRigNode(std::uint32_t animal_id) const noexcept {
  const auto it = animal_rigs_.find(animal_id);
  if (it == animal_rigs_.end()) {
    return nullptr;
  }
  return it->second.root.get();
}

// ---------------------------------------------------------------------------
// Per-animal presentation
// ---------------------------------------------------------------------------

void Wildlife3DRenderer::applyMaterialTints(AnimalRig& rig,
                                            const gameplay::WildlifeInstance& animal,
                                            bool thermal_active) {
  const double flash = clamp01(static_cast<double>(animal.hit_flash_s) / kHitFlashWindowS);
  const double signature = clamp01(animal.thermal_signature);
  const bool cold_blooded = signature < 0.35;
  double cooling = 1.0;
  if (!animal.alive) {
    const double age =
        std::isfinite(animal.carcass_age_s) ? std::max(0.0, animal.carcass_age_s) : 0.0;
    cooling = std::clamp(1.0 - age / kCarcassCoolS, 0.14, 1.0);
  }

  for (MaterialTint& tint : rig.tints) {
    if (!tint.material) {
      continue;
    }
    fs::Material& mat = *tint.material;
    if (!thermal_active) {
      mat.color.copy(tint.base_color);
      mat.emissive.copy(tint.base_emissive);
      mat.emissiveIntensity = tint.base_emissive_intensity;
      mat.opacity = tint.base_opacity;
    } else if (tint.eye) {
      if (cold_blooded) {
        mat.color.setRGB(0.12, 0.30, 0.46);
        mat.emissive.setRGB(0.18, 0.42, 0.62);
        mat.emissiveIntensity = tint.base_emissive_intensity * 0.55;
      } else {
        mat.color.setRGB(1.0, 0.96, 0.86);
        mat.emissive.setRGB(1.0, 0.84, 0.52);
        mat.emissiveIntensity = tint.base_emissive_intensity * (0.85 + 0.35 * cooling);
      }
      mat.opacity = tint.base_opacity;
    } else if (!tint.flesh) {
      // Bone, antler and tusk stay cold on the FLIR palette.
      mat.color.setRGB(0.16, 0.21, 0.30);
      mat.emissive.setRGB(0.10, 0.15, 0.24);
      mat.emissiveIntensity = 0.30;
      mat.opacity = tint.base_opacity;
    } else if (cold_blooded) {
      // A cold-blooded spider never lights up: it stays dim slate-blue so the
      // thermal optic does not hand its ambush away.
      mat.color.setRGB(0.13, 0.19, 0.30);
      mat.emissive.setRGB(0.16, 0.30, 0.55);
      mat.emissiveIntensity = 0.34 + 0.10 * cooling;
      mat.opacity = tint.base_opacity;
    } else {
      const double heat = clamp01(signature * cooling);
      const fs::Color hot_body(1.0, 0.88, 0.70);
      const fs::Color hot_glow(1.0, 0.56, 0.16);
      mat.color.copy(mixColor(tint.base_color, hot_body, 0.35 + 0.60 * heat));
      mat.emissive.copy(mixColor(fs::Color(0.10, 0.05, 0.02), hot_glow, heat));
      mat.emissiveIntensity = 0.35 + 1.55 * heat;
      mat.opacity = tint.base_opacity;
    }

    if (flash > 0.0) {
      mat.emissive.setRGB(std::min(1.6, mat.emissive.r + 0.95 * flash),
                          std::min(1.6, mat.emissive.g + 0.24 * flash),
                          std::min(1.6, mat.emissive.b + 0.12 * flash));
      mat.emissiveIntensity += 0.85 * flash;
    }
  }
}

void Wildlife3DRenderer::syncAnimal(AnimalRig& rig,
                                    const gameplay::WildlifeInstance& animal,
                                    bool thermal_active,
                                    double now,
                                    double dt) {
  if (!rig.root) {
    return;
  }
  if (!rig.body) {
    rig.root->visible = false;
    return;
  }

  const Vec3 pos = finiteVec(animal.position) ? animal.position : Vec3{};
  const double yaw = std::isfinite(animal.yaw_rad) ? animal.yaw_rad : 0.0;
  const double phase = std::isfinite(animal.anim_phase_rad) ? animal.anim_phase_rad : now * 4.0;
  const double flap = std::isfinite(animal.wing_flap_phase_rad) ? animal.wing_flap_phase_rad : 0.0;
  const double altitude =
      (std::isfinite(animal.altitude_m) && animal.altitude_m > 0.0) ? animal.altitude_m : 0.0;
  const double scale = (rig.base_scale > 0.0) ? rig.base_scale : 1.0;
  const double speed = std::sqrt(lengthSq(animal.velocity));
  const double speed_norm = clamp01(speed / 7.5);
  const bool dead = !animal.alive;

  rig.root->visible = true;
  rig.root->scale.set(scale, scale, scale);
  rig.root->rotation.set(0.0, yaw, 0.0);

  if (dead) {
    // Carcass: rolled onto its side, sunk into the grass, no gait animation.
    const double age =
        std::isfinite(animal.carcass_age_s) ? std::max(0.0, animal.carcass_age_s) : 0.0;
    const double sink = rig.body_drop * clamp01(age / 1.4);
    rig.root->position.set(pos.x, pos.y + 0.16 * scale - sink * 0.35 * scale, pos.z);
    rig.root->rotation.set(0.0, yaw, 1.45);
    if (rig.body) {
      rig.body->position.y = rig.body_base_y - 0.02;
      rig.body->rotation.x = 0.0;
    }
    if (rig.tag_marker) {
      rig.tag_marker->visible = false;
    }
    if (rig.leg_fl) {
      rig.leg_fl->rotation.set(-0.55, 0.0, 0.0);
    }
    if (rig.leg_fr) {
      rig.leg_fr->rotation.set(-0.35, 0.0, 0.0);
    }
    if (rig.leg_rl) {
      rig.leg_rl->rotation.set(0.30, 0.0, 0.0);
    }
    if (rig.leg_rr) {
      rig.leg_rr->rotation.set(0.18, 0.0, 0.0);
    }
    if (rig.kind == gameplay::WildlifeKind::BrownBear && !rig.uses_glb) {
      // Reset the authored procedural bear pivot heights a rear-up may have displaced.
      if (rig.leg_fl) {
        rig.leg_fl->position.y = kBearFrontLegPivotY;
      }
      if (rig.leg_fr) {
        rig.leg_fr->position.y = kBearFrontLegPivotY;
      }
      if (rig.leg_rl) {
        rig.leg_rl->position.y = kBearRearLegPivotY;
      }
      if (rig.leg_rr) {
        rig.leg_rr->position.y = kBearRearLegPivotY;
      }
    }
    if (rig.neck) {
      rig.neck->rotation.x = -0.12;
    }
    if (rig.head) {
      rig.head->rotation.x = rig.head_base_pitch * 0.4;
    }
    if (rig.wing_l && rig.wing_r) {
      rig.wing_l->rotation.set(0.0, -0.45, 0.10);
      rig.wing_r->rotation.set(0.0, 0.45, -0.10);
    }
    for (const GroupPtr& leg : rig.spider_legs) {
      if (leg) {
        leg->rotation.set(0.0, 0.0, 0.0);
      }
    }
    applyMaterialTints(rig, animal, thermal_active);
    return;
  }

  // --- Airborne game bird -------------------------------------------------
  const bool flying = (animal.kind == gameplay::WildlifeKind::Capercaillie) &&
                      (animal.state == gameplay::WildlifeState::Flight || altitude > 0.05);
  const double climb_rate = (dt > 1e-6) ? (altitude - rig.last_altitude_m) / dt : 0.0;
  rig.last_altitude_m = altitude;

  rig.root->position.set(pos.x, pos.y + altitude, pos.z);
  if (flying) {
    // Pitch slightly into the velocity, nose-up while climbing.
    const double pitch = std::clamp(0.06 * climb_rate, -0.16, 0.24);
    rig.root->rotation.set(pitch, yaw, 0.0);
  }

  const double gait_amp = 0.14 + 0.78 * speed_norm;

  switch (animal.kind) {
    case gameplay::WildlifeKind::RoeDeer:
      animateQuadLegs(rig, phase, gait_amp);
      rig.body->position.y = rig.body_base_y + 0.014 * std::sin(phase * 2.0) * gait_amp;
      rig.body->rotation.x = -0.03 * gait_amp;
      if (rig.neck) {
        rig.neck->rotation.x = -0.46 - 0.10 * gait_amp;
      }
      if (rig.head) {
        rig.head->rotation.x =
            rig.head_base_pitch + 0.10 * gait_amp + 0.04 * std::sin(now * 1.1);
      }
      if (rig.tail) {
        rig.tail->rotation.x = rig.tail_base_pitch - 0.10 * std::sin(now * 5.5 + phase);
      }
      break;

    case gameplay::WildlifeKind::WildRam: {
      animateQuadLegs(rig, phase, gait_amp * 0.92);
      const bool winding = (animal.state == gameplay::WildlifeState::WindupCharge);
      rig.body->position.y = rig.body_base_y + 0.016 * std::sin(phase * 2.0) * gait_amp;
      rig.body->rotation.x = -0.02 * gait_amp;
      if (rig.neck) {
        rig.neck->rotation.x = -0.28 - (winding ? 0.20 : 0.0);
      }
      if (rig.head) {
        rig.head->rotation.x = rig.head_base_pitch - (winding ? 0.22 : 0.0);
        rig.head->rotation.z = 0.05 * std::sin(now * 1.7);
      }
      if (rig.tail) {
        rig.tail->rotation.x = rig.tail_base_pitch - 0.16 * std::sin(now * 6.5);
      }
      break;
    }

    case gameplay::WildlifeKind::Capercaillie: {
      if (flying) {
        // Wings beat rapidly off the shared flap phase; feet trail behind.
        const double beat = 0.30 + 1.00 * std::abs(std::sin(flap));
        if (rig.wing_l) {
          rig.wing_l->rotation.set(0.0, 0.0, beat);
        }
        if (rig.wing_r) {
          rig.wing_r->rotation.set(0.0, 0.0, -beat);
        }
        if (rig.leg_rl) {
          rig.leg_rl->rotation.set(0.85, 0.0, 0.0);
        }
        if (rig.leg_rr) {
          rig.leg_rr->rotation.set(0.75, 0.0, 0.0);
        }
        rig.body->position.y = rig.body_base_y + 0.02 * std::sin(flap * 2.0);
        rig.body->rotation.x = 0.10;
        if (rig.tail) {
          rig.tail->rotation.x = rig.tail_base_pitch - 0.16;
        }
        if (rig.head) {
          rig.head->rotation.x = rig.head_base_pitch + 0.16;
        }
      } else {
        // Tucked on the ground: both wings folded back along the flanks.
        if (rig.wing_l) {
          rig.wing_l->rotation.set(0.0, -1.30, 0.12 + 0.03 * std::sin(now * 1.6));
        }
        if (rig.wing_r) {
          rig.wing_r->rotation.set(0.0, 1.30, -0.12 - 0.03 * std::sin(now * 1.6));
        }
        if (rig.leg_rl) {
          rig.leg_rl->rotation.set(std::sin(phase) * 0.42 * gait_amp, 0.0, 0.0);
        }
        if (rig.leg_rr) {
          rig.leg_rr->rotation.set(std::sin(phase + kPi) * 0.42 * gait_amp, 0.0, 0.0);
        }
        rig.body->position.y = rig.body_base_y + 0.010 * std::sin(phase * 2.2);
        rig.body->rotation.x = 0.0;
        if (rig.head) {
          rig.head->rotation.x = rig.head_base_pitch + 0.10 * std::sin(now * 2.4);
          rig.head->rotation.y = 0.16 * std::sin(now * 0.9);
        }
        if (rig.tail) {
          rig.tail->rotation.x = rig.tail_base_pitch - 0.08 * std::sin(now * 1.9);
        }
      }
      break;
    }

    case gameplay::WildlifeKind::FeralDog:
      animateQuadLegs(rig, phase * 1.15, gait_amp);
      rig.body->position.y = rig.body_base_y + 0.020 * std::sin(phase * 2.3) * gait_amp;
      rig.body->rotation.x = -0.05 * gait_amp;
      if (rig.mane) {
        rig.mane->visible = animal.is_pack_alpha;
      }
      if (rig.neck) {
        rig.neck->rotation.x = -0.50 - 0.08 * gait_amp;
      }
      if (rig.head) {
        rig.head->rotation.x = rig.head_base_pitch + 0.08 * gait_amp;
      }
      if (rig.tail) {
        rig.tail->rotation.x = rig.tail_base_pitch + 0.18 * gait_amp;
        rig.tail->rotation.y = 0.22 * std::sin(now * 4.4);
      }
      break;

    case gameplay::WildlifeKind::Wolf: {
      const bool stalking = (animal.state == gameplay::WildlifeState::Flank);
      animateQuadLegs(rig, phase * 1.05, gait_amp * (stalking ? 0.70 : 1.0));
      const double crouch = stalking ? 0.075 : 0.0;
      rig.body->position.y = rig.body_base_y + 0.016 * std::sin(phase * 2.2) * gait_amp - crouch;
      rig.body->rotation.x = -0.05 * gait_amp - (stalking ? 0.10 : 0.0);
      if (rig.neck) {
        rig.neck->rotation.x = -0.46 - (stalking ? 0.10 : 0.0);
      }
      if (rig.head) {
        rig.head->rotation.x =
            rig.head_base_pitch + (stalking ? 0.16 : 0.0) + 0.05 * std::sin(now * 1.4);
      }
      if (rig.tail) {
        rig.tail->rotation.x = rig.tail_base_pitch - (stalking ? 0.30 : 0.06) +
                               0.10 * std::sin(now * 2.6);
      }
      break;
    }

    case gameplay::WildlifeKind::WildBoar: {
      animateQuadLegs(rig, phase * 1.25, gait_amp * 0.92);
      const bool lowered = (animal.state == gameplay::WildlifeState::WindupCharge) ||
                           (animal.state == gameplay::WildlifeState::Charge);
      const double head_down = lowered ? 0.38 : 0.0;
      rig.body->position.y = rig.body_base_y + 0.014 * std::sin(phase * 2.4) * gait_amp;
      rig.body->rotation.x = -0.04 * gait_amp + head_down * 0.16;
      if (rig.neck) {
        rig.neck->rotation.x = -0.18 - head_down * 0.30;
      }
      if (rig.head) {
        rig.head->rotation.x = rig.head_base_pitch - head_down + 0.04 * std::sin(now * 2.1);
      }
      if (rig.tusks) {
        rig.tusks->rotation.x = -head_down * 0.30;
      }
      if (rig.tail) {
        rig.tail->rotation.x = rig.tail_base_pitch - 0.18 * std::sin(now * 3.4);
      }
      break;
    }

    case gameplay::WildlifeKind::BrownBear: {
      const double rear = clamp01(animal.rear_up_ratio);
      // Rearing lifts the whole silhouette onto its hind legs, then the torso
      // hinges at the hip pivot so the chest and head come up and forward.
      rig.root->position.y = pos.y + 0.42 * rear * scale;
      rig.body->position.y = rig.body_base_y + 0.06 * rear;
      rig.body->rotation.x = -0.95 * rear;
      animateQuadLegs(rig, phase * 0.85, gait_amp * 0.92);
      // The forepaws leave the floor and paw the air as the chest rises.
      if (rig.leg_fl) {
        if (!rig.uses_glb) {
          rig.leg_fl->position.y = kBearFrontLegPivotY + 1.05 * rear;
        }
        rig.leg_fl->rotation.set(std::sin(phase) * gait_amp * 0.92 + 1.15 * rear, 0.0,
                                 0.12 * rear);
      }
      if (rig.leg_fr) {
        if (!rig.uses_glb) {
          rig.leg_fr->position.y = kBearFrontLegPivotY + 1.05 * rear;
        }
        rig.leg_fr->rotation.set(std::sin(phase + kPi) * gait_amp * 0.92 + 1.02 * rear, 0.0,
                                 -0.12 * rear);
      }
      if (rig.neck) {
        rig.neck->rotation.x = 0.36 - 0.26 * rear;
      }
      if (rig.head) {
        rig.head->rotation.x = rig.head_base_pitch - 0.28 * rear + 0.05 * std::sin(now * 1.6);
      }
      // The root lift carries the whole rig up; counter it on the planted hind
      // legs so the rear paws never leave the forest floor.
      if (!rig.uses_glb) {
        if (rig.leg_rl) {
          rig.leg_rl->position.y = kBearRearLegPivotY - 0.42 * rear;
        }
        if (rig.leg_rr) {
          rig.leg_rr->position.y = kBearRearLegPivotY - 0.42 * rear;
        }
      }
      break;
    }

    case gameplay::WildlifeKind::ForestSpider: {
      // Alternating gait: the four left legs and the four right legs sit in
      // opposing halves of the cycle, each slot a little out of step.
      int index = 0;
      for (const GroupPtr& leg : rig.spider_legs) {
        if (!leg) {
          ++index;
          continue;
        }
        const bool left = (index < 4);
        const int slot = left ? index : (index - 4);
        const double leg_phase =
            phase * 1.6 + static_cast<double>(slot) * 0.62 + (left ? 0.0 : kPi);
        const double swing = (0.10 + 0.26 * speed_norm) * std::sin(leg_phase);
        const double rise =
            (0.06 + 0.20 * speed_norm) * std::max(0.0, std::sin(leg_phase + kHalfPi));
        leg->rotation.set(0.0, swing, (left ? 1.0 : -1.0) * rise);
        ++index;
      }
      rig.body->position.y = rig.body_base_y + 0.010 * std::sin(phase * 3.2);
      rig.body->rotation.x = 0.0;
      if (rig.head) {
        rig.head->rotation.x = rig.head_base_pitch + 0.05 * std::sin(now * 3.1);
      }
      break;
    }
  }

  // Hit-reaction shudder across the whole silhouette.
  const double flash = clamp01(static_cast<double>(animal.hit_flash_s) / kHitFlashWindowS);
  if (flash > 0.0) {
    rig.root->rotation.z += 0.06 * flash * std::sin(now * 44.0);
  }

  // --- Optical tag chevron -----------------------------------------------
  if (rig.tag_marker) {
    const bool tagged = std::isfinite(animal.spotted_s) && animal.spotted_s > 0.0;
    rig.tag_marker->visible = tagged;
    if (tagged) {
      rig.tag_marker->position.y = rig.tag_base_y + 0.05 * std::sin(now * 2.6);
      rig.tag_marker->rotation.set(0.0, now * 2.4, 0.0);
      // Fade the chevron out over the last 3 s of the optics tag.
      const double remaining = clamp01(static_cast<double>(animal.spotted_s) / 3.0);
      for (const MaterialPtr& mat : rig.tag_materials) {
        if (mat) {
          mat->opacity = 0.35 + 0.60 * remaining;
        }
      }
    }
  }

  applyMaterialTints(rig, animal, thermal_active);

  // The venom-green chelicerae keep their slow drip pulse on top of the palette,
  // dimmed but never extinguished by the FLIR pass (the body is what goes cold).
  if (animal.kind == gameplay::WildlifeKind::ForestSpider) {
    const double drip = 0.80 + 0.20 * pulseWave(now, 3.2, phase);
    for (MaterialTint& tint : rig.tints) {
      if (tint.material && tint.material->name == "wildlife_spider_venom") {
        tint.material->emissiveIntensity =
            tint.base_emissive_intensity * drip * (thermal_active ? 0.40 : 1.0);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Pooled ground sign and harvest beacons
// ---------------------------------------------------------------------------

void Wildlife3DRenderer::ensureTrackMesh(std::size_t index) {
  while (track_meshes_.size() <= index) {
    GeoBank bank{&geometry_cache_};
    MaterialPtr mat = fs::basic({
        .color = fs::Color(0x3a2a1cu),
        .transparent = true,
        .opacity = 0.60,
        .side = fs::Side::Double,
        .depthWrite = false,
        .fog = true,
        .blending = fs::Blending::Normal,
        .name = "wildlife_track_decal_" + std::to_string(track_meshes_.size()),
    });
    MeshPtr mesh = fs::make<fs::Mesh>(
        bank.box("wildlife_track_sign", 0.17, 0.014, 0.30, 0.0, 0.0, 0.0), mat);
    mesh->name = "wildlife_track_" + std::to_string(track_meshes_.size());
    mesh->castShadow = false;
    mesh->receiveShadow = false;
    mesh->frustumCulled = false;
    mesh->visible = false;
    if (root_) {
      root_->add(mesh);
    }
    track_meshes_.push_back(std::move(mesh));
  }
}

void Wildlife3DRenderer::ensureCarcassRing(std::size_t index) {
  while (carcass_rings_.size() <= index) {
    GeoBank bank{&geometry_cache_};
    MaterialPtr mat = fs::basic({
        .color = fs::Color(0xffb020u),
        .transparent = true,
        .opacity = 0.42,
        .side = fs::Side::Double,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Additive,
        .emissive = fs::Color(0xffb020u),
        .emissiveIntensity = 1.4,
        .name = "wildlife_carcass_beacon_" + std::to_string(carcass_rings_.size()),
    });
    MeshPtr ring = fs::make<fs::Mesh>(
        bank.torus("wildlife_carcass_ring", 0.55, 0.035, 0.0, 0.0, 0.0, kHalfPi, 0.0, 0.0, kPi * 2.0,
                   8, 30),
        mat);
    ring->name = "wildlife_carcass_ring_" + std::to_string(carcass_rings_.size());
    ring->castShadow = false;
    ring->receiveShadow = false;
    ring->frustumCulled = false;
    ring->visible = false;
    if (root_) {
      root_->add(ring);
    }
    carcass_rings_.push_back(std::move(ring));
  }
}

// ---------------------------------------------------------------------------
// Frame sync
// ---------------------------------------------------------------------------

void Wildlife3DRenderer::sync(const gameplay::WildlifeAndHuntingSystem& sys,
                              bool thermal_active,
                              double elapsed_s,
                              double dt_s) {
  if (!root_) {
    return;
  }
  const double now = std::isfinite(elapsed_s) ? elapsed_s : 0.0;
  const double dt = std::isfinite(dt_s) ? std::clamp(dt_s, 0.0, 0.1) : 0.0;
  visible_track_count_ = 0;
  visible_blood_track_count_ = 0;
  visible_carcass_ring_count_ = 0;

  // -------------------------------------------------------------------------
  // 1) Animal rigs: build on demand, animate, prune harvested / removed bodies.
  // -------------------------------------------------------------------------
  std::vector<std::uint32_t> live_ids;
  live_ids.reserve(sys.animals().size());

  for (const gameplay::WildlifeInstance& animal : sys.animals()) {
    if (animal.animal_id == 0u) {
      continue;
    }
    // A harvested or spoiled carcass is gone from the world: never draw it.
    if (!animal.alive && !animal.carcass_harvestable) {
      continue;
    }
    live_ids.push_back(animal.animal_id);

    auto it = animal_rigs_.find(animal.animal_id);
    if (it == animal_rigs_.end()) {
      AnimalRig fresh = buildAnimalRig(animal.kind, animal.animal_id);
      if (!fresh.root) {
        continue;
      }
      const double authored = authoredHeight(animal.kind);
      const double wanted = (std::isfinite(animal.height_m) && animal.height_m > 0.2)
                                ? animal.height_m
                                : authored;
      fresh.base_scale = std::clamp(wanted / authored, 0.85, 1.35);
      if (animal.kind == gameplay::WildlifeKind::FeralDog && animal.is_pack_alpha) {
        fresh.base_scale *= 1.12;
      }
      root_->add(fresh.root);
      it = animal_rigs_.emplace(animal.animal_id, std::move(fresh)).first;
    } else if (it->second.kind != animal.kind ||
               it->second.uses_glb != hasWildlifeGlb(animal.kind)) {
      // Never draw the wrong silhouette or stale procedural rig once a sculpted GLB arrives.
      const double keep_scale = it->second.base_scale;
      if (it->second.root) {
        it->second.root->removeFromParent();
      }
      AnimalRig rebuilt = buildAnimalRig(animal.kind, animal.animal_id);
      if (!rebuilt.root) {
        animal_rigs_.erase(it);
        continue;
      }
      rebuilt.base_scale = keep_scale;
      root_->add(rebuilt.root);
      it->second = std::move(rebuilt);
    }

    AnimalRig& rig = it->second;
    syncAnimal(rig, animal, thermal_active, now, dt);
  }

  // Prune rigs whose animal left the system entirely.
  const std::unordered_set<std::uint32_t> live_set(live_ids.begin(), live_ids.end());
  for (auto it = animal_rigs_.begin(); it != animal_rigs_.end();) {
    if (live_set.find(it->first) == live_set.end()) {
      if (it->second.root) {
        it->second.root->removeFromParent();
      }
      it = animal_rigs_.erase(it);
    } else {
      ++it;
    }
  }

  // -------------------------------------------------------------------------
  // 2) Ground sign: pooled hoof / paw decals and crimson blood spoor.
  // -------------------------------------------------------------------------
  const auto& tracks = sys.tracks();
  const std::size_t first =
      (tracks.size() > kMaxTrackMeshes) ? (tracks.size() - kMaxTrackMeshes) : 0u;
  std::size_t slot = 0;
  GeoBank bank{&geometry_cache_};
  for (std::size_t i = first; i < tracks.size(); ++i, ++slot) {
    ensureTrackMesh(slot);
    const gameplay::AnimalTrackPoint& track = tracks[i];
    MeshPtr& mesh = track_meshes_[slot];
    if (!mesh) {
      continue;
    }
    const Vec3 tp = finiteVec(track.position) ? track.position : Vec3{};
    const double yaw = std::isfinite(track.yaw_rad) ? track.yaw_rad : 0.0;
    const double visibility = clamp01(std::isfinite(track.visibility) ? track.visibility : 0.5);
    const double foot = trackFootScale(track.kind);

    mesh->visible = true;
    mesh->position.set(tp.x, tp.y + 0.03, tp.z);
    mesh->rotation.set(0.0, yaw, 0.0);
    if (track.is_blood) {
      mesh->geometry = bank.cyl("wildlife_track_blood", 0.105, 0.115, 0.012, 0.0, 0.0, 0.0, 0.0, 0.0,
                                0.0, 14);
      const double size = (0.75 + 0.45 * visibility) * foot;
      mesh->scale.set(size, 1.0, size * 0.86);
      ++visible_blood_track_count_;
    } else {
      mesh->geometry = bank.box("wildlife_track_sign", 0.17, 0.014, 0.30, 0.0, 0.0, 0.0);
      const double size = (0.66 + 0.52 * visibility) * foot;
      mesh->scale.set(size, 1.0, size);
    }
    if (mesh->material) {
      fs::Material& mat = *mesh->material;
      if (track.is_blood) {
        // Vivid crimson wound spoor with just enough emissive lift to read at dusk.
        mat.color.setHex(0xb91c1cu);
        mat.emissive.setHex(0x7f1010u);
        mat.emissiveIntensity = 0.55 + 0.45 * visibility;
        mat.opacity = 0.62 + 0.32 * visibility;
      } else {
        // Crystal clear in winter snow, barely there in high summer grass.
        const std::uint32_t earth =
            (visibility > 0.80) ? 0x2a1d12u : ((visibility > 0.60) ? 0x352517u : 0x3f2d1bu);
        mat.color.setHex(earth);
        mat.emissive.setRGB(0.0, 0.0, 0.0);
        mat.emissiveIntensity = 0.0;
        mat.opacity = 0.18 + 0.68 * visibility;
      }
    }
    ++visible_track_count_;
  }
  for (std::size_t i = slot; i < track_meshes_.size(); ++i) {
    if (track_meshes_[i]) {
      track_meshes_[i]->visible = false;
    }
  }

  // -------------------------------------------------------------------------
  // 3) Harvest beacons: a pulsing warm-amber ring around every unharvested
  //    carcass so the quarry stays findable in tall forest grass.
  // -------------------------------------------------------------------------
  std::size_t ring_index = 0;
  for (const gameplay::WildlifeInstance& animal : sys.animals()) {
    if (animal.alive || !animal.carcass_harvestable) {
      continue;
    }
    if (ring_index >= kMaxCarcassRings) {
      break;
    }
    ensureCarcassRing(ring_index);
    MeshPtr& ring = carcass_rings_[ring_index];
    ++ring_index;
    if (!ring) {
      continue;
    }
    const Vec3 cp = finiteVec(animal.position) ? animal.position : Vec3{};
    const double age =
        std::isfinite(animal.carcass_age_s) ? std::max(0.0, animal.carcass_age_s) : 0.0;
    // The beacon fades as the carcass spoils, and breathes so grass never hides it.
    const double life = std::clamp(1.0 - age / 600.0, 0.0, 1.0);
    const double breathe = pulseWave(now, 2.2, static_cast<double>(animal.animal_id) * 1.7);
    const double radius = std::max(0.55, static_cast<double>(animal.radius_m) * 1.6);
    ring->visible = true;
    ring->position.set(cp.x, cp.y + 0.045, cp.z);
    ring->rotation.set(0.0, now * 0.6 + static_cast<double>(animal.animal_id), 0.0);
    const double s = radius * (0.94 + 0.10 * breathe);
    ring->scale.set(s, 1.0, s);
    if (ring->material) {
      ring->material->opacity = (0.20 + 0.30 * breathe) * (0.35 + 0.65 * life);
      ring->material->emissiveIntensity = 0.85 + 1.15 * breathe;
    }
    ++visible_carcass_ring_count_;
  }
  for (std::size_t i = ring_index; i < carcass_rings_.size(); ++i) {
    if (carcass_rings_[i]) {
      carcass_rings_[i]->visible = false;
    }
  }
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
