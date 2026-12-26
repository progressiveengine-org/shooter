// SPDX-License-Identifier: AGPL-3.0-only
#include "render/dungeon_3d_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "render/pe_shooter_scene.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/geometries.h"
#endif

namespace shooter::render {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 1.57079632679489661923;

constexpr std::uint32_t kWalkLayer =
    CollisionLayer::kWorldStatic | CollisionLayer::kDrivable | CollisionLayer::kSoundOcclusion;
constexpr std::uint32_t kSolidLayer =
    CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;

struct Rect2D {
  double min_x = 0.0;
  double max_x = 0.0;
  double min_z = 0.0;
  double max_z = 0.0;
};

[[nodiscard]] bool rectValid(const Rect2D& r) noexcept {
  return (r.max_x - r.min_x) > 0.25 && (r.max_z - r.min_z) > 0.25;
}

/**
 * Splits `base` into non-overlapping horizontal rectangles after subtracting `hole`,
 * allowing recessed Chasm and AcidVat pits to be carved cleanly out of room floors.
 */
std::vector<Rect2D> subtractHoleRects(const std::vector<Rect2D>& rects, const Rect2D& hole) {
  std::vector<Rect2D> out;
  out.reserve(rects.size() + 4u);
  for (const Rect2D& r : rects) {
    const double ix0 = std::max(r.min_x, hole.min_x);
    const double ix1 = std::min(r.max_x, hole.max_x);
    const double iz0 = std::max(r.min_z, hole.min_z);
    const double iz1 = std::min(r.max_z, hole.max_z);
    if (ix0 >= ix1 || iz0 >= iz1) {
      out.push_back(r);
      continue;
    }
    const Rect2D south{r.min_x, r.max_x, iz1, r.max_z};
    const Rect2D north{r.min_x, r.max_x, r.min_z, iz0};
    const Rect2D west{r.min_x, ix0, iz0, iz1};
    const Rect2D east{ix1, r.max_x, iz0, iz1};
    if (rectValid(south)) out.push_back(south);
    if (rectValid(north)) out.push_back(north);
    if (rectValid(west)) out.push_back(west);
    if (rectValid(east)) out.push_back(east);
  }
  return out;
}

[[nodiscard]] std::vector<Rect2D> computeWalkableFloorSlabs(
    const gameplay::RoomNode& room,
    const gameplay::FloorLayout& floor) {
  std::vector<Rect2D> slabs = {{
      room.center.x - room.half_extents.x,
      room.center.x + room.half_extents.x,
      room.center.z - room.half_extents.z,
      room.center.z + room.half_extents.z,
  }};
  for (const auto& hz : floor.hazards) {
    if (!hz.active) {
      continue;
    }
    if (hz.kind == gameplay::DungeonHazardKind::Chasm ||
        hz.kind == gameplay::DungeonHazardKind::AcidVat ||
        hz.kind == gameplay::DungeonHazardKind::ThinIce) {
      const Rect2D hole{
          hz.center.x - hz.half_extents.x,
          hz.center.x + hz.half_extents.x,
          hz.center.z - hz.half_extents.z,
          hz.center.z + hz.half_extents.z,
      };
      slabs = subtractHoleRects(slabs, hole);
    }
  }
  return slabs;
}

enum class WallSide : std::uint8_t { NorthNegZ = 0, SouthPosZ = 1, WestNegX = 2, EastPosX = 3 };

struct PortalOpening {
  double span_min = 0.0;
  double span_max = 0.0;
};

/**
 * Finds archway spans along a room wall edge where another room connects, so adjacent
 * subterranean chambers open cleanly into one another with structural portal frames.
 */
std::vector<PortalOpening> findEdgePortals(const gameplay::RoomNode& room,
                                           const gameplay::FloorLayout& floor,
                                           WallSide side) {
  std::vector<PortalOpening> portals;
  const double r_min_x = room.center.x - room.half_extents.x;
  const double r_max_x = room.center.x + room.half_extents.x;
  const double r_min_z = room.center.z - room.half_extents.z;
  const double r_max_z = room.center.z + room.half_extents.z;

  for (const auto& other : floor.rooms) {
    if (other.room_id == room.room_id) {
      continue;
    }
    const double o_min_x = other.center.x - other.half_extents.x;
    const double o_max_x = other.center.x + other.half_extents.x;
    const double o_min_z = other.center.z - other.half_extents.z;
    const double o_max_z = other.center.z + other.half_extents.z;

    if (side == WallSide::NorthNegZ && std::abs(o_max_z - r_min_z) <= 2.2) {
      const double lo = std::max(r_min_x + 0.8, o_min_x + 0.8);
      const double hi = std::min(r_max_x - 0.8, o_max_x - 0.8);
      if (hi - lo >= 2.2) {
        portals.push_back(PortalOpening{lo, hi});
      }
    } else if (side == WallSide::SouthPosZ && std::abs(o_min_z - r_max_z) <= 2.2) {
      const double lo = std::max(r_min_x + 0.8, o_min_x + 0.8);
      const double hi = std::min(r_max_x - 0.8, o_max_x - 0.8);
      if (hi - lo >= 2.2) {
        portals.push_back(PortalOpening{lo, hi});
      }
    } else if (side == WallSide::WestNegX && std::abs(o_max_x - r_min_x) <= 2.2) {
      const double lo = std::max(r_min_z + 0.8, o_min_z + 0.8);
      const double hi = std::min(r_max_z - 0.8, o_max_z - 0.8);
      if (hi - lo >= 2.2) {
        portals.push_back(PortalOpening{lo, hi});
      }
    } else if (side == WallSide::EastPosX && std::abs(o_min_x - r_max_x) <= 2.2) {
      const double lo = std::max(r_min_z + 0.8, o_min_z + 0.8);
      const double hi = std::min(r_max_z - 0.8, o_max_z - 0.8);
      if (hi - lo >= 2.2) {
        portals.push_back(PortalOpening{lo, hi});
      }
    }
  }
  std::sort(portals.begin(), portals.end(),
            [](const PortalOpening& a, const PortalOpening& b) {
              return a.span_min < b.span_min;
            });
  return portals;
}

void appendRotatedBoxTriangles(std::vector<spatial::Triangle>& out,
                               const Vec3& center,
                               const Vec3& half_extents,
                               double yaw_rad,
                               EntityId object_id,
                               std::uint32_t layer_mask,
                               MaterialSurfaceId material,
                               double thickness_hint_m = 0.25) {
  const double c = std::cos(yaw_rad);
  const double s = std::sin(yaw_rad);
  const auto xform = [&](double lx, double ly, double lz) -> Vec3 {
    return Vec3{
        center.x + lx * c + lz * s,
        center.y + ly,
        center.z - lx * s + lz * c,
    };
  };
  const double hx = half_extents.x;
  const double hy = half_extents.y;
  const double hz = half_extents.z;

  const Vec3 v[8] = {
      xform(-hx, -hy, -hz),  // 0
      xform(+hx, -hy, -hz),  // 1
      xform(+hx, +hy, -hz),  // 2
      xform(-hx, +hy, -hz),  // 3
      xform(-hx, -hy, +hz),  // 4
      xform(+hx, -hy, +hz),  // 5
      xform(+hx, +hy, +hz),  // 6
      xform(-hx, +hy, +hz),  // 7
  };

  const auto push_quad = [&](int a, int b, int c_idx, int d) {
    out.push_back(spatial::Triangle{v[a], v[b], v[c_idx], object_id, layer_mask, material, thickness_hint_m});
    out.push_back(spatial::Triangle{v[a], v[c_idx], v[d], object_id, layer_mask, material, thickness_hint_m});
  };

  push_quad(4, 5, 6, 7);  // +Z
  push_quad(1, 0, 3, 2);  // -Z
  push_quad(5, 1, 2, 6);  // +X
  push_quad(0, 4, 7, 3);  // -X
  push_quad(3, 7, 6, 2);  // +Y (walkable top)
  push_quad(0, 1, 5, 4);  // -Y
}

struct ThemePalette {
  std::uint32_t floor_hex = 0x3b4046u;
  std::uint32_t wall_hex = 0x2d3238u;
  std::uint32_t trim_hex = 0x525a64u;
  std::uint32_t ceiling_hex = 0x1d2126u;
  std::uint32_t strip_glow_hex = 0xf5c06au;
  double wall_shininess = 18.0;
};

[[nodiscard]] ThemePalette paletteForTheme(gameplay::DungeonRoomTheme theme) noexcept {
  switch (theme) {
    case gameplay::DungeonRoomTheme::GraniteAdit:
      return {0x545b64u, 0x3b4148u, 0x646c76u, 0x22272du, 0xf6c367u, 18.0};
    case gameplay::DungeonRoomTheme::VitrifiedGallery:
      return {0x353140u, 0x292434u, 0x6b5684u, 0x1a1722u, 0x38bdf8u, 64.0};
    case gameplay::DungeonRoomTheme::AcidCollector:
      return {0x445045u, 0x303b32u, 0x566858u, 0x1c251eu, 0x84cc16u, 26.0};
    case gameplay::DungeonRoomTheme::CryoPocket:
      return {0x7c9eb6u, 0x53738cu, 0xa2cce6u, 0x2b4257u, 0x7dd3fcu, 78.0};
    case gameplay::DungeonRoomTheme::TungstenArena:
      return {0x444a58u, 0x333946u, 0x9c6e4bu, 0x20242eu, 0xe879f9u, 62.0};
    case gameplay::DungeonRoomTheme::IndustrialSubstation:
      return {0x525a64u, 0x5c6672u, 0x9b8258u, 0x21272eu, 0xfbbf24u, 32.0};
    case gameplay::DungeonRoomTheme::PipeMaze:
      return {0x48545cu, 0x4d5d66u, 0x8a725du, 0x1e252bu, 0x34d399u, 36.0};
    case gameplay::DungeonRoomTheme::CryoVault:
      return {0x2c4860u, 0x3c6482u, 0x9bd2f2u, 0x192f42u, 0x38bdf8u, 92.0};
    case gameplay::DungeonRoomTheme::SafeRoom:
      return {0x575950u, 0x434840u, 0x827354u, 0x282c26u, 0x4ade80u, 24.0};
  }
  return {};
}

#if SH_HAS_PROGRESSIVE_ENGINE

[[nodiscard]] fs::MaterialPtr makeSurfaceMat(std::uint32_t hex,
                                             double shininess,
                                             const std::string& name,
                                             const fs::TexturePtr& tex = nullptr,
                                             bool transparent = false,
                                             double opacity = 1.0) {
  return fs::phong({
      .color = fs::Color(hex),
      .map = tex,
      .transparent = transparent,
      .opacity = opacity,
      .specular = fs::Color(0x525864),
      .shininess = shininess,
      .name = name,
  });
}

[[nodiscard]] fs::MaterialPtr makeEmissiveMat(std::uint32_t hex,
                                              double intensity,
                                              const std::string& name,
                                              bool transparent = false,
                                              double opacity = 1.0) {
  return fs::basic({
      .color = fs::Color(hex),
      .transparent = transparent,
      .opacity = opacity,
      .side = transparent ? fs::Side::Double : fs::Side::Front,
      .depthWrite = !transparent,
      .fog = false,
      .emissive = fs::Color(hex),
      .emissiveIntensity = intensity,
      .name = name,
  });
}

[[nodiscard]] std::shared_ptr<fs::Mesh> addBoxMesh(const std::shared_ptr<fs::Group>& parent,
                                                   double w,
                                                   double h,
                                                   double d,
                                                   const Vec3& center,
                                                   const fs::MaterialPtr& mat,
                                                   const std::string& name,
                                                   bool cast_shadow = false) {
  auto geo = fs::boxGeometry(std::max(0.02, w), std::max(0.02, h), std::max(0.02, d));
  if (auto uv = geo->uv()) {
    const double su = std::max(1.0, std::round(std::max(w, d) / 3.2));
    const double sv = std::max(1.0, std::round(std::max(h, std::min(w, d)) / 2.6));
    for (std::size_t k = 0; k < uv->count(); ++k) {
      uv->setXY(k, uv->getX(k) * su, uv->getY(k) * sv);
    }
  }
  auto mesh = fs::make<fs::Mesh>(geo, mat);
  mesh->name = name;
  mesh->position.set(center.x, center.y, center.z);
  mesh->castShadow = cast_shadow;
  mesh->receiveShadow = true;
  parent->add(mesh);
  return mesh;
}

[[nodiscard]] std::shared_ptr<fs::Group> buildPlaceholderProp(DungeonPropKind kind,
                                                              const Vec3& pos,
                                                              double yaw_rad,
                                                              double scale) {
  const auto& meta = dungeonPropMeta(kind);
  auto grp = fs::make<fs::Group>();
  grp->name = std::string("dungeon_prop_placeholder_") + meta.key;
  grp->position.set(pos.x, pos.y, pos.z);
  grp->rotation.y = yaw_rad;
  const double s = std::clamp(scale * meta.default_scale, 0.35, 3.5);

  std::uint32_t col = 0x525861u;
  double bw = 0.75 * s;
  double bh = 0.85 * s;
  double bd = 0.75 * s;
  if (meta.category == DungeonPropCategory::RockCavern) {
    col = 0x45494fu;
    bw = 1.2 * std::min(s, 1.8);
    bh = 1.1 * std::min(s, 1.8);
    bd = 1.1 * std::min(s, 1.8);
  } else if (meta.category == DungeonPropCategory::Lighting) {
    col = 0xf5c869u;
    bw = 0.45;
    bh = 1.65;
    bd = 0.45;
  } else if (meta.category == DungeonPropCategory::BarricadeDrum) {
    col = 0x6c655cu;
    bw = 1.3;
    bh = 0.95;
    bd = 0.55;
  } else if (meta.category == DungeonPropCategory::LootGear) {
    col = 0x55644cu;
    bw = 0.85;
    bh = 0.52;
    bd = 0.55;
  }
  auto mat = makeSurfaceMat(col, 24.0, std::string("ph_mat_") + meta.key);
  addBoxMesh(grp, bw, bh, bd, {0.0, bh * 0.5, 0.0}, mat, std::string("ph_box_") + meta.key);
  return grp;
}

void addWallSectionWithPillars(const std::shared_ptr<fs::Group>& parent,
                               const Vec3& start,
                               const Vec3& end,
                               double floor_y,
                               double ceiling_h,
                               double wall_thick,
                               const fs::MaterialPtr& wall_mat,
                               const fs::MaterialPtr& trim_mat,
                               const fs::MaterialPtr& glow_mat,
                               std::size_t& mesh_count,
                               const std::string& tag) {
  const double dx = end.x - start.x;
  const double dz = end.z - start.z;
  const double len = std::hypot(dx, dz);
  if (len < 0.35) {
    return;
  }
  const bool along_x = std::abs(dx) >= std::abs(dz);
  const Vec3 mid{(start.x + end.x) * 0.5, floor_y + ceiling_h * 0.5, (start.z + end.z) * 0.5};
  const double w = along_x ? len : wall_thick;
  const double d = along_x ? wall_thick : len;
  addBoxMesh(parent, w, ceiling_h, d, mid, wall_mat, tag + "_wall");
  ++mesh_count;

  // Lower concrete dado bumper plinth + continuous wall conduit pipe for beveled depth.
  const double plinth_w = along_x ? len : (wall_thick + 0.22);
  const double plinth_d = along_x ? (wall_thick + 0.22) : len;
  addBoxMesh(parent, plinth_w, 0.44, plinth_d,
             {mid.x, floor_y + 0.22, mid.z}, trim_mat, tag + "_dado");
  addBoxMesh(parent, plinth_w, 0.14, plinth_d,
             {mid.x, floor_y + 1.35, mid.z}, trim_mat, tag + "_conduit_rail");
  mesh_count += 2u;

  // Upper structural cornice beam at ceiling line.
  addBoxMesh(parent, plinth_w, 0.38, plinth_d,
             {mid.x, floor_y + ceiling_h - 0.19, mid.z}, trim_mat, tag + "_cornice");
  ++mesh_count;

  // Vertical steel H-beam pilasters every ~4.5 m along long cavern walls.
  const int bays = std::max(1, static_cast<int>(std::floor(len / 4.5)));
  for (int i = 1; i < bays; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(bays);
    const double px = start.x + dx * t;
    const double pz = start.z + dz * t;
    addBoxMesh(parent, 0.38, ceiling_h, 0.38,
               {px, floor_y + ceiling_h * 0.5, pz}, trim_mat,
               tag + "_pilaster_" + std::to_string(i));
    addBoxMesh(parent, 0.56, 0.36, 0.56,
               {px, floor_y + 0.18, pz}, trim_mat,
               tag + "_pilaster_base_" + std::to_string(i));
    mesh_count += 2u;

    // Industrial glowing sconce strip + vertical warm/cool glow bar (zero fs::Light).
    if (i % 2 == 1) {
      addBoxMesh(parent, 0.44, 0.18, 0.44,
                 {px, floor_y + std::min(3.5, ceiling_h - 1.0), pz},
                 glow_mat, tag + "_sconce_" + std::to_string(i));
      ++mesh_count;
    }
  }
}

void buildTungstenBeltArenaCover(const std::shared_ptr<fs::Group>& parent,
                                 const gameplay::RoomNode& room,
                                 double floor_y,
                                 std::size_t& mesh_count) {
  // Monumental Floor-5 fractured scorched equatorial tungsten belt centerpiece + cover ring.
  // Angles at 0/60/120/180/240/300 deg leave a wide, unobstructed hero sightline along X=0!
  auto tungsten_mat = makeSurfaceMat(0x485060u, 86.0, "tungsten_belt_armor");
  auto char_mat = makeSurfaceMat(0x2a303cu, 48.0, "tungsten_belt_charred_rib");
  auto slag_mat = makeEmissiveMat(0xf97316u, 1.65, "tungsten_belt_slag");
  auto plasma_fissure_mat = makeEmissiveMat(0xe879f9u, 1.55, "tungsten_belt_rift_fissure", true, 0.88);
  auto cyan_vent_mat = makeEmissiveMat(0x22d3eeu, 1.45, "tungsten_belt_cyan_vent", true, 0.85);

  // 1) Central scorched equatorial fracture crater ring directly beneath RIFT-LEVIATHAN.
  const double inner_r = std::min(room.half_extents.x, room.half_extents.z) * 0.22;
  auto crater_ring_geo = fs::torusGeometry(inner_r, 0.18, 10, 40);
  crater_ring_geo->rotateX(kHalfPi);
  auto crater_ring = fs::make<fs::Mesh>(crater_ring_geo, plasma_fissure_mat);
  crater_ring->name = "tungsten_central_rift_ring";
  crater_ring->position.set(room.center.x, floor_y + 0.08, room.center.z - 2.0);
  parent->add(crater_ring);
  ++mesh_count;

  auto outer_fissure_geo = fs::torusGeometry(inner_r * 1.48, 0.09, 8, 44);
  outer_fissure_geo->rotateX(kHalfPi);
  auto outer_fissure = fs::make<fs::Mesh>(outer_fissure_geo, slag_mat);
  outer_fissure->name = "tungsten_outer_slag_ring";
  outer_fissure->position.set(room.center.x, floor_y + 0.05, room.center.z - 2.0);
  parent->add(outer_fissure);
  ++mesh_count;

  // 2) Six massive fractured equatorial tungsten belt cover bunkers surrounding the arena core.
  constexpr int kSegments = 6;
  const double ring_r = std::min(room.half_extents.x, room.half_extents.z) * 0.44;
  for (int i = 0; i < kSegments; ++i) {
    const double ang = (static_cast<double>(i) / static_cast<double>(kSegments)) * 2.0 * kPi;
    const double cx = room.center.x + std::cos(ang) * ring_r;
    const double cz = room.center.z + std::sin(ang) * ring_r;
    auto seg = fs::make<fs::Group>();
    seg->name = "tungsten_belt_cover_" + std::to_string(i);
    seg->position.set(cx, floor_y, cz);
    seg->rotation.y = -ang + kHalfPi;

    // Beveled dark-tungsten armor hull, armored footing plinth, lateral blast ribs & molten fracture seam.
    addBoxMesh(seg, 4.7, 1.68, 1.08, {0.0, 0.84, 0.0}, tungsten_mat, "tungsten_slab");
    addBoxMesh(seg, 5.1, 0.30, 1.38, {0.0, 0.15, 0.0}, char_mat, "tungsten_base");
    addBoxMesh(seg, 0.36, 1.78, 1.24, {-1.95, 0.89, 0.0}, char_mat, "tungsten_rib_l");
    addBoxMesh(seg, 0.36, 1.78, 1.24, {1.95, 0.89, 0.0}, char_mat, "tungsten_rib_r");
    addBoxMesh(seg, 4.3, 0.14, 1.15, {0.0, 1.58, 0.0}, slag_mat, "tungsten_slag_lip");
    addBoxMesh(seg, 2.8, 0.09, 1.16, {0.0, 0.72, 0.0}, (i % 2 == 0) ? cyan_vent_mat : slag_mat,
               "tungsten_mid_seam");
    parent->add(seg);
    // Glowing radial magma fracture conduit linking the central crater to each belt bunker!
    auto spoke = fs::make<fs::Group>();
    spoke->position.set(room.center.x + std::cos(ang) * (ring_r * 0.62), floor_y + 0.04,
                        room.center.z + std::sin(ang) * (ring_r * 0.62));
    spoke->rotation.y = -ang + kHalfPi;
    addBoxMesh(spoke, 0.24, 0.05, ring_r * 0.56, {0.0, 0.0, 0.0},
               (i % 2 == 0) ? plasma_fissure_mat : slag_mat, "tungsten_radial_fissure");
    parent->add(spoke);
    mesh_count += 7u;
  }

  // 3) Towering fractured equatorial tungsten monolith ribs framing the outer chamber rim
  //    (widened to 0.88 so both flanking Union Mechs stand unobstructed in front of them!).
  const double outer_r = std::min(room.half_extents.x, room.half_extents.z) * 0.88;
  for (int i = 0; i < 6; ++i) {
    const double ang = (static_cast<double>(i) / 6.0) * 2.0 * kPi;
    const double mx = room.center.x + std::cos(ang) * outer_r;
    const double mz = room.center.z + std::sin(ang) * outer_r;
    auto rib = fs::make<fs::Group>();
    rib->name = "tungsten_monolith_rib_" + std::to_string(i);
    rib->position.set(mx, floor_y, mz);
    rib->rotation.y = -ang + kHalfPi;
    auto col = fs::make<fs::Mesh>(fs::boxGeometry(1.15, 6.4, 1.35), char_mat);
    col->position.set(0.0, 3.2, 0.0);
    col->rotation.x = 0.14;  // Tilted inward like the fractured equatorial containment shell!
    rib->add(col);
    auto seam = fs::make<fs::Mesh>(fs::boxGeometry(0.18, 4.8, 0.08), plasma_fissure_mat);
    seam->name = "monolith_glow_seam";
    seam->position.set(0.0, 2.9, -0.71);
    seam->rotation.x = 0.14;
    rib->add(seam);
    parent->add(rib);
    mesh_count += 2u;
  }

  // 4) Iconic overhead Shattered Equatorial Containment Archway & glowing Rift Conduit Halo
  //    framing RIFT-LEVIATHAN high in the 11 m vault (zero dynamic fs::Light).
  for (int sx : {-1, 1}) {
    auto cant = fs::make<fs::Mesh>(fs::boxGeometry(9.6, 1.05, 1.55), char_mat);
    cant->name = sx < 0 ? "tungsten_arch_wing_w" : "tungsten_arch_wing_e";
    cant->position.set(room.center.x + static_cast<double>(sx) * 7.8, floor_y + 8.3, room.center.z - 2.0);
    cant->rotation.z = static_cast<double>(sx) * -0.26;
    parent->add(cant);
    auto trim = fs::make<fs::Mesh>(fs::boxGeometry(8.8, 0.18, 1.66), slag_mat);
    trim->position.set(room.center.x + static_cast<double>(sx) * 7.6, floor_y + 7.75, room.center.z - 2.0);
    trim->rotation.z = static_cast<double>(sx) * -0.26;
    parent->add(trim);
    mesh_count += 2u;
  }
  auto halo_geo = fs::torusGeometry(4.6, 0.14, 10, 44);
  halo_geo->rotateX(kHalfPi);
  auto halo = fs::make<fs::Mesh>(halo_geo, cyan_vent_mat);
  halo->name = "tungsten_rift_conduit_halo";
  halo->position.set(room.center.x, floor_y + 7.9, room.center.z - 2.0);
  parent->add(halo);

  // Subtle vertical magenta-cyan Rift Distortion Column rising from the crater to the Halo (ZERO fs::Light).
  auto rift_col_mat = fs::basic({
      .color = fs::Color(0xe879f9),
      .transparent = true,
      .opacity = 0.055,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0xe879f9),
      .emissiveIntensity = 0.95,
      .name = "tungsten_rift_column_mat",
  });
  auto rift_col = fs::make<fs::Mesh>(fs::cylinderGeometry(1.4, 2.8, 7.6, 20, 1, true), rift_col_mat);
  rift_col->name = "tungsten_rift_column";
  rift_col->position.set(room.center.x, floor_y + 3.9, room.center.z - 2.0);
  parent->add(rift_col);

  // Dual volumetric amber floodlight cones anchored cleanly to the twin allied Union Mechs!
  auto mech_beam_mat = fs::basic({
      .color = fs::Color(0xfbbf24),
      .transparent = true,
      .opacity = 0.052,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0xfbbf24),
      .emissiveIntensity = 0.92,
      .name = "union_mech_flood_beam_mat",
  });
  for (int sx : {-1, 1}) {
    auto beam_g = fs::make<fs::Group>();
    beam_g->name = sx < 0 ? "union_mech_beam_w" : "union_mech_beam_e";
    beam_g->position.set(room.center.x + static_cast<double>(sx) * 3.2, floor_y + 2.4, room.center.z + 7.3);
    beam_g->rotation.y = static_cast<double>(sx) * 0.415;
    auto cone = fs::make<fs::Mesh>(fs::cylinderGeometry(0.24, 2.15, 14.2, 16, 1, true), mech_beam_mat);
    cone->rotation.x = kHalfPi + 0.055;
    beam_g->add(cone);
    parent->add(beam_g);
  }
  // Twin Phase-2 Plasma Conduit Pylon Towers flanking the Tungsten Belt Ring (visible cues for GroundingPylons).
  auto copper_mat = makeSurfaceMat(0xc87533u, 90.0, "arena_conduit_copper");
  for (int sx : {-1, 1}) {
    const double px = room.center.x + static_cast<double>(sx) * 11.5;
    const double pz = room.center.z;
    auto base = fs::make<fs::Mesh>(fs::cylinderGeometry(0.55, 0.72, 0.45, 10), char_mat);
    base->position.set(px, floor_y + 0.225, pz);
    parent->add(base);
    auto spire = fs::make<fs::Mesh>(fs::cylinderGeometry(0.14, 0.20, 3.6, 10), tungsten_mat);
    spire->position.set(px, floor_y + 2.0, pz);
    parent->add(spire);
    for (int ci = 0; ci < 2; ++ci) {
      auto c_geo = fs::torusGeometry(0.42, 0.07, 8, 18);
      c_geo->rotateX(kHalfPi);
      auto coil = fs::make<fs::Mesh>(c_geo, copper_mat);
      coil->position.set(px, floor_y + 2.2 + static_cast<double>(ci) * 0.65, pz);
      parent->add(coil);
    }
    auto orb = fs::make<fs::Mesh>(fs::sphereGeometry(0.26, 12, 10), cyan_vent_mat);
    orb->position.set(px, floor_y + 3.85, pz);
    parent->add(orb);
    mesh_count += 5u;
  }
  mesh_count += 4u;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

std::size_t rebuildDungeonCollisionBvh(const gameplay::DungeonSystem& sys,
                                       spatial::Bvh3D& out_bvh) {
  const gameplay::FloorLayout* fl = sys.currentFloor();
  if (fl == nullptr) {
    out_bvh.clear();
    return 0u;
  }

  std::vector<spatial::Triangle> tris;
  tris.reserve(1024u);
  const double fy = fl->floor_y_m;
  const double ch = fl->ceiling_height_m;
  constexpr double kSlabHalfH = 0.25;
  constexpr double kWallHalfT = 0.25;

  // 1) Room walkable floor slabs (recessed around Chasm / AcidVat / ThinIce), ceiling & walls.
  for (const auto& room : fl->rooms) {
    const auto slabs = computeWalkableFloorSlabs(room, *fl);
    for (const Rect2D& s : slabs) {
      const Vec3 c{(s.min_x + s.max_x) * 0.5, fy - kSlabHalfH, (s.min_z + s.max_z) * 0.5};
      const Vec3 he{(s.max_x - s.min_x) * 0.5, kSlabHalfH, (s.max_z - s.min_z) * 0.5};
      spatial::appendBoxTriangles(tris, c, he, static_cast<EntityId>(1000u + room.room_id),
                                  kWalkLayer, MaterialSurfaceId::Concrete, 0.5);
    }

    // Ceiling slab so jump / low-G shafts stay enclosed cleanly.
    spatial::appendBoxTriangles(
        tris,
        {room.center.x, fy + ch + kSlabHalfH, room.center.z},
        {room.half_extents.x, kSlabHalfH, room.half_extents.z},
        static_cast<EntityId>(1200u + room.room_id),
        kSolidLayer,
        MaterialSurfaceId::Concrete,
        0.5);

    // Four room edges with portal openings carved where neighbor rooms connect.
    const double r_min_x = room.center.x - room.half_extents.x;
    const double r_max_x = room.center.x + room.half_extents.x;
    const double r_min_z = room.center.z - room.half_extents.z;
    const double r_max_z = room.center.z + room.half_extents.z;

    const auto emit_x_wall = [&](double z_pos, WallSide side) {
      const auto portals = findEdgePortals(room, *fl, side);
      double cursor = r_min_x;
      for (const auto& p : portals) {
        if (p.span_min - cursor > 0.35) {
          spatial::appendBoxTriangles(
              tris,
              {(cursor + p.span_min) * 0.5, fy + ch * 0.5, z_pos},
              {(p.span_min - cursor) * 0.5, ch * 0.5, kWallHalfT},
              static_cast<EntityId>(1400u + room.room_id),
              kSolidLayer,
              MaterialSurfaceId::Concrete,
              0.5);
        }
        // Overhead lintel above doorway archway (top 1.6 m).
        const double door_h = std::min(3.6, ch - 1.1);
        if (ch - door_h > 0.35) {
          spatial::appendBoxTriangles(
              tris,
              {(p.span_min + p.span_max) * 0.5, fy + door_h + (ch - door_h) * 0.5, z_pos},
              {(p.span_max - p.span_min) * 0.5, (ch - door_h) * 0.5, kWallHalfT},
              static_cast<EntityId>(1450u + room.room_id),
              kSolidLayer,
              MaterialSurfaceId::SteelRha,
              0.4);
        }
        cursor = std::max(cursor, p.span_max);
      }
      if (r_max_x - cursor > 0.35) {
        spatial::appendBoxTriangles(
            tris,
            {(cursor + r_max_x) * 0.5, fy + ch * 0.5, z_pos},
            {(r_max_x - cursor) * 0.5, ch * 0.5, kWallHalfT},
            static_cast<EntityId>(1400u + room.room_id),
            kSolidLayer,
            MaterialSurfaceId::Concrete,
            0.5);
      }
    };

    const auto emit_z_wall = [&](double x_pos, WallSide side) {
      const auto portals = findEdgePortals(room, *fl, side);
      double cursor = r_min_z;
      for (const auto& p : portals) {
        if (p.span_min - cursor > 0.35) {
          spatial::appendBoxTriangles(
              tris,
              {x_pos, fy + ch * 0.5, (cursor + p.span_min) * 0.5},
              {kWallHalfT, ch * 0.5, (p.span_min - cursor) * 0.5},
              static_cast<EntityId>(1500u + room.room_id),
              kSolidLayer,
              MaterialSurfaceId::Concrete,
              0.5);
        }
        const double door_h = std::min(3.6, ch - 1.1);
        if (ch - door_h > 0.35) {
          spatial::appendBoxTriangles(
              tris,
              {x_pos, fy + door_h + (ch - door_h) * 0.5, (p.span_min + p.span_max) * 0.5},
              {kWallHalfT, (ch - door_h) * 0.5, (p.span_max - p.span_min) * 0.5},
              static_cast<EntityId>(1550u + room.room_id),
              kSolidLayer,
              MaterialSurfaceId::SteelRha,
              0.4);
        }
        cursor = std::max(cursor, p.span_max);
      }
      if (r_max_z - cursor > 0.35) {
        spatial::appendBoxTriangles(
            tris,
            {x_pos, fy + ch * 0.5, (cursor + r_max_z) * 0.5},
            {kWallHalfT, ch * 0.5, (r_max_z - cursor) * 0.5},
            static_cast<EntityId>(1500u + room.room_id),
            kSolidLayer,
            MaterialSurfaceId::Concrete,
            0.5);
      }
    };

    emit_x_wall(r_min_z, WallSide::NorthNegZ);
    emit_x_wall(r_max_z, WallSide::SouthPosZ);
    emit_z_wall(r_min_x, WallSide::WestNegX);
    emit_z_wall(r_max_x, WallSide::EastPosX);

    // Elevated walkable platforming ledges (e.g. Floor-1 Granite Shelves & Floor-3 0.62g Low-G Pads).
    for (std::size_t li = 0; li < room.ledges.size(); ++li) {
      const auto& ledge = room.ledges[li];
      spatial::appendBoxTriangles(
          tris,
          ledge.center,
          ledge.half_extents,
          static_cast<EntityId>(1600u + room.room_id * 16u + li),
          kWalkLayer,
          MaterialSurfaceId::SteelRha,
          0.35);
    }

    // Floor-5 Tungsten Arena cover collision ring (synchronized with visual belt angles).
    if (room.theme == gameplay::DungeonRoomTheme::TungstenArena) {
      constexpr int kSegments = 6;
      const double ring_r = std::min(room.half_extents.x, room.half_extents.z) * 0.44;
      for (int i = 0; i < kSegments; ++i) {
        const double ang = (static_cast<double>(i) / static_cast<double>(kSegments)) * 2.0 * kPi;
        const Vec3 c{room.center.x + std::cos(ang) * ring_r, fy + 0.85,
                     room.center.z + std::sin(ang) * ring_r};
        appendRotatedBoxTriangles(tris, c, {2.35, 0.85, 0.55}, -ang + kHalfPi,
                                  static_cast<EntityId>(1700u + i), kSolidLayer,
                                  MaterialSurfaceId::SteelRha, 0.9);
      }
    }
  }

  // 2) Recessed pit floors & intact ThinIce decks so falling into hazards catches cleanly.
  for (const auto& hz : fl->hazards) {
    if (!hz.active) {
      continue;
    }
    if (hz.kind == gameplay::DungeonHazardKind::AcidVat) {
      spatial::appendBoxTriangles(
          tris,
          {hz.center.x, fy - 0.95, hz.center.z},
          {hz.half_extents.x, 0.20, hz.half_extents.z},
          static_cast<EntityId>(2000u + hz.hazard_id),
          kWalkLayer,
          MaterialSurfaceId::Concrete,
          0.4);
    } else if (hz.kind == gameplay::DungeonHazardKind::Chasm) {
      spatial::appendBoxTriangles(
          tris,
          {hz.center.x, fy - 4.5, hz.center.z},
          {hz.half_extents.x, 0.25, hz.half_extents.z},
          static_cast<EntityId>(2100u + hz.hazard_id),
          kWalkLayer,
          MaterialSurfaceId::Concrete,
          0.5);
    } else if (hz.kind == gameplay::DungeonHazardKind::ThinIce) {
      if (!hz.ice_broken) {
        spatial::appendBoxTriangles(
            tris,
            {hz.center.x, fy - 0.14, hz.center.z},
            {hz.half_extents.x, 0.14, hz.half_extents.z},
            static_cast<EntityId>(2200u + hz.hazard_id),
            kWalkLayer,
            MaterialSurfaceId::Generic,
            0.2);
      } else {
        spatial::appendBoxTriangles(
            tris,
            {hz.center.x, fy - 2.4, hz.center.z},
            {hz.half_extents.x, 0.20, hz.half_extents.z},
            static_cast<EntityId>(2250u + hz.hazard_id),
            kWalkLayer,
            MaterialSurfaceId::Concrete,
            0.4);
      }
    }
  }

  // 3) Closed Blast Airlock Doors block movement & bullets until opened.
  for (const auto& door : fl->airlocks) {
    if (door.is_open || door.open_progress > 0.78) {
      continue;
    }
    appendRotatedBoxTriangles(
        tris,
        {door.position.x, fy + door.half_extents.y, door.position.z},
        door.half_extents,
        door.yaw_rad,
        static_cast<EntityId>(3000u + door.door_id),
        kSolidLayer,
        MaterialSurfaceId::SteelRha,
        0.5);
  }

  // 4) Physically placed player structures: TimberBridge (walkable!) & Barricade (solid cover!).
  for (const auto& st : sys.builtStructures()) {
    if (st.destroyed || st.floor_number != fl->floor_number) {
      continue;
    }
    if (st.kind == gameplay::BuildableKind::TimberBridge) {
      appendRotatedBoxTriangles(
          tris,
          {st.position.x, st.position.y + 0.08, st.position.z},
          {st.half_extents.x, 0.12, st.half_extents.z},
          st.yaw_rad,
          static_cast<EntityId>(4000u + st.structure_id),
          kWalkLayer,
          MaterialSurfaceId::WoodTimber,
          0.24);
    } else if (st.kind == gameplay::BuildableKind::Barricade) {
      appendRotatedBoxTriangles(
          tris,
          {st.position.x, st.position.y + st.half_extents.y, st.position.z},
          st.half_extents,
          st.yaw_rad,
          static_cast<EntityId>(4500u + st.structure_id),
          kSolidLayer,
          MaterialSurfaceId::Concrete,
          0.65);
    }
  }

  const std::size_t tri_count = tris.size();
  out_bvh.build(std::move(tris));
  return tri_count;
}

#if SH_HAS_PROGRESSIVE_ENGINE

void Dungeon3DRenderer::init(const std::shared_ptr<fs::Scene>& scene) {
  if (!scene) {
    return;
  }
  if (root_) {
    clear();
  }
  scene_ = scene;
  root_ = fs::make<fs::Group>();
  root_->name = "dungeon_3d_root";
  scene_->add(root_);

  arch_group_ = fs::make<fs::Group>();
  arch_group_->name = "dungeon_architecture";
  root_->add(arch_group_);

  props_group_ = fs::make<fs::Group>();
  props_group_->name = "dungeon_cc0_props";
  root_->add(props_group_);

  interact_group_ = fs::make<fs::Group>();
  interact_group_->name = "dungeon_interactables";
  root_->add(interact_group_);

  structures_group_ = fs::make<fs::Group>();
  structures_group_->name = "dungeon_built_structures";
  root_->add(structures_group_);

  ghost_group_ = fs::make<fs::Group>();
  ghost_group_->name = "dungeon_build_ghost";
  ghost_group_->visible = false;
  root_->add(ghost_group_);

  // Boss attack telegraph ground warning ring (zero dynamic fs::Light).
  boss_telegraph_mat_ = fs::basic({
      .color = fs::Color(0xe879f9),
      .transparent = true,
      .opacity = 0.72,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0xe879f9),
      .emissiveIntensity = 1.65,
      .name = "dungeon_boss_telegraph_ring_mat",
  });
  auto tel_geo = fs::torusGeometry(1.0, 0.075, 8, 40);
  tel_geo->rotateX(kHalfPi);
  boss_telegraph_ring_ = fs::make<fs::Mesh>(tel_geo, boss_telegraph_mat_);
  boss_telegraph_ring_->name = "dungeon_boss_telegraph_ring";
  boss_telegraph_ring_->visible = false;
  root_->add(boss_telegraph_ring_);

  // Pooled dynamic LineSegments for jagged electric corridor & grounding-pylon arcs.
  auto arc_geo = fs::make<fs::BufferGeometry>();
  auto pos_attr = fs::attr(std::vector<float>{}, 3);
  pos_attr->setDynamic();
  auto col_attr = fs::attr(std::vector<float>{}, 3);
  col_attr->setDynamic();
  arc_geo->setAttribute("position", std::move(pos_attr));
  arc_geo->setAttribute("color", std::move(col_attr));
  auto arc_mat = fs::lineBasic({
      .color = fs::Color(0xffffff),
      .vertexColors = true,
      .fog = false,
      .name = "dungeon_electric_arcs",
  });
  arc_lines_ = fs::make<fs::LineSegments>(arc_geo, arc_mat);
  arc_lines_->name = "dungeon_electric_arcs";
  arc_lines_->frustumCulled = false;
  arc_lines_->visible = false;
  root_->add(arc_lines_);

  buildGhostRig();
}

void Dungeon3DRenderer::clear() {
  airlocks_.clear();
  switches_.clear();
  checkpoints_.clear();
  loot_visuals_.clear();
  transitions_.clear();
  hazards_.clear();
  deferred_props_.clear();
  structure_visuals_.clear();
  built_floor_number_ = 0;
  last_prop_lib_count_ = 0;
  ghost_built_ = false;
  stats_ = {};
  if (root_) {
    root_->removeFromParent();
    root_.reset();
  }
  arch_group_.reset();
  props_group_.reset();
  interact_group_.reset();
  structures_group_.reset();
  ghost_group_.reset();
  ghost_body_mesh_.reset();
  ghost_top_mesh_.reset();
  ghost_radius_ring_.reset();
  ghost_mat_.reset();
  ghost_ring_mat_.reset();
  boss_telegraph_ring_.reset();
  boss_telegraph_mat_.reset();
  arc_lines_.reset();
  scene_.reset();
}

void Dungeon3DRenderer::buildGhostRig() {
  if (!ghost_group_) {
    return;
  }
  ghost_group_->clear();
  ghost_mat_ = fs::basic({
      .color = fs::Color(0x22c55e),
      .transparent = true,
      .opacity = 0.44,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .emissive = fs::Color(0x22c55e),
      .emissiveIntensity = 1.15,
      .name = "build_ghost_hologram",
  });
  ghost_ring_mat_ = fs::basic({
      .color = fs::Color(0x22c55e),
      .transparent = true,
      .opacity = 0.34,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .emissive = fs::Color(0x22c55e),
      .emissiveIntensity = 0.95,
      .name = "build_ghost_effect_ring",
  });

  ghost_body_mesh_ = fs::make<fs::Mesh>(fs::boxGeometry(1.0, 1.0, 1.0), ghost_mat_);
  ghost_body_mesh_->name = "build_ghost_body";
  ghost_group_->add(ghost_body_mesh_);

  ghost_top_mesh_ = fs::make<fs::Mesh>(fs::cylinderGeometry(0.18, 0.24, 1.0, 10), ghost_mat_);
  ghost_top_mesh_->name = "build_ghost_accent";
  ghost_group_->add(ghost_top_mesh_);

  auto ring_geo = fs::torusGeometry(1.0, 0.045, 8, 36);
  ring_geo->rotateX(kHalfPi);
  ghost_radius_ring_ = fs::make<fs::Mesh>(ring_geo, ghost_ring_mat_);
  ghost_radius_ring_->name = "build_ghost_radius_ring";
  ghost_radius_ring_->position.set(0.0, 0.08, 0.0);
  ghost_group_->add(ghost_radius_ring_);
  ghost_built_ = true;
}

void Dungeon3DRenderer::rebuildFloor(
    const gameplay::FloorLayout& floor,
    const DungeonPropLibrary* prop_lib,
    const std::unordered_map<std::string, fs::TexturePtr>* world_textures) {
  if (!root_) {
    return;
  }
  arch_group_->clear();
  props_group_->clear();
  interact_group_->clear();
  structures_group_->clear();
  airlocks_.clear();
  switches_.clear();
  checkpoints_.clear();
  loot_visuals_.clear();
  transitions_.clear();
  hazards_.clear();
  deferred_props_.clear();
  structure_visuals_.clear();

  stats_ = {};
  stats_.floor_number = floor.floor_number;
  built_floor_number_ = floor.floor_number;
  last_prop_lib_count_ = (prop_lib != nullptr) ? prop_lib->loadedPropCount() : 0u;

  fs::TexturePtr tex_floor;
  fs::TexturePtr tex_wall;
  fs::TexturePtr tex_metal;
  if (world_textures != nullptr) {
    if (auto it = world_textures->find("concrete_floor"); it != world_textures->end()) {
      tex_floor = it->second;
    }
    if (auto it = world_textures->find("concrete_wall"); it != world_textures->end()) {
      tex_wall = it->second;
    }
    if (auto it = world_textures->find("rusty_metal"); it != world_textures->end()) {
      tex_metal = it->second;
    }
  }

  const double fy = floor.floor_y_m;
  const double ch = floor.ceiling_height_m;

  // 1) Build detailed subterranean architecture for every RoomNode.
  for (const auto& room : floor.rooms) {
    const ThemePalette pal = paletteForTheme(room.theme);
    const bool is_cryo_theme = (room.theme == gameplay::DungeonRoomTheme::CryoVault ||
                                room.theme == gameplay::DungeonRoomTheme::CryoPocket);
    const std::string mat_pfx = is_cryo_theme ? "cryo_" : "room_";
    auto floor_mat = makeSurfaceMat(pal.floor_hex, is_cryo_theme ? 74.0 : 22.0,
                                    mat_pfx + "floor_" + std::to_string(room.room_id),
                                    is_cryo_theme ? nullptr : tex_floor);
    auto wall_mat = makeSurfaceMat(pal.wall_hex, pal.wall_shininess,
                                   mat_pfx + "wall_" + std::to_string(room.room_id),
                                   is_cryo_theme ? nullptr : tex_wall);
    auto trim_mat = makeSurfaceMat(pal.trim_hex, is_cryo_theme ? 98.0 : 48.0,
                                   mat_pfx + "trim_" + std::to_string(room.room_id),
                                   is_cryo_theme ? nullptr : tex_metal);
    auto ceil_mat = makeSurfaceMat(pal.ceiling_hex, is_cryo_theme ? 40.0 : 12.0,
                                   mat_pfx + "ceil_" + std::to_string(room.room_id));
    auto strip_mat = makeEmissiveMat(pal.strip_glow_hex, 1.35,
                                     mat_pfx + "strip_glow_" + std::to_string(room.room_id));

    // Walkable floor deck slabs + bolted center walkway & floor expansion joints.
    const auto slabs = computeWalkableFloorSlabs(room, floor);
    auto runner_mat = makeSurfaceMat(pal.trim_hex, is_cryo_theme ? 90.0 : 36.0,
                                     mat_pfx + "runner_" + std::to_string(room.room_id),
                                     is_cryo_theme ? nullptr : tex_metal);
    for (std::size_t si = 0; si < slabs.size(); ++si) {
      const Rect2D& s = slabs[si];
      addBoxMesh(arch_group_, s.max_x - s.min_x, 0.50, s.max_z - s.min_z,
                 {(s.min_x + s.max_x) * 0.5, fy - 0.25, (s.min_z + s.max_z) * 0.5},
                 floor_mat,
                 "room_" + std::to_string(room.room_id) + "_deck_" + std::to_string(si));
      ++stats_.static_arch_mesh_count;
      // Add central grated steel walkway strip on slabs spanning the chamber centerline.
      if (s.min_x < room.center.x - 1.4 && s.max_x > room.center.x + 1.4 &&
          (s.max_z - s.min_z) > 2.2) {
        addBoxMesh(arch_group_, 2.4, 0.03, (s.max_z - s.min_z) - 0.4,
                   {room.center.x, fy + 0.015, (s.min_z + s.max_z) * 0.5},
                   runner_mat,
                   "room_" + std::to_string(room.room_id) + "_walkway_" + std::to_string(si));
        addBoxMesh(arch_group_, 0.10, 0.04, (s.max_z - s.min_z) - 0.4,
                   {room.center.x - 1.24, fy + 0.02, (s.min_z + s.max_z) * 0.5},
                   strip_mat,
                   "room_" + std::to_string(room.room_id) + "_guide_l_" + std::to_string(si));
        addBoxMesh(arch_group_, 0.10, 0.04, (s.max_z - s.min_z) - 0.4,
                   {room.center.x + 1.24, fy + 0.02, (s.min_z + s.max_z) * 0.5},
                   strip_mat,
                   "room_" + std::to_string(room.room_id) + "_guide_r_" + std::to_string(si));
        stats_.static_arch_mesh_count += 3u;
      }
    }

    // Subtle metallic catwalk grating runner if flagged.
    if (room.has_catwalk_grating) {
      addBoxMesh(arch_group_, 2.4, 0.04, room.half_extents.z * 1.65,
                 {room.center.x, fy + 0.02, room.center.z}, trim_mat,
                 "room_" + std::to_string(room.room_id) + "_catwalk");
      ++stats_.static_arch_mesh_count;
    }

    // Vaulted ceiling slab + transverse steel support I-beam ribs + emissive fixture strips.
    addBoxMesh(arch_group_, room.half_extents.x * 2.0, 0.45, room.half_extents.z * 2.0,
               {room.center.x, fy + ch + 0.225, room.center.z}, ceil_mat,
               "room_" + std::to_string(room.room_id) + "_ceiling");
    ++stats_.static_arch_mesh_count;

    if (room.has_ceiling_beams) {
      auto hood_mat = makeSurfaceMat(0x232830u, 48.0, "room_lamp_hood_" + std::to_string(room.room_id));
      auto pipe_mat = makeSurfaceMat(0x4b5560u, 60.0, "room_conduit_pipe_" + std::to_string(room.room_id));
      auto cone_outer_mat = fs::basic({
          .color = fs::Color(pal.strip_glow_hex),
          .transparent = true,
          .opacity = 0.032,
          .side = fs::Side::Double,
          .depthWrite = false,
          .fog = false,
          .blending = fs::Blending::Additive,
          .emissive = fs::Color(pal.strip_glow_hex),
          .emissiveIntensity = 0.65,
          .name = "room_lamp_cone_outer_" + std::to_string(room.room_id),
      });
      auto cone_inner_mat = fs::basic({
          .color = fs::Color(pal.strip_glow_hex),
          .transparent = true,
          .opacity = 0.044,
          .side = fs::Side::Double,
          .depthWrite = false,
          .fog = false,
          .blending = fs::Blending::Additive,
          .emissive = fs::Color(pal.strip_glow_hex),
          .emissiveIntensity = 0.85,
          .name = "room_lamp_cone_inner_" + std::to_string(room.room_id),
      });
      // Continuous longitudinal overhead cable trays & steel pipe runs along both chamber shoulders.
      const double span_z = room.half_extents.z * 2.0;
      addBoxMesh(arch_group_, 0.24, 0.22, span_z - 0.6,
                 {room.center.x - room.half_extents.x + 0.72, fy + ch - 0.68, room.center.z},
                 pipe_mat, "room_" + std::to_string(room.room_id) + "_tray_w");
      addBoxMesh(arch_group_, 0.24, 0.22, span_z - 0.6,
                 {room.center.x + room.half_extents.x - 0.72, fy + ch - 0.68, room.center.z},
                 pipe_mat, "room_" + std::to_string(room.room_id) + "_tray_e");
      stats_.static_arch_mesh_count += 2u;

      const int rib_count = std::max(2, static_cast<int>(std::floor(span_z / 5.0)));
      for (int ri = 1; ri < rib_count; ++ri) {
        const double rz = (room.center.z - room.half_extents.z) +
                          span_z * (static_cast<double>(ri) / static_cast<double>(rib_count));
        // Overhead transverse I-beam flange & stepped knee-brace haunch gussets.
        addBoxMesh(arch_group_, room.half_extents.x * 2.0 - 0.4, 0.36, 0.40,
                   {room.center.x, fy + ch - 0.18, rz}, trim_mat,
                   "room_" + std::to_string(room.room_id) + "_rib_" + std::to_string(ri));
        addBoxMesh(arch_group_, 0.85, 0.45, 0.38,
                   {room.center.x - room.half_extents.x + 0.55, fy + ch - 0.52, rz},
                   trim_mat, "room_" + std::to_string(room.room_id) + "_haunch_w1");
        addBoxMesh(arch_group_, 0.45, 0.95, 0.36,
                   {room.center.x - room.half_extents.x + 0.34, fy + ch - 0.92, rz},
                   trim_mat, "room_" + std::to_string(room.room_id) + "_haunch_w2");
        addBoxMesh(arch_group_, 0.85, 0.45, 0.38,
                   {room.center.x + room.half_extents.x - 0.55, fy + ch - 0.52, rz},
                   trim_mat, "room_" + std::to_string(room.room_id) + "_haunch_e1");
        addBoxMesh(arch_group_, 0.45, 0.95, 0.36,
                   {room.center.x + room.half_extents.x - 0.34, fy + ch - 0.92, rz},
                   trim_mat, "room_" + std::to_string(room.room_id) + "_haunch_e2");
        stats_.static_arch_mesh_count += 5u;

        // Industrial steel luminaire shade + emissive tube + silky dual-cone light shaft (ZERO fs::Light!).
        const double lamp_w = std::min(4.0, room.half_extents.x * 0.70);
        addBoxMesh(arch_group_, lamp_w + 0.24, 0.18, 0.34,
                   {room.center.x, fy + ch - 0.32, rz}, hood_mat,
                   "room_" + std::to_string(room.room_id) + "_hood_" + std::to_string(ri));
        addBoxMesh(arch_group_, lamp_w, 0.08, 0.18,
                   {room.center.x, fy + ch - 0.44, rz}, strip_mat,
                   "room_" + std::to_string(room.room_id) + "_lamp_" + std::to_string(ri));
        const double cone_h = std::max(1.8, ch - 1.6);
        auto shaft_outer = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.42, 2.55, cone_h, 18, 1, true), cone_outer_mat);
        shaft_outer->position.set(room.center.x, fy + ch - 0.48 - cone_h * 0.5, rz);
        arch_group_->add(shaft_outer);
        auto shaft_inner = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.24, 1.35, cone_h * 0.82, 16, 1, true), cone_inner_mat);
        shaft_inner->position.set(room.center.x, fy + ch - 0.48 - cone_h * 0.41, rz);
        arch_group_->add(shaft_inner);
        stats_.static_arch_mesh_count += 4u;
      }
    }

    // Perimeter walls with portal openings & pilasters.
    const double r_min_x = room.center.x - room.half_extents.x;
    const double r_max_x = room.center.x + room.half_extents.x;
    const double r_min_z = room.center.z - room.half_extents.z;
    const double r_max_z = room.center.z + room.half_extents.z;

    const auto build_x_edge = [&](double z_pos, WallSide side, const char* sname) {
      const auto portals = findEdgePortals(room, floor, side);
      double cursor = r_min_x;
      int seg_i = 0;
      for (const auto& p : portals) {
        if (p.span_min - cursor > 0.35) {
          addWallSectionWithPillars(arch_group_, {cursor, fy, z_pos}, {p.span_min, fy, z_pos},
                                    fy, ch, 0.48, wall_mat, trim_mat, strip_mat,
                                    stats_.static_arch_mesh_count,
                                    "r" + std::to_string(room.room_id) + "_" + sname + "_" +
                                        std::to_string(seg_i++));
        }
        // Portal bulkhead frame lintel + riveted steel I-beam bottom flange & gusset ribs.
        const double door_h = std::min(3.6, ch - 1.1);
        if (ch - door_h > 0.35) {
          const double p_mid = (p.span_min + p.span_max) * 0.5;
          const double p_len = p.span_max - p.span_min;
          addBoxMesh(arch_group_, p_len, ch - door_h, 0.56,
                     {p_mid, fy + door_h + (ch - door_h) * 0.5, z_pos},
                     trim_mat, "portal_lintel_" + std::to_string(room.room_id));
          addBoxMesh(arch_group_, p_len + 0.4, 0.18, 0.78,
                     {p_mid, fy + door_h + 0.06, z_pos},
                     ceil_mat, "portal_flange_" + std::to_string(room.room_id));
          if (is_cryo_theme) {
            addBoxMesh(arch_group_, p_len - 0.6, 0.09, 0.84,
                       {p_mid, fy + door_h + 0.18, z_pos},
                       strip_mat, "cryo_portal_glow_bar_" + std::to_string(room.room_id));
            ++stats_.static_arch_mesh_count;
          }
          const int gussets = std::max(2, static_cast<int>(std::floor(p_len / 4.2)));
          for (int gi = 1; gi < gussets; ++gi) {
            const double gx = p.span_min + p_len * (static_cast<double>(gi) / static_cast<double>(gussets));
            addBoxMesh(arch_group_, 0.22, ch - door_h, 0.72,
                       {gx, fy + door_h + (ch - door_h) * 0.5, z_pos},
                       ceil_mat, "portal_gusset_" + std::to_string(gi));
            ++stats_.static_arch_mesh_count;
          }
          stats_.static_arch_mesh_count += 2u;
        }
        addBoxMesh(arch_group_, 0.32, door_h, 0.62, {p.span_min, fy + door_h * 0.5, z_pos},
                   trim_mat, "portal_jamb_a");
        addBoxMesh(arch_group_, 0.32, door_h, 0.62, {p.span_max, fy + door_h * 0.5, z_pos},
                   trim_mat, "portal_jamb_b");
        stats_.static_arch_mesh_count += 2u;
        cursor = std::max(cursor, p.span_max);
      }
      if (r_max_x - cursor > 0.35) {
        addWallSectionWithPillars(arch_group_, {cursor, fy, z_pos}, {r_max_x, fy, z_pos},
                                  fy, ch, 0.48, wall_mat, trim_mat, strip_mat,
                                  stats_.static_arch_mesh_count,
                                  "r" + std::to_string(room.room_id) + "_" + sname + "_end");
      }
    };

    const auto build_z_edge = [&](double x_pos, WallSide side, const char* sname) {
      const auto portals = findEdgePortals(room, floor, side);
      double cursor = r_min_z;
      int seg_i = 0;
      for (const auto& p : portals) {
        if (p.span_min - cursor > 0.35) {
          addWallSectionWithPillars(arch_group_, {x_pos, fy, cursor}, {x_pos, fy, p.span_min},
                                    fy, ch, 0.48, wall_mat, trim_mat, strip_mat,
                                    stats_.static_arch_mesh_count,
                                    "r" + std::to_string(room.room_id) + "_" + sname + "_" +
                                        std::to_string(seg_i++));
        }
        const double door_h = std::min(3.6, ch - 1.1);
        if (ch - door_h > 0.35) {
          addBoxMesh(arch_group_, 0.56, ch - door_h, p.span_max - p.span_min,
                     {x_pos, fy + door_h + (ch - door_h) * 0.5, (p.span_min + p.span_max) * 0.5},
                     trim_mat, "portal_lintel_" + std::to_string(room.room_id));
          ++stats_.static_arch_mesh_count;
        }
        addBoxMesh(arch_group_, 0.62, door_h, 0.32, {x_pos, fy + door_h * 0.5, p.span_min},
                   trim_mat, "portal_jamb_a");
        addBoxMesh(arch_group_, 0.62, door_h, 0.32, {x_pos, fy + door_h * 0.5, p.span_max},
                   trim_mat, "portal_jamb_b");
        stats_.static_arch_mesh_count += 2u;
        cursor = std::max(cursor, p.span_max);
      }
      if (r_max_z - cursor > 0.35) {
        addWallSectionWithPillars(arch_group_, {x_pos, fy, cursor}, {x_pos, fy, r_max_z},
                                  fy, ch, 0.48, wall_mat, trim_mat, strip_mat,
                                  stats_.static_arch_mesh_count,
                                  "r" + std::to_string(room.room_id) + "_" + sname + "_end");
      }
    };

    build_x_edge(r_min_z, WallSide::NorthNegZ, "n");
    build_x_edge(r_max_z, WallSide::SouthPosZ, "s");
    build_z_edge(r_min_x, WallSide::WestNegX, "w");
    build_z_edge(r_max_x, WallSide::EastPosX, "e");

    if (room.theme == gameplay::DungeonRoomTheme::TungstenArena) {
      buildTungstenBeltArenaCover(arch_group_, room, fy, stats_.static_arch_mesh_count);
    } else if (room.theme == gameplay::DungeonRoomTheme::VitrifiedGallery) {
      // Multi-shard scorched vitrified obsidian-glass crystalline clusters flanking Marshak galleries.
      auto glass_mat = makeSurfaceMat(0x281e3cu, 114.0, "marshak_vitrified_glass");
      auto slag_base_mat = makeEmissiveMat(0xf97316u, 1.15, "marshak_slag_footing");
      auto vein_mat = makeEmissiveMat(0x38bdf8u, 1.55, "marshak_glass_vein");
      const int pairs = std::max(2, static_cast<int>(std::floor((room.half_extents.z * 2.0) / 7.0)));
      for (int gi = 1; gi <= pairs; ++gi) {
        const double gz = (room.center.z - room.half_extents.z) +
                          (room.half_extents.z * 2.0) * (static_cast<double>(gi) / static_cast<double>(pairs + 1));
        for (int sx : {-1, 1}) {
          const double gx = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 1.05);
          const double s = static_cast<double>(sx);
          auto spire = fs::make<fs::Mesh>(fs::coneGeometry(0.62, 3.5, 5), glass_mat);
          spire->position.set(gx, fy + 1.70, gz);
          spire->rotation.z = s * 0.20;
          arch_group_->add(spire);
          auto sub_a = fs::make<fs::Mesh>(fs::coneGeometry(0.38, 2.1, 5), glass_mat);
          sub_a->position.set(gx - s * 0.36, fy + 1.02, gz + 0.44);
          sub_a->rotation.z = s * 0.34;
          sub_a->rotation.x = 0.18;
          arch_group_->add(sub_a);
          auto sub_b = fs::make<fs::Mesh>(fs::coneGeometry(0.34, 1.75, 5), glass_mat);
          sub_b->position.set(gx - s * 0.28, fy + 0.85, gz - 0.46);
          sub_b->rotation.z = s * 0.28;
          sub_b->rotation.x = -0.20;
          arch_group_->add(sub_b);
          addBoxMesh(arch_group_, 0.95, 0.12, 1.25, {gx - s * 0.15, fy + 0.06, gz},
                     slag_base_mat, "marshak_slag_base_" + std::to_string(gi));
          addBoxMesh(arch_group_, 0.14, 2.3, 0.14,
                     {gx - s * 0.38, fy + 1.15, gz}, vein_mat,
                     "marshak_vein_" + std::to_string(gi));
          stats_.static_arch_mesh_count += 5u;
        }
      }
    } else if (room.theme == gameplay::DungeonRoomTheme::IndustrialSubstation) {
      // High-voltage transformer banks, ceramic insulator stacks & overhead copper busbar rails.
      auto xfmr_mat = makeSurfaceMat(0x374151u, 44.0, "substation_xfmr_body");
      auto copper_bus_mat = makeSurfaceMat(0xc87533u, 88.0, "substation_copper_bus");
      auto ceramic_mat = makeSurfaceMat(0x9ca3afu, 72.0, "substation_insulator");
      auto amber_bus_mat = makeEmissiveMat(0xfbbf24u, 1.35, "substation_amber_bus");
      const int bays = std::max(2, static_cast<int>(std::floor((room.half_extents.z * 2.0) / 7.5)));
      for (int bi = 1; bi <= bays; ++bi) {
        const double bz = (room.center.z - room.half_extents.z) +
                          (room.half_extents.z * 2.0) * (static_cast<double>(bi) / static_cast<double>(bays + 1));
        for (int sx : {-1, 1}) {
          const double bx = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 1.15);
          addBoxMesh(arch_group_, 1.25, 2.15, 1.85, {bx, fy + 1.075, bz}, xfmr_mat,
                     "substation_xfmr_" + std::to_string(bi));
          addBoxMesh(arch_group_, 1.32, 0.16, 1.92, {bx, fy + 0.35, bz}, amber_bus_mat,
                     "substation_hazard_band_" + std::to_string(bi));
          addBoxMesh(arch_group_, 0.10, 0.36, 0.16,
                     {bx - static_cast<double>(sx) * 0.66, fy + 1.68, bz}, amber_bus_mat,
                     "substation_led_" + std::to_string(bi));
          auto ins = fs::make<fs::Mesh>(fs::cylinderGeometry(0.14, 0.20, 0.95, 10), ceramic_mat);
          ins->position.set(bx, fy + 2.62, bz);
          arch_group_->add(ins);
          stats_.static_arch_mesh_count += 4u;
        }
      }
      // Twin overhead copper high-voltage busbar rails + cross-trusses & insulator drops.
      for (int sx : {-1, 1}) {
        auto bus = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.11, 0.11, room.half_extents.z * 1.85, 10), copper_bus_mat);
        bus->rotation.x = kHalfPi;
        bus->position.set(room.center.x + static_cast<double>(sx) * (room.half_extents.x * 0.46),
                          fy + ch - 0.95, room.center.z);
        arch_group_->add(bus);
        // Riveted floor cable-trench plates flanking the entry walkway.
        addBoxMesh(arch_group_, 1.15, 0.04, room.half_extents.z * 1.45,
                   {room.center.x + static_cast<double>(sx) * 3.1, fy + 0.02, room.center.z},
                   xfmr_mat, "substation_cable_grate_" + std::to_string(sx > 0 ? 1 : 0));
        stats_.static_arch_mesh_count += 2u;
      }
      for (int bi = 1; bi <= bays; ++bi) {
        const double bz = (room.center.z - room.half_extents.z) +
                          (room.half_extents.z * 2.0) * (static_cast<double>(bi) / static_cast<double>(bays + 1));
        addBoxMesh(arch_group_, room.half_extents.x * 1.05, 0.14, 0.22,
                   {room.center.x, fy + ch - 0.80, bz}, xfmr_mat,
                   "substation_bus_truss_" + std::to_string(bi));
        for (int sx : {-1, 1}) {
          auto drop = fs::make<fs::Mesh>(fs::cylinderGeometry(0.08, 0.12, 0.55, 8), ceramic_mat);
          drop->position.set(room.center.x + static_cast<double>(sx) * (room.half_extents.x * 0.46),
                             fy + ch - 1.25, bz);
          arch_group_->add(drop);
        }
        stats_.static_arch_mesh_count += 3u;
      }
      // High-voltage warning chevron beam & twin ceramic isolator stacks across the North portal.
      addBoxMesh(arch_group_, room.half_extents.x * 1.15, 0.12, 0.24,
                 {room.center.x, fy + std::min(3.55, ch - 1.15), room.center.z - room.half_extents.z + 0.35},
                 amber_bus_mat, "substation_hv_header");
      ++stats_.static_arch_mesh_count;
    } else if (room.theme == gameplay::DungeonRoomTheme::PipeMaze) {
      // Multi-tier subterranean overhead coolant pipe mains, wall triple-pipe manifolds & bridges.
      auto pipe_steel_mat = makeSurfaceMat(0x4b6570u, 62.0, "pipemaze_coolant_main");
      auto pipe_copper_mat = makeSurfaceMat(0xb0683eu, 78.0, "pipemaze_copper_pipe");
      auto pipe_flange_mat = makeSurfaceMat(0x273238u, 48.0, "pipemaze_pipe_flange");
      auto valve_glow_mat = makeEmissiveMat(0x34d399u, 1.35, "pipemaze_pressure_gauge");
      // Horizontal triple-pipe industrial manifolds running along both East & West walls!
      for (int sx : {-1, 1}) {
        const double wx_p = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 0.52);
        const double pipe_ys[3] = {1.55, 2.02, 2.48};
        for (int wi = 0; wi < 3; ++wi) {
          auto wp = fs::make<fs::Mesh>(
              fs::cylinderGeometry(0.11, 0.11, room.half_extents.z * 1.84, 10),
              (wi == 1) ? pipe_copper_mat : pipe_steel_mat);
          wp->rotation.x = kHalfPi;
          wp->position.set(wx_p, fy + pipe_ys[wi], room.center.z);
          arch_group_->add(wp);
          ++stats_.static_arch_mesh_count;
        }
        // Dark steel wall clamp brackets every 4.5 m along the wall pipe manifold.
        const int clamps = std::max(2, static_cast<int>(std::floor((room.half_extents.z * 2.0) / 4.5)));
        for (int ci = 1; ci < clamps; ++ci) {
          const double cz = (room.center.z - room.half_extents.z) +
                            (room.half_extents.z * 2.0) * (static_cast<double>(ci) / static_cast<double>(clamps));
          addBoxMesh(arch_group_, 0.28, 1.18, 0.16, {wx_p, fy + 2.02, cz},
                     pipe_flange_mat, "pipemaze_wall_clamp_" + std::to_string(ci));
          ++stats_.static_arch_mesh_count;
        }
        // Grounded dark slatted sump-drainage grates with subtle emerald under-glow flanking intake.
        if (room.half_extents.z <= 8.0) {
          auto dark_grate_mat = makeSurfaceMat(0x182126u, 14.0, "pipemaze_dark_grate");
          const double gx = room.center.x + static_cast<double>(sx) * 3.1;
          addBoxMesh(arch_group_, 1.28, 0.03, room.half_extents.z * 1.38,
                     {gx, fy + 0.016, room.center.z}, dark_grate_mat,
                     "pipemaze_sump_bed_" + std::to_string(sx > 0 ? 1 : 0));
          addBoxMesh(arch_group_, 0.14, 0.025, room.half_extents.z * 1.26,
                     {gx, fy + 0.028, room.center.z}, valve_glow_mat,
                     "pipemaze_sump_glow_" + std::to_string(sx > 0 ? 1 : 0));
          for (int si = -2; si <= 2; ++si) {
            addBoxMesh(arch_group_, 1.30, 0.036, 0.14,
                       {gx, fy + 0.034, room.center.z + static_cast<double>(si) * 1.45},
                       pipe_flange_mat, "pipemaze_sump_slat_" + std::to_string(si));
          }
          stats_.static_arch_mesh_count += 7u;
        }
      }
      for (int pi = 0; pi < 3; ++pi) {
        const double px = room.center.x + (static_cast<double>(pi) - 1.0) * (room.half_extents.x * 0.56);
        const double py = fy + ch - (0.72 + static_cast<double>(pi % 2) * 0.34);
        const double rad = (pi == 1) ? 0.24 : 0.17;
        auto main_p = fs::make<fs::Mesh>(
            fs::cylinderGeometry(rad, rad, room.half_extents.z * 1.92, 12),
            (pi == 1) ? pipe_steel_mat : pipe_copper_mat);
        main_p->rotation.x = kHalfPi;
        main_p->position.set(px, py, room.center.z);
        arch_group_->add(main_p);
        ++stats_.static_arch_mesh_count;
      }
      const int risers = std::max(2, static_cast<int>(std::floor((room.half_extents.z * 2.0) / 8.0)));
      for (int ri = 1; ri <= risers; ++ri) {
        const double rz = (room.center.z - room.half_extents.z) +
                          (room.half_extents.z * 2.0) * (static_cast<double>(ri) / static_cast<double>(risers + 1));
        // Overhead transverse flanged coolant pipe bridge with glowing emerald valve handwheel!
        auto cross_p = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.18, 0.18, room.half_extents.x * 1.88, 12), pipe_copper_mat);
        cross_p->rotation.z = kHalfPi;
        cross_p->position.set(room.center.x, fy + ch - 1.18, rz);
        arch_group_->add(cross_p);
        auto wheel_geo = fs::torusGeometry(0.32, 0.045, 8, 18);
        auto wheel = fs::make<fs::Mesh>(wheel_geo, valve_glow_mat);
        wheel->position.set(room.center.x + ((ri % 2 == 0) ? 2.6 : -2.6), fy + ch - 1.48, rz);
        arch_group_->add(wheel);
        stats_.static_arch_mesh_count += 2u;
        for (int sx : {-1, 1}) {
          const double rx = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 0.72);
          auto riser = fs::make<fs::Mesh>(fs::cylinderGeometry(0.16, 0.16, ch - 0.6, 10), pipe_steel_mat);
          riser->position.set(rx, fy + (ch - 0.6) * 0.5, rz);
          arch_group_->add(riser);
          auto gauge = fs::make<fs::Mesh>(fs::cylinderGeometry(0.22, 0.22, 0.14, 10), valve_glow_mat);
          gauge->position.set(rx - static_cast<double>(sx) * 0.16, fy + 1.85, rz);
          gauge->rotation.z = kHalfPi;
          arch_group_->add(gauge);
          stats_.static_arch_mesh_count += 2u;
        }
      }
    } else if (room.theme == gameplay::DungeonRoomTheme::SafeRoom) {
      // Glowing emerald Safe Room portal sign bar guiding squads toward shelter & checkpoints!
      auto safe_beacon = makeEmissiveMat(0x4ade80u, 1.55, "saferoom_portal_beacon");
      addBoxMesh(arch_group_, 0.22, 0.22, 3.6,
                 {room.center.x + room.half_extents.x - 0.12, fy + 3.45, room.center.z},
                 safe_beacon, "saferoom_east_beacon");
      ++stats_.static_arch_mesh_count;
    } else if (room.theme == gameplay::DungeonRoomTheme::CryoVault) {
      // Frosted steel cryo ribs & museum-grade cylindrical bio-specimen containment pods (ZERO fs::Light).
      auto pod_cap_mat = makeSurfaceMat(0x283848u, 82.0, "cryo_pod_steel_cap");
      auto pod_glass_mat = makeSurfaceMat(0x7dd3fcu, 118.0, "cryo_pod_glass", nullptr, true, 0.30);
      auto pod_core_mat = makeEmissiveMat(0x38bdf8u, 1.65, "cryo_pod_stasis_core", true, 0.85);
      auto pod_sample_mat = makeEmissiveMat(0xbae6fdu, 1.85, "cryo_pod_sample_ring", true, 0.90);
      auto cryo_frost_mat = makeSurfaceMat(0xc8ecffu, 96.0, "cryo_vault_frost_rib", nullptr, true, 0.80);
      if (room.half_extents.z >= 9.0) {
        for (int pz_i : {-1, 1}) {
          for (int sx : {-1, 1}) {
            const double px = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 2.35);
            const double pz = room.center.z + static_cast<double>(pz_i) * 4.4;
            auto base = fs::make<fs::Mesh>(fs::cylinderGeometry(0.95, 1.12, 0.56, 16), pod_cap_mat);
            base->position.set(px, fy + 0.28, pz);
            arch_group_->add(base);
            auto top = fs::make<fs::Mesh>(fs::cylinderGeometry(1.04, 0.94, 0.48, 16), pod_cap_mat);
            top->position.set(px, fy + 3.56, pz);
            arch_group_->add(top);
            // Overhead cryogenic coolant feed pipe connecting pod cap to the vaulted ceiling!
            const double feed_h = std::max(0.5, ch - 3.80);
            auto feed = fs::make<fs::Mesh>(fs::cylinderGeometry(0.18, 0.22, feed_h, 10), pod_cap_mat);
            feed->position.set(px, fy + 3.80 + feed_h * 0.5, pz);
            arch_group_->add(feed);
            auto glass = fs::make<fs::Mesh>(fs::cylinderGeometry(0.76, 0.76, 2.86, 18), pod_glass_mat);
            glass->position.set(px, fy + 1.96, pz);
            arch_group_->add(glass);
            auto core = fs::make<fs::Mesh>(fs::cylinderGeometry(0.22, 0.22, 2.58, 12), pod_core_mat);
            core->position.set(px, fy + 1.96, pz);
            arch_group_->add(core);
            // Dual glowing stasis collar rings (lower & upper) + suspended specimen sample rings.
            for (double cy : {0.60, 3.28}) {
              auto collar_geo = fs::torusGeometry(0.86, 0.06, 8, 22);
              collar_geo->rotateX(kHalfPi);
              auto collar = fs::make<fs::Mesh>(collar_geo, pod_core_mat);
              collar->position.set(px, fy + cy, pz);
              arch_group_->add(collar);
            }
            for (double sy : {1.45, 2.05, 2.65}) {
              auto sample_geo = fs::torusGeometry(0.42, 0.045, 8, 18);
              sample_geo->rotateX(kHalfPi);
              auto sample = fs::make<fs::Mesh>(sample_geo, pod_sample_mat);
              sample->position.set(px, fy + sy, pz);
              arch_group_->add(sample);
            }
            // Three external dark-steel protective structural cage struts (120 deg spacing).
            for (int si = 0; si < 3; ++si) {
              const double sang = (static_cast<double>(si) / 3.0) * 2.0 * kPi + 0.35;
              auto strut = fs::make<fs::Mesh>(fs::boxGeometry(0.11, 2.95, 0.11), pod_cap_mat);
              strut->position.set(px + std::cos(sang) * 0.86, fy + 1.96, pz + std::sin(sang) * 0.86);
              arch_group_->add(strut);
            }
            stats_.static_arch_mesh_count += 13u;
          }
        }
      }
      // Translucent ceiling frost spears framing the sub-zero vault rafters + low frost mist ribbon.
      for (int fi = -2; fi <= 2; ++fi) {
        const double fx = room.center.x + static_cast<double>(fi) * (room.half_extents.x * 0.34);
        const double fh = 0.65 + 0.22 * static_cast<double>(std::abs(fi % 2));
        auto spear = fs::make<fs::Mesh>(fs::cylinderGeometry(0.02, 0.13, fh, 6), cryo_frost_mat);
        spear->rotation.x = kPi;
        spear->position.set(fx, fy + ch - 0.55 - fh * 0.5, room.center.z + room.half_extents.z - 0.9);
        arch_group_->add(spear);
        ++stats_.static_arch_mesh_count;
      }
      if (room.half_extents.z >= 9.0) {
        // Subtle glacier frost vapor blanket + glowing vault crest & twin cryo columns flanking North Airlock!
        auto mist_mat = makeEmissiveMat(0xbae6fdu, 0.65, "cryo_floor_mist", true, 0.08);
        auto gold_crest_mat = makeEmissiveMat(0xfbbf24u, 1.50, "cryo_vault_gold_trim");
        addBoxMesh(arch_group_, room.half_extents.x * 1.75, 0.22, room.half_extents.z * 1.50,
                   {room.center.x, fy + 0.14, room.center.z}, mist_mat, "cryo_specimen_vapor");
        auto crest_geo = fs::torusGeometry(1.85, 0.07, 8, 28);
        auto crest = fs::make<fs::Mesh>(crest_geo, pod_core_mat);
        crest->position.set(room.center.x, fy + 4.45, room.center.z - room.half_extents.z + 0.38);
        arch_group_->add(crest);
        // Twin illuminated cryogenic coolant columns + golden artifact vault lintel flanking the North Airlock.
        addBoxMesh(arch_group_, 4.8, 0.10, 0.22,
                   {room.center.x, fy + 3.82, room.center.z - room.half_extents.z + 0.42},
                   gold_crest_mat, "cryo_vault_gold_lintel");
        for (int sx : {-1, 1}) {
          auto col_tube = fs::make<fs::Mesh>(fs::cylinderGeometry(0.18, 0.18, 3.6, 12), pod_glass_mat);
          col_tube->position.set(room.center.x + static_cast<double>(sx) * 2.85, fy + 1.80,
                                 room.center.z - room.half_extents.z + 0.48);
          arch_group_->add(col_tube);
          auto col_core = fs::make<fs::Mesh>(fs::cylinderGeometry(0.07, 0.07, 3.4, 8), pod_core_mat);
          col_core->position.set(room.center.x + static_cast<double>(sx) * 2.85, fy + 1.80,
                                 room.center.z - room.half_extents.z + 0.48);
          arch_group_->add(col_core);
        }
        stats_.static_arch_mesh_count += 7u;
      }
      // Subtle horizontal frosted architectural seam rails & vertical cryo portal conduits.
      for (int sx : {-1, 1}) {
        addBoxMesh(arch_group_, 0.14, 0.10, room.half_extents.z * 1.86,
                   {room.center.x + static_cast<double>(sx) * (room.half_extents.x - 0.32),
                    fy + 2.45, room.center.z},
                   pod_cap_mat, "cryo_wall_seam_rib");
        // Vertical dark-steel cryo conduit pipes with glowing ice-blue collars flanking the portal.
        const double jx = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 0.65);
        const double jz = room.center.z - room.half_extents.z + 0.55;
        auto pipe_j = fs::make<fs::Mesh>(fs::cylinderGeometry(0.11, 0.11, std::min(3.5, ch - 1.2), 10), pod_cap_mat);
        pipe_j->position.set(jx, fy + std::min(3.5, ch - 1.2) * 0.5, jz);
        arch_group_->add(pipe_j);
        auto j_ring_geo = fs::torusGeometry(0.16, 0.032, 6, 14);
        j_ring_geo->rotateX(kHalfPi);
        auto j_ring = fs::make<fs::Mesh>(j_ring_geo, pod_core_mat);
        j_ring->position.set(jx, fy + 2.15, jz);
        arch_group_->add(j_ring);
        stats_.static_arch_mesh_count += 3u;
      }
      // Translucent glacier ice-crystal clusters blending permafrost outcrops into the specimen hall.
      if (room.half_extents.z >= 9.0) {
        for (int sx : {-1, 1}) {
          const double ix = room.center.x + static_cast<double>(sx) * (room.half_extents.x - 3.6);
          const double iz = room.center.z + 7.2;
          auto shard_a = fs::make<fs::Mesh>(fs::coneGeometry(0.42, 1.55, 5), cryo_frost_mat);
          shard_a->position.set(ix, fy + 0.72, iz);
          shard_a->rotation.z = static_cast<double>(sx) * 0.22;
          arch_group_->add(shard_a);
          auto shard_b = fs::make<fs::Mesh>(fs::coneGeometry(0.28, 1.05, 5), cryo_frost_mat);
          shard_b->position.set(ix - static_cast<double>(sx) * 0.38, fy + 0.48, iz + 0.28);
          shard_b->rotation.z = static_cast<double>(sx) * 0.36;
          arch_group_->add(shard_b);
          stats_.static_arch_mesh_count += 2u;
        }
      }
    }

    // Render elevated walkable platforming ledges (Granite shelves & 0.62g Low-G jump pads).
    for (std::size_t li = 0; li < room.ledges.size(); ++li) {
      const auto& ledge = room.ledges[li];
      const double lw = ledge.half_extents.x * 2.0;
      const double lh = ledge.half_extents.y * 2.0;
      const double ld = ledge.half_extents.z * 2.0;
      addBoxMesh(arch_group_, lw, lh, ld, ledge.center, trim_mat,
                 "room_" + std::to_string(room.room_id) + "_ledge_" + std::to_string(li));
      // Glowing jump-pad trim rail along the front & side lips for instant spatial readability.
      addBoxMesh(arch_group_, lw + 0.08, 0.07, 0.10,
                 {ledge.center.x, ledge.center.y + ledge.half_extents.y, ledge.center.z + ledge.half_extents.z},
                 strip_mat, "ledge_trim_f_" + std::to_string(li));
      addBoxMesh(arch_group_, lw + 0.08, 0.07, 0.10,
                 {ledge.center.x, ledge.center.y + ledge.half_extents.y, ledge.center.z - ledge.half_extents.z},
                 strip_mat, "ledge_trim_b_" + std::to_string(li));
      // Twin steel I-beam support legs down to room floor deck.
      const double leg_h = std::max(0.25, (ledge.center.y - ledge.half_extents.y) - fy);
      addBoxMesh(arch_group_, 0.22, leg_h, 0.22,
                 {ledge.center.x - ledge.half_extents.x + 0.25, fy + leg_h * 0.5, ledge.center.z},
                 ceil_mat, "ledge_leg_l_" + std::to_string(li));
      addBoxMesh(arch_group_, 0.22, leg_h, 0.22,
                 {ledge.center.x + ledge.half_extents.x - 0.25, fy + leg_h * 0.5, ledge.center.z},
                 ceil_mat, "ledge_leg_r_" + std::to_string(li));
      stats_.static_arch_mesh_count += 5u;
      // On Low-G shafts (0.62g), add glowing cyan updraft guide strips beneath elevated jump pads.
      if (floor.gravity_scale < 0.80) {
        auto updraft_mat = makeEmissiveMat(0x22d3eeu, 1.35, "lowg_updraft_guide", true, 0.52);
        auto col_ring_geo = fs::torusGeometry(std::min(lw, ld) * 0.36, 0.045, 8, 24);
        col_ring_geo->rotateX(kHalfPi);
        auto u_ring = fs::make<fs::Mesh>(col_ring_geo, updraft_mat);
        u_ring->position.set(ledge.center.x, fy + leg_h * 0.48, ledge.center.z);
        arch_group_->add(u_ring);
        ++stats_.static_arch_mesh_count;
      }
    }

    // Highlight doorway lintels leading into hidden blueprint vaults with a subtle gold-emerald beacon.
    bool has_secret_vault = false;
    for (const auto& lc : floor.loot_caches) {
      if (lc.is_secret_blueprint &&
          std::abs(lc.position.x - room.center.x) <= room.half_extents.x &&
          std::abs(lc.position.z - room.center.z) <= room.half_extents.z) {
        has_secret_vault = true;
        break;
      }
    }
    if (has_secret_vault) {
      auto vault_beacon = makeEmissiveMat(0x34d399u, 1.55, "secret_vault_arch_beacon");
      addBoxMesh(arch_group_, 0.24, 0.22, 3.4,
                 {room.center.x - room.half_extents.x + 0.12, fy + 3.45, room.center.z},
                 vault_beacon, "secret_vault_west_arch_glow");
      ++stats_.static_arch_mesh_count;
      if (room.theme == gameplay::DungeonRoomTheme::CryoVault) {
        auto ped_base_mat = makeSurfaceMat(0x334155u, 82.0, "cryo_artifact_pedestal_base");
        auto ped_gold_mat = makeEmissiveMat(0xfbbf24u, 1.60, "cryo_artifact_ring_gold");
        auto ped_core_mat = makeEmissiveMat(0x38bdf8u, 1.85, "cryo_artifact_magnetic_core");
        for (const auto& lc : floor.loot_caches) {
          if (!lc.is_secret_blueprint ||
              std::abs(lc.position.x - room.center.x) > room.half_extents.x ||
              std::abs(lc.position.z - room.center.z) > room.half_extents.z) {
            continue;
          }
          auto plinth = fs::make<fs::Mesh>(fs::cylinderGeometry(1.15, 1.45, 0.55, 12), ped_base_mat);
          plinth->position.set(lc.position.x, fy + 0.275, lc.position.z);
          arch_group_->add(plinth);
          auto ring_geo = fs::torusGeometry(1.25, 0.07, 8, 28);
          ring_geo->rotateX(kHalfPi);
          auto ring = fs::make<fs::Mesh>(ring_geo, ped_gold_mat);
          ring->position.set(lc.position.x, fy + 0.62, lc.position.z);
          arch_group_->add(ring);
          auto orb = fs::make<fs::Mesh>(fs::sphereGeometry(0.34, 14, 12), ped_core_mat);
          orb->position.set(lc.position.x, fy + 1.55, lc.position.z);
          arch_group_->add(orb);
          stats_.static_arch_mesh_count += 3u;
        }
      }
    }

    // Dress room with Phase-3 Poly Haven CC0 dungeon props (deferring unloaded GLBs for hot-swap).
    for (std::size_t pi = 0; pi < room.props.size(); ++pi) {
      const auto& pr = room.props[pi];
      if (prop_lib != nullptr && prop_lib->hasProp(pr.prop)) {
        auto inst = prop_lib->instantiateProp(
            pr.prop, pr.position, pr.yaw_rad, pr.scale,
            "r" + std::to_string(room.room_id) + "_prop_" + std::to_string(pi));
        if (inst) {
          props_group_->add(inst);
          ++stats_.cc0_prop_instance_count;
          continue;
        }
      }
      auto ph = buildPlaceholderProp(pr.prop, pr.position, pr.yaw_rad, pr.scale);
      props_group_->add(ph);
      deferred_props_.push_back(DeferredPropSlot{pr.prop, pr.position, pr.yaw_rad, pr.scale, ph, false});
      ++stats_.deferred_prop_count;
    }
  }

  // 2) Build visual Hazard basins / coils / cryo frost / thin ice sheets.
  auto caution_mat = makeSurfaceMat(0xd99b26u, 36.0, "hazard_caution_trim");
  auto abyss_wall_mat = makeSurfaceMat(0x13161cu, 8.0, "hazard_abyss_walls");
  for (const auto& hz : floor.hazards) {
    const double wx = hz.half_extents.x * 2.0;
    const double wz = hz.half_extents.z * 2.0;
    HazardVisual hv{};
    hv.hazard_id = hz.hazard_id;
    hv.kind = hz.kind;
    hv.base_y = fy;

    if (hz.kind == gameplay::DungeonHazardKind::Chasm) {
      // Deep rocky abyss walls + safety curb lips + bridge-anchor stanchions + abyssal mist.
      addBoxMesh(arch_group_, wx, 4.6, 0.32,
                 {hz.center.x, fy - 2.3, hz.center.z - hz.half_extents.z}, abyss_wall_mat, "chasm_n");
      addBoxMesh(arch_group_, wx, 4.6, 0.32,
                 {hz.center.x, fy - 2.3, hz.center.z + hz.half_extents.z}, abyss_wall_mat, "chasm_s");
      addBoxMesh(arch_group_, wx, 0.14, 0.24,
                 {hz.center.x, fy + 0.07, hz.center.z - hz.half_extents.z - 0.14}, caution_mat, "chasm_curb_n");
      addBoxMesh(arch_group_, wx, 0.14, 0.24,
                 {hz.center.x, fy + 0.07, hz.center.z + hz.half_extents.z + 0.14}, caution_mat, "chasm_curb_s");
      // Twin safety handrail bollards flanking a clean 3.4m central TimberBridge anchor slot!
      for (int side_z : {-1, 1}) {
        const double rz = hz.center.z + static_cast<double>(side_z) * (hz.half_extents.z + 0.26);
        for (double bx : {-4.2, -1.9, 1.9, 4.2}) {
          addBoxMesh(arch_group_, 0.14, 0.92, 0.14, {hz.center.x + bx, fy + 0.46, rz},
                     caution_mat, "chasm_bollard");
        }
        addBoxMesh(arch_group_, 2.4, 0.08, 0.08, {hz.center.x - 3.05, fy + 0.86, rz},
                   abyss_wall_mat, "chasm_rail_l");
        addBoxMesh(arch_group_, 2.4, 0.08, 0.08, {hz.center.x + 3.05, fy + 0.86, rz},
                   abyss_wall_mat, "chasm_rail_r");
        // Glowing central BRIDGE ANCHOR chevron strip between inner bollards!
        auto anchor_mat = makeEmissiveMat(0xf59e0bu, 1.35, "chasm_bridge_anchor");
        addBoxMesh(arch_group_, 2.2, 0.04, 0.22, {hz.center.x, fy + 0.025, rz},
                   anchor_mat, "chasm_bridge_anchor_pad");
      }
      hv.surface_mat = makeEmissiveMat(0x1e293bu, 0.85, "chasm_mist", true, 0.68);
      hv.surface_mesh = addBoxMesh(arch_group_, wx - 0.1, 0.12, wz - 0.1,
                                   {hz.center.x, fy - 3.6, hz.center.z}, hv.surface_mat, "chasm_abyss_floor");
      stats_.static_arch_mesh_count += 19u;
    } else if (hz.kind == gameplay::DungeonHazardKind::AcidVat) {
      // Recessed containment trough + safety bollards + bubbling toxic lime acid + vapor haze.
      addBoxMesh(arch_group_, wx, 1.0, 0.24,
                 {hz.center.x, fy - 0.5, hz.center.z - hz.half_extents.z}, abyss_wall_mat, "acid_wall_n");
      addBoxMesh(arch_group_, wx, 1.0, 0.24,
                 {hz.center.x, fy - 0.5, hz.center.z + hz.half_extents.z}, abyss_wall_mat, "acid_wall_s");
      addBoxMesh(arch_group_, wx, 0.12, 0.22,
                 {hz.center.x, fy + 0.06, hz.center.z - hz.half_extents.z - 0.12}, caution_mat, "acid_curb_n");
      addBoxMesh(arch_group_, wx, 0.12, 0.22,
                 {hz.center.x, fy + 0.06, hz.center.z + hz.half_extents.z + 0.12}, caution_mat, "acid_curb_s");
      for (int side_z : {-1, 1}) {
        const double rz = hz.center.z + static_cast<double>(side_z) * (hz.half_extents.z + 0.24);
        for (double bx : {-4.0, -1.8, 1.8, 4.0}) {
          addBoxMesh(arch_group_, 0.12, 0.88, 0.12, {hz.center.x + bx, fy + 0.44, rz},
                     caution_mat, "acid_bollard");
        }
        auto anchor_mat = makeEmissiveMat(0x4ade80u, 1.35, "acid_bridge_anchor");
        addBoxMesh(arch_group_, 2.2, 0.04, 0.22, {hz.center.x, fy + 0.025, rz},
                   anchor_mat, "acid_bridge_anchor_pad");
      }
      // Bubbling toxic lime surface + translucent drifting corrosive vapor blanket.
      hv.surface_mat = makeEmissiveMat(0x4ade80u, 1.45, "acid_surface", true, 0.86);
      hv.surface_mesh = addBoxMesh(arch_group_, wx - 0.12, 0.14, wz - 0.12,
                                   {hz.center.x, fy - 0.52, hz.center.z}, hv.surface_mat, "acid_pool_fluid");
      auto vapor_mat = makeEmissiveMat(0x84cc16u, 1.05, "acid_vapor", true, 0.20);
      addBoxMesh(arch_group_, wx - 0.3, 0.44, wz - 0.3,
                 {hz.center.x, fy - 0.04, hz.center.z}, vapor_mat, "acid_toxic_haze");
      hv.base_y = fy - 0.52;
      stats_.static_arch_mesh_count += 14u;
    } else if (hz.kind == gameplay::DungeonHazardKind::ElectricArc) {
      // Overhead twin Tesla emitter pylons + glowing spark tips + floor arc grate.
      auto steel_mat = makeSurfaceMat(0x4b5563u, 64.0, "arc_emitter_steel");
      hv.surface_mat = makeEmissiveMat(0x38bdf8u, 1.45, "arc_emitter_glow", true, 0.62);
      auto spark_mat = makeEmissiveMat(0x7dd3fcu, 1.85, "arc_emitter_spark_tip");
      addBoxMesh(arch_group_, 0.36, 1.15, 0.36,
                 {hz.center.x - 1.4, fy + ch - 0.65, hz.center.z}, steel_mat, "arc_coil_l");
      addBoxMesh(arch_group_, 0.36, 1.15, 0.36,
                 {hz.center.x + 1.4, fy + ch - 0.65, hz.center.z}, steel_mat, "arc_coil_r");
      auto tip_l = fs::make<fs::Mesh>(fs::sphereGeometry(0.18, 10, 8), spark_mat);
      tip_l->position.set(hz.center.x - 1.4, fy + ch - 1.25, hz.center.z);
      arch_group_->add(tip_l);
      auto tip_r = fs::make<fs::Mesh>(fs::sphereGeometry(0.18, 10, 8), spark_mat);
      tip_r->position.set(hz.center.x + 1.4, fy + ch - 1.25, hz.center.z);
      arch_group_->add(tip_r);
      hv.surface_mesh = addBoxMesh(arch_group_, wx * 0.72, 0.06, wz * 0.72,
                                   {hz.center.x, fy + 0.03, hz.center.z}, hv.surface_mat, "arc_floor_pad");
      hv.base_y = fy + 0.03;
      stats_.static_arch_mesh_count += 5u;
    } else if (hz.kind == gameplay::DungeonHazardKind::CryoPocket) {
      // Crystalline -75 C frost sheet + hanging ceiling icicles + rim crystal spires.
      hv.surface_mat = makeEmissiveMat(0x7dd3fcu, 0.80, "cryo_frost_layer", true, 0.42);
      hv.surface_mesh = addBoxMesh(arch_group_, wx, 0.06, wz,
                                   {hz.center.x, fy + 0.03, hz.center.z}, hv.surface_mat, "cryo_frost_sheet");
      auto ice_mat = makeSurfaceMat(0xbce3f8u, 96.0, "cryo_icicle", nullptr, true, 0.78);
      // Hanging permafrost icicle fringe along the south Cryo entrance threshold!
      for (int fi = -3; fi <= 3; ++fi) {
        if (fi == 0) continue;
        const double fx = hz.center.x + static_cast<double>(fi) * 2.1;
        const double fz = hz.center.z + hz.half_extents.z - 0.35;
        const double fh = 0.55 + 0.25 * static_cast<double>(std::abs(fi) % 3);
        auto icicle = fs::make<fs::Mesh>(fs::cylinderGeometry(0.02, 0.14, fh, 6), ice_mat);
        icicle->rotation.x = kPi;
        icicle->position.set(fx, fy + std::min(3.6, ch - 1.1) - fh * 0.5, fz);
        arch_group_->add(icicle);
        ++stats_.static_arch_mesh_count;
      }
      for (int ic = 0; ic < 4; ++ic) {
        const double ox = (ic % 2 == 0 ? -1.0 : 1.0) * hz.half_extents.x * 0.45;
        const double oz = (ic < 2 ? -1.0 : 1.0) * hz.half_extents.z * 0.45;
        auto cone = fs::make<fs::Mesh>(fs::cylinderGeometry(0.03, 0.22, 1.15, 7), ice_mat);
        cone->rotation.x = kPi;
        cone->position.set(hz.center.x + ox, fy + ch - 0.65, hz.center.z + oz);
        cone->name = "cryo_icicle_" + std::to_string(ic);
        arch_group_->add(cone);
        // Multi-shard crystalline floor frost clusters framing the -75 C threshold!
        const double sx = hz.center.x + (ic % 2 == 0 ? -1.0 : 1.0) * (hz.half_extents.x - 1.45);
        const double sz = hz.center.z + (ic < 2 ? 0.82 : -0.65) * hz.half_extents.z;
        const double tilt_s = (ic % 2 == 0) ? -1.0 : 1.0;
        auto main_shard = fs::make<fs::Mesh>(fs::cylinderGeometry(0.03, 0.30, 1.45, 6), ice_mat);
        main_shard->position.set(sx, fy + 0.70, sz);
        main_shard->rotation.z = tilt_s * 0.14;
        arch_group_->add(main_shard);
        auto side_a = fs::make<fs::Mesh>(fs::cylinderGeometry(0.025, 0.22, 0.96, 6), ice_mat);
        side_a->position.set(sx - tilt_s * 0.26, fy + 0.45, sz + 0.18);
        side_a->rotation.z = -tilt_s * 0.28;
        side_a->rotation.x = 0.18;
        arch_group_->add(side_a);
        auto side_b = fs::make<fs::Mesh>(fs::cylinderGeometry(0.02, 0.18, 0.74, 5), ice_mat);
        side_b->position.set(sx + tilt_s * 0.16, fy + 0.34, sz - 0.22);
        side_b->rotation.z = tilt_s * 0.32;
        side_b->rotation.x = -0.22;
        arch_group_->add(side_b);
        stats_.static_arch_mesh_count += 4u;
      }
      hv.base_y = fy + 0.03;
      ++stats_.static_arch_mesh_count;
    } else if (hz.kind == gameplay::DungeonHazardKind::ThinIce) {
      // Translucent fracturing ice sheet suspended over dark freezing chasm water,
      // elevated cleanly above the walkway strip with vivid angular dark-cobalt crack lines.
      hv.surface_mat = makeSurfaceMat(0x9ce6ffu, 110.0, "thin_ice_sheet", nullptr, true, 0.84);
      hv.surface_mesh = addBoxMesh(arch_group_, wx - 0.08, 0.05, wz - 0.08,
                                   {hz.center.x, fy + 0.036, hz.center.z}, hv.surface_mat, "thin_ice_deck");
      auto crack_mat = makeSurfaceMat(0x041d30u, 92.0, "thin_ice_crack_seam");
      const double crack_xs[6] = {-6.2, -3.6, -1.2, 1.1, 3.8, 6.0};
      const double crack_angs[6] = {0.42, -0.52, 0.36, -0.44, 0.56, -0.38};
      for (int ci = 0; ci < 6; ++ci) {
        auto crack = fs::make<fs::Mesh>(fs::boxGeometry(0.16, 0.032, wz * 0.90), crack_mat);
        crack->position.set(hz.center.x + crack_xs[ci], fy + 0.060, hz.center.z);
        crack->rotation.y = crack_angs[ci];
        arch_group_->add(crack);
      }
      // Subtle amber rim curbs signaling the fragile ThinIce threshold for TimberBridge placement.
      addBoxMesh(arch_group_, wx, 0.09, 0.16,
                 {hz.center.x, fy + 0.045, hz.center.z + hz.half_extents.z + 0.08}, caution_mat, "ice_curb_s");
      addBoxMesh(arch_group_, wx, 0.09, 0.16,
                 {hz.center.x, fy + 0.045, hz.center.z - hz.half_extents.z - 0.08}, caution_mat, "ice_curb_n");
      auto abyss_ice = makeEmissiveMat(0x0c4a6eu, 0.65, "thin_ice_underwater", true, 0.78);
      addBoxMesh(arch_group_, wx, 0.12, wz, {hz.center.x, fy - 2.2, hz.center.z}, abyss_ice, "thin_ice_water");
      hv.base_y = fy + 0.036;
      stats_.static_arch_mesh_count += 10u;
    } else if (hz.kind == gameplay::DungeonHazardKind::SeismicVent) {
      hv.surface_mat = makeEmissiveMat(0xf97316u, 1.35, "seismic_vent_glow", true, 0.70);
      hv.surface_mesh = addBoxMesh(arch_group_, wx * 0.65, 0.08, wz * 0.65,
                                   {hz.center.x, fy + 0.04, hz.center.z}, hv.surface_mat, "seismic_vent_pad");
      hv.base_y = fy + 0.04;
      ++stats_.static_arch_mesh_count;
    }
    hazards_.push_back(std::move(hv));
  }

  // 3) Animated Blast Airlocks.
  auto door_metal = makeSurfaceMat(0x47505au, 58.0, "airlock_steel", tex_metal);
  auto door_stripe = makeSurfaceMat(0xd99b26u, 32.0, "airlock_chevron");
  for (const auto& door : floor.airlocks) {
    AirlockVisual av{};
    av.door_id = door.door_id;
    av.base_pos = door.position;
    av.half_width = door.half_extents.x;
    av.yaw_rad = door.yaw_rad;
    av.group = fs::make<fs::Group>();
    av.group->name = "airlock_" + std::to_string(door.door_id);
    av.group->position.set(door.position.x, fy, door.position.z);
    av.group->rotation.y = door.yaw_rad;

    const double leaf_w = door.half_extents.x;
    const double leaf_h = door.half_extents.y * 2.0;
    const double leaf_d = door.half_extents.z * 2.0;
    av.left_leaf = addBoxMesh(av.group, leaf_w, leaf_h, leaf_d,
                              {-leaf_w * 0.5, leaf_h * 0.5, 0.0}, door_metal, "airlock_leaf_l", true);
    av.right_leaf = addBoxMesh(av.group, leaf_w, leaf_h, leaf_d,
                               {leaf_w * 0.5, leaf_h * 0.5, 0.0}, door_metal, "airlock_leaf_r", true);
    // Overhead bulkhead housing & status beacon bar.
    addBoxMesh(av.group, leaf_w * 2.25, 0.42, leaf_d + 0.24,
               {0.0, leaf_h + 0.21, 0.0}, door_stripe, "airlock_header");
    av.beacon_mat = makeEmissiveMat(door.locked ? 0xef4444u : 0x22c55eu, 1.5,
                                    "airlock_beacon_" + std::to_string(door.door_id));
    addBoxMesh(av.group, 1.35, 0.16, leaf_d + 0.32,
               {0.0, leaf_h + 0.22, 0.0}, av.beacon_mat, "airlock_status_bar");
    interact_group_->add(av.group);
    airlocks_.push_back(std::move(av));
  }

  // 4) Interactive Power Switches.
  auto console_mat = makeSurfaceMat(0x3a434cu, 44.0, "switch_console_steel");
  auto lever_mat = makeSurfaceMat(0xeab308u, 52.0, "switch_lever_yellow");
  for (const auto& sw : floor.switches) {
    SwitchVisual sv{};
    sv.switch_id = sw.switch_id;
    sv.group = fs::make<fs::Group>();
    sv.group->name = "power_switch_" + std::to_string(sw.switch_id);
    sv.group->position.set(sw.position.x, fy, sw.position.z);

    addBoxMesh(sv.group, 0.58, 1.25, 0.44, {0.0, 0.625, 0.0}, console_mat, "switch_pedestal");
    sv.lamp_mat = makeEmissiveMat(sw.activated ? 0x22c55eu : 0xef4444u, 1.65,
                                  "switch_lamp_" + std::to_string(sw.switch_id));
    auto dome = fs::make<fs::Mesh>(fs::sphereGeometry(0.14, 12, 8), sv.lamp_mat);
    dome->position.set(0.0, 1.34, 0.0);
    sv.group->add(dome);

    sv.lever_pivot = fs::make<fs::Group>();
    sv.lever_pivot->position.set(0.0, 1.02, 0.22);
    addBoxMesh(sv.lever_pivot, 0.08, 0.36, 0.08, {0.0, 0.18, 0.05}, lever_mat, "switch_lever");
    sv.lever_pivot->rotation.x = sw.activated ? 0.85 : -0.65;
    sv.group->add(sv.lever_pivot);

    interact_group_->add(sv.group);
    switches_.push_back(std::move(sv));
  }

  // 5) Squad Safe Checkpoints.
  auto pad_mat = makeSurfaceMat(0x4b5563u, 42.0, "checkpoint_pad");
  for (const auto& cp : floor.checkpoints) {
    CheckpointVisual cv{};
    cv.checkpoint_id = cp.checkpoint_id;
    cv.group = fs::make<fs::Group>();
    cv.group->name = "checkpoint_" + std::to_string(cp.checkpoint_id);
    cv.group->position.set(cp.position.x, fy, cp.position.z);

    auto disc = fs::make<fs::Mesh>(fs::cylinderGeometry(1.55, 1.72, 0.12, 16), pad_mat);
    disc->position.set(0.0, 0.06, 0.0);
    cv.group->add(disc);

    cv.ring_mat = makeEmissiveMat(cp.activated ? 0x22c55eu : 0x38bdf8u, 1.4,
                                  "checkpoint_ring_" + std::to_string(cp.checkpoint_id), true, 0.82);
    auto ring_geo = fs::torusGeometry(1.62, 0.07, 8, 28);
    ring_geo->rotateX(kHalfPi);
    auto ring = fs::make<fs::Mesh>(ring_geo, cv.ring_mat);
    ring->position.set(0.0, 0.14, 0.0);
    cv.group->add(ring);
    interact_group_->add(cv.group);
    checkpoints_.push_back(std::move(cv));
  }

  // 6) Supply / Secret Blueprint Loot Caches.
  auto crate_fallback_mat = makeSurfaceMat(0x4c5f47u, 28.0, "loot_crate_fallback");
  for (const auto& lc : floor.loot_caches) {
    LootVisual lv{};
    lv.cache_id = lc.cache_id;
    lv.group = fs::make<fs::Group>();
    lv.group->name = "loot_cache_" + std::to_string(lc.cache_id);
    lv.group->position.set(lc.position.x, fy, lc.position.z);

    if (prop_lib != nullptr && prop_lib->hasProp(DungeonPropKind::OldMilitaryCrate)) {
      auto inst = prop_lib->instantiateProp(DungeonPropKind::OldMilitaryCrate, {0.0, 0.0, 0.0},
                                            0.35, 1.0, "loot_cc0_crate");
      if (inst) {
        lv.group->add(inst);
        lv.has_cc0_prop = true;
      }
    }
    if (!lv.has_cc0_prop) {
      lv.fallback_box =
          addBoxMesh(lv.group, 0.92, 0.52, 0.58, {0.0, 0.26, 0.0}, crate_fallback_mat, "loot_box");
    }
    lv.beacon_mat = makeEmissiveMat(lc.is_secret_blueprint ? 0x38bdf8u : 0xf59e0bu, 1.6,
                                    "loot_beacon_" + std::to_string(lc.cache_id), true, 0.88);
    auto diamond_geo = fs::icosahedronGeometry(0.16, 0);
    lv.beacon_mesh = fs::make<fs::Mesh>(diamond_geo, lv.beacon_mat);
    lv.beacon_mesh->name = "loot_beacon_diamond";
    lv.beacon_mesh->position.set(0.0, 0.92, 0.0);
    lv.group->add(lv.beacon_mesh);
    interact_group_->add(lv.group);
    loot_visuals_.push_back(std::move(lv));
  }

  // 7) Vertical Shaft / Service Lift Transitions.
  auto lift_steel = makeSurfaceMat(0x525b66u, 52.0, "lift_cage_steel", tex_metal);
  auto lift_deck = makeSurfaceMat(0x2d343du, 32.0, "lift_deck");
  for (const auto& tr : floor.transitions) {
    TransitionVisual tv{};
    tv.transition_id = tr.transition_id;
    tv.group = fs::make<fs::Group>();
    tv.group->name = "transition_" + std::to_string(tr.transition_id);
    tv.group->position.set(tr.position.x, fy, tr.position.z);

    addBoxMesh(tv.group, 2.8, 0.16, 2.8, {0.0, 0.08, 0.0}, lift_deck, "lift_platform");
    // Four corner lift guide stanchions + overhead hoist crossbeam.
    for (int ci = 0; ci < 4; ++ci) {
      const double sx = (ci % 2 == 0) ? -1.32 : 1.32;
      const double sz = (ci < 2) ? -1.32 : 1.32;
      addBoxMesh(tv.group, 0.16, std::min(4.2, ch - 0.3), 0.16,
                 {sx, std::min(4.2, ch - 0.3) * 0.5, sz}, lift_steel, "lift_post");
    }
    addBoxMesh(tv.group, 2.85, 0.24, 2.85, {0.0, std::min(4.2, ch - 0.3), 0.0},
               lift_steel, "lift_header");

    tv.beacon_mat = makeEmissiveMat(tr.unlocked ? 0x22c55eu : 0xef4444u, 1.55,
                                    "lift_beacon_" + std::to_string(tr.transition_id), true, 0.88);
    addBoxMesh(tv.group, 1.6, 0.14, 0.18, {0.0, std::min(3.9, ch - 0.6), 1.36},
               tv.beacon_mat, "lift_status_sign");
    // Floor-number indicator chevron bars mounted on the lift stanchion face.
    for (std::uint32_t fi = 0u; fi < std::min<std::uint32_t>(floor.floor_number, 5u); ++fi) {
      addBoxMesh(tv.group, 0.22, 0.08, 0.10,
                 {-1.32, 1.45 + 0.18 * static_cast<double>(fi), 1.36},
                 tv.beacon_mat, "lift_floor_pip_" + std::to_string(fi));
    }
    interact_group_->add(tv.group);
    transitions_.push_back(std::move(tv));
  }
}

void Dungeon3DRenderer::refreshDeferredProps(const DungeonPropLibrary* prop_lib) {
  if (prop_lib == nullptr) {
    return;
  }
  const std::size_t lib_count = prop_lib->loadedPropCount();
  if (lib_count == last_prop_lib_count_) {
    return;
  }
  last_prop_lib_count_ = lib_count;

  for (auto& slot : deferred_props_) {
    if (slot.resolved || !prop_lib->hasProp(slot.kind)) {
      continue;
    }
    auto inst = prop_lib->instantiateProp(slot.kind, slot.position, slot.yaw_rad, slot.scale,
                                          "dungeon_hotswapped_prop");
    if (!inst) {
      continue;
    }
    if (slot.placeholder) {
      slot.placeholder->removeFromParent();
      slot.placeholder.reset();
    }
    props_group_->add(inst);
    slot.resolved = true;
    ++stats_.cc0_prop_instance_count;
    if (stats_.deferred_prop_count > 0u) {
      --stats_.deferred_prop_count;
    }
  }

  // Also hot-swap LootCache fallback boxes into real Poly Haven CC0 OldMilitaryCrate GLBs!
  if (prop_lib->hasProp(DungeonPropKind::OldMilitaryCrate)) {
    for (auto& lv : loot_visuals_) {
      if (lv.has_cc0_prop || !lv.group) {
        continue;
      }
      auto inst = prop_lib->instantiateProp(DungeonPropKind::OldMilitaryCrate, {0.0, 0.0, 0.0},
                                            0.35, 1.0, "loot_cc0_crate_hotswap");
      if (!inst) {
        continue;
      }
      if (lv.fallback_box) {
        lv.fallback_box->removeFromParent();
        lv.fallback_box.reset();
      }
      lv.group->add(inst);
      lv.has_cc0_prop = true;
      ++stats_.cc0_prop_instance_count;
    }
  }
}

Dungeon3DRenderer::StructureVisual Dungeon3DRenderer::createStructureVisual(
    const gameplay::BuiltStructure& st,
    const DungeonPropLibrary* prop_lib) {
  StructureVisual sv{};
  sv.structure_id = st.structure_id;
  sv.kind = st.kind;
  sv.group = fs::make<fs::Group>();
  sv.group->name = "built_structure_" + std::to_string(st.structure_id);
  sv.group->position.set(st.position.x, st.position.y, st.position.z);
  sv.group->rotation.y = st.yaw_rad;

  if (st.kind == gameplay::BuildableKind::TimberBridge) {
    sv.base_body_hex = 0x7c5836u;
    sv.body_mat = makeSurfaceMat(sv.base_body_hex, 18.0, "bridge_timber");
    auto steel_mat = makeSurfaceMat(0x4b5563u, 52.0, "bridge_stringer");
    sv.accent_mat = makeEmissiveMat(0xf59e0bu, 1.15, "bridge_guide_strip");
    const double bw = st.half_extents.x * 2.0;
    const double bl = st.half_extents.z * 2.0;
    // Twin steel stringer rails + segmented heavy timber deck planks + side curbs.
    addBoxMesh(sv.group, 0.14, 0.18, bl, {-bw * 0.42, 0.08, 0.0}, steel_mat, "bridge_rail_l");
    addBoxMesh(sv.group, 0.14, 0.18, bl, {bw * 0.42, 0.08, 0.0}, steel_mat, "bridge_rail_r");
    constexpr int kPlanks = 9;
    const double plank_len = (bl - 0.2) / static_cast<double>(kPlanks);
    for (int i = 0; i < kPlanks; ++i) {
      const double pz = -bl * 0.5 + 0.1 + (static_cast<double>(i) + 0.5) * plank_len;
      addBoxMesh(sv.group, bw, 0.10, plank_len * 0.88, {0.0, 0.14, pz},
                 sv.body_mat, "bridge_plank_" + std::to_string(i));
    }
    addBoxMesh(sv.group, 0.12, 0.16, bl, {-bw * 0.48, 0.24, 0.0}, sv.accent_mat, "bridge_curb_l");
    addBoxMesh(sv.group, 0.12, 0.16, bl, {bw * 0.48, 0.24, 0.0}, sv.accent_mat, "bridge_curb_r");
  } else if (st.kind == gameplay::BuildableKind::GroundingPylon) {
    sv.base_body_hex = 0x4b5563u;
    sv.body_mat = makeSurfaceMat(sv.base_body_hex, 64.0, "pylon_mast");
    auto copper_mat = makeSurfaceMat(0xc87533u, 96.0, "pylon_copper_coil");
    sv.accent_mat = makeEmissiveMat(0x38bdf8u, 1.65, "pylon_corona", true, 0.85);
    // Heavy steel base plate + mast + 3 copper induction coils + glowing cyan spire tip.
    auto base = fs::make<fs::Mesh>(fs::cylinderGeometry(0.45, 0.62, 0.22, 10), sv.body_mat);
    base->position.set(0.0, 0.11, 0.0);
    sv.group->add(base);
    auto mast = fs::make<fs::Mesh>(fs::cylinderGeometry(0.09, 0.14, 2.35, 10), sv.body_mat);
    mast->position.set(0.0, 1.28, 0.0);
    sv.group->add(mast);
    for (int ci = 0; ci < 3; ++ci) {
      auto coil_geo = fs::torusGeometry(0.28 - 0.03 * static_cast<double>(ci), 0.06, 8, 18);
      coil_geo->rotateX(kHalfPi);
      auto coil = fs::make<fs::Mesh>(coil_geo, copper_mat);
      coil->position.set(0.0, 1.15 + 0.36 * static_cast<double>(ci), 0.0);
      sv.group->add(coil);
    }
    auto tip = fs::make<fs::Mesh>(fs::sphereGeometry(0.18, 12, 10), sv.accent_mat);
    tip->position.set(0.0, 2.48, 0.0);
    sv.group->add(tip);
    auto ring_geo = fs::torusGeometry(0.55, 0.035, 8, 24);
    ring_geo->rotateX(kHalfPi);
    sv.glow_ring = fs::make<fs::Mesh>(ring_geo, sv.accent_mat);
    sv.glow_ring->position.set(0.0, 2.46, 0.0);
    sv.group->add(sv.glow_ring);
  } else if (st.kind == gameplay::BuildableKind::Barricade) {
    sv.base_body_hex = 0x767b82u;
    sv.body_mat = makeSurfaceMat(sv.base_body_hex, 24.0, "barricade_concrete");
    sv.accent_mat = makeEmissiveMat(0xf59e0bu, 1.0, "barricade_hazard_trim");
    if (prop_lib != nullptr && prop_lib->hasProp(DungeonPropKind::ConcreteRoadBarrier)) {
      auto inst = prop_lib->instantiateProp(DungeonPropKind::ConcreteRoadBarrier,
                                            {0.0, 0.0, 0.0}, 0.0, 1.15, "barricade_cc0");
      if (inst) {
        sv.group->add(inst);
        sv.uses_cc0_prop = true;
      }
    }
    if (!sv.uses_cc0_prop) {
      addBoxMesh(sv.group, st.half_extents.x * 2.0, 0.42, st.half_extents.z * 2.0,
                 {0.0, 0.21, 0.0}, sv.body_mat, "barricade_foot");
      addBoxMesh(sv.group, st.half_extents.x * 1.9, st.half_extents.y * 1.5, st.half_extents.z * 1.3,
                 {0.0, st.half_extents.y * 1.15, 0.0}, sv.body_mat, "barricade_wall");
    }
    // Reinforced blast-steel top shield lip & tactical caution marker.
    addBoxMesh(sv.group, st.half_extents.x * 1.85, 0.14, 0.22,
               {0.0, st.half_extents.y * 1.92, 0.0}, sv.accent_mat, "barricade_crest");
  } else if (st.kind == gameplay::BuildableKind::BarrelStove) {
    sv.base_body_hex = 0x463d38u;
    sv.body_mat = makeSurfaceMat(sv.base_body_hex, 36.0, "stove_iron");
    sv.accent_mat = makeEmissiveMat(0xff6b1au, 1.85, "stove_ember_glow", true, 0.88);
    if (prop_lib != nullptr && prop_lib->hasProp(DungeonPropKind::BarrelStove)) {
      auto inst = prop_lib->instantiateProp(DungeonPropKind::BarrelStove,
                                            {0.0, 0.0, 0.0}, 0.0, 1.0, "stove_cc0");
      if (inst) {
        sv.group->add(inst);
        sv.uses_cc0_prop = true;
      }
    }
    if (!sv.uses_cc0_prop) {
      auto drum = fs::make<fs::Mesh>(fs::cylinderGeometry(0.42, 0.44, 0.96, 14), sv.body_mat);
      drum->position.set(0.0, 0.48, 0.0);
      sv.group->add(drum);
      auto flue = fs::make<fs::Mesh>(fs::cylinderGeometry(0.09, 0.09, 1.25, 10), sv.body_mat);
      flue->position.set(0.0, 1.52, -0.14);
      sv.group->add(flue);
    }
    // Recessed glowing orange hearth coals inside firebox + iron grate + subtle ground warmth ring.
    auto firebox_mat = makeSurfaceMat(0x1f1b18u, 18.0, "stove_firebox_frame");
    addBoxMesh(sv.group, 0.30, 0.24, 0.14, {0.0, 0.44, 0.33}, firebox_mat, "stove_firebox_hood");
    auto ember = fs::make<fs::Mesh>(fs::sphereGeometry(0.13, 12, 10), sv.accent_mat);
    ember->position.set(0.0, 0.42, 0.35);
    sv.group->add(ember);
    auto ring_geo = fs::torusGeometry(1.25, 0.032, 8, 28);
    ring_geo->rotateX(kHalfPi);
    sv.glow_ring = fs::make<fs::Mesh>(ring_geo, sv.accent_mat);
    sv.glow_ring->position.set(0.0, 0.06, 0.0);
    sv.group->add(sv.glow_ring);
  } else {
    // BaunameshRelay: tactical folding tripod, transceiver box, tall antenna mast & green pulse ring.
    sv.base_body_hex = 0x3b4d3eu;
    sv.body_mat = makeSurfaceMat(sv.base_body_hex, 48.0, "relay_chassis");
    sv.accent_mat = makeEmissiveMat(0x22c55eu, 1.65, "relay_mesh_pulse", true, 0.82);
    auto base = fs::make<fs::Mesh>(fs::cylinderGeometry(0.36, 0.52, 0.42, 8), sv.body_mat);
    base->position.set(0.0, 0.21, 0.0);
    sv.group->add(base);
    addBoxMesh(sv.group, 0.44, 0.34, 0.32, {0.0, 0.62, 0.0}, sv.body_mat, "relay_radio_unit");
    auto mast = fs::make<fs::Mesh>(fs::cylinderGeometry(0.035, 0.055, 2.05, 8), sv.body_mat);
    mast->position.set(0.0, 1.68, 0.0);
    sv.group->add(mast);
    // Crossbar Yagi elements at top of mast.
    addBoxMesh(sv.group, 0.72, 0.04, 0.04, {0.0, 2.38, 0.0}, sv.body_mat, "relay_yagi_a");
    addBoxMesh(sv.group, 0.52, 0.04, 0.04, {0.0, 2.58, 0.0}, sv.body_mat, "relay_yagi_b");
    auto beacon = fs::make<fs::Mesh>(fs::sphereGeometry(0.11, 10, 8), sv.accent_mat);
    beacon->position.set(0.0, 2.74, 0.0);
    sv.group->add(beacon);
    auto ring_geo = fs::torusGeometry(0.68, 0.035, 8, 24);
    ring_geo->rotateX(kHalfPi);
    sv.glow_ring = fs::make<fs::Mesh>(ring_geo, sv.accent_mat);
    sv.glow_ring->position.set(0.0, 2.58, 0.0);
    sv.group->add(sv.glow_ring);
  }

  return sv;
}

void Dungeon3DRenderer::syncBuiltStructures(const gameplay::DungeonSystem& sys,
                                            const DungeonPropLibrary* prop_lib,
                                            double elapsed_s) {
  if (!structures_group_) {
    return;
  }
  const std::uint32_t floor_num = sys.currentFloorNumber();
  std::unordered_set<std::uint32_t> alive_ids;
  for (const auto& st : sys.builtStructures()) {
    if (st.destroyed || st.floor_number != floor_num) {
      continue;
    }
    alive_ids.insert(st.structure_id);
    auto it = structure_visuals_.find(st.structure_id);
    if (it == structure_visuals_.end()) {
      StructureVisual sv = createStructureVisual(st, prop_lib);
      structures_group_->add(sv.group);
      it = structure_visuals_.emplace(st.structure_id, std::move(sv)).first;
    }
    StructureVisual& sv = it->second;
    sv.group->visible = true;
    sv.group->position.set(st.position.x, st.position.y, st.position.z);
    sv.group->rotation.y = st.yaw_rad;

    // Damage flash feedback when acid or seismic waves strike a structure.
    if (sv.body_mat) {
      if (st.damage_flash_s > 0.01) {
        sv.body_mat->color.setHex(0xf97316u);
      } else {
        sv.body_mat->color.setHex(sv.base_body_hex);
      }
    }
    // Subtle animated emissive rings on Pylons, Barrel Stoves, and BaunaMesh Relays.
    if (sv.glow_ring) {
      const double pulse = 0.85 + 0.25 * std::sin(elapsed_s * 3.6 + static_cast<double>(st.structure_id));
      sv.glow_ring->scale.set(pulse, 1.0, pulse);
      if (sv.kind == gameplay::BuildableKind::BaunameshRelay) {
        sv.glow_ring->rotation.y = elapsed_s * 1.4;
      }
    }
  }

  // Remove destroyed or other-floor structure visuals cleanly.
  for (auto it = structure_visuals_.begin(); it != structure_visuals_.end();) {
    if (alive_ids.find(it->first) == alive_ids.end()) {
      if (it->second.group) {
        it->second.group->removeFromParent();
      }
      it = structure_visuals_.erase(it);
    } else {
      ++it;
    }
  }
  stats_.built_structure_mesh_count = structure_visuals_.size();
}

void Dungeon3DRenderer::syncElectricArcs(const gameplay::DungeonSystem& sys, double elapsed_s) {
  if (!arc_lines_) {
    return;
  }
  std::vector<gameplay::DungeonElectricArcVfx> arcs = sys.recentArcs();
  // Always render crackling ambient plasma arcs across active ElectricArc gallery coils
  // (redirecting into any active GroundingPylon tip within range!).
  if (const gameplay::FloorLayout* fl = sys.currentFloor()) {
    for (const auto& hz : fl->hazards) {
      if (!hz.active || hz.kind != gameplay::DungeonHazardKind::ElectricArc) {
        continue;
      }
      Vec3 pylon_tip{};
      const double sup = sys.electricArcSuppressionFactor(hz.center, &pylon_tip);
      gameplay::DungeonElectricArcVfx amb{};
      const double coil_y = fl->floor_y_m + fl->ceiling_height_m - 1.15;
      amb.start = Vec3{hz.center.x - 1.4, coil_y, hz.center.z};
      if (sup >= 0.5) {
        amb.end = pylon_tip;
        amb.grounded_to_pylon = true;
        amb.color_hex = 0x22d3eeu;
      } else {
        amb.end = Vec3{hz.center.x + 1.4, coil_y, hz.center.z};
        amb.grounded_to_pylon = false;
        amb.color_hex = 0x60a5fau;
      }
      arcs.push_back(amb);
    }
  }
  if (arcs.empty()) {
    arc_lines_->visible = false;
    return;
  }

  constexpr int kSegments = 7;
  std::vector<float> pos;
  std::vector<float> col;
  pos.reserve(arcs.size() * static_cast<std::size_t>(kSegments) * 6u);
  col.reserve(arcs.size() * static_cast<std::size_t>(kSegments) * 6u);

  for (std::size_t ai = 0; ai < arcs.size(); ++ai) {
    const auto& arc = arcs[ai];
    const float r = static_cast<float>((arc.color_hex >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((arc.color_hex >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(arc.color_hex & 0xFFu) / 255.0f;
    Vec3 prev = arc.start;
    for (int s = 1; s <= kSegments; ++s) {
      const double t = static_cast<double>(s) / static_cast<double>(kSegments);
      Vec3 curr{
          arc.start.x + (arc.end.x - arc.start.x) * t,
          arc.start.y + (arc.end.y - arc.start.y) * t,
          arc.start.z + (arc.end.z - arc.start.z) * t,
      };
      if (s < kSegments) {
        const double jitter = arc.grounded_to_pylon ? 0.22 : 0.38;
        const double phase = elapsed_s * 34.0 + static_cast<double>(ai * 11u + s * 7u);
        curr.x += std::sin(phase) * jitter;
        curr.y += std::cos(phase * 1.37) * jitter * 0.7;
        curr.z += std::sin(phase * 0.83 + 1.4) * jitter;
      }
      pos.push_back(static_cast<float>(prev.x));
      pos.push_back(static_cast<float>(prev.y));
      pos.push_back(static_cast<float>(prev.z));
      pos.push_back(static_cast<float>(curr.x));
      pos.push_back(static_cast<float>(curr.y));
      pos.push_back(static_cast<float>(curr.z));
      col.push_back(r);
      col.push_back(g);
      col.push_back(b);
      col.push_back(r);
      col.push_back(g);
      col.push_back(b);
      prev = curr;
    }
  }

  auto geo = arc_lines_->geometry;
  auto new_pos = fs::attr(std::move(pos), 3);
  new_pos->setDynamic();
  auto new_col = fs::attr(std::move(col), 3);
  new_col->setDynamic();
  geo->setAttribute("position", std::move(new_pos));
  geo->setAttribute("color", std::move(new_col));
  geo->boundingBox.reset();
  geo->boundingSphere.reset();
  geo->invalidateLayout();
  arc_lines_->visible = true;
}

void Dungeon3DRenderer::sync(const gameplay::DungeonSystem& sys,
                             const DungeonPropLibrary* prop_lib,
                             double elapsed_s) {
  if (!root_) {
    return;
  }
  const gameplay::FloorLayout* fl = sys.currentFloor();
  if (fl == nullptr) {
    root_->visible = false;
    return;
  }
  root_->visible = true;

  if (built_floor_number_ != fl->floor_number) {
    rebuildFloor(*fl, prop_lib);
  }
  refreshDeferredProps(prop_lib);

  // 1) Animate blast airlock doors sliding open & beacon color switching red -> amber -> green.
  for (auto& av : airlocks_) {
    for (const auto& door : fl->airlocks) {
      if (door.door_id != av.door_id) {
        continue;
      }
      const double slide = std::clamp(door.open_progress, 0.0, 1.0) * (av.half_width * 0.96);
      if (av.left_leaf) {
        av.left_leaf->position.x = -av.half_width * 0.5 - slide;
      }
      if (av.right_leaf) {
        av.right_leaf->position.x = av.half_width * 0.5 + slide;
      }
      if (av.beacon_mat) {
        if (door.is_open || !door.locked) {
          av.beacon_mat->color.setHex(0x22c55eu);
          av.beacon_mat->emissive.setHex(0x22c55eu);
        } else if (door.requires_hold_breach && door.breach_progress_s > 0.05) {
          av.beacon_mat->color.setHex(0xf59e0bu);
          av.beacon_mat->emissive.setHex(0xf59e0bu);
        } else {
          av.beacon_mat->color.setHex(0xef4444u);
          av.beacon_mat->emissive.setHex(0xef4444u);
        }
      }
      break;
    }
  }

  // 2) Power switch levers and indicator domes.
  for (auto& sv : switches_) {
    for (const auto& sw : fl->switches) {
      if (sw.switch_id != sv.switch_id) {
        continue;
      }
      if (sv.lever_pivot) {
        sv.lever_pivot->rotation.x = sw.activated ? 0.85 : -0.65;
      }
      if (sv.lamp_mat) {
        const std::uint32_t hex = sw.activated ? 0x22c55eu : 0xef4444u;
        sv.lamp_mat->color.setHex(hex);
        sv.lamp_mat->emissive.setHex(hex);
      }
      break;
    }
  }

  // 3) Checkpoint beacons.
  for (auto& cv : checkpoints_) {
    for (const auto& cp : fl->checkpoints) {
      if (cp.checkpoint_id != cv.checkpoint_id) {
        continue;
      }
      if (cv.ring_mat) {
        const std::uint32_t hex = cp.activated ? 0x22c55eu : 0x38bdf8u;
        cv.ring_mat->color.setHex(hex);
        cv.ring_mat->emissive.setHex(hex);
      }
      break;
    }
  }

  // 4) Loot cache beacon bars hide once opened.
  for (auto& lv : loot_visuals_) {
    for (const auto& lc : fl->loot_caches) {
      if (lc.cache_id != lv.cache_id) {
        continue;
      }
      if (lv.beacon_mesh) {
        lv.beacon_mesh->visible = !lc.opened;
        lv.beacon_mesh->position.y = 0.92 + 0.08 * std::sin(elapsed_s * 3.2 + static_cast<double>(lc.cache_id));
        lv.beacon_mesh->rotation.y = elapsed_s * 2.1;
      }
      break;
    }
  }

  // 5) Vertical lift unlock indicators.
  for (auto& tv : transitions_) {
    for (const auto& tr : fl->transitions) {
      if (tr.transition_id != tv.transition_id) {
        continue;
      }
      if (tv.beacon_mat) {
        const std::uint32_t hex = tr.unlocked ? 0x22c55eu : 0xef4444u;
        tv.beacon_mat->color.setHex(hex);
        tv.beacon_mat->emissive.setHex(hex);
      }
      break;
    }
  }

  // 6) Dynamic Hazard animations (acid swell, cracking/broken thin ice drop, electric pad pulse).
  for (auto& hv : hazards_) {
    for (const auto& hz : fl->hazards) {
      if (hz.hazard_id != hv.hazard_id) {
        continue;
      }
      if (hv.kind == gameplay::DungeonHazardKind::AcidVat && hv.surface_mesh) {
        hv.surface_mesh->position.y = hv.base_y + 0.04 * std::sin(elapsed_s * 2.8);
      } else if (hv.kind == gameplay::DungeonHazardKind::ThinIce && hv.surface_mesh) {
        hv.surface_mesh->visible = !hz.ice_broken;
        if (hv.surface_mat) {
          hv.surface_mat->opacity = std::clamp(0.38 + 0.42 * hz.ice_integrity, 0.25, 0.82);
        }
      } else if (hv.kind == gameplay::DungeonHazardKind::ElectricArc && hv.surface_mat) {
        if (hv.surface_mesh) {
          hv.surface_mesh->visible = hz.active;
        }
        const double charge = std::clamp(hz.arc_timer_s / std::max(0.2, hz.arc_period_s), 0.0, 1.0);
        hv.surface_mat->opacity = hz.active ? (0.25 + 0.55 * charge) : 0.0;
      }
      break;
    }
  }

  // 7) Color-coded interactive 3D Build Ghost preview (Green = Valid, Red = Invalid).
  const gameplay::BuildGhostPreview& ghost = sys.ghostPreview();
  if (ghost_group_) {
    ghost_group_->visible = ghost.active;
    if (ghost.active && ghost_built_) {
      const gameplay::BuildableSpec& spec = gameplay::buildableSpec(ghost.kind);
      ghost_group_->position.set(ghost.position.x, ghost.position.y, ghost.position.z);
      ghost_group_->rotation.y = ghost.yaw_rad;

      const std::uint32_t g_hex = ghost.valid ? 0x22c55eu : 0xef4444u;
      const double pulse = ghost.valid ? (0.42 + 0.12 * std::sin(elapsed_s * 4.5))
                                       : (0.36 + 0.20 * std::abs(std::sin(elapsed_s * 10.0)));
      if (ghost_mat_) {
        ghost_mat_->color.setHex(g_hex);
        ghost_mat_->emissive.setHex(g_hex);
        ghost_mat_->opacity = pulse;
      }
      if (ghost_ring_mat_) {
        ghost_ring_mat_->color.setHex(g_hex);
        ghost_ring_mat_->emissive.setHex(g_hex);
        ghost_ring_mat_->opacity = pulse * 0.72;
      }
      if (ghost_body_mesh_) {
        if (ghost.kind == gameplay::BuildableKind::BarrelStove) {
          ghost_body_mesh_->scale.set(0.82, 0.96, 0.82);
          ghost_body_mesh_->position.set(0.0, 0.52, 0.0);
        } else {
          // Lift by +0.04m so flat TimberBridge ghosts never Z-fight against floor decks.
          ghost_body_mesh_->scale.set(spec.half_extents.x * 2.0,
                                      spec.half_extents.y * 2.0,
                                      spec.half_extents.z * 2.0);
          ghost_body_mesh_->position.set(0.0, spec.half_extents.y + 0.04, 0.0);
        }
      }
      if (ghost_top_mesh_) {
        const bool show_mast = (ghost.kind == gameplay::BuildableKind::GroundingPylon ||
                                ghost.kind == gameplay::BuildableKind::BaunameshRelay ||
                                ghost.kind == gameplay::BuildableKind::BarrelStove);
        ghost_top_mesh_->visible = show_mast;
        if (ghost.kind == gameplay::BuildableKind::BarrelStove) {
          ghost_top_mesh_->scale.set(0.45, 1.35, 0.45);
          ghost_top_mesh_->position.set(0.0, 1.45, -0.14);
        } else if (show_mast) {
          ghost_top_mesh_->scale.set(0.75, spec.half_extents.y * 1.9, 0.75);
          ghost_top_mesh_->position.set(0.0, spec.half_extents.y * 1.15, 0.0);
        }
      }
      if (ghost_radius_ring_) {
        const bool show_radius = (spec.effect_radius_m > 3.5);
        ghost_radius_ring_->visible = show_radius;
        if (show_radius) {
          const double r = std::min(10.0, spec.effect_radius_m);
          ghost_radius_ring_->scale.set(r, 1.0, r);
        }
      }
    }
  }

  // 8) Sync boss attack telegraph warning ring (pulses amber -> magenta -> crimson by phase).
  if (boss_telegraph_ring_ && boss_telegraph_mat_) {
    bool show_ring = false;
    for (const auto& en : sys.activeEnemies()) {
      if (!en.alive || !en.is_boss) {
        continue;
      }
      if (en.attack_telegraph > 0.22) {
        show_ring = true;
        const double t = std::clamp((en.attack_telegraph - 0.22) / 0.78, 0.0, 1.0);
        const double radius = 2.4 + 3.4 * t;
        const std::uint32_t hex =
            (en.boss_phase >= 3u) ? 0xff3b30u : ((en.boss_phase == 2u) ? 0xe879f9u : 0xf59e0bu);
        boss_telegraph_ring_->position.set(en.position.x, en.position.y + 0.14, en.position.z);
        boss_telegraph_ring_->scale.set(radius, 1.0, radius);
        boss_telegraph_ring_->rotation.y = elapsed_s * (1.8 + static_cast<double>(en.boss_phase) * 0.9);
        boss_telegraph_mat_->color.setHex(hex);
        boss_telegraph_mat_->emissive.setHex(hex);
        boss_telegraph_mat_->opacity = 0.28 + 0.56 * t;
        break;
      }
    }
    boss_telegraph_ring_->visible = show_ring;
  }

  // 9) Sync all 5 placed physical structures & jagged electric arcs.
  syncBuiltStructures(sys, prop_lib, elapsed_s);
  syncElectricArcs(sys, elapsed_s);
  stats_.dynamic_light_count = countLightsUnderRoot();
}

std::size_t Dungeon3DRenderer::countLightsUnderRoot() const {
  if (!root_) {
    return 0u;
  }
  std::size_t count = 0u;
  std::vector<const fs::Object3D*> stack;
  stack.push_back(root_.get());
  while (!stack.empty()) {
    const fs::Object3D* cur = stack.back();
    stack.pop_back();
    if (cur == nullptr) {
      continue;
    }
    if (cur->type == fs::ObjectType::Light) {
      ++count;
    }
    for (const auto& child : cur->children) {
      if (child) {
        stack.push_back(child.get());
      }
    }
  }
  return count;
}

ArenaGeometrySpec buildDungeonFloorArena(const gameplay::DungeonSystem& sys,
                                         spatial::Bvh3D& out_bvh,
                                         ShooterPeScene* out_scene) {
  ArenaGeometrySpec spec{};
  spec.arena_half_extent_m = 48.0;
  spec.upper_deck_y_m = 4.0;
  spec.ramp_width_m = 3.0;
  spec.range_lane_max_z_m = -44.0;

  const gameplay::FloorLayout* fl = sys.currentFloor();
  if (fl != nullptr) {
    spec.player_spawn_pos = fl->spawn_pos;
    spec.bot_patrol_20m_a = {fl->spawn_pos.x - 2.0, fl->floor_y_m, fl->spawn_pos.z - 12.0};
    spec.bot_patrol_20m_b = {fl->spawn_pos.x + 2.0, fl->floor_y_m, fl->spawn_pos.z - 12.0};
    spec.bot_patrol_40m_a = {fl->spawn_pos.x - 2.0, fl->floor_y_m, fl->spawn_pos.z - 26.0};
    spec.bot_patrol_40m_b = {fl->spawn_pos.x + 2.0, fl->floor_y_m, fl->spawn_pos.z - 26.0};
    spec.bot_patrol_65m_a = {fl->spawn_pos.x - 2.0, fl->floor_y_m, fl->spawn_pos.z - 40.0};
    spec.bot_patrol_65m_b = {fl->spawn_pos.x + 2.0, fl->floor_y_m, fl->spawn_pos.z - 40.0};
  }

  spec.bvh_triangle_count = rebuildDungeonCollisionBvh(sys, out_bvh);

  if (out_scene != nullptr && fl != nullptr) {
    out_scene->scene = fs::make<fs::Scene>();
    out_scene->scene->name = "shooter_dungeon_floor_" + std::to_string(fl->floor_number);
    out_scene->scene->background = fs::Color(fl->fog_color_hex);
    const double fog_near = (fl->ceiling_height_m >= 9.0) ? 18.0 : 12.0;
    const double fog_far = (fl->ceiling_height_m >= 9.0) ? 96.0 : 66.0;
    out_scene->scene->fog = std::make_shared<fs::Fog>(fs::Color(fl->fog_color_hex), fog_near, fog_far);

    // Strictly 2 static base scene lights (identical to range/biome maps) + ZERO dynamic lights.
    const bool tall_boss_arena = (fl->ceiling_height_m >= 9.0);
    auto hemi = fs::hemisphereLight(fs::Color(0xd8ecff), fs::Color(0x364050),
                                    tall_boss_arena ? 1.14 : 0.96);
    hemi->name = "dungeon_base_hemisphere_light";
    auto key = fs::directionalLight(fs::Color(0xffecd2), tall_boss_arena ? 1.48 : 1.28);
    key->position.set(14.0, 32.0, 18.0);
    key->castShadow = false;
    key->name = "dungeon_base_key_light";
    out_scene->scene->add(hemi, key);

    out_scene->dynamic_group = fs::make<fs::Group>();
    out_scene->dynamic_group->name = "dynamic_entities";
    out_scene->scene->add(out_scene->dynamic_group);

    out_scene->target_meshes.clear();
    out_scene->skinned_targets.clear();
    out_scene->grenade_meshes.clear();
    out_scene->zone_meshes.clear();
    out_scene->loot_meshes.clear();
    out_scene->smoke_meshes.clear();
    out_scene->ping_meshes.clear();
    out_scene->safe_zone_meshes.clear();
    out_scene->barrel_groups.clear();
    out_scene->loot_prop_groups.clear();
    out_scene->npc_groups.clear();
    out_scene->door_groups.clear();
    out_scene->breaker_groups.clear();
    out_scene->hazard_groups.clear();
    out_scene->camera_groups.clear();
    out_scene->turret_groups.clear();
    out_scene->tripwire_groups.clear();
    out_scene->c4_groups.clear();
    out_scene->destructible_light_groups.clear();
    out_scene->destructible_point_lights.clear();
    out_scene->killhouse_groups.clear();
    out_scene->window_frame_groups.clear();
    out_scene->remote_player_rigs.clear();
    out_scene->ladder_groups.clear();
    out_scene->zipline_groups.clear();
    out_scene->scope_glint_meshes.clear();
    out_scene->bot_flashlight_groups.clear();
    out_scene->optiwand_marker_meshes.clear();
    out_scene->radio_ping_groups.clear();
    out_scene->mob_renderer.clear();
    out_scene->hero_renderer.clear();
    out_scene->dungeon_renderer.clear();
    if (out_scene->expedition_staging_group) {
      out_scene->expedition_staging_group->removeFromParent();
      out_scene->expedition_staging_group.reset();
    }
    out_scene->expedition_staging_scene_ptr = nullptr;
    out_scene->expedition_staging_prop_count = 0u;
    out_scene->biome_visuals.clear();
    out_scene->biome_atmosphere_initialized = false;
    out_scene->recent_tracers_.clear();
    out_scene->last_synced_tick_ = 0xFFFFFFFFu;
    out_scene->target_geometry = nullptr;
    out_scene->grenade_geometry = nullptr;
    out_scene->zone_ring_geometry = nullptr;
    out_scene->loot_crate_geometry = nullptr;
    out_scene->smoke_sphere_geometry = nullptr;
    out_scene->ping_beam_geometry = nullptr;

    // Ballistic tracers + debug wireframe lines.
    auto tracer_geo = fs::make<fs::BufferGeometry>();
    auto empty_pos = fs::attr(std::vector<float>{}, 3);
    empty_pos->setDynamic();
    tracer_geo->setAttribute("position", std::move(empty_pos));
    auto tracer_mat = fs::lineBasic({
        .color = fs::Color(0xffd866),
        .fog = false,
        .name = "ballistic_tracers",
    });
    out_scene->tracer_lines = fs::make<fs::LineSegments>(tracer_geo, tracer_mat);
    out_scene->tracer_lines->name = "ballistic_tracers";
    out_scene->tracer_lines->frustumCulled = false;
    out_scene->tracer_lines->visible = false;
    out_scene->dynamic_group->add(out_scene->tracer_lines);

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
    out_scene->hitbox_lines = fs::make<fs::LineSegments>(hit_geo, hit_mat);
    out_scene->hitbox_lines->name = "hitbox_debug_wireframe";
    out_scene->hitbox_lines->frustumCulled = false;
    out_scene->hitbox_lines->visible = false;
    out_scene->dynamic_group->add(out_scene->hitbox_lines);

    out_scene->camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
    out_scene->camera->rotation.order(fs::Euler::YXZ);
    out_scene->camera->position.set(
        spec.player_spawn_pos.x,
        spec.player_spawn_pos.y + 1.62,
        spec.player_spawn_pos.z);
    out_scene->camera->rotation.set(0.0, fl->spawn_yaw_rad, 0.0);
    out_scene->camera->updateProjectionMatrix();
    out_scene->camera->updateMatrixWorld(true);

    out_scene->vfx.clear();
    out_scene->vfx.attachToScene(*out_scene->scene);
    out_scene->mob_renderer.init(out_scene->scene);
    out_scene->hero_renderer.init(out_scene->scene);

    out_scene->dungeon_renderer.init(out_scene->scene);
    out_scene->dungeon_renderer.rebuildFloor(*fl, &out_scene->dungeon_props,
                                             &out_scene->world_textures);
    spec.pe_static_mesh_count = out_scene->dungeon_renderer.stats().static_arch_mesh_count +
                                out_scene->dungeon_renderer.stats().cc0_prop_instance_count;
  }

  return spec;
}

#else

ArenaGeometrySpec buildDungeonFloorArena(const gameplay::DungeonSystem& sys,
                                         spatial::Bvh3D& out_bvh,
                                         void* /*out_scene*/) {
  ArenaGeometrySpec spec{};
  spec.bvh_triangle_count = rebuildDungeonCollisionBvh(sys, out_bvh);
  if (const gameplay::FloorLayout* fl = sys.currentFloor()) {
    spec.player_spawn_pos = fl->spawn_pos;
  }
  return spec;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace shooter::render
