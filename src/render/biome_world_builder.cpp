// SPDX-License-Identifier: AGPL-3.0-only
#include "render/biome_world_builder.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "render/pe_shooter_scene.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/procedural_vfx.h"
#endif

namespace shooter {

namespace {

constexpr double kHalfPi = 1.57079632679489661923;

constexpr std::uint32_t kStaticWalk =
    CollisionLayer::kWorldStatic | CollisionLayer::kDrivable | CollisionLayer::kSoundOcclusion;
constexpr std::uint32_t kStaticSolid =
    CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;

#if SH_HAS_PROGRESSIVE_ENGINE

constexpr double kPi = 3.14159265358979323846;

constexpr std::uint32_t hashHex(std::uint32_t seed) noexcept {
  std::uint32_t x = seed * 0x9E3779B1u + 0x85EBCA77u;
  x ^= x >> 15;
  x *= 0x2545F491u;
  x ^= x >> 13;
  return x;
}

[[nodiscard]] constexpr std::uint32_t blendHex(std::uint32_t a,
                                               std::uint32_t b,
                                               double t) noexcept {
  const double k = (t < 0.0) ? 0.0 : (t > 1.0 ? 1.0 : t);
  const std::uint32_t ar = (a >> 16) & 0xFFu;
  const std::uint32_t ag = (a >> 8) & 0xFFu;
  const std::uint32_t ab = a & 0xFFu;
  const std::uint32_t br = (b >> 16) & 0xFFu;
  const std::uint32_t bg = (b >> 8) & 0xFFu;
  const std::uint32_t bb = b & 0xFFu;
  const std::uint32_t rr = static_cast<std::uint32_t>(ar + (br - ar) * k + 0.5);
  const std::uint32_t gg = static_cast<std::uint32_t>(ag + (bg - ag) * k + 0.5);
  const std::uint32_t bl = static_cast<std::uint32_t>(ab + (bb - ab) * k + 0.5);
  return ((rr & 0xFFu) << 16) | ((gg & 0xFFu) << 8) | (bl & 0xFFu);
}

void applyPaletteVector(const std::vector<fs::MaterialPtr>& mats,
                        const std::uint32_t* palette,
                        std::size_t palette_len) {
  if (palette == nullptr || palette_len == 0u || mats.empty()) {
    return;
  }
  for (std::size_t i = 0; i < mats.size(); ++i) {
    if (mats[i]) {
      mats[i]->color.setHex(palette[i % palette_len]);
    }
  }
}

[[nodiscard]] fs::GeometryPtr makeRampGeometry(const Vec3& start_center,
                                               const Vec3& end_center,
                                               double width,
                                               double slab_thickness) {
  std::vector<spatial::Triangle> tris;
  spatial::appendRampTriangles(tris, start_center, end_center, width, slab_thickness, 0u,
                               CollisionLayer::kWorldStatic, MaterialSurfaceId::Generic);
  if (tris.empty()) {
    return nullptr;
  }
  std::vector<float> positions;
  std::vector<float> uvs;
  positions.reserve(tris.size() * 9u);
  uvs.reserve(tris.size() * 6u);
  for (const auto& t : tris) {
    const Vec3 verts[3] = {t.v0, t.v1, t.v2};
    for (int vi = 0; vi < 3; ++vi) {
      const Vec3& p = verts[vi];
      positions.push_back(static_cast<float>(p.x));
      positions.push_back(static_cast<float>(p.y));
      positions.push_back(static_cast<float>(p.z));
      uvs.push_back(static_cast<float>(p.x * 0.2 + p.z * 0.2));
      uvs.push_back(static_cast<float>(p.y * 0.2 + p.z * 0.2));
    }
  }
  auto geo = fs::make<fs::BufferGeometry>();
  geo->setAttribute("position", fs::attr(std::move(positions), 3));
  geo->setAttribute("uv", fs::attr(std::move(uvs), 2));
  geo->computeVertexNormals();
  geo->computeBoundingBox();
  geo->computeBoundingSphere();
  return geo;
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

struct BiomeArenaBuilder {
  std::vector<spatial::Triangle> tris;
  ArenaGeometrySpec spec{};
#if SH_HAS_PROGRESSIVE_ENGINE
  ShooterPeScene* pe_scene = nullptr;
  ScenePtr scene;
  GroupPtr static_group;
  GroupPtr biome_visuals_root;
  std::vector<fs::MaterialPtr> ground_natural_mats;
  std::vector<fs::MaterialPtr> foliage_deciduous_mats;
  std::vector<fs::MaterialPtr> foliage_pine_mats;
  std::vector<fs::MaterialPtr> village_roof_mats;
  std::vector<GroupPtr> transformer_groups;
  std::vector<GroupPtr> portal_groups;
  std::vector<GroupPtr> spore_pod_groups;

  fs::GeometryPtr unit_cylinder_8;
  fs::GeometryPtr unit_cylinder_6;
  fs::GeometryPtr unit_cone_7;
  fs::GeometryPtr unit_sphere_12;
  fs::GeometryPtr unit_ico_0;
  fs::GeometryPtr unit_torus_16;
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
  explicit BiomeArenaBuilder(ShooterPeScene* out_scene) : pe_scene(out_scene) {
#else
  explicit BiomeArenaBuilder(ShooterPeScene* out_scene) {
    (void)out_scene;
#endif
    spec.arena_half_extent_m = 120.0;
    spec.upper_deck_y_m = 3.8;
    spec.ramp_width_m = 3.8;
    spec.range_lane_max_z_m = -102.0;
    spec.player_spawn_pos = {0.0, 0.0, 92.0};
    spec.bot_patrol_20m_a = {-8.0, 0.0, 52.0};
    spec.bot_patrol_20m_b = {8.0, 0.0, 52.0};
    spec.bot_patrol_40m_a = {-6.0, 0.0, 28.0};
    spec.bot_patrol_40m_b = {6.0, 0.0, 28.0};
    spec.bot_patrol_65m_a = {-4.0, 0.0, -18.0};
    spec.bot_patrol_65m_b = {4.0, 0.0, -18.0};

#if SH_HAS_PROGRESSIVE_ENGINE
    if (pe_scene != nullptr) {
      pe_scene->scene = fs::make<fs::Scene>();
      pe_scene->scene->name = "shooter_biome_world";
      pe_scene->scene->background = fs::Color(0x6a88b0);
      pe_scene->scene->fog = std::make_shared<fs::Fog>(fs::Color(0xb8cce0), 120.0, 520.0);

      auto hemi = fs::hemisphereLight(fs::Color(0xdbe8ff), fs::Color(0x2b3340), 0.85);
      hemi->name = "biome_world_hemisphere_light";
      auto sun = fs::directionalLight(fs::Color(0xfff5e6), 1.20);
      sun->position.set(45.0, 75.0, 35.0);
      sun->castShadow = true;
      sun->name = "biome_world_sun_light";
      pe_scene->scene->add(hemi, sun);

      scene = pe_scene->scene;

      static_group = fs::make<fs::Group>();
      static_group->name = "biome_world_static_geometry";
      scene->add(static_group);

      pe_scene->dynamic_group = fs::make<fs::Group>();
      pe_scene->dynamic_group->name = "dynamic_entities";
      scene->add(pe_scene->dynamic_group);

      pe_scene->target_meshes.clear();
      pe_scene->skinned_targets.clear();
      pe_scene->grenade_meshes.clear();
      pe_scene->zone_meshes.clear();
      pe_scene->loot_meshes.clear();
      pe_scene->smoke_meshes.clear();
      pe_scene->ping_meshes.clear();
      pe_scene->safe_zone_meshes.clear();
      pe_scene->barrel_groups.clear();
      pe_scene->loot_prop_groups.clear();
      pe_scene->npc_groups.clear();
      pe_scene->door_groups.clear();
      pe_scene->breaker_groups.clear();
      pe_scene->hazard_groups.clear();
      pe_scene->camera_groups.clear();
      pe_scene->turret_groups.clear();
      pe_scene->tripwire_groups.clear();
      pe_scene->c4_groups.clear();
      pe_scene->destructible_light_groups.clear();
      pe_scene->destructible_point_lights.clear();
      pe_scene->killhouse_groups.clear();
      pe_scene->window_frame_groups.clear();
      pe_scene->remote_player_rigs.clear();
      pe_scene->ladder_groups.clear();
      pe_scene->zipline_groups.clear();
      pe_scene->scope_glint_meshes.clear();
      pe_scene->bot_flashlight_groups.clear();
      pe_scene->optiwand_marker_meshes.clear();
      pe_scene->radio_ping_groups.clear();
      pe_scene->mob_renderer.clear();
      pe_scene->hero_renderer.clear();
      pe_scene->dungeon_renderer.clear();
      if (pe_scene->expedition_staging_group) {
        pe_scene->expedition_staging_group->removeFromParent();
        pe_scene->expedition_staging_group.reset();
      }
      pe_scene->expedition_staging_scene_ptr = nullptr;
      pe_scene->expedition_staging_prop_count = 0u;
      pe_scene->recent_tracers_.clear();
      pe_scene->last_synced_tick_ = 0xFFFFFFFFu;
      pe_scene->target_geometry = nullptr;
      pe_scene->grenade_geometry = nullptr;
      pe_scene->zone_ring_geometry = nullptr;
      pe_scene->loot_crate_geometry = nullptr;
      pe_scene->smoke_sphere_geometry = nullptr;
      pe_scene->ping_beam_geometry = nullptr;

      // Ballistic tracer wireframe segments
      auto tracer_geo = fs::make<fs::BufferGeometry>();
      auto empty_pos = fs::attr(std::vector<float>{}, 3);
      empty_pos->setDynamic();
      tracer_geo->setAttribute("position", std::move(empty_pos));
      auto tracer_mat = fs::lineBasic({
          .color = fs::Color(0xffd866),
          .fog = false,
          .name = "ballistic_tracers",
      });
      pe_scene->tracer_lines = fs::make<fs::LineSegments>(tracer_geo, tracer_mat);
      pe_scene->tracer_lines->name = "ballistic_tracers";
      pe_scene->tracer_lines->frustumCulled = false;
      pe_scene->tracer_lines->visible = false;
      pe_scene->dynamic_group->add(pe_scene->tracer_lines);

      // Debug hitbox wireframe segments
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
      pe_scene->hitbox_lines = fs::make<fs::LineSegments>(hit_geo, hit_mat);
      pe_scene->hitbox_lines->name = "hitbox_debug_wireframe";
      pe_scene->hitbox_lines->frustumCulled = false;
      pe_scene->hitbox_lines->visible = false;
      pe_scene->dynamic_group->add(pe_scene->hitbox_lines);

      pe_scene->camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 750.0);
      pe_scene->camera->rotation.order(fs::Euler::YXZ);
      pe_scene->camera->position.set(
          spec.player_spawn_pos.x,
          spec.player_spawn_pos.y + 1.62,
          spec.player_spawn_pos.z);
      pe_scene->camera->rotation.set(0.0, 0.0, 0.0);
      pe_scene->camera->updateProjectionMatrix();
      pe_scene->camera->updateMatrixWorld(true);

      pe_scene->vfx.clear();
      pe_scene->vfx.attachToScene(*scene);

      biome_visuals_root = fs::make<fs::Group>();
      biome_visuals_root->name = "biome_world_visuals";
      scene->add(biome_visuals_root);

      pe_scene->biome_visuals.clear();
      pe_scene->biome_visuals.root = biome_visuals_root;
      pe_scene->biome_visuals.world_arc_pool.init(scene, 512);
      pe_scene->biome_atmosphere_initialized = false;

      unit_cylinder_8 = fs::cylinderGeometry(1.0, 1.0, 1.0, 8, 1, false);
      unit_cylinder_6 = fs::cylinderGeometry(1.0, 1.0, 1.0, 6, 1, false);
      unit_cone_7 = fs::coneGeometry(1.0, 1.0, 7, 1, false);
      unit_sphere_12 = fs::sphereGeometry(1.0, 12, 8);
      unit_ico_0 = fs::icosahedronGeometry(1.0, 0);
      unit_torus_16 = fs::torusGeometry(1.0, 0.1, 8, 20);
    }
#endif
  }

  void addBox(const Vec3& center,
              const Vec3& half_extents,
              EntityId object_id,
              std::uint32_t layer_mask,
              MaterialSurfaceId material,
              double thickness_hint_m,
              std::uint32_t color_hex,
              const std::string& name,
              bool shiny_steel = false,
              bool transparent = false,
              double opacity = 1.0,
              bool visual = true) {
    spatial::appendBoxTriangles(
        tris, center, half_extents, object_id, layer_mask, material, thickness_hint_m);
#if SH_HAS_PROGRESSIVE_ENGINE
    if (visual && static_group != nullptr) {
      auto geo = fs::boxGeometry(
          half_extents.x * 2.0,
          half_extents.y * 2.0,
          half_extents.z * 2.0);
      fs::MaterialPtr mat;
      if (transparent) {
        mat = fs::basic({
            .color = fs::Color(color_hex),
            .transparent = true,
            .opacity = opacity,
            .side = fs::Side::Double,
            .depthWrite = false,
            .name = name,
        });
      } else if (shiny_steel) {
        mat = fs::phong({
            .color = fs::Color(color_hex),
            .specular = fs::Color(0xc4d0dcu),
            .shininess = 72.0,
            .name = name,
        });
      } else {
        mat = fs::lambert({
            .color = fs::Color(color_hex),
            .name = name,
        });
      }
      if (name.rfind("terrain_slab_", 0) == 0) {
        if (std::find(ground_natural_mats.begin(), ground_natural_mats.end(), mat) ==
            ground_natural_mats.end()) {
          ground_natural_mats.push_back(mat);
        }
      }
      auto mesh = fs::make<fs::Mesh>(geo, mat);
      mesh->name = name;
      mesh->position.set(center.x, center.y, center.z);
      mesh->castShadow = !transparent;
      mesh->receiveShadow = !transparent;
      mesh->userData["surface_id"] = static_cast<double>(static_cast<int>(material));
      static_group->add(mesh);
      ++spec.pe_static_mesh_count;
    }
#else
    (void)color_hex;
    (void)name;
    (void)shiny_steel;
    (void)transparent;
    (void)opacity;
    (void)visual;
#endif
  }

#if SH_HAS_PROGRESSIVE_ENGINE
  void addVisualBox(const Vec3& center,
                    const Vec3& half_extents,
                    const fs::MaterialPtr& mat,
                    const std::string& name,
                    double rot_y = 0.0,
                    double rot_x = 0.0,
                    double rot_z = 0.0,
                    bool shadow = true) {
    if (static_group == nullptr || !mat) {
      return;
    }
    auto geo = fs::boxGeometry(
        half_extents.x * 2.0,
        half_extents.y * 2.0,
        half_extents.z * 2.0);
    auto mesh = fs::make<fs::Mesh>(geo, mat);
    mesh->name = name;
    mesh->position.set(center.x, center.y, center.z);
    mesh->rotation.set(rot_x, rot_y, rot_z);
    mesh->castShadow = shadow;
    mesh->receiveShadow = shadow;
    static_group->add(mesh);
    ++spec.pe_static_mesh_count;
  }

  void addVisualCylinder(const Vec3& center,
                         double radius_top,
                         double radius_bottom,
                         double height,
                         const fs::MaterialPtr& mat,
                         const std::string& name,
                         int radial_segs = 8,
                         bool shadow = true) {
    if (static_group == nullptr || !mat) {
      return;
    }
    auto geo = (radial_segs <= 6) ? unit_cylinder_6 : unit_cylinder_8;
    if (!geo) {
      geo = fs::cylinderGeometry(1.0, 1.0, 1.0, radial_segs, 1, false);
    }
    auto mesh = fs::make<fs::Mesh>(geo, mat);
    mesh->name = name;
    mesh->position.set(center.x, center.y, center.z);
    const double sc_xz = std::max(0.01, (radius_top + radius_bottom) * 0.5);
    mesh->scale.set(sc_xz, std::max(0.01, height), sc_xz);
    mesh->castShadow = shadow;
    mesh->receiveShadow = shadow;
    static_group->add(mesh);
    ++spec.pe_static_mesh_count;
  }

  void addVisualSphere(const Vec3& center,
                       const Vec3& radii,
                       const fs::MaterialPtr& mat,
                       const std::string& name,
                       bool shadow = true) {
    if (static_group == nullptr || !mat) {
      return;
    }
    auto geo = unit_sphere_12 ? unit_sphere_12 : fs::sphereGeometry(1.0, 10, 6);
    auto mesh = fs::make<fs::Mesh>(geo, mat);
    mesh->name = name;
    mesh->position.set(center.x, center.y, center.z);
    mesh->scale.set(radii.x, radii.y, radii.z);
    mesh->castShadow = shadow;
    mesh->receiveShadow = shadow;
    static_group->add(mesh);
    ++spec.pe_static_mesh_count;
  }

  void addVisualCone(const Vec3& center,
                     double radius,
                     double height,
                     const fs::MaterialPtr& mat,
                     const std::string& name,
                     bool shadow = true) {
    if (static_group == nullptr || !mat) {
      return;
    }
    auto geo = unit_cone_7 ? unit_cone_7 : fs::coneGeometry(1.0, 1.0, 7, 1, false);
    auto mesh = fs::make<fs::Mesh>(geo, mat);
    mesh->name = name;
    mesh->position.set(center.x, center.y, center.z);
    mesh->scale.set(radius, height, radius);
    mesh->castShadow = shadow;
    mesh->receiveShadow = shadow;
    static_group->add(mesh);
    ++spec.pe_static_mesh_count;
  }

  void addRamp(const Vec3& start_center,
               const Vec3& end_center,
               double width,
               double slab_thickness,
               EntityId object_id,
               std::uint32_t layer_mask,
               MaterialSurfaceId material,
               std::uint32_t color_hex,
               const std::string& name) {
    const std::size_t before = tris.size();
    spatial::appendRampTriangles(
        tris, start_center, end_center, width, slab_thickness, object_id, layer_mask, material);
    if (static_group != nullptr && tris.size() > before) {
      auto geo = makeRampGeometry(start_center, end_center, width, slab_thickness);
      if (geo) {
        auto mat = fs::lambert({
            .color = fs::Color(color_hex),
            .name = name,
        });
        auto mesh = fs::make<fs::Mesh>(geo, mat);
        mesh->name = name;
        mesh->castShadow = true;
        mesh->receiveShadow = true;
        mesh->userData["surface_id"] = static_cast<double>(static_cast<int>(material));
        static_group->add(mesh);
        ++spec.pe_static_mesh_count;
      }
    }
  }
#endif

  void buildTerrainAndChasm() {
    constexpr double kWorldHalf = 120.0;
    constexpr double kChasmHalf = 26.0;
    constexpr double kRiftFloorY = -14.0;

    // 1) Four surface terrain slabs around the physical Rift Chasm cutout [-26, +26].
    // Top surface sits at Y = 0.0 (thickness 0.8 m, center Y = -0.4).
    const double slab_half = (kWorldHalf - kChasmHalf) * 0.5;  // 47.0 m
    const double slab_center = (kWorldHalf + kChasmHalf) * 0.5;  // 73.0 m
    addBox({0.0, -0.4, -slab_center}, {kWorldHalf, 0.4, slab_half},
           1001, kStaticWalk, MaterialSurfaceId::Generic, 0.8, 0x4e7d3c, "terrain_slab_north");
    addBox({0.0, -0.4, slab_center}, {kWorldHalf, 0.4, slab_half},
           1002, kStaticWalk, MaterialSurfaceId::Generic, 0.8, 0x557f40, "terrain_slab_south");
    addBox({-slab_center, -0.4, 0.0}, {slab_half, 0.4, kChasmHalf},
           1003, kStaticWalk, MaterialSurfaceId::Generic, 0.8, 0x4a7639, "terrain_slab_west");
    addBox({slab_center, -0.4, 0.0}, {slab_half, 0.4, kChasmHalf},
           1004, kStaticWalk, MaterialSurfaceId::Generic, 0.8, 0x4a7639, "terrain_slab_east");

    // Subtle raised biome ground accent pads (visual + thin BVH collision flush at Y = 0.0).
    struct PadDef {
      double x;
      double z;
      double half_x;
      double half_z;
      std::uint32_t hex;
      const char* name;
    };
    const PadDef pads[6] = {
        {62.0, 58.0, 24.0, 20.0, 0x3d4a24, "pad_acid_basin"},
        {-68.0, -52.0, 24.0, 20.0, 0x3f464f, "pad_electric_power"},
        {74.0, 6.0, 22.0, 18.0, 0x52565e, "pad_metallic_foundry"},
        {0.0, -82.0, 26.0, 20.0, 0x756956, "pad_stone_quarry"},
        {-76.0, 12.0, 22.0, 18.0, 0x4b3f66, "pad_arcane_campus"},
        {0.0, 88.0, 20.0, 15.0, 0x827a6b, "pad_village_cobble"},
    };
    for (std::size_t i = 0; i < 6u; ++i) {
      const PadDef& p = pads[i];
      // Thin visual pad placed at Y = 0.025 to avoid z-fighting with surface slab.
      addBox({p.x, -0.27, p.z}, {p.half_x, 0.30, p.half_z},
             1100 + static_cast<EntityId>(i), kStaticWalk, MaterialSurfaceId::Generic, 0.30,
             p.hex, p.name);
    }

#if SH_HAS_PROGRESSIVE_ENGINE
    // Natural ground slab materials were captured by name during buildTerrainAndChasm().
#endif

    // 2) Playable Physical Deep Rift Chasm (72x72 m abyss floor at Y = -14.0 m).
    constexpr double kAbyssHalf = 36.0;
    const Vec3 abyss_center{0.0, kRiftFloorY - 0.4, 0.0};
    addBox(abyss_center, {kAbyssHalf, 0.4, kAbyssHalf},
           1200, kStaticWalk, MaterialSurfaceId::Concrete, 0.8, 0x2b1c30, "rift_abyss_floor");

    // 4 stepped cliff walls bounding the chasm from Y = -14.0 up to Y = 0.0.
    // Inner faces sit at |coord| = 27.6 m (1.6 m under the surface slab overhang at +-26.0),
    // leaving the entire [-26, +26] cutout 100% physically open downward to Y = -14.0.
    const double wall_y = -7.3;
    const double wall_half_y = 6.6;  // spans Y in [-13.9, -0.7] overlapping slab (-0.8) and abyss floor (-14.0).
    const double wall_half_t = 0.8;
    const double wall_inner = 27.6;
    const double wall_center = wall_inner + wall_half_t;  // 28.4 m

    // South cliff wall (inner face Z = +27.6 -> 1.6 m clearance behind Extraction Lift portal at Z = 26.0).
    addBox({0.0, wall_y, wall_center}, {wall_center, wall_half_y, wall_half_t},
           1210, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_south");

    // North cliff wall with recessed North Boss Lair alcove (X in [-7.6, +7.6], recessed to Z = -33.8).
    addBox({-16.8, wall_y, -wall_center}, {9.2, wall_half_y, wall_half_t},
           1211, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_north_w");
    addBox({16.8, wall_y, -wall_center}, {9.2, wall_half_y, wall_half_t},
           1212, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_north_e");
    addBox({0.0, wall_y, -34.6}, {7.6, wall_half_y, wall_half_t},
           1213, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_north_back");
    addBox({-7.6, wall_y, -31.0}, {wall_half_t, wall_half_y, 2.7},
           1214, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_north_side_w");
    addBox({7.6, wall_y, -31.0}, {wall_half_t, wall_half_y, 2.7},
           1215, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_north_side_e");

    // West cliff wall with recessed West Boss Lair alcove (Z in [2.5, 13.5], recessed to X = -34.6).
    addBox({-wall_center, wall_y, 19.75}, {wall_half_t, wall_half_y, 6.25},
           1216, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_west_s");
    addBox({-wall_center, wall_y, -11.75}, {wall_half_t, wall_half_y, 14.25},
           1217, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_west_n");
    addBox({-34.6, wall_y, 8.0}, {wall_half_t, wall_half_y, 5.5},
           1218, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_west_back");
    addBox({-31.1, wall_y, 2.5}, {2.7, wall_half_y, wall_half_t},
           1219, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_west_side_s");
    addBox({-31.1, wall_y, 13.5}, {2.7, wall_half_y, wall_half_t},
           1220, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_west_side_n");

    // East cliff wall with recessed East Boss Lair alcove (Z in [2.5, 13.5], recessed to X = +34.6).
    addBox({wall_center, wall_y, 19.75}, {wall_half_t, wall_half_y, 6.25},
           1221, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_east_s");
    addBox({wall_center, wall_y, -11.75}, {wall_half_t, wall_half_y, 14.25},
           1222, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x3a2536, "rift_wall_east_n");
    addBox({34.6, wall_y, 8.0}, {wall_half_t, wall_half_y, 5.5},
           1223, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_east_back");
    addBox({31.1, wall_y, 2.5}, {2.7, wall_half_y, wall_half_t},
           1224, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_east_side_s");
    addBox({31.1, wall_y, 13.5}, {2.7, wall_half_y, wall_half_t},
           1225, kStaticSolid, MaterialSurfaceId::Concrete, 1.5, 0x341f30, "rift_alcove_east_side_n");

    // Rift Core Pillar at chasm center (0, -14, 0) + tactical basalt cover pillars on chasm floor.
    addBox({0.0, kRiftFloorY + 2.75, 0.0}, {1.6, 2.75, 1.6},
           1230, kStaticSolid, MaterialSurfaceId::Generic, 1.6, 0x521d44, "rift_core_pillar");

    struct CoverDef {
      double x;
      double z;
      double r;
      double h;
    };
    const CoverDef rift_pillars[8] = {
        {-9.0, -17.0, 1.0, 4.2},
        {9.0, -17.0, 1.0, 4.2},
        {-14.0, -2.0, 1.1, 4.8},
        {14.0, -2.0, 1.1, 4.8},
        {-10.0, 15.0, 1.0, 4.0},
        {10.0, 15.0, 1.0, 4.0},
        {-4.0, -7.0, 0.9, 3.6},
        {4.0, 6.0, 0.9, 3.6},
    };
    for (std::size_t i = 0; i < 8u; ++i) {
      const CoverDef& c = rift_pillars[i];
      addBox({c.x, kRiftFloorY + c.h * 0.5, c.z}, {c.r * 0.85, c.h * 0.5, c.r * 0.85},
             1240 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::Generic, 1.2,
             0x3c2942, "rift_cover_pillar_" + std::to_string(i));
    }

    // 2 walkable rock descent ramps connecting surface (Y = 0) and abyss floor (Y = -14).
    // Ramp 1: South-East wall, from South rim landing (-4, 0, 25.0) down East to (+24, -14, 25.0).
    addBox({-4.0, -0.15, 25.9}, {1.9, 0.15, 1.2},
           1260, kStaticWalk, MaterialSurfaceId::Generic, 0.3, 0x4f5742, "rift_ramp_se_top_landing");
    addRamp({-4.0, 0.0, 25.0}, {24.0, -14.0, 25.0}, 3.8, 0.35,
            1261, kStaticWalk, MaterialSurfaceId::Generic, 0x484a52, "rift_ramp_se");
    addBox({24.0, -14.15, 25.0}, {2.0, 0.15, 1.9},
           1262, kStaticWalk, MaterialSurfaceId::Generic, 0.3, 0x484a52, "rift_ramp_se_bottom_landing");

    // Ramp 2: North-West wall, from North rim landing (-24, 0, -25.0) down South to (-24, -14, +3.0).
    addBox({-24.0, -0.15, -25.9}, {1.9, 0.15, 1.2},
           1263, kStaticWalk, MaterialSurfaceId::Generic, 0.3, 0x4f5742, "rift_ramp_nw_top_landing");
    addRamp({-24.0, 0.0, -25.0}, {-24.0, -14.0, 3.0}, 3.8, 0.35,
            1264, kStaticWalk, MaterialSurfaceId::Generic, 0x484a52, "rift_ramp_nw");
    addBox({-24.0, -14.15, 3.0}, {1.9, 0.15, 2.0},
           1265, kStaticWalk, MaterialSurfaceId::Generic, 0.3, 0x484a52, "rift_ramp_nw_bottom_landing");

    // Rim landing platforms bridging the 2 Deep Rift Chasm cliff ladders (X = -27.6 / +27.6, Z = -8.0) to surface slabs.
    addBox({-26.25, -0.15, -8.0}, {1.35, 0.15, 1.15},
           1270, kStaticWalk, MaterialSurfaceId::Generic, 0.3, 0x4a4b54, "rift_ladder_west_rim_landing");
    addBox({26.25, -0.15, -8.0}, {1.35, 0.15, 1.15},
           1271, kStaticWalk, MaterialSurfaceId::Generic, 0.3, 0x4a4b54, "rift_ladder_east_rim_landing");

#if SH_HAS_PROGRESSIVE_ENGINE
    // Visual crystal veins, rift core obelisk, glowing veins, and rock buttresses for ladders.
    auto mat_rift_crystal = fs::basic({
        .color = fs::Color(0xff3b6e),
        .name = "rift_crimson_crystal",
    });
    auto mat_rift_violet = fs::basic({
        .color = fs::Color(0xc084fc),
        .name = "rift_violet_crystal",
    });
    auto mat_rift_rock = fs::lambert({
        .color = fs::Color(0x2f2138),
        .name = "rift_basalt_rock",
    });
    auto mat_vein_red = fs::lambert({
        .color = fs::Color(0x5c1028),
        .emissive = fs::Color(0xd81b4c),
        .emissiveIntensity = 1.15,
        .name = "rift_glowing_vein",
    });
    auto mat_vein_violet = fs::lambert({
        .color = fs::Color(0x3b1860),
        .emissive = fs::Color(0x9d4edd),
        .emissiveIntensity = 1.05,
        .name = "rift_vein_violet",
    });

    // Central Rift Core Pillar visuals: stepped obsidian spire + orbiting crystal shards.
    addVisualBox({0.0, kRiftFloorY + 2.6, 0.0}, {1.7, 2.6, 1.7}, mat_rift_rock, "rift_core_base");
    addVisualCylinder({0.0, kRiftFloorY + 6.1, 0.0}, 0.25, 1.3, 2.2, mat_rift_crystal,
                      "rift_core_spire", 6);
    addVisualSphere({0.0, kRiftFloorY + 5.4, 0.0}, {0.95, 0.95, 0.95}, mat_rift_crystal,
                    "rift_core_orb", false);
    addVisualSphere({0.0, kRiftFloorY + 5.4, 0.0}, {1.35, 0.45, 1.35}, mat_rift_violet,
                    "rift_core_ring", false);

    // Radiating crimson-violet crystal veins & floor energy strips across the 72x72 m abyss floor.
    const Vec3 vein_dirs[8] = {
        {1.0, 0.0, 0.0},   {-1.0, 0.0, 0.0},  {0.0, 0.0, 1.0},   {0.0, 0.0, -1.0},
        {0.707, 0.0, 0.707}, {-0.707, 0.0, 0.707}, {0.707, 0.0, -0.707}, {-0.707, 0.0, -0.707},
    };
    for (std::size_t i = 0; i < 8u; ++i) {
      const Vec3 dir = vein_dirs[i];
      const double len = (i < 4u) ? 26.0 : 18.0;
      const Vec3 center{dir.x * (2.5 + len * 0.5), kRiftFloorY + 0.06, dir.z * (2.5 + len * 0.5)};
      const double rot_y = std::atan2(dir.x, dir.z);
      const bool use_violet = (i % 2u == 1u);
      addVisualBox(center, {0.24, 0.05, len * 0.5},
                   use_violet ? mat_vein_violet : mat_vein_red,
                   "rift_vein_" + std::to_string(i), rot_y, 0.0, 0.0, false);
    }

    // Cluster crystals near the 3 boss alcoves and core.
    const Vec3 crystal_spots[6] = {
        {-5.5, kRiftFloorY + 1.2, -26.0},
        {5.5, kRiftFloorY + 1.5, -26.0},
        {-25.5, kRiftFloorY + 1.3, 5.2},
        {-25.5, kRiftFloorY + 1.1, 10.8},
        {25.5, kRiftFloorY + 1.4, 5.2},
        {25.5, kRiftFloorY + 1.2, 10.8},
    };
    for (std::size_t i = 0; i < 6u; ++i) {
      addVisualCone(crystal_spots[i], 0.55, 2.6,
                    (i % 2u == 0u) ? mat_rift_crystal : mat_rift_violet,
                    "rift_alcove_crystal_" + std::to_string(i));
    }

    // Visual rock buttresses behind the 2 chasm cliff ladders and alcove pillars.
    addVisualBox({-28.1, kRiftFloorY + 6.5, -8.0}, {0.6, 6.5, 1.1}, mat_rift_rock,
                 "rift_ladder_buttress_west");
    addVisualBox({28.1, kRiftFloorY + 6.5, -8.0}, {0.6, 6.5, 1.1}, mat_rift_rock,
                 "rift_ladder_buttress_east");
    addVisualBox({0.0, kRiftFloorY + 6.5, -34.5}, {4.5, 6.5, 0.6}, mat_rift_rock,
                 "rift_alcove_north_portal_arch");
    addVisualBox({-34.5, kRiftFloorY + 6.5, 8.0}, {0.6, 6.5, 3.2}, mat_rift_rock,
                 "rift_alcove_west_portal_arch");
    addVisualBox({34.5, kRiftFloorY + 6.5, 8.0}, {0.6, 6.5, 3.2}, mat_rift_rock,
                 "rift_alcove_east_portal_arch");
#endif

    // 3) Outer perimeter cliff/fence boundary at +-120 m.
    addBox({0.0, 3.0, 120.5}, {121.0, 3.0, 0.5},
           1280, kStaticSolid, MaterialSurfaceId::Concrete, 1.0, 0x3f4c42, "perimeter_cliff_south");
    addBox({0.0, 3.0, -120.5}, {121.0, 3.0, 0.5},
           1281, kStaticSolid, MaterialSurfaceId::Concrete, 1.0, 0x3f4c42, "perimeter_cliff_north");
    addBox({-120.5, 3.0, 0.0}, {0.5, 3.0, 121.0},
           1282, kStaticSolid, MaterialSurfaceId::Concrete, 1.0, 0x3f4c42, "perimeter_cliff_west");
    addBox({120.5, 3.0, 0.0}, {0.5, 3.0, 121.0},
           1283, kStaticSolid, MaterialSurfaceId::Concrete, 1.0, 0x3f4c42, "perimeter_cliff_east");
  }

  void buildOakridgeVillage() {
    // Oakridge Village Safe Hub centered at (0, 0, 88), player spawn (0, 0, 92.0).
    struct CabinDef {
      double x;
      double z;
      bool door_w;
    };
    const CabinDef cabins[4] = {
        {-14.0, 91.0, false},
        {14.0, 91.0, true},
        {-13.0, 78.0, false},
        {13.0, 78.0, true},
    };

    for (std::size_t i = 0; i < 4u; ++i) {
      const CabinDef& c = cabins[i];
      const EntityId base_id = 2000 + static_cast<EntityId>(i) * 40u;
      // Walls: 6.4 x 4.2 x 5.4 m with 2.0 m doorway on X face facing village center.
      const double h = 4.2;
      const double half_y = h * 0.5;
      // Back wall (-X if door on +X, else +X)
      const double back_x = c.door_w ? (c.x - 3.1) : (c.x + 3.1);
      addBox({back_x, half_y, c.z}, {0.2, half_y, 2.7},
             base_id + 1, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x8b6240,
             "cabin_" + std::to_string(i) + "_back");
      // Front wall split around 2.0 m doorway
      const double front_x = c.door_w ? (c.x + 3.1) : (c.x - 3.1);
      addBox({front_x, half_y, c.z - 1.85}, {0.2, half_y, 0.80},
             base_id + 2, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x9c7048,
             "cabin_" + std::to_string(i) + "_front_a");
      addBox({front_x, half_y, c.z + 1.85}, {0.2, half_y, 0.80},
             base_id + 3, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x9c7048,
             "cabin_" + std::to_string(i) + "_front_b");
      addBox({front_x, 3.65, c.z}, {0.2, 0.55, 1.05},
             base_id + 4, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x9c7048,
             "cabin_" + std::to_string(i) + "_lintel");
      // Side walls
      addBox({c.x, half_y, c.z - 2.7}, {3.1, half_y, 0.2},
             base_id + 5, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x8b6240,
             "cabin_" + std::to_string(i) + "_side_s");
      addBox({c.x, half_y, c.z + 2.7}, {3.1, half_y, 0.2},
             base_id + 6, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x8b6240,
             "cabin_" + std::to_string(i) + "_side_n");

#if SH_HAS_PROGRESSIVE_ENGINE
      auto roof_mat = fs::lambert({
          .color = fs::Color(0x8c3b2b),
          .name = "village_roof_" + std::to_string(i),
      });
      village_roof_mats.push_back(roof_mat);
      // Pitched roof: two slanted timber/terracotta roof slopes meeting at ridge Y = 6.1.
      addVisualBox({c.x - 1.85, 5.15, c.z}, {2.15, 0.16, 3.15}, roof_mat,
                   "cabin_" + std::to_string(i) + "_roof_w", 0.0, 0.0, -0.62);
      addVisualBox({c.x + 1.85, 5.15, c.z}, {2.15, 0.16, 3.15}, roof_mat,
                   "cabin_" + std::to_string(i) + "_roof_e", 0.0, 0.0, 0.62);
#endif
    }

    // Barn on North edge of village (0, 0, 71) facing North gate toward Meadows.
    addBox({-4.9, 2.3, 71.0}, {0.2, 2.3, 3.6},
           2200, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x7c4c30, "village_barn_west");
    addBox({4.9, 2.3, 71.0}, {0.2, 2.3, 3.6},
           2201, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x7c4c30, "village_barn_east");
    // South wall with 4 m doorway opening facing village center
    addBox({-3.4, 2.3, 74.5}, {1.5, 2.3, 0.2},
           2202, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x8d5836, "village_barn_south_w");
    addBox({3.4, 2.3, 74.5}, {1.5, 2.3, 0.2},
           2203, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x8d5836, "village_barn_south_e");
    addBox({0.0, 4.15, 74.5}, {1.9, 0.45, 0.2},
           2204, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x8d5836, "village_barn_south_lintel");
    // North wall with 4 m doorway opening toward Meadows
    addBox({-3.4, 2.3, 67.5}, {1.5, 2.3, 0.2},
           2205, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x7c4c30, "village_barn_north_w");
    addBox({3.4, 2.3, 67.5}, {1.5, 2.3, 0.2},
           2206, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x7c4c30, "village_barn_north_e");
    addBox({0.0, 4.15, 67.5}, {1.9, 0.45, 0.2},
           2207, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.4, 0x7c4c30, "village_barn_north_lintel");

#if SH_HAS_PROGRESSIVE_ENGINE
    auto barn_roof = fs::lambert({
        .color = fs::Color(0x7a3224),
        .name = "village_barn_roof",
    });
    village_roof_mats.push_back(barn_roof);
    addVisualBox({-2.8, 5.55, 71.0}, {3.2, 0.18, 4.2}, barn_roof, "village_barn_roof_w", 0.0, 0.0, -0.60);
    addVisualBox({2.8, 5.55, 71.0}, {3.2, 0.18, 4.2}, barn_roof, "village_barn_roof_e", 0.0, 0.0, 0.60);
#endif

    // Perimeter timber fence around village with wide North gate opening (X in [-5, +5]).
    // North fence line at Z = 74.5: West segment X in [-20, -5], East segment X in [+5, +20].
    addBox({-12.5, 0.6, 75.2}, {7.5, 0.6, 0.15},
           2300, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.3, 0x946a43, "village_fence_north_w");
    addBox({12.5, 0.6, 75.2}, {7.5, 0.6, 0.15},
           2301, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.3, 0x946a43, "village_fence_north_e");
    // West & East fences (Z in [75, 101]).
    addBox({-20.0, 0.6, 88.0}, {0.15, 0.6, 13.0},
           2302, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.3, 0x946a43, "village_fence_west");
    addBox({20.0, 0.6, 88.0}, {0.15, 0.6, 13.0},
           2303, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.3, 0x946a43, "village_fence_east");
    // South fence at Z = 101.0 (X in [-20, +20]).
    addBox({0.0, 0.6, 101.0}, {20.0, 0.6, 0.15},
           2304, kStaticSolid, MaterialSurfaceId::WoodTimber, 0.3, 0x946a43, "village_fence_south");

    // Central campfire pit + glowing embers at (0, 0, 88).
    addBox({0.0, 0.10, 88.0}, {1.25, 0.10, 1.25},
           2310, kStaticSolid, MaterialSurfaceId::Generic, 0.2, 0x3a3530, "village_campfire_pit");

    // Stone well at (-5.8, 0, 84.2).
    addBox({-5.8, 0.65, 84.2}, {0.95, 0.65, 0.95},
           2320, kStaticSolid, MaterialSurfaceId::Concrete, 0.5, 0x7a7d82, "village_well_base");

#if SH_HAS_PROGRESSIVE_ENGINE
    auto mat_stone = fs::lambert({.color = fs::Color(0x6f747c), .name = "village_stone"});
    auto mat_wood = fs::lambert({.color = fs::Color(0x6c482a), .name = "village_wood"});
    auto mat_ember = fs::basic({.color = fs::Color(0xff7b1a), .name = "village_campfire_embers"});
    auto mat_ash = fs::lambert({.color = fs::Color(0x282320), .name = "village_campfire_ash"});
    // Fire ring stones
    for (int i = 0; i < 8; ++i) {
      const double ang = (2.0 * kPi * static_cast<double>(i)) / 8.0;
      addVisualBox({std::cos(ang) * 1.35, 0.18, 88.0 + std::sin(ang) * 1.35},
                   {0.24, 0.18, 0.22}, mat_stone,
                   "campfire_stone_" + std::to_string(i), ang);
    }
    addVisualSphere({0.0, 0.22, 88.0}, {0.85, 0.28, 0.85}, mat_ash, "campfire_ash", false);
    addVisualCone({0.0, 0.85, 88.0}, 0.48, 1.35, mat_ember, "campfire_glow_flame", false);
    addVisualBox({0.0, 0.28, 88.0}, {0.55, 0.14, 0.16}, mat_wood, "campfire_log_a", 0.4, 0.0, 0.25);
    addVisualBox({0.0, 0.28, 88.0}, {0.55, 0.14, 0.16}, mat_wood, "campfire_log_b", -0.9, 0.0, -0.25);

    // Well posts + roof
    addVisualBox({-6.6, 1.35, 84.2}, {0.10, 1.35, 0.10}, mat_wood, "well_post_w");
    addVisualBox({-5.0, 1.35, 84.2}, {0.10, 1.35, 0.10}, mat_wood, "well_post_e");
    auto well_roof = fs::lambert({.color = fs::Color(0x6e3224), .name = "well_roof"});
    village_roof_mats.push_back(well_roof);
    addVisualBox({-5.8, 2.85, 84.2}, {1.15, 0.10, 1.25}, well_roof, "well_roof_slab", 0.0, 0.18, 0.0);
#endif
  }

  void buildNaturalOvergrowth() {
    struct TreeDef {
      double x;
      double z;
      double scale;
      bool is_pine;
    };
    const TreeDef trees[32] = {
        // Meadows
        {-8.0, 50.0, 1.0, false},   {9.5, 48.0, 1.05, false},
        {-10.5, 63.5, 0.95, false}, {12.5, 61.5, 1.0, false},
        // West Pine Forest
        {-42.0, 52.0, 1.15, true},  {-54.0, 50.0, 1.20, true},
        {-44.0, 66.0, 1.10, true},  {-56.0, 65.0, 1.05, true},
        {-38.0, 68.5, 1.0, true},   {-60.0, 42.0, 1.15, true},
        {-30.0, 48.0, 0.95, true},  {-50.0, 78.0, 1.10, true},
        // Lowland Wetlands
        {32.0, 62.0, 0.95, false},  {40.5, 73.5, 1.0, false},
        {29.0, 75.5, 0.90, false},  {44.5, 66.0, 0.95, false},
        // Deep Timber Ravine
        {38.0, -36.0, 1.15, true},  {48.0, -34.0, 1.20, true},
        {40.0, -52.0, 1.10, true},  {54.0, -46.0, 1.15, true},
        {44.0, -60.0, 1.05, true},  {56.0, -32.0, 1.10, false},
        {34.0, -44.0, 0.95, false}, {52.0, -62.0, 1.15, true},
        // Scattered perimeter natural pockets (clear of hubs, ramps, ziplines)
        {-34.0, -36.0, 1.05, true}, {-24.0, -68.0, 1.0, true},
        {28.0, -70.0, 1.05, false}, {-32.0, 88.0, 1.0, false},
        {34.0, 86.0, 0.95, false},  {-86.0, 42.0, 1.10, true},
        {20.0, -58.0, 0.95, false}, {-72.0, 74.0, 1.10, true},
    };

    struct BushDef {
      double x;
      double z;
      double r;
    };
    const BushDef bushes[12] = {
        {-6.0, 55.0, 1.15}, {7.0, 54.0, 1.25}, {-12.0, 57.0, 1.10}, {11.0, 56.0, 1.15},
        {34.0, 68.0, 1.20}, {41.0, 62.0, 1.10}, {36.0, -42.0, 1.20}, {46.0, -48.0, 1.15},
        {-48.0, 59.0, 1.25}, {-40.0, 61.0, 1.15}, {-30.0, 76.0, 1.20}, {26.0, 80.0, 1.15},
    };

    struct RockDef {
      double x;
      double z;
      double r;
    };
    const RockDef rocks[10] = {
        {-15.0, 44.0, 1.5}, {16.0, 42.0, 1.4}, {-62.0, 72.0, 1.8}, {48.0, 82.0, 1.6},
        {62.0, -24.0, 1.7}, {-44.0, -28.0, 1.9}, {-92.0, -24.0, 1.8}, {88.0, 32.0, 1.8},
        {-22.0, 104.0, 1.6}, {24.0, 104.0, 1.7},
    };

    const Vec3 log_centers[4] = {
        {42.0, 0.42, -42.0}, {50.0, 0.42, -52.0}, {-48.0, 0.42, 56.0}, {36.0, 0.42, 70.0}
    };

    // Headless-safe BVH colliders for all natural props.
    for (std::size_t i = 0; i < 32u; ++i) {
      const TreeDef& t = trees[i];
      const double trunk_h = (t.is_pine ? 3.8 : 3.2) * t.scale;
      const double trunk_r = (t.is_pine ? 0.34 : 0.38) * t.scale;
      addBox({t.x, trunk_h * 0.5, t.z}, {trunk_r, trunk_h * 0.5, trunk_r},
             3000 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::WoodTimber,
             trunk_r * 1.6, 0x54422e, "tree_trunk_bvh_" + std::to_string(i),
             false, false, 1.0, false);
    }
    for (std::size_t i = 0; i < 12u; ++i) {
      const BushDef& b = bushes[i];
      addBox({b.x, 0.6, b.z}, {b.r * 0.75, 0.6, b.r * 0.75},
             3200 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::Generic, 0.5,
             0x356f39, "stealth_bush_bvh_" + std::to_string(i), false, false, 1.0, false);
    }
    for (std::size_t i = 0; i < 10u; ++i) {
      const RockDef& r = rocks[i];
      addBox({r.x, r.r * 0.65, r.z}, {r.r * 0.85, r.r * 0.65, r.r * 0.85},
             3300 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::Generic,
             r.r * 1.5, 0x6d6b68, "natural_boulder_bvh_" + std::to_string(i),
             false, false, 1.0, false);
    }
    for (std::size_t i = 0; i < 4u; ++i) {
      const Vec3 p = log_centers[i];
      addBox(p, {1.8, 0.42, 0.45},
             3400 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::WoodTimber,
             0.9, 0x5a3d26, "fallen_log_bvh_" + std::to_string(i),
             false, false, 1.0, false);
    }

#if SH_HAS_PROGRESSIVE_ENGINE
    // Shared seasonal foliage/trunk materials (3 variants per family for natural palette richness).
    std::vector<fs::MaterialPtr> bark_mats;
    const std::uint32_t bark_hexes[2] = {0x5c4028u, 0x4b341f};
    for (std::size_t i = 0; i < 2u; ++i) {
      bark_mats.push_back(fs::lambert({
          .color = fs::Color(bark_hexes[i]),
          .name = "natural_tree_bark_" + std::to_string(i),
      }));
    }

    const std::uint32_t decid_init[3] = {0x4ea854u, 0x64be58u, 0x3c8f44u};
    const std::uint32_t pine_init[3] = {0x245c36u, 0x2d6e42u, 0x1e4f2d};
    for (std::size_t i = 0; i < 3u; ++i) {
      foliage_deciduous_mats.push_back(fs::lambert({
          .color = fs::Color(decid_init[i]),
          .name = "foliage_deciduous_" + std::to_string(i),
      }));
      foliage_pine_mats.push_back(fs::lambert({
          .color = fs::Color(pine_init[i]),
          .name = "foliage_pine_" + std::to_string(i),
      }));
    }

    for (std::size_t i = 0; i < 32u; ++i) {
      const TreeDef& t = trees[i];
      const double trunk_h = (t.is_pine ? 3.8 : 3.2) * t.scale;
      const double trunk_r = (t.is_pine ? 0.34 : 0.38) * t.scale;
      auto mat_bark = bark_mats[i % bark_mats.size()];
      auto mesh_trunk = fs::make<fs::Mesh>(unit_cylinder_8, mat_bark);
      mesh_trunk->name = "tree_trunk_" + std::to_string(i);
      mesh_trunk->position.set(t.x, trunk_h * 0.5, t.z);
      mesh_trunk->scale.set(trunk_r * 0.9, trunk_h, trunk_r * 0.9);
      mesh_trunk->castShadow = true;
      mesh_trunk->receiveShadow = true;
      static_group->add(mesh_trunk);
      ++spec.pe_static_mesh_count;

      if (t.is_pine) {
        auto mat_pine = foliage_pine_mats[i % foliage_pine_mats.size()];
        // 3 stacked tapered pine tiers
        const double tier_r[3] = {2.3 * t.scale, 1.8 * t.scale, 1.15 * t.scale};
        const double tier_h[3] = {2.3 * t.scale, 2.2 * t.scale, 2.0 * t.scale};
        const double tier_y[3] = {
            trunk_h + 0.5 * t.scale,
            trunk_h + 1.8 * t.scale,
            trunk_h + 3.1 * t.scale,
        };
        for (int tier = 0; tier < 3; ++tier) {
          auto mesh_cone = fs::make<fs::Mesh>(unit_cone_7, mat_pine);
          mesh_cone->name = "tree_pine_tier_" + std::to_string(i) + "_" + std::to_string(tier);
          mesh_cone->position.set(t.x, tier_y[tier], t.z);
          mesh_cone->scale.set(tier_r[tier], tier_h[tier], tier_r[tier]);
          mesh_cone->castShadow = true;
          mesh_cone->receiveShadow = true;
          static_group->add(mesh_cone);
          ++spec.pe_static_mesh_count;
        }
      } else {
        auto mat_decid = foliage_deciduous_mats[i % foliage_deciduous_mats.size()];
        // Stylized billowing deciduous crown: 3 overlapping icosahedron/sphere lobes
        const Vec3 lobe_off[3] = {
            {0.0, trunk_h + 1.7 * t.scale, 0.0},
            {-1.05 * t.scale, trunk_h + 1.15 * t.scale, 0.45 * t.scale},
            {0.95 * t.scale, trunk_h + 1.25 * t.scale, -0.55 * t.scale},
        };
        const double lobe_r[3] = {2.15 * t.scale, 1.65 * t.scale, 1.55 * t.scale};
        for (int lobe = 0; lobe < 3; ++lobe) {
          auto mesh_crown = fs::make<fs::Mesh>(unit_ico_0, mat_decid);
          mesh_crown->name = "tree_decid_crown_" + std::to_string(i) + "_" + std::to_string(lobe);
          mesh_crown->position.set(t.x + lobe_off[lobe].x,
                                   lobe_off[lobe].y,
                                   t.z + lobe_off[lobe].z);
          mesh_crown->scale.set(lobe_r[lobe], lobe_r[lobe] * 0.82, lobe_r[lobe]);
          mesh_crown->rotation.set(0.0, static_cast<double>(lobe) * 0.9 + i, 0.0);
          mesh_crown->castShadow = true;
          mesh_crown->receiveShadow = true;
          static_group->add(mesh_crown);
          ++spec.pe_static_mesh_count;
        }
      }
    }

    auto mat_bush = fs::lambert({.color = fs::Color(0x356f39), .name = "stealth_bush"});
    auto mat_bush_dark = fs::lambert({.color = fs::Color(0x2b5c32), .name = "stealth_bush_dark"});
    auto mat_boulder = fs::lambert({.color = fs::Color(0x6d6b68), .name = "natural_boulder"});
    auto mat_log = fs::lambert({.color = fs::Color(0x5a3d26), .name = "fallen_log"});

    for (std::size_t i = 0; i < 12u; ++i) {
      const BushDef& b = bushes[i];
      auto mesh = fs::make<fs::Mesh>(unit_ico_0, (i % 2u == 0u) ? mat_bush : mat_bush_dark);
      mesh->name = "stealth_bush_vis_" + std::to_string(i);
      mesh->position.set(b.x, 0.85, b.z);
      mesh->scale.set(b.r, b.r * 0.85, b.r);
      mesh->castShadow = true;
      mesh->receiveShadow = true;
      static_group->add(mesh);
      ++spec.pe_static_mesh_count;
    }

    for (std::size_t i = 0; i < 10u; ++i) {
      const RockDef& r = rocks[i];
      auto mesh = fs::make<fs::Mesh>(unit_ico_0, mat_boulder);
      mesh->name = "natural_boulder_" + std::to_string(i);
      mesh->position.set(r.x, r.r * 0.55, r.z);
      mesh->scale.set(r.r * 0.95, r.r * 0.72, r.r * 0.85);
      mesh->rotation.set(0.2 * i, 0.7 * i, 0.1 * i);
      mesh->castShadow = true;
      mesh->receiveShadow = true;
      static_group->add(mesh);
      ++spec.pe_static_mesh_count;
    }

    for (std::size_t i = 0; i < 4u; ++i) {
      const Vec3 p = log_centers[i];
      auto mesh = fs::make<fs::Mesh>(unit_cylinder_8, mat_log);
      mesh->name = "fallen_log_" + std::to_string(i);
      mesh->position.set(p.x, p.y, p.z);
      mesh->scale.set(0.42, 3.6, 0.42);
      mesh->rotation.set(0.0, 0.0, kHalfPi);
      mesh->castShadow = true;
      mesh->receiveShadow = true;
      static_group->add(mesh);
      ++spec.pe_static_mesh_count;
    }
#endif
  }

  void buildTechHubs() {
    // =========================================================================
    // Hub 1: Old Power Station (-68, 0, -52) [Electric]
    // =========================================================================
    // Substation building
    addBox({-75.0, 2.25, -56.0}, {4.2, 2.25, 3.2},
           4001, kStaticSolid, MaterialSurfaceId::Concrete, 0.6, 0x424a54, "power_substation_bldg");
    // 4 tall steel transmission pylons (H = 10 m)
    const Vec3 pylon_pos[4] = {
        {-58.0, 0.0, -46.0},
        {-72.0, 0.0, -58.0},
        {-64.0, 0.0, -64.0},
        {-80.0, 0.0, -48.0},
    };
    for (std::size_t i = 0; i < 4u; ++i) {
      const Vec3& p = pylon_pos[i];
      // Keep pylon base compact in BVH (0.45 m half) so players can fight between pylons.
      addBox({p.x, 5.0, p.z}, {0.45, 5.0, 0.45},
             4010 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::SteelRha,
             0.45, 0x5a6674, "power_pylon_bvh_" + std::to_string(i), true);
    }

    // 3 EMP Transformers matching biomes.empTransformers() order:
    // (-58, 0, -46), (-72, 0, -58), (-64, 0, -64)
    const Vec3 transformer_positions[3] = {
        {-58.0, 0.0, -46.0},
        {-72.0, 0.0, -58.0},
        {-64.0, 0.0, -64.0},
    };
    for (std::size_t i = 0; i < 3u; ++i) {
      const Vec3& p = transformer_positions[i];
      addBox({p.x, 0.85, p.z}, {0.85, 0.85, 0.85},
             4100 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::SteelRha,
             0.85, 0x4d5866, "emp_transformer_bvh_" + std::to_string(i), true);
    }

#if SH_HAS_PROGRESSIVE_ENGINE
    auto mat_power_wall = fs::lambert({.color = fs::Color(0x3b4350), .name = "power_wall"});
    auto mat_power_steel = fs::phong({
        .color = fs::Color(0x6c7a89),
        .specular = fs::Color(0xcfe4ff),
        .shininess = 68.0,
        .name = "power_pylon_steel",
    });
    auto mat_power_cyan = fs::basic({.color = fs::Color(0x38bdf8), .name = "power_cyan_glow"});
    auto mat_power_roof = fs::lambert({.color = fs::Color(0x2c343e), .name = "power_roof"});
    addVisualBox({-75.0, 2.25, -56.0}, {4.25, 2.25, 3.25}, mat_power_wall, "power_substation_vis");
    addVisualBox({-75.0, 4.65, -56.0}, {4.45, 0.22, 3.45}, mat_power_roof, "power_substation_roof");
    addVisualBox({-70.7, 2.1, -56.0}, {0.08, 0.35, 2.2}, mat_power_cyan, "power_substation_glow_band", 0.0, 0.0, 0.0, false);

    for (std::size_t i = 0; i < 4u; ++i) {
      const Vec3& p = pylon_pos[i];
      addVisualBox({p.x, 5.0, p.z}, {0.28, 5.0, 0.28}, mat_power_steel,
                   "pylon_mast_" + std::to_string(i));
      addVisualBox({p.x, 8.4, p.z}, {1.65, 0.10, 0.12}, mat_power_steel,
                   "pylon_arm_low_" + std::to_string(i));
      addVisualBox({p.x, 9.2, p.z}, {1.25, 0.10, 0.12}, mat_power_steel,
                   "pylon_arm_high_" + std::to_string(i), kHalfPi);
      addVisualSphere({p.x, 9.45, p.z}, {0.28, 0.28, 0.28}, mat_power_cyan,
                      "pylon_insulator_glow_" + std::to_string(i), false);
    }
    // Power Pole base accent pad ring
    addVisualBox({-68.0, 0.04, -52.0}, {10.5, 0.03, 8.5}, mat_power_roof, "power_yard_slab", 0.0, 0.0, 0.0, false);

    // Build 3 visual EMP transformer groups (order matches biomes.empTransformers()).
    for (std::size_t i = 0; i < 3u; ++i) {
      const Vec3 p = transformer_positions[i];
      auto grp = fs::make<fs::Group>();
      grp->name = "biome_emp_transformer_" + std::to_string(i);
      grp->position.set(p.x, p.y, p.z);

      auto mat_base = fs::phong({
          .color = fs::Color(0x45505e),
          .specular = fs::Color(0x9eb4cc),
          .shininess = 56.0,
          .name = "emp_base_" + std::to_string(i),
      });
      auto mat_fin = fs::lambert({
          .color = fs::Color(0x2d3642),
          .name = "emp_fins_" + std::to_string(i),
      });
      auto mat_glow = fs::basic({
          .color = fs::Color(0x38bdf8),
          .name = "emp_core_glow_" + std::to_string(i),
      });
      auto mat_coil_emissive = fs::lambert({
          .color = fs::Color(0x0e4b7a),
          .emissive = fs::Color(0x38bdf8),
          .emissiveIntensity = 1.2,
          .name = "emp_coil_glow_" + std::to_string(i),
      });

      auto base_mesh = fs::make<fs::Mesh>(fs::boxGeometry(1.7, 1.7, 1.7), mat_base);
      base_mesh->name = "emp_body";
      base_mesh->position.set(0.0, 0.85, 0.0);
      base_mesh->castShadow = true;
      base_mesh->receiveShadow = true;

      auto fin_mesh = fs::make<fs::Mesh>(fs::boxGeometry(1.95, 0.85, 1.15), mat_fin);
      fin_mesh->name = "emp_cooling_fins";
      fin_mesh->position.set(0.0, 0.95, 0.0);
      fin_mesh->castShadow = true;

      auto coil_mesh = fs::make<fs::Mesh>(unit_cylinder_8, mat_coil_emissive);
      coil_mesh->name = "emp_coil_glow";
      coil_mesh->position.set(0.0, 1.95, 0.0);
      coil_mesh->scale.set(0.42, 0.85, 0.42);
      coil_mesh->userData["is_emp_glow"] = 1.0;

      auto core_mesh = fs::make<fs::Mesh>(unit_sphere_12, mat_glow);
      core_mesh->name = "emp_core_orb";
      core_mesh->position.set(0.0, 2.45, 0.0);
      core_mesh->scale.set(0.36, 0.36, 0.36);
      core_mesh->userData["is_emp_glow"] = 1.0;

      grp->add(base_mesh, fin_mesh, coil_mesh, core_mesh);
      biome_visuals_root->add(grp);
      transformer_groups.push_back(grp);
    }
#endif

    // =========================================================================
    // Hub 2: Ironworks Foundry (+74, 0, +6) [Metallic]
    // =========================================================================
    // Foundry steel frame columns
    const Vec3 foundry_cols[4] = {
        {68.0, 0.0, 1.0}, {80.0, 0.0, 1.0}, {68.0, 0.0, 11.0}, {80.0, 0.0, 11.0}
    };
    for (std::size_t i = 0; i < 4u; ++i) {
      addBox({foundry_cols[i].x, 3.5, foundry_cols[i].z}, {0.35, 3.5, 0.35},
             4200 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::SteelRha,
             0.35, 0x6b7480, "foundry_col_" + std::to_string(i), true);
    }
    // Shipping containers (2)
    addBox({76.5, 1.3, 2.2}, {2.8, 1.3, 1.25},
           4210, kStaticSolid, MaterialSurfaceId::SteelRha, 0.25, 0x9e3b2c,
           "foundry_container_a", true);
    addBox({71.0, 1.3, 9.2}, {2.6, 1.3, 1.25},
           4211, kStaticSolid, MaterialSurfaceId::SteelRha, 0.25, 0x2f658c,
           "foundry_container_b", true);
    // Catwalk deck at Y = 3.8 m + access ramp
    addBox({76.5, 3.65, 8.5}, {5.5, 0.15, 2.0},
           4220, kStaticWalk, MaterialSurfaceId::SteelRha, 0.30, 0x627080, "foundry_catwalk_deck", true);
    addRamp({66.5, 0.0, 13.6}, {74.0, 3.8, 10.5}, 3.0, 0.28,
            4221, kStaticWalk, MaterialSurfaceId::SteelRha, 0x5c6a7a, "foundry_catwalk_ramp");
    // Catwalk railings
    addBox({76.5, 4.45, 10.45}, {5.5, 0.60, 0.10},
           4222, kStaticSolid, MaterialSurfaceId::SteelRha, 0.15, 0x8c98a8, "foundry_deck_rail_n", true);
    addBox({71.05, 4.45, 8.5}, {0.10, 0.60, 2.0},
           4223, kStaticSolid, MaterialSurfaceId::SteelRha, 0.15, 0x8c98a8, "foundry_deck_rail_w", true);
    // 2 Smokestacks
    const Vec3 stack_pos[2] = {{80.5, 0.0, 3.5}, {82.0, 0.0, 8.5}};
    for (std::size_t i = 0; i < 2u; ++i) {
      addBox({stack_pos[i].x, 6.0, stack_pos[i].z}, {1.1, 6.0, 1.1},
             4230 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::Concrete,
             2.2, 0x5a5250, "foundry_smokestack_" + std::to_string(i));
    }

#if SH_HAS_PROGRESSIVE_ENGINE
    auto mat_foundry_steel = fs::phong({
        .color = fs::Color(0x64707d),
        .specular = fs::Color(0xd0dae6),
        .shininess = 74.0,
        .name = "foundry_steel",
    });
    auto mat_foundry_roof = fs::lambert({.color = fs::Color(0x474f59), .name = "foundry_roof"});
    auto mat_container_red = fs::lambert({.color = fs::Color(0xa63c2c), .name = "foundry_container_red"});
    auto mat_container_blue = fs::lambert({.color = fs::Color(0x2f6894), .name = "foundry_container_blue"});
    auto mat_ember_ring = fs::basic({.color = fs::Color(0xff8224), .name = "foundry_ember_glow"});
    auto mat_brick_stack = fs::lambert({.color = fs::Color(0x695c58), .name = "foundry_smokestack_mat"});

    for (std::size_t i = 0; i < 4u; ++i) {
      addVisualBox({foundry_cols[i].x, 3.5, foundry_cols[i].z}, {0.28, 3.5, 0.28},
                   mat_foundry_steel, "foundry_col_vis_" + std::to_string(i));
    }
    addVisualBox({74.0, 7.2, 1.0}, {6.2, 0.20, 0.28}, mat_foundry_steel, "foundry_beam_n");
    addVisualBox({74.0, 7.2, 11.0}, {6.2, 0.20, 0.28}, mat_foundry_steel, "foundry_beam_s");
    addVisualBox({74.0, 7.5, 6.0}, {6.4, 0.18, 5.4}, mat_foundry_roof, "foundry_roof_canopy");
    addVisualBox({76.5, 1.3, 2.2}, {2.8, 1.3, 1.25}, mat_container_red, "foundry_container_a_vis");
    addVisualBox({71.0, 1.3, 9.2}, {2.6, 1.3, 1.25}, mat_container_blue, "foundry_container_b_vis");
    addVisualBox({76.5, 3.65, 8.5}, {5.55, 0.15, 2.05}, mat_foundry_steel, "foundry_catwalk_vis");
    for (std::size_t i = 0; i < 2u; ++i) {
      addVisualCylinder({stack_pos[i].x, 6.0, stack_pos[i].z}, 0.95, 1.15, 12.0,
                        mat_brick_stack, "foundry_smokestack_vis_" + std::to_string(i), 8);
      addVisualSphere({stack_pos[i].x, 12.15, stack_pos[i].z}, {0.85, 0.45, 0.85},
                      mat_ember_ring, "foundry_smokestack_glow_" + std::to_string(i), false);
    }
#endif

    // =========================================================================
    // Hub 3: Basalt Quarry (0, 0, -82) [Stone]
    // =========================================================================
    // Terraces:
    // - Ground floor Y = 0 at (0, 0, -82) kept open for quarry lair & mobs.
    // - West Terrace Y = 3.0: X in [-28, -12], Z in [-96, -78].
    // - East Terrace Y = 3.0: X in [+12, +28], Z in [-96, -78].
    // - North Upper Terrace Y = 6.0: X in [-20, +20], Z in [-107, -95].
    addBox({-20.0, 1.5, -87.0}, {8.0, 1.5, 9.0},
           4301, kStaticWalk, MaterialSurfaceId::Generic, 1.0, 0x6f6455, "quarry_terrace_west_3m");
    addBox({20.0, 1.5, -87.0}, {8.0, 1.5, 9.0},
           4302, kStaticWalk, MaterialSurfaceId::Generic, 1.0, 0x6f6455, "quarry_terrace_east_3m");
    addBox({0.0, 4.5, -101.0}, {20.0, 1.5, 6.0},
           4303, kStaticWalk, MaterialSurfaceId::Generic, 1.0, 0x7c705d, "quarry_terrace_north_6m");

    // Ramps connecting Ground -> West/East 3m terraces -> North 6m terrace.
    addRamp({-18.0, 0.0, -70.0}, {-18.0, 3.0, -78.0}, 3.6, 0.35,
            4310, kStaticWalk, MaterialSurfaceId::Generic, 0x7d715c, "quarry_ramp_west_0_to_3");
    addRamp({18.0, 0.0, -70.0}, {18.0, 3.0, -78.0}, 3.6, 0.35,
            4311, kStaticWalk, MaterialSurfaceId::Generic, 0x7d715c, "quarry_ramp_east_0_to_3");
    addRamp({-16.0, 3.0, -89.5}, {-16.0, 6.0, -95.0}, 3.4, 0.35,
            4312, kStaticWalk, MaterialSurfaceId::Generic, 0x8a7e67, "quarry_ramp_3_to_6");

    // Small top lip platforms for Quarry ladders so dismounting at Y = 3.0 lands cleanly.
    addBox({-16.0, 2.85, -77.65}, {1.3, 0.15, 0.65},
           4315, kStaticWalk, MaterialSurfaceId::Generic, 0.30, 0x7c705d, "quarry_ladder_west_lip");
    addBox({16.0, 2.85, -77.65}, {1.3, 0.15, 0.65},
           4316, kStaticWalk, MaterialSurfaceId::Generic, 0.30, 0x7c705d, "quarry_ladder_east_lip");

#if SH_HAS_PROGRESSIVE_ENGINE
    auto mat_basalt = fs::lambert({.color = fs::Color(0x6d6254), .name = "quarry_basalt"});
    auto mat_basalt_dark = fs::lambert({.color = fs::Color(0x534b42), .name = "quarry_basalt_dark"});
    auto mat_quarry_ochre = fs::lambert({.color = fs::Color(0x8d7d62), .name = "quarry_ochre"});
    addVisualBox({-20.0, 1.5, -87.0}, {8.0, 1.5, 9.0}, mat_basalt, "quarry_west_vis");
    addVisualBox({20.0, 1.5, -87.0}, {8.0, 1.5, 9.0}, mat_basalt, "quarry_east_vis");
    addVisualBox({0.0, 4.5, -101.0}, {20.0, 1.5, 6.0}, mat_basalt, "quarry_north_vis");

    // Hexagonal basalt stone columns lining terrace steps.
    struct HexColDef {
      double x;
      double y_base;
      double z;
      double h;
      double r;
    };
    const HexColDef hex_cols[12] = {
        {-12.5, 3.0, -79.5, 4.2, 1.15}, {-12.5, 3.0, -84.5, 5.4, 1.25},
        {-12.5, 3.0, -90.0, 4.6, 1.10}, {-23.5, 3.0, -91.0, 5.8, 1.30},
        {12.5, 3.0, -79.5, 4.4, 1.15},  {12.5, 3.0, -84.5, 5.2, 1.25},
        {12.5, 3.0, -90.0, 4.8, 1.10},  {23.5, 3.0, -91.0, 5.6, 1.30},
        {-12.0, 6.0, -97.5, 3.8, 1.05}, {-6.0, 6.0, -98.5, 4.6, 1.15},
        {6.0, 6.0, -98.5, 4.4, 1.15},   {12.0, 6.0, -97.5, 3.6, 1.05},
    };
    for (std::size_t i = 0; i < 12u; ++i) {
      const HexColDef& c = hex_cols[i];
      addVisualCylinder({c.x, c.y_base + c.h * 0.5, c.z}, c.r * 0.92, c.r, c.h,
                        (i % 2u == 0u) ? mat_basalt_dark : mat_quarry_ochre,
                        "quarry_hex_column_" + std::to_string(i), 6);
    }

    // Northern Mountain Range cradling the Basalt Quarry (carved directly into the mountainside).
    auto mat_mountain_rock = fs::lambert({.color = fs::Color(0x4b4744), .name = "mountain_range_rock"});
    auto mat_mountain_cap = fs::lambert({.color = fs::Color(0x7c766e), .name = "mountain_peak_cap"});
    village_roof_mats.push_back(mat_mountain_cap);
    struct PeakDef {
      double x;
      double z;
      double radius;
      double height;
    };
    const PeakDef ridge_peaks[7] = {
        {-68.0, -112.0, 26.0, 28.0},
        {-34.0, -114.0, 28.0, 34.0},
        {0.0, -116.0, 32.0, 40.0},
        {36.0, -114.0, 28.0, 35.0},
        {72.0, -110.0, 26.0, 29.0},
        {-108.0, -78.0, 24.0, 25.0},
        {108.0, -74.0, 24.0, 26.0},
    };
    for (std::size_t i = 0; i < 7u; ++i) {
      const PeakDef& pk = ridge_peaks[i];
      addVisualCone({pk.x, pk.height * 0.5, pk.z}, pk.radius, pk.height,
                    mat_mountain_rock, "mountain_ridge_peak_" + std::to_string(i), false);
      addVisualCone({pk.x, pk.height * 0.84, pk.z}, pk.radius * 0.34, pk.height * 0.34,
                    mat_mountain_cap, "mountain_ridge_cap_" + std::to_string(i), false);
    }
#endif

    // =========================================================================
    // Hub 4: University Campus (-76, 0, +12) [Arcane]
    // =========================================================================
    // 2 ruined academic halls
    addBox({-88.0, 2.6, 2.0}, {4.4, 2.6, 3.4},
           4401, kStaticSolid, MaterialSurfaceId::Concrete, 0.6, 0x4b3f62, "campus_hall_a");
    addBox({-88.0, 2.6, 22.0}, {4.4, 2.6, 3.4},
           4402, kStaticSolid, MaterialSurfaceId::Concrete, 0.6, 0x4b3f62, "campus_hall_b");

    // 3 floating arcane stone platforms in BVH:
    // Platform 1 top Y = 2.8, Platform 2 top Y = 5.2 (destination of CAMPUS PAD A!), Platform 3 top Y = 6.8.
    addBox({-76.0, 2.65, 10.0}, {2.8, 0.15, 2.8},
           4410, kStaticWalk, MaterialSurfaceId::Generic, 0.30, 0x6d5a96, "campus_float_plat_1_2p8");
    addBox({-84.0, 5.05, 18.0}, {3.2, 0.15, 3.2},
           4411, kStaticWalk, MaterialSurfaceId::Generic, 0.30, 0x6d5a96, "campus_float_plat_2_5p2");
    addBox({-79.0, 6.65, 12.0}, {2.6, 0.15, 2.6},
           4412, kStaticWalk, MaterialSurfaceId::Generic, 0.30, 0x7a66a6, "campus_float_plat_3_6p8");

    // 3 Arcane Portals matching biomes.arcanePortals() order:
    // 0: CAMPUS PAD A at (-64, 0, 6)
    // 1: CAMPUS FLOATING TERRACE B at (-84, 5.2, 18)
    // 2: RIFT EXTRACTION LIFT at (0, -14, 26)
#if SH_HAS_PROGRESSIVE_ENGINE
    auto mat_campus_stone = fs::lambert({.color = fs::Color(0x4b3f62), .name = "campus_stone"});
    auto mat_campus_trim = fs::lambert({.color = fs::Color(0x6e5c9c), .name = "campus_trim"});
    auto mat_campus_crystal = fs::basic({.color = fs::Color(0xc084fc), .name = "campus_crystal_glow"});
    auto mat_campus_cyan = fs::basic({.color = fs::Color(0x6ce4ff), .name = "campus_cyan_glow"});
    auto mat_campus_wall = fs::lambert({.color = fs::Color(0x564976), .name = "campus_wall"});

    // Ruined hall visuals with broken roof edges
    addVisualBox({-88.0, 2.6, 2.0}, {4.4, 2.6, 3.4}, mat_campus_wall, "campus_hall_a_vis");
    addVisualBox({-88.0, 5.45, 1.0}, {4.5, 0.22, 2.2}, mat_campus_stone, "campus_hall_a_roof_part");
    addVisualBox({-88.0, 2.6, 22.0}, {4.4, 2.6, 3.4}, mat_campus_wall, "campus_hall_b_vis");
    addVisualBox({-88.0, 5.45, 23.0}, {4.5, 0.22, 2.0}, mat_campus_stone, "campus_hall_b_roof_part");

    // Floating platform visuals + glowing rune underside crystals
    const Vec3 plat_pos[3] = {{-76.0, 2.65, 10.0}, {-84.0, 5.05, 18.0}, {-79.0, 6.65, 12.0}};
    const double plat_r[3] = {2.8, 3.2, 2.6};
    for (std::size_t i = 0; i < 3u; ++i) {
      addVisualCylinder({plat_pos[i].x, plat_pos[i].y, plat_pos[i].z}, plat_r[i], plat_r[i] * 0.88, 0.28,
                        mat_campus_trim, "campus_plat_" + std::to_string(i), 8);
      addVisualCone({plat_pos[i].x, plat_pos[i].y - 1.45, plat_pos[i].z}, plat_r[i] * 0.72, 2.5,
                    mat_campus_crystal, "campus_plat_crystal_" + std::to_string(i), false);
    }

    // Glowing crystal clusters around campus quad
    const Vec3 campus_crystals[5] = {
        {-70.0, 1.6, 14.0}, {-82.0, 1.8, 10.0}, {-72.0, 1.4, 4.0},
        {-80.0, 1.7, 26.0}, {-90.0, 2.0, 12.0},
    };
    for (std::size_t i = 0; i < 5u; ++i) {
      addVisualCone(campus_crystals[i], 0.75, 3.2,
                    (i % 2u == 0u) ? mat_campus_crystal : mat_campus_cyan,
                    "campus_crystal_" + std::to_string(i));
    }

    // 3 Arcane Portal groups (order matches biomes.arcanePortals()).
    const Vec3 portal_pos[3] = {
        {-64.0, 0.0, 6.0},
        {-84.0, 5.2, 18.0},
        {0.0, -14.0, 26.0},
    };
    const std::uint32_t portal_colors[3] = {0xc084fcu, 0x38bdf8u, 0xf43f5eu};
    for (std::size_t i = 0; i < 3u; ++i) {
      const Vec3& p = portal_pos[i];
      auto grp = fs::make<fs::Group>();
      grp->name = "biome_arcane_portal_" + std::to_string(i);
      grp->position.set(p.x, p.y, p.z);

      auto mat_ped = fs::lambert({
          .color = fs::Color(0x4a3f66),
          .name = "portal_pedestal_" + std::to_string(i),
      });
      auto mat_ring = fs::basic({
          .color = fs::Color(portal_colors[i]),
          .name = "portal_ring_glow_" + std::to_string(i),
      });
      auto mat_core = fs::basic({
          .color = fs::Color(portal_colors[i]),
          .transparent = true,
          .opacity = 0.62,
          .side = fs::Side::Double,
          .depthWrite = false,
          .name = "portal_core_disc_" + std::to_string(i),
      });

      auto ped = fs::make<fs::Mesh>(unit_cylinder_8, mat_ped);
      ped->name = "portal_pedestal";
      ped->position.set(0.0, 0.15, 0.0);
      ped->scale.set(2.2, 0.30, 2.2);
      ped->receiveShadow = true;

      auto ring_spinner = fs::make<fs::Group>();
      ring_spinner->name = "portal_ring_spinner";
      ring_spinner->position.set(0.0, 1.65, 0.0);

      auto outer_ring = fs::make<fs::Mesh>(unit_torus_16, mat_ring);
      outer_ring->name = "portal_ring_outer";
      outer_ring->scale.set(1.75, 1.75, 1.75);
      outer_ring->rotation.set(kHalfPi, 0.0, 0.0);
      outer_ring->userData["is_portal_glow"] = 1.0;

      auto inner_ring = fs::make<fs::Mesh>(unit_torus_16, mat_ring);
      inner_ring->name = "portal_ring_inner";
      inner_ring->scale.set(1.32, 1.32, 1.32);
      inner_ring->rotation.set(0.0, kHalfPi, 0.0);
      inner_ring->userData["is_portal_glow"] = 1.0;

      auto core_disc = fs::make<fs::Mesh>(unit_cylinder_8, mat_core);
      core_disc->name = "portal_core_disc";
      core_disc->scale.set(1.42, 0.06, 1.42);
      core_disc->userData["is_portal_glow"] = 1.0;

      auto core_light = fs::make<fs::Mesh>(unit_sphere_12, mat_ring);
      core_light->name = "portal_core_orb";
      core_light->scale.set(0.52, 0.52, 0.52);
      core_light->position.set(0.0, 1.65, 0.0);
      core_light->userData["is_portal_glow"] = 1.0;

      ring_spinner->add(outer_ring, inner_ring, core_disc);
      grp->add(ped, ring_spinner, core_light);
      biome_visuals_root->add(grp);
      portal_groups.push_back(grp);
    }
#endif

    // =========================================================================
    // Hub 5: Chemical Settling Basin (+62, 0, +58) [Acid]
    // =========================================================================
    // 2 concrete acid retention vats (low concrete walls in BVH around glowing green liquid).
    const Vec3 vat_centers[2] = {{56.0, 0.0, 59.0}, {68.0, 0.0, 62.0}};
    for (std::size_t i = 0; i < 2u; ++i) {
      const Vec3& c = vat_centers[i];
      // 4 concrete wall segments per vat (octangonal frame, height 1.4 m)
      addBox({c.x - 3.2, 0.7, c.z}, {0.35, 0.7, 3.2},
             4520 + static_cast<EntityId>(i) * 4u, kStaticSolid, MaterialSurfaceId::Concrete,
             0.6, 0x7e847c, "acid_vat_wall_w_" + std::to_string(i));
      addBox({c.x + 3.2, 0.7, c.z}, {0.35, 0.7, 3.2},
             4521 + static_cast<EntityId>(i) * 4u, kStaticSolid, MaterialSurfaceId::Concrete,
             0.6, 0x7e847c, "acid_vat_wall_e_" + std::to_string(i));
      addBox({c.x, 0.7, c.z - 3.2}, {3.2, 0.7, 0.35},
             4522 + static_cast<EntityId>(i) * 4u, kStaticSolid, MaterialSurfaceId::Concrete,
             0.6, 0x7e847c, "acid_vat_wall_n_" + std::to_string(i));
      addBox({c.x, 0.7, c.z + 3.2}, {3.2, 0.7, 0.35},
             4523 + static_cast<EntityId>(i) * 4u, kStaticSolid, MaterialSurfaceId::Concrete,
             0.6, 0x7e847c, "acid_vat_wall_s_" + std::to_string(i));
    }

    // 4 rusted chemical tanks
    const Vec3 tank_pos[4] = {
        {49.0, 0.0, 65.0}, {74.0, 0.0, 53.0}, {52.0, 0.0, 48.5}, {75.0, 0.0, 67.5}
    };
    for (std::size_t i = 0; i < 4u; ++i) {
      const double h = 4.6 + static_cast<double>(i % 2u) * 1.0;
      addBox({tank_pos[i].x, h * 0.5, tank_pos[i].z}, {1.25, h * 0.5, 1.25},
             4550 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::SteelRha,
             2.5, 0x854a34, "acid_rust_tank_bvh_" + std::to_string(i), true);
    }

    // 4 giant SporePod mushrooms matching biomes.sporePods() order:
    // (56, 0, 52), (66, 0, 54), (60, 0, 66), (70, 0, 62)
    const Vec3 spore_positions[4] = {
        {56.0, 0.0, 52.0},
        {66.0, 0.0, 54.0},
        {60.0, 0.0, 66.0},
        {70.0, 0.0, 62.0},
    };
    for (std::size_t i = 0; i < 4u; ++i) {
      const Vec3& p = spore_positions[i];
      addBox({p.x, 0.9, p.z}, {0.75, 0.9, 0.75},
             4580 + static_cast<EntityId>(i), kStaticSolid, MaterialSurfaceId::Generic,
             1.0, 0x4f7a2c, "spore_pod_bvh_" + std::to_string(i));
    }

#if SH_HAS_PROGRESSIVE_ENGINE
    auto mat_vat_concrete = fs::lambert({.color = fs::Color(0x787e76), .name = "acid_vat_concrete"});
    auto mat_acid_glow = fs::basic({.color = fs::Color(0x84ff24), .name = "acid_liquid_glow"});
    auto mat_rust_tank = fs::phong({
        .color = fs::Color(0x8f4c34),
        .specular = fs::Color(0xc88a68),
        .shininess = 34.0,
        .name = "acid_rust_tank_metal",
    });

    for (std::size_t i = 0; i < 2u; ++i) {
      const Vec3& c = vat_centers[i];
      // Concrete vat rim (open cylinder) + glowing neon-green acid surface disc
      addVisualCylinder({c.x, 0.7, c.z}, 3.55, 3.55, 1.4, mat_vat_concrete,
                        "acid_vat_rim_" + std::to_string(i), 8);
      addVisualCylinder({c.x, 1.44, c.z}, 2.9, 2.9, 0.10, mat_acid_glow,
                        "acid_vat_liquid_" + std::to_string(i), 8, false);
    }
    for (std::size_t i = 0; i < 4u; ++i) {
      const double h = 4.6 + static_cast<double>(i % 2u) * 1.0;
      addVisualCylinder({tank_pos[i].x, h * 0.5, tank_pos[i].z}, 1.2, 1.25, h,
                        mat_rust_tank, "acid_rust_tank_vis_" + std::to_string(i), 8);
      addVisualSphere({tank_pos[i].x, h + 0.18, tank_pos[i].z}, {1.24, 0.35, 1.24},
                      mat_rust_tank, "acid_rust_tank_cap_" + std::to_string(i));
    }

    // Build 4 visual SporePod groups (order matches biomes.sporePods()).
    for (std::size_t i = 0; i < 4u; ++i) {
      const Vec3& p = spore_positions[i];
      auto grp = fs::make<fs::Group>();
      grp->name = "biome_spore_pod_" + std::to_string(i);
      grp->position.set(p.x, p.y, p.z);

      auto mat_stalk = fs::lambert({
          .color = fs::Color(0x5c7b38),
          .name = "spore_stalk_" + std::to_string(i),
      });
      auto mat_cap = fs::lambert({
          .color = fs::Color(0x7ec23c),
          .emissive = fs::Color(0x4ea81c),
          .emissiveIntensity = 0.75,
          .name = "spore_cap_" + std::to_string(i),
      });
      auto mat_sac = fs::basic({
          .color = fs::Color(0xc2ff4d),
          .name = "spore_sac_glow_" + std::to_string(i),
      });

      auto stalk = fs::make<fs::Mesh>(unit_cylinder_8, mat_stalk);
      stalk->name = "spore_stalk";
      stalk->position.set(0.0, 0.95, 0.0);
      stalk->scale.set(0.42, 1.9, 0.42);
      stalk->castShadow = true;

      auto cap = fs::make<fs::Mesh>(unit_sphere_12, mat_cap);
      cap->name = "spore_cap";
      cap->position.set(0.0, 2.15, 0.0);
      cap->scale.set(1.35, 0.85, 1.35);
      cap->castShadow = true;
      cap->userData["is_spore_glow"] = 1.0;

      auto sac_a = fs::make<fs::Mesh>(unit_sphere_12, mat_sac);
      sac_a->name = "spore_sac_a";
      sac_a->position.set(0.65, 1.85, 0.35);
      sac_a->scale.set(0.34, 0.34, 0.34);
      sac_a->userData["is_spore_glow"] = 1.0;

      auto sac_b = fs::make<fs::Mesh>(unit_sphere_12, mat_sac);
      sac_b->name = "spore_sac_b";
      sac_b->position.set(-0.58, 1.95, -0.42);
      sac_b->scale.set(0.30, 0.30, 0.30);
      sac_b->userData["is_spore_glow"] = 1.0;

      grp->add(stalk, cap, sac_a, sac_b);
      biome_visuals_root->add(grp);
      spore_pod_groups.push_back(grp);
    }
#endif
  }

  void finalizeVisuals() {
#if SH_HAS_PROGRESSIVE_ENGINE
    if (pe_scene != nullptr) {
      BiomeWorldVisuals& vis = pe_scene->biome_visuals;
      vis.root = biome_visuals_root;
      vis.ground_natural_mats = std::move(ground_natural_mats);
      vis.foliage_deciduous_mats = std::move(foliage_deciduous_mats);
      vis.foliage_pine_mats = std::move(foliage_pine_mats);
      vis.village_roof_mats = std::move(village_roof_mats);
      vis.transformer_groups = std::move(transformer_groups);
      vis.portal_groups = std::move(portal_groups);
      vis.spore_pod_groups = std::move(spore_pod_groups);
      vis.applySeasonPalette(gameplay::SeasonKind::Spring);
    }
#endif
  }
};

#if SH_HAS_PROGRESSIVE_ENGINE
void collectGlowMaterials(const fs::Object3D& obj,
                          const std::string& user_key,
                          std::vector<fs::MaterialPtr>& out) {
  if (obj.isMesh()) {
    const auto* mesh = dynamic_cast<const fs::Mesh*>(&obj);
    if (mesh != nullptr && mesh->material &&
        mesh->userData.find(user_key) != mesh->userData.end()) {
      if (std::find(out.begin(), out.end(), mesh->material) == out.end()) {
        out.push_back(mesh->material);
      }
    }
  }
  for (const auto& child : obj.children) {
    if (child) {
      collectGlowMaterials(*child, user_key, out);
    }
  }
}
#endif

}  // namespace

#if SH_HAS_PROGRESSIVE_ENGINE

// ---------------------------------------------------------------------------
// BiomeWorldVisuals
// ---------------------------------------------------------------------------

void BiomeWorldVisuals::clear() {
  ground_natural_mats.clear();
  foliage_deciduous_mats.clear();
  foliage_pine_mats.clear();
  village_roof_mats.clear();
  transformer_groups.clear();
  portal_groups.clear();
  spore_pod_groups.clear();
  active_arcs_.clear();
  arc_seed_ = 1u;
  if (root) {
    root->removeFromParent();
    root.reset();
  }
  applied_season = gameplay::SeasonKind::Spring;
  season_initialized = false;
}

void BiomeWorldVisuals::applySeasonPalette(gameplay::SeasonKind season) {
  applied_season = season;
  season_initialized = true;

  static constexpr std::uint32_t kSpringGround[3] = {0x4c8a40u, 0x5c9e4c, 0x3f7b38};
  static constexpr std::uint32_t kSummerGround[3] = {0x628f36u, 0x74a13e, 0x507c2c};
  static constexpr std::uint32_t kAutumnGround[3] = {0x8a6b36u, 0x9b7b3f, 0x75592c};
  static constexpr std::uint32_t kWinterGround[3] = {0xdbe6f0u, 0xc9d8e6, 0xe6eff7};

  static constexpr std::uint32_t kSpringDecid[3] = {0x4ea854u, 0x64be58, 0x3c8f44};
  static constexpr std::uint32_t kSummerDecid[3] = {0x2c8038u, 0x3c9642, 0x236b2f};
  static constexpr std::uint32_t kAutumnDecid[3] = {0xd96b1fu, 0xe08a24, 0xb8431c};
  static constexpr std::uint32_t kWinterDecid[3] = {0x9ab8bc, 0xaecad0, 0x87a6ac};

  static constexpr std::uint32_t kSpringPine[3] = {0x245c36u, 0x2d6e42, 0x1e4f2d};
  static constexpr std::uint32_t kSummerPine[3] = {0x1b4e2cu, 0x245e36, 0x163f24};
  static constexpr std::uint32_t kAutumnPine[3] = {0x3b5431u, 0x445e36, 0x2f4427};
  static constexpr std::uint32_t kWinterPine[3] = {0x4b6e66u, 0x5c8278, 0x3a5952};

  static constexpr std::uint32_t kSpringRoof[2] = {0x8c3b2bu, 0x7a3224};
  static constexpr std::uint32_t kSummerRoof[2] = {0x9e432eu, 0x883424};
  static constexpr std::uint32_t kAutumnRoof[2] = {0x7c3e2au, 0x6a3322};
  static constexpr std::uint32_t kWinterRoof[2] = {0x594e52u, 0x4c4145};

  const std::uint32_t* g_pal = kSpringGround;
  const std::uint32_t* d_pal = kSpringDecid;
  const std::uint32_t* p_pal = kSpringPine;
  const std::uint32_t* r_pal = kSpringRoof;

  switch (season) {
    case gameplay::SeasonKind::Spring:
      g_pal = kSpringGround;
      d_pal = kSpringDecid;
      p_pal = kSpringPine;
      r_pal = kSpringRoof;
      break;
    case gameplay::SeasonKind::Summer:
      g_pal = kSummerGround;
      d_pal = kSummerDecid;
      p_pal = kSummerPine;
      r_pal = kSummerRoof;
      break;
    case gameplay::SeasonKind::Autumn:
      g_pal = kAutumnGround;
      d_pal = kAutumnDecid;
      p_pal = kAutumnPine;
      r_pal = kAutumnRoof;
      break;
    case gameplay::SeasonKind::Winter:
      g_pal = kWinterGround;
      d_pal = kWinterDecid;
      p_pal = kWinterPine;
      r_pal = kWinterRoof;
      break;
  }

  applyPaletteVector(ground_natural_mats, g_pal, 3u);
  applyPaletteVector(foliage_deciduous_mats, d_pal, 3u);
  applyPaletteVector(foliage_pine_mats, p_pal, 3u);
  applyPaletteVector(village_roof_mats, r_pal, 2u);
}

void BiomeWorldVisuals::sync(const gameplay::BiomeWorldSystem& biomes,
                             const gameplay::BiomeTickOutput& tick,
                             double elapsed_s,
                             double dt_s) {
  const double safe_elapsed = std::isfinite(elapsed_s) ? elapsed_s : 0.0;
  const double dt = std::isfinite(dt_s) ? std::clamp(dt_s, 0.0, 0.2) : 0.0;

  if (!season_initialized || applied_season != biomes.season()) {
    applySeasonPalette(biomes.season());
  }

  // 1) Interactive EMP Transformers: dim & spark when overloaded, pulse when healthy.
  const auto& transformers = biomes.empTransformers();
  for (std::size_t i = 0; i < transformer_groups.size() && i < transformers.size(); ++i) {
    GroupPtr grp = transformer_groups[i];
    if (!grp) {
      continue;
    }
    const gameplay::EmpTransformer& tr = transformers[i];
    const double flicker =
        0.5 + 0.5 * std::sin(safe_elapsed * 26.0 + static_cast<double>(i) * 2.1);
    grp->userData["overloaded"] = tr.overloaded ? 1.0 : 0.0;
    grp->userData["hp_ratio"] =
        (tr.max_hp > 0.0f) ? std::clamp(static_cast<double>(tr.hp / tr.max_hp), 0.0, 1.0) : 0.0;

    if (tr.overloaded) {
      grp->scale.set(0.92, 0.86 + 0.04 * flicker, 0.92);
      grp->rotation.set(0.0, static_cast<double>(i) * 0.4, 0.06 * std::sin(safe_elapsed * 35.0));
    } else {
      grp->scale.set(1.0, 1.0, 1.0);
      grp->rotation.set(0.0, static_cast<double>(i) * 0.4, 0.0);
    }

    std::vector<fs::MaterialPtr> glow_mats;
    collectGlowMaterials(*grp, "is_emp_glow", glow_mats);
    for (const fs::MaterialPtr& mat : glow_mats) {
      if (!mat) {
        continue;
      }
      if (tr.overloaded) {
        mat->color.setHex(blendHex(0x3a1f1f, 0xf59e0b, flicker * 0.35));
        mat->emissive.setHex(0x401a0a);
        mat->emissiveIntensity = 0.20 + 0.30 * flicker;
        mat->opacity = 0.55;
      } else {
        const double pulse = 0.72 + 0.28 * std::sin(safe_elapsed * 4.2 + static_cast<double>(i));
        mat->color.setHex(0x38bdf8);
        mat->emissive.setHex(0x38bdf8);
        mat->emissiveIntensity = 1.15 * pulse;
        mat->opacity = 1.0;
      }
    }
  }

  // 2) Arcane Portals: spin outer/inner torus rings & pulse portal glow.
  const auto& portals = biomes.arcanePortals();
  for (std::size_t i = 0; i < portal_groups.size() && i < portals.size(); ++i) {
    GroupPtr grp = portal_groups[i];
    if (!grp) {
      continue;
    }
    const gameplay::ArcanePortal& p = portals[i];
    const bool cooling = p.cooldown_s > 0.0;
    const double pulse = 0.5 + 0.5 * std::sin(safe_elapsed * 3.8 + static_cast<double>(i) * 1.3);
    grp->userData["cooldown_s"] = p.cooldown_s;

    for (const auto& child : grp->children) {
      if (!child) {
        continue;
      }
      if (child->name == "portal_ring_spinner") {
        child->rotation.set(0.0, safe_elapsed * (1.75 + static_cast<double>(i) * 0.25), 0.0);
        for (const auto& sub : child->children) {
          if (!sub) {
            continue;
          }
          if (sub->name == "portal_ring_inner") {
            sub->rotation.set(0.35 * std::sin(safe_elapsed * 2.0 + i),
                              kHalfPi,
                              safe_elapsed * 2.6);
          } else if (sub->name == "portal_ring_outer") {
            sub->rotation.set(kHalfPi, 0.0, -safe_elapsed * 1.4);
          }
        }
      } else if (child->name == "portal_core_orb") {
        const double orb_scale = cooling ? 0.34 : (0.46 + 0.14 * pulse);
        child->scale.set(orb_scale, orb_scale, orb_scale);
        const double bob = 0.12 * std::sin(safe_elapsed * 2.8 + static_cast<double>(i));
        child->position.set(0.0, 1.65 + bob, 0.0);
      }
    }

    std::vector<fs::MaterialPtr> glow_mats;
    collectGlowMaterials(*grp, "is_portal_glow", glow_mats);
    for (const fs::MaterialPtr& mat : glow_mats) {
      if (!mat) {
        continue;
      }
      mat->color.setHex(p.color_hex);
      mat->emissive.setHex(p.color_hex);
      mat->emissiveIntensity = cooling ? 0.45 : (1.05 + 0.65 * pulse);
      mat->opacity = cooling ? 0.24 : (0.50 + 0.28 * pulse);
    }
  }

  // 3) Spore Pods: shrink & dim burst pods until regrown.
  const auto& pods = biomes.sporePods();
  for (std::size_t i = 0; i < spore_pod_groups.size() && i < pods.size(); ++i) {
    GroupPtr grp = spore_pod_groups[i];
    if (!grp) {
      continue;
    }
    const gameplay::SporePod& pod = pods[i];
    const double wobble = 0.5 + 0.5 * std::sin(safe_elapsed * 6.0 + static_cast<double>(i) * 1.7);
    grp->userData["burst"] = pod.burst ? 1.0 : 0.0;
    grp->userData["regrow_remaining_s"] = pod.regrow_remaining_s;

    if (pod.burst) {
      grp->scale.set(0.24, 0.14, 0.24);
    } else if (pod.hp < pod.max_hp * 0.55f) {
      const double dmg_pulse = 1.0 + 0.06 * wobble;
      grp->scale.set(dmg_pulse, 1.0 - 0.03 * wobble, dmg_pulse);
    } else {
      const double breathe = 1.0 + 0.03 * wobble;
      grp->scale.set(breathe, 1.0, breathe);
    }

    std::vector<fs::MaterialPtr> glow_mats;
    collectGlowMaterials(*grp, "is_spore_glow", glow_mats);
    for (const fs::MaterialPtr& mat : glow_mats) {
      if (!mat) {
        continue;
      }
      if (pod.burst) {
        mat->emissive.setHex(0x2c3318);
        mat->emissiveIntensity = 0.18;
        mat->opacity = 0.35;
      } else {
        mat->emissive.setHex(0x5fd624);
        mat->emissiveIntensity = 0.85 + 0.40 * wobble;
        mat->opacity = 1.0;
      }
    }
  }

  // 4) Pooled world energy arcs (Power Plant pylon lightning + Rift energy veins + EMP sparks).
  for (const gameplay::BiomeWorldArcEvent& ev : tick.ambient_arcs) {
    const double dur = (std::isfinite(ev.duration_s) && ev.duration_s > 0.05)
                           ? ev.duration_s
                           : 0.35;
    const bool is_pylon = (ev.start.y > 6.0 && ev.end.y > 6.0 &&
                           ev.start.x < -40.0 && ev.start.z < -30.0);
    active_arcs_.push_back(ActiveArc{ev.start, ev.end, ev.color_hex, dur, dur, is_pylon});
  }
  if (active_arcs_.size() > 64u) {
    active_arcs_.erase(active_arcs_.begin(),
                       active_arcs_.begin() + static_cast<std::ptrdiff_t>(active_arcs_.size() - 64u));
  }

  if (dt > 0.0) {
    for (ActiveArc& arc : active_arcs_) {
      arc.remaining_s -= dt;
    }
    active_arcs_.erase(
        std::remove_if(active_arcs_.begin(),
                       active_arcs_.end(),
                       [](const ActiveArc& a) { return a.remaining_s <= 0.0; }),
        active_arcs_.end());
  }

  if (world_arc_pool.isInitialized()) {
    world_arc_pool.beginFrame();
    for (const ActiveArc& arc : active_arcs_) {
      fs::vfx::BeamArcDesc desc{};
      desc.start.set(arc.start.x, arc.start.y, arc.start.z);
      desc.end.set(arc.end.x, arc.end.y, arc.end.z);
      desc.color_hex = arc.color_hex;
      desc.jitter_m = arc.pylon_lightning ? 0.42 : 0.14;
      desc.segments = arc.pylon_lightning ? 9 : 6;
      desc.seed = ++arc_seed_;
      world_arc_pool.pushArc(desc);
    }
    // Emit local crackle arcs around any overloaded EMP transformer.
    for (std::size_t i = 0; i < transformer_groups.size() && i < transformers.size(); ++i) {
      const gameplay::EmpTransformer& tr = transformers[i];
      if (!tr.overloaded) {
        continue;
      }
      const std::uint32_t h = hashHex(arc_seed_ + static_cast<std::uint32_t>(i * 17u + 3u));
      const double ang = static_cast<double>(h & 0xFFFFu) * (2.0 * kPi / 65536.0);
      const double off_r = 0.65 + 0.25 * std::sin(safe_elapsed * 31.0 + static_cast<double>(i));
      fs::vfx::BeamArcDesc spark{};
      spark.start.set(tr.position.x, tr.position.y + 2.45, tr.position.z);
      spark.end.set(tr.position.x + std::cos(ang) * off_r,
                    tr.position.y + 0.95,
                    tr.position.z + std::sin(ang) * off_r);
      spark.color_hex = 0xf59e0b;
      spark.jitter_m = 0.26;
      spark.segments = 5;
      spark.seed = ++arc_seed_;
      world_arc_pool.pushArc(spark);
    }
    world_arc_pool.commit();
  }

  if (root) {
    root->updateMatrixWorld(true);
  }
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

// ---------------------------------------------------------------------------
// buildBiomeWorldArena
// ---------------------------------------------------------------------------

ArenaGeometrySpec buildBiomeWorldArena(spatial::Bvh3D& bvh,
                                       ShooterPeScene* out_scene,
                                       gameplay::BiomeWorldSystem* out_biomes,
                                       gameplay::VerticalTraversalSystem* out_vertical) {
  BiomeArenaBuilder builder(out_scene);

  // 1) Terrain slabs around the Rift cutout, physical Deep Rift Chasm, and outer perimeter.
  builder.buildTerrainAndChasm();

  // 2) Oakridge Village Safe Hub.
  builder.buildOakridgeVillage();

  // 3) Natural overgrowth (~60% of map: trees, stealth bushes, boulders, logs).
  builder.buildNaturalOvergrowth();

  // 4) 5 Anomalous Tech Hubs + interactive props.
  builder.buildTechHubs();

  // 5) Apply default Spring palette and transfer visual bindings into ShooterPeScene.
  builder.finalizeVisuals();

  // 6) Initialize gameplay geography & vertical traversal rig if requested.
  if (out_biomes != nullptr) {
    out_biomes->initDefaultWorldLayout();
  }

  if (out_vertical != nullptr) {
    out_vertical->clear();
    // 2 climbable Deep Rift Chasm cliff ladders (Y = -14.0 -> Y = 0.0, flush against cliff faces at +-27.6).
    out_vertical->addLadder({-27.6, -14.0, -8.0}, 14.0, kHalfPi, "RIFT WEST CLIFF LADDER");
    out_vertical->addLadder({27.6, -14.0, -8.0}, 14.0, -kHalfPi, "RIFT EAST CLIFF LADDER");
    // 2 ziplines descending from Rift surface rim (Y = 1.6) onto Deep Rift Abyss floor (Y = -11.6 -> rider -13.28).
    out_vertical->addZipline({0.0, 1.6, 26.2}, {0.0, -11.6, 10.0}, 13.5, 0.55,
                             "RIFT SOUTH ABYSS ZIPLINE");
    out_vertical->addZipline({12.0, 1.6, -26.2}, {12.0, -11.6, -12.0}, 13.5, 0.55,
                             "RIFT NORTH ABYSS ZIPLINE");
    // 2 Quarry cliff ladders (Y = 0.0 -> Y = 3.0) + 1 Quarry zipline (Y = 8.0 -> Y = 2.2).
    out_vertical->addLadder({-16.0, 0.0, -77.5}, 3.0, 0.0, "QUARRY WEST CLIFF LADDER");
    out_vertical->addLadder({16.0, 0.0, -77.5}, 3.0, 0.0, "QUARRY EAST CLIFF LADDER");
    out_vertical->addZipline({0.0, 8.0, -98.0}, {0.0, 2.2, -62.0}, 12.0, 0.50,
                             "QUARRY CANYON ZIPLINE");
  }

  // 7) Upload triangle set into BVH.
  builder.spec.bvh_triangle_count = builder.tris.size();
  bvh.build(std::move(builder.tris));

#if SH_HAS_PROGRESSIVE_ENGINE
  if (out_scene != nullptr && out_scene->scene) {
    out_scene->mob_renderer.init(out_scene->scene);
    out_scene->hero_renderer.init(out_scene->scene);
    out_scene->scene->updateMatrixWorld(true);
  }
#endif

  return builder.spec;
}

}  // namespace shooter
