// SPDX-License-Identifier: AGPL-3.0-only

#include "spatial/parkhaus_glb.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/gltf.h"
#include "render/pe_shooter_scene.hpp"
#include "spatial/bvh3d.h"
#include "spatial/building_probe.h"
#include "spatial/navmesh3d.h"
#ifndef __EMSCRIPTEN__
#include <fstream>
#endif
#endif

namespace shooter::spatial {

namespace {

constexpr int kMatConcrete = 0;
constexpr int kMatGlass = 1;
constexpr int kMatSteel = 2;

struct ParkhausLayout {
  int floor_count = 4;
  double floor_h = 3.2;
  double slab_t = 0.24;
  double half_w = 18.0;
  double half_d = 12.0;
  double ramp_w = 4.6;
  double ramp_half_z = 5.75;
  double cut_x0 = 12.4;
  double cut_x1 = 17.0;
  double ramp_cx = 14.7;
  std::array<double, 2> pillar_xs{-9.0, 3.5};
  std::array<double, 3> pillar_zs{-6.5, 0.0, 6.5};
};

[[nodiscard]] ParkhausLayout computeLayout(const ParkhausSpec& spec) {
  ParkhausLayout lay{};
  lay.floor_count = std::max(2, spec.floor_count);
  lay.floor_h = std::max(1.5, spec.floor_height_m);
  lay.half_w = std::max(10.0, spec.width_x_m * 0.5);
  lay.half_d = std::max(10.0, spec.depth_z_m * 0.5);
  lay.slab_t = std::clamp(spec.slab_thickness_m, 0.05, lay.floor_h * 0.4);
  lay.ramp_w = std::clamp(spec.ramp_width_m, 2.0, lay.half_w * 0.5);
  const double max_ramp_half_z = std::max(1.0, lay.half_d - 0.5);
  lay.ramp_half_z = std::clamp(spec.ramp_length_m * 0.5, 1.5, max_ramp_half_z);
  lay.cut_x1 = lay.half_w - 1.0;
  lay.cut_x0 = lay.cut_x1 - lay.ramp_w;
  lay.ramp_cx = (lay.cut_x0 + lay.cut_x1) * 0.5;
  return lay;
}

[[nodiscard]] inline double floorY(const ParkhausLayout& lay, int k) noexcept {
  return static_cast<double>(k) * lay.floor_h;
}

[[nodiscard]] std::string deckNodeName(int k) {
  switch (k) {
    case 0:
      return "FS_DRIVABLE_Deck_EG";
    case 1:
      return "FS_DRIVABLE_Deck_OG1";
    case 2:
      return "FS_DRIVABLE_Deck_OG2";
    case 3:
      return "FS_DRIVABLE_Deck_Roof";
    default:
      return "FS_DRIVABLE_Deck_OG" + std::to_string(k);
  }
}

struct GlbMeshData {
  std::string name;
  std::vector<float> positions;
  std::vector<float> normals;
  std::vector<float> uvs;
  std::vector<std::uint16_t> indices;
  int material = kMatConcrete;
};

void pushQuad(GlbMeshData& mesh,
              const Vec3& a,
              const Vec3& b,
              const Vec3& c,
              const Vec3& d,
              const Vec3& normal) {
  const std::uint16_t base = static_cast<std::uint16_t>(mesh.positions.size() / 3u);
  const std::array<Vec3, 4> pts = {a, b, c, d};
  const double ax = std::abs(normal.x);
  const double ay = std::abs(normal.y);
  const double az = std::abs(normal.z);
  for (const Vec3& p : pts) {
    mesh.positions.push_back(static_cast<float>(p.x));
    mesh.positions.push_back(static_cast<float>(p.y));
    mesh.positions.push_back(static_cast<float>(p.z));
    mesh.normals.push_back(static_cast<float>(normal.x));
    mesh.normals.push_back(static_cast<float>(normal.y));
    mesh.normals.push_back(static_cast<float>(normal.z));
    double u = 0.0;
    double v = 0.0;
    if (ay >= 0.5) {
      u = p.x * 0.25;
      v = p.z * 0.25;
    } else if (ax >= az) {
      u = p.z * 0.30;
      v = p.y * 0.30;
    } else {
      u = p.x * 0.30;
      v = p.y * 0.30;
    }
    mesh.uvs.push_back(static_cast<float>(u));
    mesh.uvs.push_back(static_cast<float>(v));
  }
  mesh.indices.push_back(base);
  mesh.indices.push_back(static_cast<std::uint16_t>(base + 1u));
  mesh.indices.push_back(static_cast<std::uint16_t>(base + 2u));
  mesh.indices.push_back(base);
  mesh.indices.push_back(static_cast<std::uint16_t>(base + 2u));
  mesh.indices.push_back(static_cast<std::uint16_t>(base + 3u));
}

void pushBox(GlbMeshData& mesh, const Vec3& center, const Vec3& half) {
  const double x0 = center.x - half.x;
  const double x1 = center.x + half.x;
  const double y0 = center.y - half.y;
  const double y1 = center.y + half.y;
  const double z0 = center.z - half.z;
  const double z1 = center.z + half.z;

  pushQuad(mesh, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}, {1.0, 0.0, 0.0});
  pushQuad(mesh, {x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {-1.0, 0.0, 0.0});
  pushQuad(mesh, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}, {0.0, 1.0, 0.0});
  pushQuad(mesh, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {0.0, -1.0, 0.0});
  pushQuad(mesh, {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {0.0, 0.0, 1.0});
  pushQuad(mesh, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}, {0.0, 0.0, -1.0});
}

void pushRampPrism(GlbMeshData& mesh,
                   const Vec3& start_center,
                   const Vec3& end_center,
                   double width,
                   double slab_thickness) {
  const Vec3 along = end_center - start_center;
  const double along_len_sq = lengthSq(along);
  if (along_len_sq <= 1e-18 || width <= 1e-9 || slab_thickness <= 1e-9) {
    return;
  }

  const Vec3 u = along * (1.0 / std::sqrt(along_len_sq));
  const Vec3 side = normalized(cross(Vec3{0.0, 1.0, 0.0}, u), {1.0, 0.0, 0.0});
  const Vec3 up = normalized(cross(u, side), {0.0, 1.0, 0.0});

  const Vec3 half_w = side * (width * 0.5);
  const Vec3 thickness_vec = up * slab_thickness;

  const Vec3 s_l = start_center - half_w;
  const Vec3 s_r = start_center + half_w;
  const Vec3 e_l = end_center - half_w;
  const Vec3 e_r = end_center + half_w;

  const Vec3 s_l_b = s_l - thickness_vec;
  const Vec3 s_r_b = s_r - thickness_vec;
  const Vec3 e_l_b = e_l - thickness_vec;
  const Vec3 e_r_b = e_r - thickness_vec;

  pushQuad(mesh, s_r, s_l, e_l, e_r, up);
  pushQuad(mesh, s_r_b, e_r_b, e_l_b, s_l_b, -up);
  pushQuad(mesh, s_l_b, s_l, s_r, s_r_b, -u);
  pushQuad(mesh, e_r_b, e_r, e_l, e_l_b, u);
  pushQuad(mesh, s_l, s_l_b, e_l_b, e_l, -side);
  pushQuad(mesh, s_r_b, s_r, e_r, e_r_b, side);
}

[[nodiscard]] std::vector<GlbMeshData> buildParkhausMeshes(
    const ParkhausLayout& lay) {
  std::vector<GlbMeshData> meshes;
  meshes.reserve(static_cast<std::size_t>(lay.floor_count + 7));

  const double half_t = lay.slab_t * 0.5;

  // 1) Floor decks: EG is a full solid slab; upper decks have a clean atrium cutout
  // over the ramp corridor so ascending ramps never collide with overhanging slabs.
  for (int k = 0; k < lay.floor_count; ++k) {
    GlbMeshData deck{};
    deck.name = deckNodeName(k);
    deck.material = kMatConcrete;
    const double yk = floorY(lay, k);
    const double yc = yk - half_t;

    if (k == 0) {
      pushBox(deck, {0.0, yc, 0.0}, {lay.half_w, half_t, lay.half_d});
    } else {
      // West main slab spanning [-half_w, cut_x0] x [-half_d, +half_d].
      const double west_cx = (lay.cut_x0 - lay.half_w) * 0.5;
      const double west_hx = (lay.cut_x0 + lay.half_w) * 0.5;
      pushBox(deck, {west_cx, yc, 0.0}, {west_hx, half_t, lay.half_d});

      // South landing apron in ramp corridor: [cut_x0, cut_x1] x [+ramp_half_z, +half_d].
      const double apron_cz_south = (lay.ramp_half_z + lay.half_d) * 0.5;
      const double apron_hz = (lay.half_d - lay.ramp_half_z) * 0.5;
      if (apron_hz > 1e-6) {
        pushBox(deck, {lay.ramp_cx, yc, apron_cz_south},
                {lay.ramp_w * 0.5, half_t, apron_hz});

        // North landing apron in ramp corridor: [cut_x0, cut_x1] x [-half_d, -ramp_half_z].
        const double apron_cz_north = (-lay.half_d - lay.ramp_half_z) * 0.5;
        pushBox(deck, {lay.ramp_cx, yc, apron_cz_north},
                {lay.ramp_w * 0.5, half_t, apron_hz});
      }

      // East perimeter walkway strip: [cut_x1, half_w] x [-ramp_half_z, +ramp_half_z].
      const double strip_cx = (lay.cut_x1 + lay.half_w) * 0.5;
      const double strip_hx = (lay.half_w - lay.cut_x1) * 0.5;
      if (strip_hx > 1e-6) {
        pushBox(deck, {strip_cx, yc, 0.0}, {strip_hx, half_t, lay.ramp_half_z});
      }
    }
    meshes.push_back(std::move(deck));
  }

  // 2) Sloped connecting ramps: Ramp k -> k+1 rises North (-Z) from y_k to y_{k+1}.
  for (int k = 0; k + 1 < lay.floor_count; ++k) {
    GlbMeshData ramp{};
    ramp.name = "FS_DRIVABLE_Ramp_" + std::to_string(k) + "_" +
                std::to_string(k + 1);
    ramp.material = kMatConcrete;
    const Vec3 start{lay.ramp_cx, floorY(lay, k), +lay.ramp_half_z};
    const Vec3 end{lay.ramp_cx, floorY(lay, k + 1), -lay.ramp_half_z};
    pushRampPrism(ramp, start, end, lay.ramp_w, 0.20);
    meshes.push_back(std::move(ramp));
  }

  // 3) Concrete structural cover pillars (2x3 grid per floor; short cover blocks on roof).
  {
    GlbMeshData pillars{};
    pillars.name = "FS_COLLIDER_Pillars_Concrete";
    pillars.material = kMatConcrete;
    const double col_span = std::max(0.5, lay.floor_h - lay.slab_t);
    for (int k = 0; k < lay.floor_count; ++k) {
      const double yk = floorY(lay, k);
      const bool is_roof = (k == lay.floor_count - 1);
      const double col_h = is_roof ? 1.20 : col_span;
      const double cy = yk + col_h * 0.5;
      for (double px : lay.pillar_xs) {
        for (double pz : lay.pillar_zs) {
          pushBox(pillars, {px, cy, pz}, {0.40, col_h * 0.5, 0.40});
        }
      }
    }
    meshes.push_back(std::move(pillars));
  }

  // 4) Perimeter waist-high concrete cover parapets (1.15 m tall), with an open
  // vehicle/infantry entrance portal on EG south side.
  {
    GlbMeshData parapets{};
    parapets.name = "FS_COLLIDER_Parapets_Concrete";
    parapets.material = kMatConcrete;
    const double par_h = 1.15;
    const double par_t = 0.24;
    const double half_par_t = par_t * 0.5;
    const double half_par_h = par_h * 0.5;
    const double portal_half_w = 3.5;

    for (int k = 0; k < lay.floor_count; ++k) {
      const double yc = floorY(lay, k) + half_par_h;
      // North edge
      pushBox(parapets, {0.0, yc, -lay.half_d + half_par_t},
              {lay.half_w, half_par_h, half_par_t});
      // West edge
      pushBox(parapets, {-lay.half_w + half_par_t, yc, 0.0},
              {half_par_t, half_par_h, lay.half_d});
      // East edge
      pushBox(parapets, {lay.half_w - half_par_t, yc, 0.0},
              {half_par_t, half_par_h, lay.half_d});
      // South edge (split around open EG entrance portal)
      if (k == 0) {
        const double seg_hx = (lay.half_w - portal_half_w) * 0.5;
        const double seg_cx = (lay.half_w + portal_half_w) * 0.5;
        pushBox(parapets, {-seg_cx, yc, lay.half_d - half_par_t},
                {seg_hx, half_par_h, half_par_t});
        pushBox(parapets, {+seg_cx, yc, lay.half_d - half_par_t},
                {seg_hx, half_par_h, half_par_t});
      } else {
        pushBox(parapets, {0.0, yc, lay.half_d - half_par_t},
                {lay.half_w, half_par_h, half_par_t});
      }
    }
    meshes.push_back(std::move(parapets));
  }

  // 5) Thin 0.04 m soda-lime glass stairwell partitions near the west stairwell bay.
  {
    GlbMeshData glass{};
    glass.name = "FS_COLLIDER_Stairwell_Glass";
    glass.material = kMatGlass;
    const double panel_h = 2.40;
    const double half_t = 0.02;  // 0.04 m thick
    for (int k = 0; k < lay.floor_count; ++k) {
      const double yc = floorY(lay, k) + panel_h * 0.5;
      // South-facing/internal stairwell partition along Z (normal +/-X)
      pushBox(glass, {-12.5, yc, 0.0}, {half_t, panel_h * 0.5, 3.0});
      // Cross partition along X (normal +/-Z)
      pushBox(glass, {-14.5, yc, 3.0}, {2.0, panel_h * 0.5, half_t});
    }
    meshes.push_back(std::move(glass));
  }

  // 6) 0.06 m SteelRha guard rails lining both edges of every ramp.
  {
    GlbMeshData rails{};
    rails.name = "FS_COLLIDER_GuardRails_Steel";
    rails.material = kMatSteel;
    const double rail_t = 0.06;
    const double rail_h = 0.95;
    const Vec3 along{
        0.0,
        lay.floor_h,
        -2.0 * lay.ramp_half_z,
    };
    const Vec3 u = normalized(along, {0.0, 0.0, -1.0});
    const Vec3 side = normalized(cross(Vec3{0.0, 1.0, 0.0}, u), {-1.0, 0.0, 0.0});
    const Vec3 up = normalized(cross(u, side), {0.0, 1.0, 0.0});

    for (int k = 0; k + 1 < lay.floor_count; ++k) {
      const double y0 = floorY(lay, k);
      const double y1 = floorY(lay, k + 1);
      const double inner_x = lay.cut_x0 - rail_t * 0.5;
      const double outer_x = lay.cut_x1 + rail_t * 0.5;
      // Guard rail center is offset up by rail_h so the bottom rests on ramp edge.
      const Vec3 inner_start =
          Vec3{inner_x, y0, +lay.ramp_half_z} + up * rail_h;
      const Vec3 inner_end =
          Vec3{inner_x, y1, -lay.ramp_half_z} + up * rail_h;
      const Vec3 outer_start =
          Vec3{outer_x, y0, +lay.ramp_half_z} + up * rail_h;
      const Vec3 outer_end =
          Vec3{outer_x, y1, -lay.ramp_half_z} + up * rail_h;
      pushRampPrism(rails, inner_start, inner_end, rail_t, rail_h);
      pushRampPrism(rails, outer_start, outer_end, rail_t, rail_h);
    }
    meshes.push_back(std::move(rails));
  }

  return meshes;
}

void putU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void appendBytes(std::vector<std::uint8_t>& out,
                 const void* ptr,
                 std::size_t bytes) {
  const auto* p = static_cast<const std::uint8_t*>(ptr);
  out.insert(out.end(), p, p + bytes);
}

void padBinTo4(std::vector<std::uint8_t>& bin) {
  while ((bin.size() % 4u) != 0u) {
    bin.push_back(0x00u);
  }
}

[[nodiscard]] std::string formatFloat(double v) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.6f", v);
  return std::string(buf);
}

[[nodiscard]] std::vector<std::uint8_t> encodeGlb(
    const std::vector<GlbMeshData>& meshes) {
  std::vector<std::uint8_t> bin;
  bin.reserve(65536);

  std::string buffer_views_json;
  std::string accessors_json;
  std::string meshes_json;
  std::string nodes_json;
  std::string scene_nodes_json;

  int bv_idx = 0;
  int acc_idx = 0;

  for (std::size_t i = 0; i < meshes.size(); ++i) {
    const GlbMeshData& m = meshes[i];
    const std::size_t vert_count = m.positions.size() / 3u;
    const std::size_t pos_bytes = m.positions.size() * sizeof(float);
    const std::size_t nor_bytes = m.normals.size() * sizeof(float);
    const std::size_t uv_bytes = m.uvs.size() * sizeof(float);
    const std::size_t idx_bytes = m.indices.size() * sizeof(std::uint16_t);

    padBinTo4(bin);
    const std::size_t pos_off = bin.size();
    appendBytes(bin, m.positions.data(), pos_bytes);

    padBinTo4(bin);
    const std::size_t nor_off = bin.size();
    appendBytes(bin, m.normals.data(), nor_bytes);

    padBinTo4(bin);
    const std::size_t uv_off = bin.size();
    if (!m.uvs.empty()) {
      appendBytes(bin, m.uvs.data(), uv_bytes);
    }

    padBinTo4(bin);
    const std::size_t idx_off = bin.size();
    appendBytes(bin, m.indices.data(), idx_bytes);

    float minx = 0.0f, miny = 0.0f, minz = 0.0f;
    float maxx = 0.0f, maxy = 0.0f, maxz = 0.0f;
    if (vert_count > 0u) {
      minx = maxx = m.positions[0];
      miny = maxy = m.positions[1];
      minz = maxz = m.positions[2];
      for (std::size_t k = 3; k < m.positions.size(); k += 3) {
        minx = std::min(minx, m.positions[k + 0]);
        maxx = std::max(maxx, m.positions[k + 0]);
        miny = std::min(miny, m.positions[k + 1]);
        maxy = std::max(maxy, m.positions[k + 1]);
        minz = std::min(minz, m.positions[k + 2]);
        maxz = std::max(maxz, m.positions[k + 2]);
      }
    }

    const int bv_pos = bv_idx++;
    const int bv_nor = bv_idx++;
    const int bv_uv = bv_idx++;
    const int bv_idx_buf = bv_idx++;

    if (!buffer_views_json.empty()) {
      buffer_views_json += ",";
      accessors_json += ",";
      meshes_json += ",";
      nodes_json += ",";
      scene_nodes_json += ",";
    }

    buffer_views_json +=
        "{\"buffer\":0,\"byteOffset\":" + std::to_string(pos_off) +
        ",\"byteLength\":" + std::to_string(pos_bytes) + ",\"target\":34962},";
    buffer_views_json +=
        "{\"buffer\":0,\"byteOffset\":" + std::to_string(nor_off) +
        ",\"byteLength\":" + std::to_string(nor_bytes) + ",\"target\":34962},";
    buffer_views_json +=
        "{\"buffer\":0,\"byteOffset\":" + std::to_string(uv_off) +
        ",\"byteLength\":" + std::to_string(uv_bytes) + ",\"target\":34962},";
    buffer_views_json +=
        "{\"buffer\":0,\"byteOffset\":" + std::to_string(idx_off) +
        ",\"byteLength\":" + std::to_string(idx_bytes) + ",\"target\":34963}";

    const int acc_pos = acc_idx++;
    const int acc_nor = acc_idx++;
    const int acc_uv = acc_idx++;
    const int acc_indices = acc_idx++;

    accessors_json +=
        "{\"bufferView\":" + std::to_string(bv_pos) +
        ",\"componentType\":5126,\"count\":" + std::to_string(vert_count) +
        ",\"type\":\"VEC3\",\"min\":[" + formatFloat(minx) + "," +
        formatFloat(miny) + "," + formatFloat(minz) + "],\"max\":[" +
        formatFloat(maxx) + "," + formatFloat(maxy) + "," +
        formatFloat(maxz) + "]},";
    accessors_json +=
        "{\"bufferView\":" + std::to_string(bv_nor) +
        ",\"componentType\":5126,\"count\":" + std::to_string(vert_count) +
        ",\"type\":\"VEC3\"},";
    accessors_json +=
        "{\"bufferView\":" + std::to_string(bv_uv) +
        ",\"componentType\":5126,\"count\":" + std::to_string(vert_count) +
        ",\"type\":\"VEC2\"},";
    accessors_json +=
        "{\"bufferView\":" + std::to_string(bv_idx_buf) +
        ",\"componentType\":5123,\"count\":" +
        std::to_string(m.indices.size()) + ",\"type\":\"SCALAR\"}";

    meshes_json +=
        "{\"name\":\"" + m.name +
        "\",\"primitives\":[{\"attributes\":{\"POSITION\":" +
        std::to_string(acc_pos) + ",\"NORMAL\":" + std::to_string(acc_nor) +
        ",\"TEXCOORD_0\":" + std::to_string(acc_uv) +
        "},\"indices\":" + std::to_string(acc_indices) +
        ",\"material\":" + std::to_string(m.material) + "}]}";

    nodes_json +=
        "{\"name\":\"" + m.name +
        "\",\"mesh\":" + std::to_string(i) + "}";
    scene_nodes_json += std::to_string(i);
  }

  padBinTo4(bin);

  const std::string materials_json =
      "["
      "{\"name\":\"concrete\",\"pbrMetallicRoughness\":{"
      "\"baseColorFactor\":[0.580000,0.600000,0.620000,1.000000],"
      "\"metallicFactor\":0.050000,\"roughnessFactor\":0.880000}},"
      "{\"name\":\"glass\",\"pbrMetallicRoughness\":{"
      "\"baseColorFactor\":[0.450000,0.760000,0.880000,0.420000],"
      "\"metallicFactor\":0.100000,\"roughnessFactor\":0.120000},"
      "\"alphaMode\":\"BLEND\",\"doubleSided\":true},"
      "{\"name\":\"steel\",\"pbrMetallicRoughness\":{"
      "\"baseColorFactor\":[0.240000,0.280000,0.340000,1.000000],"
      "\"metallicFactor\":0.850000,\"roughnessFactor\":0.350000}}"
      "]";

  std::string json;
  json.reserve(4096 + bin.size() / 4);
  json +=
      "{\"asset\":{\"version\":\"2.0\","
      "\"generator\":\"shooter_parkhaus_glb_generator\"},";
  json += "\"scene\":0,\"scenes\":[{\"nodes\":[" + scene_nodes_json + "]}],";
  json += "\"nodes\":[" + nodes_json + "],";
  json += "\"materials\":" + materials_json + ",";
  json += "\"meshes\":[" + meshes_json + "],";
  json += "\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) +
          "}],";
  json += "\"bufferViews\":[" + buffer_views_json + "],";
  json += "\"accessors\":[" + accessors_json + "]}";

  while ((json.size() % 4u) != 0u) {
    json.push_back(' ');
  }

  const std::uint32_t total_len = static_cast<std::uint32_t>(
      12u + 8u + json.size() + 8u + bin.size());
  std::vector<std::uint8_t> glb;
  glb.reserve(total_len);

  putU32(glb, 0x46546C67u);  // "glTF" magic
  putU32(glb, 2u);           // glTF version 2
  putU32(glb, total_len);
  putU32(glb, static_cast<std::uint32_t>(json.size()));
  putU32(glb, 0x4E4F534Au);  // "JSON" chunk
  appendBytes(glb, json.data(), json.size());
  putU32(glb, static_cast<std::uint32_t>(bin.size()));
  putU32(glb, 0x004E4942u);  // "BIN\0" chunk
  appendBytes(glb, bin.data(), bin.size());
  return glb;
}

void populateArenaMetadata(const ParkhausLayout& lay,
                           std::size_t glb_byte_size,
                           std::size_t static_mesh_count,
                           ParkhausArenaInfo& info) {
  info.floor_y_m.clear();
  info.floor_y_m.reserve(static_cast<std::size_t>(lay.floor_count));
  for (int k = 0; k < lay.floor_count; ++k) {
    info.floor_y_m.push_back(floorY(lay, k));
  }

  // Player spawns on EG at South landing facing North toward Ramp 0->1.
  info.player_spawn = {lay.ramp_cx, 0.0, lay.ramp_half_z + 3.25};

  info.bot_spawns.clear();
  for (int k = 0; k < lay.floor_count; ++k) {
    const double yk = floorY(lay, k);
    if (k == 0) {
      info.bot_spawns.push_back({-6.0, yk, 4.0});
    } else if (k == 1) {
      info.bot_spawns.push_back({0.0, yk, 0.0});
    } else if (k == 2) {
      info.bot_spawns.push_back({-4.0, yk, -2.0});
    } else {
      info.bot_spawns.push_back({0.0, yk, -4.0});
    }
  }

  info.ramp_waypoints.clear();
  for (int k = 0; k + 1 < lay.floor_count; ++k) {
    info.ramp_waypoints.push_back(
        {lay.ramp_cx, floorY(lay, k), +lay.ramp_half_z});
    info.ramp_waypoints.push_back(
        {lay.ramp_cx, floorY(lay, k + 1), -lay.ramp_half_z});
  }

  info.cover_pillars.clear();
  for (int k = 0; k < lay.floor_count; ++k) {
    const double yk = floorY(lay, k);
    for (double px : lay.pillar_xs) {
      for (double pz : lay.pillar_zs) {
        info.cover_pillars.push_back({px, yk, pz});
      }
    }
  }

  info.domination_zones.clear();
  info.domination_zones.push_back({0.0, floorY(lay, 0), 0.0});  // A: EG
  info.domination_zones.push_back(
      {0.0, floorY(lay, 1), 0.0});  // B: OG1
  info.domination_zones.push_back(
      {0.0, floorY(lay, lay.floor_count - 1), 0.0});  // C: Roof

  info.extraction_zone =
      {-2.0, floorY(lay, lay.floor_count - 1), -8.0};

  info.loot_spawns.clear();
  for (int k = 0; k < lay.floor_count; ++k) {
    const double yk = floorY(lay, k);
    info.loot_spawns.push_back({-4.0, yk, (k % 2 == 0) ? -4.0 : 5.0});
    info.loot_spawns.push_back({7.0, yk, (k % 2 == 0) ? 2.0 : -3.0});
  }

  info.glb_byte_size = glb_byte_size;
  info.static_mesh_count = static_mesh_count;
}

#if SH_HAS_PROGRESSIVE_ENGINE
void appendTrianglesFromGltfModel(const fs::gltf::Model& model,
                                  const ParkhausSpec& spec,
                                  std::vector<Triangle>& out_tris) {
  EntityId next_obj_id = 1001;
  for (const fs::gltf::Primitive& prim : model.prims) {
    const std::string& name =
        !prim.nodeName.empty() ? prim.nodeName : prim.meshName;

    std::uint32_t layer_mask =
        CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
    MaterialSurfaceId material = MaterialSurfaceId::Concrete;
    double thickness = 0.24;

    if (name.find("Glass") != std::string::npos) {
      layer_mask = CollisionLayer::kWorldStatic |
                   CollisionLayer::kPenetrableCover |
                   CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::GlassSodaLime;
      thickness = 0.04;
    } else if (name.find("Steel") != std::string::npos) {
      layer_mask =
          CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::SteelRha;
      thickness = 0.06;
    } else if (name.find("Pillar") != std::string::npos) {
      layer_mask =
          CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::Concrete;
      thickness = 0.80;
    } else if (name.find("Parapet") != std::string::npos) {
      layer_mask =
          CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::Concrete;
      thickness = 0.24;
    } else if (prim.drivableTag || name.find("Ramp") != std::string::npos ||
               name.find("Deck") != std::string::npos) {
      layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable |
                   CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::Concrete;
      thickness = (name.find("Ramp") != std::string::npos)
                      ? 0.20
                      : spec.slab_thickness_m;
    }

    const EntityId obj_id = next_obj_id++;
    const std::size_t vcount = prim.pos.size() / 3u;
    if (vcount == 0u) {
      continue;
    }

    const auto vertex_at = [&](std::uint32_t idx) noexcept -> Vec3 {
      const std::size_t base = static_cast<std::size_t>(idx) * 3u;
      return {
          static_cast<double>(prim.pos[base + 0]),
          static_cast<double>(prim.pos[base + 1]),
          static_cast<double>(prim.pos[base + 2]),
      };
    };

    if (!prim.index.empty()) {
      for (std::size_t i = 0; i + 2 < prim.index.size(); i += 3) {
        const std::uint32_t i0 = prim.index[i + 0];
        const std::uint32_t i1 = prim.index[i + 1];
        const std::uint32_t i2 = prim.index[i + 2];
        if (i0 >= vcount || i1 >= vcount || i2 >= vcount) {
          continue;
        }
        const Vec3 v0 = vertex_at(i0);
        const Vec3 v1 = vertex_at(i1);
        const Vec3 v2 = vertex_at(i2);
        if (lengthSq(cross(v1 - v0, v2 - v0)) <= 1e-24) {
          continue;
        }
        Triangle tri{};
        tri.v0 = v0;
        tri.v1 = v1;
        tri.v2 = v2;
        tri.object_id = obj_id;
        tri.layer_mask = layer_mask;
        tri.material = material;
        tri.thickness_hint_m = thickness;
        out_tris.push_back(tri);
      }
    } else {
      for (std::size_t i = 0; i + 2 < vcount; i += 3) {
        const Vec3 v0 = vertex_at(static_cast<std::uint32_t>(i + 0));
        const Vec3 v1 = vertex_at(static_cast<std::uint32_t>(i + 1));
        const Vec3 v2 = vertex_at(static_cast<std::uint32_t>(i + 2));
        if (lengthSq(cross(v1 - v0, v2 - v0)) <= 1e-24) {
          continue;
        }
        Triangle tri{};
        tri.v0 = v0;
        tri.v1 = v1;
        tri.v2 = v2;
        tri.object_id = obj_id;
        tri.layer_mask = layer_mask;
        tri.material = material;
        tri.thickness_hint_m = thickness;
        out_tris.push_back(tri);
      }
    }
  }
}

void initParkhausScene(ShooterPeScene& pe_scene,
                       const ParkhausArenaInfo& info,
                       const fs::gltf::Model& model) {
  pe_scene.scene = fs::make<fs::Scene>();
  pe_scene.scene->name = "shooter_parkhaus_arena";
  pe_scene.scene->background = fs::Color(0x6D8294);
  pe_scene.scene->fog = std::make_shared<fs::Fog>(fs::Color(0x52616D), 28.0, 110.0);

  auto ambient = fs::ambientLight(fs::Color(0x9aa8ba), 0.45);
  ambient->name = "parkhaus_ambient_light";
  auto hemi = fs::hemisphereLight(fs::Color(0xe2efff), fs::Color(0x3a4552), 0.95);
  hemi->name = "parkhaus_hemisphere_light";
  auto sun = fs::directionalLight(fs::Color(0xfff5e6), 1.30);
  sun->position.set(35.0, 55.0, 25.0);
  sun->castShadow = true;
  sun->name = "parkhaus_sun_light";
  pe_scene.scene->add(ambient, hemi, sun);

  // Interior ceiling fixtures across EG (y=2.8), OG1 (y=6.0), and OG2 (y=9.2).
  struct DeckFixture {
    int floor_index;
    double ceiling_y;
    double x;
    double z;
    std::uint32_t color_hex;
    const char* label;
  };
  const DeckFixture fixtures[] = {
      {0, 2.8, -8.0, 0.0, 0xffdfb2u, "eg_warm"},
      {0, 2.8, 8.0, 0.0, 0xd2e8ffu, "eg_cool"},
      {1, 6.0, -8.0, 0.0, 0xd2e8ffu, "og1_cool"},
      {1, 6.0, 8.0, 0.0, 0xffdfb2u, "og1_warm"},
      {2, 9.2, -8.0, 0.0, 0xffdfb2u, "og2_warm"},
      {2, 9.2, 8.0, 0.0, 0xd2e8ffu, "og2_cool"},
  };
  const int floor_count = static_cast<int>(info.floor_y_m.size());
  for (const DeckFixture& fx : fixtures) {
    if (fx.floor_index >= floor_count - 1 || floor_count < 2) {
      continue;
    }
    auto lamp = fs::pointLight(fs::Color(fx.color_hex), 4.2, 20.0, 1.8);
    lamp->name = "parkhaus_lamp_" + std::string(fx.label);
    lamp->position.set(fx.x, fx.ceiling_y, fx.z);
    pe_scene.scene->add(lamp);
  }

  fs::ObjectPtr glb_obj = fs::gltf::buildObject(model);
  if (glb_obj) {
    glb_obj->name = "parkhaus_static_geometry";
    // Tag each built mesh with its source glTF node/primitive name and a per-mesh
    // cloned material so Poly Haven textures bind distinctly to decks, ramps,
    // concrete pillars/parapets, asphalt EG, and rusty steel ramp rails.
    std::size_t prim_idx = 0u;
    glb_obj->traverse([&](fs::Object3D& obj) {
      if (!obj.isMesh()) {
        return;
      }
      auto* mesh = dynamic_cast<fs::Mesh*>(&obj);
      if (!mesh) {
        return;
      }
      if (prim_idx < model.prims.size()) {
        const std::string& pname = !model.prims[prim_idx].nodeName.empty()
                                       ? model.prims[prim_idx].nodeName
                                       : model.prims[prim_idx].meshName;
        if (mesh->name.empty() && !pname.empty()) {
          mesh->name = pname;
        }
        if (mesh->material && !mesh->material->transparent) {
          mesh->material = mesh->material->clone();
        }
      }
      ++prim_idx;
    });
    pe_scene.scene->add(glb_obj);
  }

  pe_scene.dynamic_group = fs::make<fs::Group>();
  pe_scene.dynamic_group->name = "dynamic_entities";
  pe_scene.scene->add(pe_scene.dynamic_group);

  pe_scene.target_meshes.clear();
  pe_scene.skinned_targets.clear();
  pe_scene.grenade_meshes.clear();
  pe_scene.zone_meshes.clear();
  pe_scene.loot_meshes.clear();
  pe_scene.recent_tracers_.clear();
  pe_scene.last_synced_tick_ = 0xFFFFFFFFu;

  // Ballistic tracer wireframe segments.
  auto tracer_geo = fs::make<fs::BufferGeometry>();
  auto empty_pos = fs::attr(std::vector<float>{}, 3);
  empty_pos->setDynamic();
  tracer_geo->setAttribute("position", std::move(empty_pos));
  auto tracer_mat = fs::lineBasic({
      .color = fs::Color(0xffd866),
      .fog = false,
      .name = "ballistic_tracers",
  });
  pe_scene.tracer_lines = fs::make<fs::LineSegments>(tracer_geo, tracer_mat);
  pe_scene.tracer_lines->name = "ballistic_tracers";
  pe_scene.tracer_lines->frustumCulled = false;
  pe_scene.tracer_lines->visible = false;
  pe_scene.dynamic_group->add(pe_scene.tracer_lines);

  // Debug hitbox wireframe segments.
  auto hit_geo = fs::make<fs::BufferGeometry>();
  auto hit_pos = fs::attr(std::vector<float>{}, 3);
  hit_pos->setDynamic();
  auto hit_col = fs::attr(std::vector<float>{}, 3);
  hit_col->setDynamic();
  hit_geo->setAttribute("position", std::move(hit_pos));
  hit_geo->setAttribute("color", std::move(hit_col));
  auto hit_mat = fs::lineBasic({
      .color = fs::Color(0xffffff),
      .vertexColors = true,
      .fog = false,
      .name = "hitbox_debug_wireframe",
  });
  pe_scene.hitbox_lines = fs::make<fs::LineSegments>(hit_geo, hit_mat);
  pe_scene.hitbox_lines->name = "hitbox_debug_wireframe";
  pe_scene.hitbox_lines->frustumCulled = false;
  pe_scene.hitbox_lines->visible = false;
  pe_scene.dynamic_group->add(pe_scene.hitbox_lines);

  // Shared primitive geometries for dynamic targets and grenades.
  auto target_geo = fs::make<fs::BufferGeometry>();
  const std::vector<float> target_pos = {
      -0.30f, 0.0f,  -0.20f, 0.30f, 0.0f,  -0.20f,
      0.30f,  1.80f, -0.20f, -0.30f, 1.80f, -0.20f,
  };
  target_geo->setAttribute("position", fs::attr(target_pos, 3));
  target_geo->computeVertexNormals();
  target_geo->computeBoundingBox();
  target_geo->computeBoundingSphere();
  pe_scene.target_geometry = target_geo;

  auto grenade_geo = fs::make<fs::BufferGeometry>();
  const std::vector<float> grenade_pos = {
      -0.08f, -0.08f, -0.08f, 0.08f, -0.08f, -0.08f,
      0.08f,  0.08f,  -0.08f, -0.08f, 0.08f,  -0.08f,
      -0.08f, -0.08f, 0.08f,  0.08f, -0.08f, 0.08f,
      0.08f,  0.08f,  0.08f,  -0.08f, 0.08f,  0.08f,
  };
  grenade_geo->setAttribute("position", fs::attr(grenade_pos, 3));
  grenade_geo->computeVertexNormals();
  grenade_geo->computeBoundingBox();
  grenade_geo->computeBoundingSphere();
  pe_scene.grenade_geometry = grenade_geo;

  pe_scene.camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
  pe_scene.camera->rotation.order(fs::Euler::YXZ);
  pe_scene.camera->position.set(
      info.player_spawn.x,
      info.player_spawn.y + 1.62,
      info.player_spawn.z);
  pe_scene.camera->rotation.set(0.0, 0.0, 0.0);
  pe_scene.camera->updateProjectionMatrix();
  pe_scene.camera->updateMatrixWorld(true);

  pe_scene.vfx.clear();
  pe_scene.vfx.attachToScene(*pe_scene.scene);
  pe_scene.scene->updateMatrixWorld(true);
}

[[nodiscard]] bool isFiniteVec3(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

[[nodiscard]] Vec3 toShooterVec(const fs::Vector3& v) noexcept {
  return Vec3{v.x, v.y, v.z};
}

[[nodiscard]] double dist3D(const Vec3& a, const Vec3& b) noexcept {
  return distance(a, b);
}

void initBaunatalParkhausScene(ShooterPeScene& pe_scene,
                               const ParkhausArenaInfo& info,
                               const fs::gltf::Model& model,
                               const std::vector<fs::spatial::FloorBand>& bands) {
  pe_scene.scene = fs::make<fs::Scene>();
  pe_scene.scene->name = "shooter_baunatal_parkhaus_arena";
  pe_scene.scene->background = fs::Color(0x6D8294);
  pe_scene.scene->fog = std::make_shared<fs::Fog>(fs::Color(0x52616D), 28.0, 120.0);

  auto ambient = fs::ambientLight(fs::Color(0x9aa8ba), 0.45);
  ambient->name = "parkhaus_ambient_light";
  auto hemi = fs::hemisphereLight(fs::Color(0xe2efff), fs::Color(0x3a4552), 0.85);
  hemi->name = "parkhaus_hemisphere_light";
  auto sun = fs::directionalLight(fs::Color(0xfff5e6), 1.15);
  sun->position.set(35.0, 55.0, 25.0);
  sun->castShadow = true;
  sun->name = "parkhaus_sun_light";
  pe_scene.scene->add(ambient, hemi, sun);

  // Interior warm PointLights distributed across every discovered Baunatal floor band
  // so multi-deck corridors remain readable and atmospheric at both Noon and Night.
  const std::size_t band_count = bands.size();
  for (std::size_t i = 0; i < band_count; ++i) {
    const fs::spatial::FloorBand& band = bands[i];
    const double span_x = std::max(6.0, band.max_pt.x - band.min_pt.x);
    const double span_z = std::max(6.0, band.max_pt.z - band.min_pt.z);
    const double ceiling_y = band.elevation_y + 2.45;
    const double offset_x = std::min(8.0, span_x * 0.24);
    const double offset_z = std::min(5.0, span_z * 0.18);
    const double xs[2] = {band.centroid.x - offset_x, band.centroid.x + offset_x};
    for (int k = 0; k < 2; ++k) {
      auto lamp = fs::pointLight(fs::Color(0xffdfb2u), 4.0, 22.0, 1.8);
      lamp->name = "parkhaus_band_lamp_" + std::to_string(i) + "_" + std::to_string(k);
      lamp->position.set(xs[k], ceiling_y, band.centroid.z + ((k == 0) ? -offset_z : offset_z));
      pe_scene.scene->add(lamp);
    }
  }
  if (band_count == 0u) {
    auto fallback_lamp = fs::pointLight(fs::Color(0xffdfb2u), 4.2, 22.0, 1.8);
    fallback_lamp->name = "parkhaus_warm_lamp_fallback";
    fallback_lamp->position.set(info.player_spawn.x, info.player_spawn.y + 2.5, info.player_spawn.z);
    pe_scene.scene->add(fallback_lamp);
  }

  // Build untouched PBR geometry from the real Baunatal GLB (preserving all 20 embedded
  // materials and 4 embedded textures), and enable shadow reception/casting on all meshes.
  fs::ObjectPtr glb_obj = fs::gltf::buildObject(model);
  if (glb_obj) {
    glb_obj->name = "parkhaus_static_geometry";
    glb_obj->traverse([&](fs::Object3D& obj) {
      if (!obj.isMesh()) {
        return;
      }
      auto* mesh = dynamic_cast<fs::Mesh*>(&obj);
      if (!mesh) {
        return;
      }
      mesh->castShadow = true;
      mesh->receiveShadow = true;
    });
    pe_scene.scene->add(glb_obj);
  }

  pe_scene.dynamic_group = fs::make<fs::Group>();
  pe_scene.dynamic_group->name = "dynamic_entities";
  pe_scene.scene->add(pe_scene.dynamic_group);

  pe_scene.target_meshes.clear();
  pe_scene.skinned_targets.clear();
  pe_scene.grenade_meshes.clear();
  pe_scene.zone_meshes.clear();
  pe_scene.loot_meshes.clear();
  pe_scene.smoke_meshes.clear();
  pe_scene.ping_meshes.clear();
  pe_scene.safe_zone_meshes.clear();
  pe_scene.barrel_groups.clear();
  pe_scene.loot_prop_groups.clear();
  pe_scene.npc_groups.clear();
  pe_scene.recent_tracers_.clear();
  pe_scene.last_synced_tick_ = 0xFFFFFFFFu;
  pe_scene.target_geometry = nullptr;
  pe_scene.grenade_geometry = nullptr;
  pe_scene.zone_ring_geometry = nullptr;
  pe_scene.loot_crate_geometry = nullptr;
  pe_scene.smoke_sphere_geometry = nullptr;
  pe_scene.ping_beam_geometry = nullptr;

  // Ballistic tracer wireframe segments.
  auto tracer_geo = fs::make<fs::BufferGeometry>();
  auto empty_pos = fs::attr(std::vector<float>{}, 3);
  empty_pos->setDynamic();
  tracer_geo->setAttribute("position", std::move(empty_pos));
  auto tracer_mat = fs::lineBasic({
      .color = fs::Color(0xffd866),
      .fog = false,
      .name = "ballistic_tracers",
  });
  pe_scene.tracer_lines = fs::make<fs::LineSegments>(tracer_geo, tracer_mat);
  pe_scene.tracer_lines->name = "ballistic_tracers";
  pe_scene.tracer_lines->frustumCulled = false;
  pe_scene.tracer_lines->visible = false;
  pe_scene.dynamic_group->add(pe_scene.tracer_lines);

  // Debug hitbox wireframe segments.
  auto hit_geo = fs::make<fs::BufferGeometry>();
  auto hit_pos = fs::attr(std::vector<float>{}, 3);
  hit_pos->setDynamic();
  auto hit_col = fs::attr(std::vector<float>{}, 3);
  hit_col->setDynamic();
  hit_geo->setAttribute("position", std::move(hit_pos));
  hit_geo->setAttribute("color", std::move(hit_col));
  auto hit_mat = fs::lineBasic({
      .color = fs::Color(0xffffff),
      .vertexColors = true,
      .fog = false,
      .name = "hitbox_debug_wireframe",
  });
  pe_scene.hitbox_lines = fs::make<fs::LineSegments>(hit_geo, hit_mat);
  pe_scene.hitbox_lines->name = "hitbox_debug_wireframe";
  pe_scene.hitbox_lines->frustumCulled = false;
  pe_scene.hitbox_lines->visible = false;
  pe_scene.dynamic_group->add(pe_scene.hitbox_lines);

  pe_scene.camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
  pe_scene.camera->rotation.order(fs::Euler::YXZ);
  pe_scene.camera->position.set(
      info.player_spawn.x,
      info.player_spawn.y + 1.62,
      info.player_spawn.z);
  pe_scene.camera->rotation.set(0.0, 0.0, 0.0);
  pe_scene.camera->updateProjectionMatrix();
  pe_scene.camera->updateMatrixWorld(true);

  pe_scene.vfx.clear();
  pe_scene.vfx.attachToScene(*pe_scene.scene);
  pe_scene.scene->updateMatrixWorld(true);
}
#endif

}  // namespace

std::vector<std::uint8_t> generateParkhausGlbBytes(const ParkhausSpec& spec) {
  const ParkhausLayout lay = computeLayout(spec);
  const std::vector<GlbMeshData> meshes = buildParkhausMeshes(lay);
  return encodeGlb(meshes);
}

#if SH_HAS_PROGRESSIVE_ENGINE

ParkhausArenaInfo buildParkhausArena(Bvh3D& out_bvh,
                                     shooter::ShooterPeScene* out_scene,
                                     const ParkhausSpec& spec) {
  const ParkhausLayout lay = computeLayout(spec);
  const std::vector<std::uint8_t> glb_bytes = generateParkhausGlbBytes(spec);
  const std::vector<GlbMeshData> meshes = buildParkhausMeshes(lay);

  ParkhausArenaInfo info{};
  populateArenaMetadata(lay, glb_bytes.size(), meshes.size(), info);

  fs::gltf::Model model{};
  std::string why;
  std::vector<Triangle> tris;
  if (fs::gltf::parseGlb(glb_bytes, model, &why)) {
    appendTrianglesFromGltfModel(model, spec, tris);
  }

  info.bvh_triangle_count = tris.size();
  out_bvh.build(std::move(tris));

  if (out_scene != nullptr && model.triangles > 0u) {
    initParkhausScene(*out_scene, info, model);
  }
  return info;
}

ParkhausArenaInfo buildBaunatalParkhausArena(
    Bvh3D& out_bvh,
    shooter::ShooterPeScene* out_scene,
    const std::vector<std::uint8_t>& glb_bytes) {
  fs::gltf::Model model{};
  std::string why;
  if (glb_bytes.empty() || !fs::gltf::parseGlb(glb_bytes, model, &why) ||
      model.triangles == 0u || model.prims.empty()) {
    return buildParkhausArena(out_bvh, out_scene);
  }

  // Ingest BOTH FS_DRIVABLE decks/ramps and INTERIOR_ParkhausKit structural
  // pillars, walls, stairwells, and railings by disabling tag-only filtering.
  constexpr EntityId kWorldId = 1001u;
  std::vector<Triangle> tris;
  tris.reserve(model.triangles + 16u);
  appendFromGltfModel(
      tris, model, kWorldId, MaterialSurfaceId::Concrete, Vec3{}, false);
  if (tris.empty()) {
    return buildParkhausArena(out_bvh, out_scene);
  }

  // Measure the real garage bounds before appending the infinite-fall safety slab.
  Aabb3 glb_bounds;
  for (const Triangle& tri : tris) {
    glb_bounds.expand(tri.v0);
    glb_bounds.expand(tri.v1);
    glb_bounds.expand(tri.v2);
  }

  // Append a large ground safety floor slab just beneath `glb_bounds.min.y - 0.15`
  // so players and grenades can never fall infinitely outside the garage apron.
  const double slab_top_y = glb_bounds.min.y - 0.15;
  const double slab_half_y = 0.30;
  const double slab_cx = (glb_bounds.min.x + glb_bounds.max.x) * 0.5;
  const double slab_cz = (glb_bounds.min.z + glb_bounds.max.z) * 0.5;
  const double slab_half_x =
      std::max(120.0, (glb_bounds.max.x - glb_bounds.min.x) * 0.5 + 60.0);
  const double slab_half_z =
      std::max(120.0, (glb_bounds.max.z - glb_bounds.min.z) * 0.5 + 60.0);
  appendBoxTriangles(
      tris,
      Vec3{slab_cx, slab_top_y - slab_half_y, slab_cz},
      Vec3{slab_half_x, slab_half_y, slab_half_z},
      1002u,
      CollisionLayer::kWorldStatic | CollisionLayer::kDrivable |
          CollisionLayer::kSoundOcclusion,
      MaterialSurfaceId::Concrete,
      0.60);

  ParkhausArenaInfo info{};
  info.glb_byte_size = glb_bytes.size();
  info.bvh_triangle_count = tris.size();
  info.static_mesh_count = model.prims.size();

  // Mirror triangles into Progressive Engine's fs::spatial::Bvh3D for building analysis.
  std::vector<fs::spatial::Triangle> pe_tris;
  pe_tris.reserve(tris.size());
  for (const Triangle& tri : tris) {
    fs::spatial::Triangle out{};
    out.v0 = fs::Vector3{tri.v0.x, tri.v0.y, tri.v0.z};
    out.v1 = fs::Vector3{tri.v1.x, tri.v1.y, tri.v1.z};
    out.v2 = fs::Vector3{tri.v2.x, tri.v2.y, tri.v2.z};
    out.objectId = static_cast<std::uint64_t>(tri.object_id);
    out.layerMask = tri.layer_mask;
    out.materialTag = static_cast<std::uint16_t>(tri.material);
    out.thicknessHint = tri.thickness_hint_m;
    pe_tris.push_back(out);
  }

  out_bvh.build(std::move(tris));

  fs::spatial::Bvh3D pe_bvh{};
  pe_bvh.build(std::move(pe_tris));

  fs::spatial::NavMeshConfig nav_cfg{};
  nav_cfg.cell_size_m = 2.0;
  fs::spatial::NavMesh3D nav{};
  const fs::Vector3 nav_min{
      glb_bounds.min.x,
      glb_bounds.min.y - 0.10,
      glb_bounds.min.z};
  const fs::Vector3 nav_max{
      glb_bounds.max.x,
      glb_bounds.max.y + 0.50,
      glb_bounds.max.z};
  nav.buildFromBvh(pe_bvh, nav_min, nav_max, nav_cfg);

  fs::spatial::BuildingProbeConfig probe_cfg{};
  probe_cfg.max_tactical_spots = 24u;
  const fs::spatial::BuildingProbeResult probe =
      fs::spatial::analyzeBuildingFloors(pe_bvh, nav, probe_cfg);

  // 1) Discovered floor elevation bands.
  info.floor_y_m.clear();
  info.floor_y_m.reserve(probe.floors.size());
  for (const fs::spatial::FloorBand& band : probe.floors) {
    info.floor_y_m.push_back(band.elevation_y);
  }

  // 2) Primary spawn and highest overlook.
  const Vec3 probe_spawn = toShooterVec(probe.primary_spawn);
  if (probe.valid && isFiniteVec3(probe_spawn)) {
    info.player_spawn = probe_spawn;
  } else {
    info.player_spawn = Vec3{0.0, 0.0, 10.0};
  }

  const Vec3 probe_overlook = toShooterVec(probe.highest_overlook);
  if (probe.valid && isFiniteVec3(probe_overlook)) {
    info.extraction_zone = probe_overlook;
  } else if (!probe.floors.empty()) {
    info.extraction_zone = toShooterVec(probe.floors.back().centroid);
  } else {
    info.extraction_zone = info.player_spawn + Vec3{0.0, 6.4, -8.0};
  }

  // 3) Bot spawns: up to 5 well-spaced tactical spots farthest from player_spawn
  // (preferring at least 10 m away).
  std::vector<Vec3> candidates;
  candidates.reserve(probe.tactical_spots.size());
  for (const fs::Vector3& spot : probe.tactical_spots) {
    const Vec3 p = toShooterVec(spot);
    if (isFiniteVec3(p)) {
      candidates.push_back(p);
    }
  }
  std::vector<Vec3> sorted_spots = candidates;
  std::sort(sorted_spots.begin(),
            sorted_spots.end(),
            [&](const Vec3& a, const Vec3& b) {
              return dist3D(a, info.player_spawn) >
                     dist3D(b, info.player_spawn);
            });

  info.bot_spawns.clear();
  for (double min_sep : {10.0, 5.0, 0.0}) {
    for (const Vec3& spot : sorted_spots) {
      if (info.bot_spawns.size() >= 5u) {
        break;
      }
      if (dist3D(spot, info.player_spawn) < min_sep) {
        continue;
      }
      bool too_close = false;
      for (const Vec3& chosen : info.bot_spawns) {
        if (dist3D(spot, chosen) < 4.0) {
          too_close = true;
          break;
        }
      }
      if (!too_close) {
        info.bot_spawns.push_back(spot);
      }
    }
    if (info.bot_spawns.size() >= 5u) {
      break;
    }
  }
  // Fill remaining bot spawns from floor band centroids if needed.
  for (const fs::spatial::FloorBand& band : probe.floors) {
    if (info.bot_spawns.size() >= 5u) {
      break;
    }
    const Vec3 c = toShooterVec(band.centroid);
    if (dist3D(c, info.player_spawn) >= 4.0) {
      bool too_close = false;
      for (const Vec3& chosen : info.bot_spawns) {
        if (dist3D(c, chosen) < 4.0) {
          too_close = true;
          break;
        }
      }
      if (!too_close) {
        info.bot_spawns.push_back(c);
      }
    }
  }
  if (info.bot_spawns.empty()) {
    info.bot_spawns.push_back(
        info.player_spawn + Vec3{-10.0, 0.0, -4.0});
  }

  // 4) Domination zones across lowest, mid, and highest floor bands (up to 3).
  info.domination_zones.clear();
  if (!probe.floors.empty()) {
    const std::size_t n = probe.floors.size();
    const std::size_t indices[3] = {0u, n / 2u, n - 1u};
    const std::size_t target_count = std::min<std::size_t>(3u, n);
    for (std::size_t k = 0; k < target_count; ++k) {
      info.domination_zones.push_back(
          toShooterVec(probe.floors[indices[k]].centroid));
    }
  }

  // 5) Loot spawns: up to 6 points from probe.tactical_spots.
  info.loot_spawns.clear();
  for (const Vec3& spot : candidates) {
    if (info.loot_spawns.size() >= 6u) {
      break;
    }
    info.loot_spawns.push_back(spot);
  }
  for (const fs::spatial::FloorBand& band : probe.floors) {
    if (info.loot_spawns.size() >= 6u) {
      break;
    }
    info.loot_spawns.push_back(toShooterVec(band.centroid));
  }

  // 6) Cover pillars: remaining tactical spots plus floor band centroids.
  info.cover_pillars.clear();
  for (const Vec3& spot : candidates) {
    bool used_as_bot = false;
    for (const Vec3& b : info.bot_spawns) {
      if (dist3D(spot, b) < 0.25) {
        used_as_bot = true;
        break;
      }
    }
    if (!used_as_bot) {
      info.cover_pillars.push_back(spot);
    }
  }
  for (const fs::spatial::FloorBand& band : probe.floors) {
    info.cover_pillars.push_back(toShooterVec(band.centroid));
  }

  if (out_scene != nullptr) {
    initBaunatalParkhausScene(*out_scene, info, model, probe.floors);
  }
  return info;
}

ParkhausArenaInfo buildBaunatalParkhausArenaFromFile(
    Bvh3D& out_bvh,
    shooter::ShooterPeScene* out_scene,
    const std::string& glb_path) {
#ifndef __EMSCRIPTEN__
  if (!glb_path.empty()) {
    std::ifstream file(glb_path, std::ios::binary);
    if (file) {
      file.seekg(0, std::ios::end);
      const std::streamoff file_size = file.tellg();
      if (file_size > 0) {
        file.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> glb_bytes(
            static_cast<std::size_t>(file_size));
        file.read(reinterpret_cast<char*>(glb_bytes.data()), file_size);
        if (file && static_cast<std::streamsize>(file.gcount()) == file_size) {
          return buildBaunatalParkhausArena(out_bvh, out_scene, glb_bytes);
        }
      }
    }
  }
#else
  (void)glb_path;
#endif
  return buildParkhausArena(out_bvh, out_scene);
}

#else

ParkhausArenaInfo buildParkhausArena(Bvh3D& out_bvh,
                                     void* out_scene,
                                     const ParkhausSpec& spec) {
  (void)out_scene;
  const ParkhausLayout lay = computeLayout(spec);
  const std::vector<std::uint8_t> glb_bytes = generateParkhausGlbBytes(spec);
  const std::vector<GlbMeshData> meshes = buildParkhausMeshes(lay);

  ParkhausArenaInfo info{};
  populateArenaMetadata(lay, glb_bytes.size(), meshes.size(), info);

  // Non-PE fallback: build collision triangles directly from generated meshes.
  std::vector<Triangle> tris;
  EntityId next_obj_id = 1001;
  for (const GlbMeshData& m : meshes) {
    std::uint32_t layer_mask =
        CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
    MaterialSurfaceId material = MaterialSurfaceId::Concrete;
    double thickness = 0.24;
    if (m.name.find("Glass") != std::string::npos) {
      layer_mask = CollisionLayer::kWorldStatic |
                   CollisionLayer::kPenetrableCover |
                   CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::GlassSodaLime;
      thickness = 0.04;
    } else if (m.name.find("Steel") != std::string::npos) {
      layer_mask =
          CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::SteelRha;
      thickness = 0.06;
    } else if (m.name.find("Pillar") != std::string::npos) {
      layer_mask =
          CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::Concrete;
      thickness = 0.80;
    } else if (m.name.find("Parapets") != std::string::npos) {
      layer_mask =
          CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::Concrete;
      thickness = 0.24;
    } else if (m.name.find("Ramp") != std::string::npos ||
               m.name.find("Deck") != std::string::npos) {
      layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable |
                   CollisionLayer::kSoundOcclusion;
      material = MaterialSurfaceId::Concrete;
      thickness = (m.name.find("Ramp") != std::string::npos)
                      ? 0.20
                      : spec.slab_thickness_m;
    }

    const EntityId obj_id = next_obj_id++;
    const std::size_t vcount = m.positions.size() / 3u;
    const auto vertex_at = [&](std::uint32_t idx) noexcept -> Vec3 {
      const std::size_t base = static_cast<std::size_t>(idx) * 3u;
      return {
          static_cast<double>(m.positions[base + 0]),
          static_cast<double>(m.positions[base + 1]),
          static_cast<double>(m.positions[base + 2]),
      };
    };
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
      const std::uint32_t i0 = m.indices[i + 0];
      const std::uint32_t i1 = m.indices[i + 1];
      const std::uint32_t i2 = m.indices[i + 2];
      if (i0 >= vcount || i1 >= vcount || i2 >= vcount) {
        continue;
      }
      const Vec3 v0 = vertex_at(i0);
      const Vec3 v1 = vertex_at(i1);
      const Vec3 v2 = vertex_at(i2);
      if (lengthSq(cross(v1 - v0, v2 - v0)) <= 1e-24) {
        continue;
      }
      Triangle tri{};
      tri.v0 = v0;
      tri.v1 = v1;
      tri.v2 = v2;
      tri.object_id = obj_id;
      tri.layer_mask = layer_mask;
      tri.material = material;
      tri.thickness_hint_m = thickness;
      tris.push_back(tri);
    }
  }

  info.bvh_triangle_count = tris.size();
  out_bvh.build(std::move(tris));
  return info;
}

#endif

}  // namespace shooter::spatial
