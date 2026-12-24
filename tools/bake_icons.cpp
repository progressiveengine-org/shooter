// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Offline 3D-to-2D studio inventory icon baker using Progressive Engine's
 * headless OpenGL ES 3.2 renderer (`fs::Renderer` + `fs::gltf::parseGlb`).
 *
 * Renders each CC0 Poly Haven `.glb` model and clean-room procedural gear piece
 * once into a transparent 128x128 RGBA PNG (`256x256` 2x supersampled) for direct
 * use inside native and WebAssembly Grid Inventory & Quickbar UI panels.
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "platform/native/native.h"

#if defined(FS_NATIVE_GL)
#include <GLES3/gl3.h>
#endif

#if defined(FS_HAVE_PNG)
#include <png.h>
#endif

namespace {

bool readFileBytes(const std::filesystem::path& path, fs::Bytes& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) {
    return false;
  }
  const auto sz = f.tellg();
  if (sz <= 0) {
    return false;
  }
  out.resize(static_cast<std::size_t>(sz));
  f.seekg(0, std::ios::beg);
  return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

bool writePngRgba(const std::filesystem::path& path,
                  int width,
                  int height,
                  const std::vector<std::uint8_t>& rgba) {
#if defined(FS_HAVE_PNG)
  FILE* fp = std::fopen(path.c_str(), "wb");
  if (!fp) {
    return false;
  }
  png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
  if (!png) {
    std::fclose(fp);
    return false;
  }
  png_infop info = png_create_info_struct(png);
  if (!info || setjmp(png_jmpbuf(png))) {
    png_destroy_write_struct(&png, &info);
    std::fclose(fp);
    return false;
  }
  png_init_io(png, fp);
  png_set_IHDR(png,
               info,
               static_cast<png_uint_32>(width),
               static_cast<png_uint_32>(height),
               8,
               PNG_COLOR_TYPE_RGBA,
               PNG_INTERLACE_NONE,
               PNG_COMPRESSION_TYPE_DEFAULT,
               PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png, info);

  std::vector<png_bytep> rows(static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    rows[static_cast<std::size_t>(y)] =
        const_cast<png_bytep>(rgba.data() + static_cast<std::size_t>(y) * width * 4u);
  }
  png_write_image(png, rows.data());
  png_write_end(png, nullptr);
  png_destroy_write_struct(&png, &info);
  std::fclose(fp);
  return true;
#else
  (void)path;
  (void)width;
  (void)height;
  (void)rgba;
  return false;
#endif
}

struct StudioRig {
  std::shared_ptr<fs::Scene> scene;
  std::shared_ptr<fs::Camera> camera;
  std::shared_ptr<fs::Group> subject_root;

  void init() {
    scene = fs::make<fs::Scene>();
    camera = fs::perspectiveCamera(34.0, 1.0, 0.02, 50.0);

    auto amb = fs::ambientLight(fs::Color(0xD8E0D6), 1.05);
    auto hemi = fs::hemisphereLight(fs::Color(0xF6F2E8), fs::Color(0x303B34), 0.75);
    auto key = fs::directionalLight(fs::Color(0xFFF6E4), 2.2);
    key->position.set(2.4, 3.2, 3.0);
    auto rim = fs::directionalLight(fs::Color(0x98C6E8), 1.15);
    rim->position.set(-2.6, 1.8, -2.4);

    scene->add(amb);
    scene->add(hemi);
    scene->add(key);
    scene->add(rim);

    subject_root = fs::make<fs::Group>();
    scene->add(subject_root);
  }
};

struct BoxBounds {
  fs::Vector3 lo{1e9, 1e9, 1e9};
  fs::Vector3 hi{-1e9, -1e9, -1e9};
  bool valid = false;

  void expand(const fs::Vector3& p) {
    lo.x = std::min(lo.x, p.x);
    lo.y = std::min(lo.y, p.y);
    lo.z = std::min(lo.z, p.z);
    hi.x = std::max(hi.x, p.x);
    hi.y = std::max(hi.y, p.y);
    hi.z = std::max(hi.z, p.z);
    valid = true;
  }
};

void computeBoundsRecursive(const fs::Object3D& obj,
                            const fs::Matrix4& parent_world,
                            BoxBounds& out) {
  fs::Matrix4 local;
  local.compose(obj.position, obj.quaternion, obj.scale);
  fs::Matrix4 world;
  world.multiplyMatrices(parent_world, local);

  if (obj.type == fs::ObjectType::Mesh || obj.type == fs::ObjectType::SkinnedMesh) {
    const auto& mesh = static_cast<const fs::Mesh&>(obj);
    if (mesh.geometry && mesh.geometry->position()) {
      const auto& pos = *mesh.geometry->position();
      const std::size_t n = pos.count();
      for (std::size_t i = 0; i < n; ++i) {
        fs::Vector3 v(pos.getX(i), pos.getY(i), pos.getZ(i));
        v.applyMatrix4(world);
        out.expand(v);
      }
    }
  }
  for (const auto& ch : obj.children) {
    if (ch) {
      computeBoundsRecursive(*ch, world, out);
    }
  }
}

void addBoxPart(const std::shared_ptr<fs::Group>& g,
                double sx,
                double sy,
                double sz,
                double px,
                double py,
                double pz,
                uint32_t hex_color,
                double rx = 0.0,
                double ry = 0.0,
                double rz = 0.0) {
  auto geo = fs::boxGeometry(sx, sy, sz);
  auto mat = fs::phong(fs::MaterialParams{.color = fs::Color(hex_color), .shininess = 42.0});
  auto m = fs::make<fs::Mesh>(geo, mat);
  m->position.set(px, py, pz);
  m->rotation.set(rx, ry, rz);
  g->add(m);
}

void addCylPart(const std::shared_ptr<fs::Group>& g,
                double r_top,
                double r_bot,
                double h,
                int segs,
                double px,
                double py,
                double pz,
                uint32_t hex_color,
                double rx = 0.0,
                double ry = 0.0,
                double rz = 0.0) {
  auto geo = fs::cylinderGeometry(r_top, r_bot, h, segs);
  auto mat = fs::phong(fs::MaterialParams{.color = fs::Color(hex_color), .shininess = 55.0});
  auto m = fs::make<fs::Mesh>(geo, mat);
  m->position.set(px, py, pz);
  m->rotation.set(rx, ry, rz);
  g->add(m);
}

std::shared_ptr<fs::Group> buildProceduralGear(const std::string& id) {
  auto g = fs::make<fs::Group>();
  constexpr double kHalfPi = 1.5707963267948966;

  if (id == "armor_plate") {
    // SAPI ballistic ceramic plate with beveled top corners and tactical carrier webbing.
    addBoxPart(g, 0.26, 0.32, 0.032, 0.0, 0.0, 0.0, 0x35443C);
    addBoxPart(g, 0.22, 0.28, 0.036, 0.0, 0.0, 0.0, 0x4C6258);
    addBoxPart(g, 0.27, 0.04, 0.042, 0.0, 0.07, 0.0, 0x262C28);
    addBoxPart(g, 0.27, 0.04, 0.042, 0.0, -0.07, 0.0, 0x262C28);
    addBoxPart(g, 0.10, 0.035, 0.045, 0.0, 0.11, 0.004, 0xD8A948);
  } else if (id == "smoke_can") {
    // M18-style cylindrical tactical smoke grenade canister.
    addCylPart(g, 0.040, 0.040, 0.155, 20, 0.0, 0.0, 0.0, 0x526449);
    addCylPart(g, 0.0415, 0.0415, 0.030, 20, 0.0, 0.035, 0.0, 0xD8A948);
    addCylPart(g, 0.016, 0.020, 0.032, 16, 0.0, 0.090, 0.0, 0x7A8280);
    addBoxPart(g, 0.014, 0.105, 0.008, 0.042, 0.038, 0.0, 0x363D3B, 0.0, 0.0, -0.15);
  } else if (id == "suppressor") {
    // Cylindrical tactical rifle suppressor with mounting collar and cooling flutes.
    addCylPart(g, 0.022, 0.022, 0.24, 24, 0.0, 0.0, 0.0, 0x2E3436, 0.0, 0.0, kHalfPi);
    addCylPart(g, 0.026, 0.026, 0.035, 24, -0.105, 0.0, 0.0, 0x566062, 0.0, 0.0, kHalfPi);
    addCylPart(g, 0.024, 0.024, 0.018, 24, 0.112, 0.0, 0.0, 0x1E2324, 0.0, 0.0, kHalfPi);
  } else if (id == "scope_4x") {
    // 4x tactical optical scope with objective bell, adjustment turrets, and rail rings.
    addCylPart(g, 0.019, 0.019, 0.28, 20, 0.0, 0.0, 0.0, 0x262C2B, 0.0, 0.0, kHalfPi);
    addCylPart(g, 0.028, 0.022, 0.085, 22, 0.115, 0.0, 0.0, 0x202626, 0.0, 0.0, kHalfPi);
    addCylPart(g, 0.024, 0.021, 0.055, 20, -0.120, 0.0, 0.0, 0x202626, 0.0, 0.0, kHalfPi);
    addCylPart(g, 0.010, 0.010, 0.026, 14, 0.0, 0.028, 0.0, 0x6A746E);
    addBoxPart(g, 0.024, 0.036, 0.032, -0.05, -0.026, 0.0, 0x3D4642);
    addBoxPart(g, 0.024, 0.036, 0.032, 0.05, -0.026, 0.0, 0x3D4642);
    addCylPart(g, 0.025, 0.025, 0.008, 20, 0.156, 0.0, 0.0, 0x4EA4CC, 0.0, 0.0, kHalfPi);
  } else if (id == "red_dot") {
    // Compact reflex red-dot optic with emitter hood and rail mount.
    addBoxPart(g, 0.085, 0.020, 0.038, 0.0, -0.022, 0.0, 0x2C3330);
    addCylPart(g, 0.024, 0.024, 0.072, 20, 0.0, 0.012, 0.0, 0x323A38, 0.0, 0.0, kHalfPi);
    addCylPart(g, 0.018, 0.018, 0.008, 18, 0.035, 0.012, 0.0, 0xCC4444, 0.0, 0.0, kHalfPi);
  } else if (id == "vertical_grip") {
    // Rail-mounted tactical foregrip.
    addBoxPart(g, 0.060, 0.024, 0.034, 0.0, 0.055, 0.0, 0x2B3130);
    addCylPart(g, 0.018, 0.016, 0.115, 16, 0.0, -0.008, 0.0, 0x3A423F);
    addCylPart(g, 0.020, 0.020, 0.014, 16, 0.0, -0.068, 0.0, 0x232826);
  } else if (id == "ext_mag") {
    // Curved extended 45-round rifle magazine.
    addBoxPart(g, 0.066, 0.145, 0.026, 0.0, 0.055, 0.0, 0x363D3A, 0.0, 0.0, -0.10);
    addBoxPart(g, 0.064, 0.115, 0.025, 0.024, -0.065, 0.0, 0x2F3532, 0.0, 0.0, -0.28);
    addBoxPart(g, 0.070, 0.016, 0.030, 0.042, -0.122, 0.0, 0xD8A948, 0.0, 0.0, -0.28);
  } else if (id == "carbine_556") {
    // Detailed tactical 5.56 carbine silhouette.
    addBoxPart(g, 0.28, 0.072, 0.044, 0.0, 0.0, 0.0, 0x38403D);       // receiver
    addBoxPart(g, 0.24, 0.054, 0.046, 0.25, 0.008, 0.0, 0x2E3533);    // handguard
    addCylPart(g, 0.012, 0.012, 0.26, 16, 0.44, 0.012, 0.0, 0x222726, 0.0, 0.0, kHalfPi);  // barrel
    addBoxPart(g, 0.24, 0.095, 0.036, -0.25, -0.012, 0.0, 0x323A36);  // stock
    addBoxPart(g, 0.042, 0.115, 0.032, -0.07, -0.082, 0.0, 0x242A28, 0.0, 0.0, 0.24);      // grip
    addBoxPart(g, 0.056, 0.145, 0.026, 0.07, -0.098, 0.0, 0x4C5248, 0.0, 0.0, -0.18);      // mag
    addBoxPart(g, 0.34, 0.014, 0.024, 0.08, 0.044, 0.0, 0x525C56);    // picatinny rail
  } else if (id == "pistol_9mm") {
    // Detailed 9mm sidearm silhouette.
    addBoxPart(g, 0.20, 0.038, 0.030, 0.02, 0.036, 0.0, 0x3D4446);    // slide
    addBoxPart(g, 0.18, 0.022, 0.028, 0.01, 0.008, 0.0, 0x292E2D);    // frame
    addBoxPart(g, 0.046, 0.105, 0.028, -0.052, -0.048, 0.0, 0x232827, 0.0, 0.0, 0.22);     // grip
    addCylPart(g, 0.008, 0.008, 0.045, 14, 0.132, 0.036, 0.0, 0x1E2222, 0.0, 0.0, kHalfPi);
  }
  return g;
}

bool allTexturesReady(const fs::Object3D& obj) {
  if (obj.type == fs::ObjectType::Mesh || obj.type == fs::ObjectType::SkinnedMesh) {
    const auto& mesh = static_cast<const fs::Mesh&>(obj);
    if (mesh.material) {
      if (mesh.material->map && mesh.material->map->image == 0 && !mesh.material->map->data) {
        return false;
      }
    }
  }
  for (const auto& ch : obj.children) {
    if (ch && !allTexturesReady(*ch)) {
      return false;
    }
  }
  return true;
}

bool renderSubjectToIcon(fs::Renderer& renderer,
                         StudioRig& rig,
                         const std::shared_ptr<fs::Object3D>& obj,
                         const std::filesystem::path& out_png,
                         double yaw_deg,
                         double pitch_deg,
                         double roll_deg = 0.0,
                         double fill_factor = 0.80) {
#if defined(FS_NATIVE_GL)
  constexpr int kRenderDim = 256;
  constexpr int kOutDim = 128;

  rig.subject_root->children.clear();
  auto pivot = fs::make<fs::Group>();
  pivot->add(obj);

  // Measure bounds before framing.
  BoxBounds bounds{};
  computeBoundsRecursive(*obj, fs::Matrix4{}, bounds);
  if (!bounds.valid) {
    return false;
  }
  const fs::Vector3 center(
      (bounds.lo.x + bounds.hi.x) * 0.5,
      (bounds.lo.y + bounds.hi.y) * 0.5,
      (bounds.lo.z + bounds.hi.z) * 0.5);
  const double ex = bounds.hi.x - bounds.lo.x;
  const double ey = bounds.hi.y - bounds.lo.y;
  const double ez = bounds.hi.z - bounds.lo.z;
  const double max_ext = std::max({ex, ey, ez, 1e-4});

  obj->position.set(-center.x, -center.y, -center.z);
  const double inv_scale = 1.0 / max_ext;
  pivot->scale.set(inv_scale, inv_scale, inv_scale);

  constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
  pivot->rotation.set(pitch_deg * kDegToRad, yaw_deg * kDegToRad, roll_deg * kDegToRad, fs::Euler::YXZ);
  rig.subject_root->add(pivot);

  // Re-evaluate rotated projected extents to frame tightly inside 128x128 icon.
  BoxBounds rot_bounds{};
  computeBoundsRecursive(*pivot, fs::Matrix4{}, rot_bounds);
  const double half_w = std::max(std::abs(rot_bounds.lo.x), std::abs(rot_bounds.hi.x));
  const double half_h = std::max(std::abs(rot_bounds.lo.y), std::abs(rot_bounds.hi.y));
  const double half_span = std::max({half_w, half_h, 0.18});
  const double tan_half_fov = std::tan(0.5 * rig.camera->fov * kDegToRad);
  const double cam_dist = (half_span / (tan_half_fov * fill_factor)) + std::max(0.25, rot_bounds.hi.z);

  rig.camera->position.set(0.0, 0.02, cam_dist);
  rig.camera->lookAt(0.0, 0.0, 0.0);
  rig.camera->updateProjectionMatrix();

  // Wait for native async JPEG/PNG decoders so every embedded glTF texture uploads before capture.
  for (int i = 0; i < 60; ++i) {
    fs::plat::native::pump();
    if (allTexturesReady(*obj)) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  for (int i = 0; i < 3; ++i) {
    fs::plat::native::pump();
    renderer.setViewport(0, 0, kRenderDim, kRenderDim);
    renderer.setClearColor(fs::Color(0x000000), 0.0);
    renderer.render(*rig.scene, *rig.camera);
  }
  glFinish();

  std::vector<std::uint8_t> raw(static_cast<std::size_t>(kRenderDim) * kRenderDim * 4u, 0u);
  glReadPixels(0, 0, kRenderDim, kRenderDim, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());

  // 2x2 box downsample + vertical flip (GL bottom-left -> PNG top-left).
  std::vector<std::uint8_t> out(static_cast<std::size_t>(kOutDim) * kOutDim * 4u, 0u);
  for (int y = 0; y < kOutDim; ++y) {
    for (int x = 0; x < kOutDim; ++x) {
      int sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0;
      for (int dy = 0; dy < 2; ++dy) {
        const int sy = (kRenderDim - 1) - (y * 2 + dy);
        for (int dx = 0; dx < 2; ++dx) {
          const int sx = x * 2 + dx;
          const std::size_t idx = (static_cast<std::size_t>(sy) * kRenderDim + sx) * 4u;
          const int a = raw[idx + 3u];
          sum_r += raw[idx + 0u] * a;
          sum_g += raw[idx + 1u] * a;
          sum_b += raw[idx + 2u] * a;
          sum_a += a;
        }
      }
      const std::size_t dst = (static_cast<std::size_t>(y) * kOutDim + x) * 4u;
      if (sum_a > 0) {
        out[dst + 0u] = static_cast<std::uint8_t>(std::min(255, sum_r / sum_a));
        out[dst + 1u] = static_cast<std::uint8_t>(std::min(255, sum_g / sum_a));
        out[dst + 2u] = static_cast<std::uint8_t>(std::min(255, sum_b / sum_a));
        out[dst + 3u] = static_cast<std::uint8_t>(std::min(255, sum_a / 4));
      }
    }
  }
  return writePngRgba(out_png, kOutDim, kOutDim, out);
#else
  (void)renderer;
  (void)rig;
  (void)obj;
  (void)out_png;
  (void)yaw_deg;
  (void)pitch_deg;
  (void)fill_factor;
  return false;
#endif
}

}  // namespace

int main(int argc, char** argv) {
  std::filesystem::path assets_dir =
      (argc > 1) ? std::filesystem::path(argv[1])
                 : std::filesystem::path(SH_SOURCE_DIR) / "assets";
  const std::filesystem::path models_dir = assets_dir / "models";
  const std::filesystem::path icons_dir = assets_dir / "icons";
  std::filesystem::create_directories(icons_dir);

  if (!fs::plat::gl::createContext("sh_bake_icons", 256, 256)) {
    std::fprintf(stderr, "[bake_icons] failed to create headless EGL/GLES3 context\n");
    return 1;
  }

  fs::Renderer renderer;
  if (!renderer.init()) {
    std::fprintf(stderr, "[bake_icons] failed to initialize Progressive Engine Renderer\n");
    return 1;
  }

  StudioRig rig;
  rig.init();

  struct GlbJob {
    const char* file;
    const char* icon;
    double yaw_deg;
    double pitch_deg;
    double roll_deg;
    double fill;
  };
  const std::array<GlbJob, 7> glb_jobs = {{
      {"bolt_action_rifle_7_62.glb", "bolt_action_rifle_7_62.png", 10.0, 12.0, 26.0, 0.90},
      {"ammo_box.glb", "ammo_box.png", 38.0, 22.0, 0.0, 0.80},
      {"medical_box.glb", "medical_box.png", 32.0, 32.0, 0.0, 0.80},
      {"old_gas_mask.glb", "old_gas_mask.png", 26.0, 12.0, 16.0, 0.84},
      {"barrel_explosive.glb", "barrel_explosive.png", 24.0, 18.0, 0.0, 0.80},
      {"binoculars.glb", "binoculars.png", 34.0, 28.0, 0.0, 0.82},
      {"fish_knife.glb", "fish_knife.png", 14.0, 14.0, 32.0, 0.88},
  }};

  int ok_count = 0;
  for (const auto& job : glb_jobs) {
    fs::Bytes bytes;
    const auto glb_path = models_dir / job.file;
    if (!readFileBytes(glb_path, bytes)) {
      std::fprintf(stderr, "[bake_icons] missing GLB: %s\n", glb_path.c_str());
      return 1;
    }
    fs::gltf::Model model;
    std::string why;
    if (!fs::gltf::parseGlb(bytes, model, &why)) {
      std::fprintf(stderr, "[bake_icons] parseGlb failed (%s): %s\n", job.file, why.c_str());
      return 1;
    }
    auto obj = fs::gltf::buildObject(model);
    if (!obj) {
      std::fprintf(stderr, "[bake_icons] buildObject failed for %s\n", job.file);
      return 1;
    }
    const auto out_path = icons_dir / job.icon;
    if (!renderSubjectToIcon(renderer, rig, obj, out_path, job.yaw_deg, job.pitch_deg, job.roll_deg, job.fill)) {
      std::fprintf(stderr, "[bake_icons] render/write failed for %s\n", out_path.c_str());
      return 1;
    }
    std::printf("[bake_icons] baked %s (%zu tris)\n", job.icon, model.triangles);
    ++ok_count;
  }

  struct ProcJob {
    const char* id;
    double yaw_deg;
    double pitch_deg;
    double roll_deg;
    double fill;
  };
  const std::array<ProcJob, 9> proc_jobs = {{
      {"armor_plate", 28.0, 14.0, 0.0, 0.80},
      {"smoke_can", 26.0, 18.0, 10.0, 0.80},
      {"suppressor", 24.0, 16.0, 26.0, 0.88},
      {"scope_4x", 22.0, 16.0, 24.0, 0.88},
      {"red_dot", 34.0, 20.0, 0.0, 0.80},
      {"vertical_grip", 30.0, 18.0, 0.0, 0.80},
      {"ext_mag", 28.0, 14.0, 0.0, 0.82},
      {"carbine_556", 14.0, 12.0, 26.0, 0.90},
      {"pistol_9mm", 18.0, 12.0, 18.0, 0.84},
  }};

  for (const auto& job : proc_jobs) {
    auto obj = buildProceduralGear(job.id);
    const auto out_path = icons_dir / (std::string(job.id) + ".png");
    if (!renderSubjectToIcon(renderer, rig, obj, out_path, job.yaw_deg, job.pitch_deg, job.roll_deg, job.fill)) {
      std::fprintf(stderr, "[bake_icons] procedural render failed for %s\n", job.id);
      return 1;
    }
    std::printf("[bake_icons] baked %s.png (procedural)\n", job.id);
    ++ok_count;
  }

  std::printf("[bake_icons] DONE: %d studio icons written to %s\n", ok_count, icons_dir.c_str());
  return 0;
}
