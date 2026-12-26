// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "net/sim_loopback.hpp"
#include "platform/plat.h"
#ifndef __EMSCRIPTEN__
#include "platform/native/native.h"
#endif
#endif

namespace shooter {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct ArenaBuilder {
  std::vector<spatial::Triangle> tris;
#if SH_HAS_PROGRESSIVE_ENGINE
  ShooterPeScene* pe_scene = nullptr;
  ScenePtr scene;
  GroupPtr static_group;
#endif
  ArenaGeometrySpec spec{};

#if SH_HAS_PROGRESSIVE_ENGINE
  explicit ArenaBuilder(ShooterPeScene* out_scene) : pe_scene(out_scene) {
    if (pe_scene != nullptr) {
      pe_scene->scene = fs::make<fs::Scene>();
      pe_scene->scene->name = "shooter_multi_story_range";
      pe_scene->scene->background = fs::Color(0x6D8294);
      pe_scene->scene->fog = std::make_shared<fs::Fog>(fs::Color(0x52616D), 35.0, 130.0);

      auto hemi = fs::hemisphereLight(fs::Color(0xdbe8ff), fs::Color(0x2b3340), 0.85);
      hemi->name = "range_hemisphere_light";
      auto sun = fs::directionalLight(fs::Color(0xfff5e6), 1.20);
      sun->position.set(35.0, 55.0, 25.0);
      sun->castShadow = true;
      sun->name = "range_sun_light";
      pe_scene->scene->add(hemi, sun);

      static_group = fs::make<fs::Group>();
      static_group->name = "arena_static_geometry";
      pe_scene->scene->add(static_group);

      pe_scene->dynamic_group = fs::make<fs::Group>();
      pe_scene->dynamic_group->name = "dynamic_entities";
      pe_scene->scene->add(pe_scene->dynamic_group);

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
      pe_scene->biome_visuals.clear();
      pe_scene->biome_atmosphere_initialized = false;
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

      // Debug hitbox wireframe segments (live server capsules + rewound ghosts)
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

      pe_scene->camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
      pe_scene->camera->rotation.order(fs::Euler::YXZ);
      pe_scene->camera->position.set(
          spec.player_spawn_pos.x,
          spec.player_spawn_pos.y + 1.62,
          spec.player_spawn_pos.z);
      pe_scene->camera->rotation.set(0.0, 0.0, 0.0);
      pe_scene->camera->updateProjectionMatrix();
      pe_scene->camera->updateMatrixWorld(true);

      pe_scene->vfx.clear();
      pe_scene->vfx.attachToScene(*pe_scene->scene);

      // Step 16: dedicated mob / lair / projectile / beam / shockwave renderer.
      pe_scene->mob_renderer.init(pe_scene->scene);
      pe_scene->hero_renderer.init(pe_scene->scene);
    }
  }
#else
  explicit ArenaBuilder(void* out_scene) {
    (void)out_scene;
    (void)spec;
  }
#endif

  void addBox(const Vec3& center,
              const Vec3& half_extents,
              EntityId object_id,
              std::uint32_t layer_mask,
              MaterialSurfaceId material,
              double thickness_hint_m,
              std::uint32_t color_hex,
              const std::string& name,
              bool transparent_glass = false,
              bool shiny_steel = false) {
    spatial::appendBoxTriangles(
        tris, center, half_extents, object_id, layer_mask, material, thickness_hint_m);
#if SH_HAS_PROGRESSIVE_ENGINE
    if (static_group != nullptr) {
      auto geo = fs::boxGeometry(
          half_extents.x * 2.0,
          half_extents.y * 2.0,
          half_extents.z * 2.0);
      fs::MaterialPtr mat;
      if (transparent_glass) {
        mat = fs::lambert({
            .color = fs::Color(color_hex),
            .transparent = true,
            .opacity = 0.34,
            .side = fs::Side::Double,
            .depthWrite = false,
            .name = name,
        });
      } else if (shiny_steel) {
        mat = fs::phong({
            .color = fs::Color(color_hex),
            .specular = fs::Color(0xcccccc),
            .shininess = 80.0,
            .name = name,
        });
      } else {
        mat = fs::lambert({
            .color = fs::Color(color_hex),
            .name = name,
        });
      }
      auto mesh = fs::make<fs::Mesh>(geo, mat);
      mesh->name = name;
      mesh->position.set(center.x, center.y, center.z);
      mesh->castShadow = !transparent_glass;
      mesh->receiveShadow = !transparent_glass;
      mesh->userData["surface_id"] = static_cast<double>(static_cast<int>(material));
      if (auto uv_attr = geo->uv()) {
        const double scale_u = std::max(1.0, std::round((half_extents.x * 2.0 + half_extents.z * 2.0) / 5.0));
        const double scale_v = std::max(1.0, std::round((half_extents.z * 2.0 + half_extents.y * 2.0) / 5.0));
        for (std::size_t k = 0; k < uv_attr->count(); ++k) {
          uv_attr->setXY(k, uv_attr->getX(k) * scale_u, uv_attr->getY(k) * scale_v);
        }
      }
      static_group->add(mesh);
      ++spec.pe_static_mesh_count;
    }
#else
    (void)color_hex;
    (void)name;
    (void)transparent_glass;
    (void)shiny_steel;
#endif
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
    const std::size_t tri_start = tris.size();
    spatial::appendRampTriangles(
        tris, start_center, end_center, width, slab_thickness, object_id, layer_mask, material);
#if SH_HAS_PROGRESSIVE_ENGINE
    if (static_group != nullptr && tris.size() > tri_start) {
      std::vector<float> positions;
      std::vector<float> uvs;
      positions.reserve((tris.size() - tri_start) * 9u);
      uvs.reserve((tris.size() - tri_start) * 6u);
      for (std::size_t i = tri_start; i < tris.size(); ++i) {
        const auto& t = tris[i];
        const Vec3 verts[3] = {t.v0, t.v1, t.v2};
        for (int vi = 0; vi < 3; ++vi) {
          const Vec3& p = verts[vi];
          positions.push_back(static_cast<float>(p.x));
          positions.push_back(static_cast<float>(p.y));
          positions.push_back(static_cast<float>(p.z));
          uvs.push_back(static_cast<float>(p.x * 0.25 + p.z * 0.25));
          uvs.push_back(static_cast<float>(p.y * 0.25 + p.z * 0.25));
        }
      }
      auto geo = fs::make<fs::BufferGeometry>();
      geo->setAttribute("position", fs::attr(std::move(positions), 3));
      geo->setAttribute("uv", fs::attr(std::move(uvs), 2));
      geo->computeVertexNormals();
      geo->computeBoundingBox();
      geo->computeBoundingSphere();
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
#else
    (void)tri_start;
    (void)color_hex;
    (void)name;
#endif
  }

  void addVisualStrip(const Vec3& center,
                      const Vec3& half_extents,
                      std::uint32_t color_hex,
                      const std::string& name) {
#if SH_HAS_PROGRESSIVE_ENGINE
    if (static_group != nullptr) {
      auto geo = fs::boxGeometry(
          half_extents.x * 2.0,
          half_extents.y * 2.0,
          half_extents.z * 2.0);
      auto mat = fs::basic({
          .color = fs::Color(color_hex),
          .name = name,
      });
      auto mesh = fs::make<fs::Mesh>(geo, mat);
      mesh->name = name;
      mesh->position.set(center.x, center.y, center.z);
      static_group->add(mesh);
      ++spec.pe_static_mesh_count;
    }
#else
    (void)center;
    (void)half_extents;
    (void)color_hex;
    (void)name;
#endif
  }
};

#if SH_HAS_PROGRESSIVE_ENGINE
void setDynamicGeometryAttributes(fs::BufferGeometry& geom,
                                  std::vector<float>&& positions,
                                  std::vector<float>* colors) {
  auto pos_attr = fs::attr(std::move(positions), 3);
  pos_attr->setDynamic();
  geom.setAttribute("position", std::move(pos_attr));
  if (colors != nullptr) {
    auto col_attr = fs::attr(std::move(*colors), 3);
    col_attr->setDynamic();
    geom.setAttribute("color", std::move(col_attr));
  }
  geom.boundingBox.reset();
  geom.boundingSphere.reset();
  geom.invalidateLayout();
}

void appendWireSegment(std::vector<float>& pos,
                       std::vector<float>& col,
                       const Vec3& a,
                       const Vec3& b,
                       float r,
                       float g,
                       float bl) {
  pos.push_back(static_cast<float>(a.x));
  pos.push_back(static_cast<float>(a.y));
  pos.push_back(static_cast<float>(a.z));
  pos.push_back(static_cast<float>(b.x));
  pos.push_back(static_cast<float>(b.y));
  pos.push_back(static_cast<float>(b.z));

  col.push_back(r);
  col.push_back(g);
  col.push_back(bl);
  col.push_back(r);
  col.push_back(g);
  col.push_back(bl);
}

void appendCapsuleWireframe(std::vector<float>& pos,
                            std::vector<float>& col,
                            const Capsule3& cap,
                            float r,
                            float g,
                            float bl) {
  appendWireSegment(pos, col, cap.a, cap.b, r, g, bl);

  constexpr int kRingSegs = 6;
  const double rad = std::max(0.01, cap.radius);

  Vec3 ring_a_xz[kRingSegs];
  Vec3 ring_b_xz[kRingSegs];
  Vec3 ring_mid_xy[kRingSegs];
  for (int i = 0; i < kRingSegs; ++i) {
    const double ang = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(kRingSegs);
    const double ca = std::cos(ang) * rad;
    const double sa = std::sin(ang) * rad;
    const Vec3 off_xz{ca, 0.0, sa};
    ring_a_xz[i] = cap.a + off_xz;
    ring_b_xz[i] = cap.b + off_xz;
    ring_mid_xy[i] = cap.a + Vec3{ca, sa, 0.0};
  }

  for (int i = 0; i < kRingSegs; ++i) {
    const int j = (i + 1) % kRingSegs;
    // Rings at both endpoints (XZ plane)
    appendWireSegment(pos, col, ring_a_xz[i], ring_a_xz[j], r, g, bl);
    appendWireSegment(pos, col, ring_b_xz[i], ring_b_xz[j], r, g, bl);
    // Vertical ring at A (XY plane)
    appendWireSegment(pos, col, ring_mid_xy[i], ring_mid_xy[j], r, g, bl);
  }
  // Four longitudinal ribs connecting endpoint rings
  const int rib_indices[4] = {0, 2, 3, 5};
  for (int idx : rib_indices) {
    appendWireSegment(pos, col, ring_a_xz[idx], ring_b_xz[idx], r, g, bl);
  }
}

void appendWeightedBox(std::vector<float>& pos,
                       std::vector<float>& norm,
                       std::vector<float>& col,
                       std::vector<float>& skin_idx,
                       std::vector<float>& skin_w,
                       const Vec3& center,
                       const Vec3& half,
                       int bone_a,
                       int bone_b,
                       double base_blend_b,
                       float cr,
                       float cg,
                       float cb,
                       bool blend_top_to_torso = false) {
  struct FaceDef {
    double nx, ny, nz;
    double ux, uy, uz;
    double vx, vy, vz;
  };
  const FaceDef faces[6] = {
      {1, 0, 0, 0, 0, -1, 0, 1, 0},
      {-1, 0, 0, 0, 0, 1, 0, 1, 0},
      {0, 1, 0, 1, 0, 0, 0, 0, -1},
      {0, -1, 0, 1, 0, 0, 0, 0, 1},
      {0, 0, 1, 1, 0, 0, 0, 1, 0},
      {0, 0, -1, -1, 0, 0, 0, 1, 0},
  };

  for (const FaceDef& f : faces) {
    const Vec3 n{f.nx, f.ny, f.nz};
    const Vec3 u{f.ux * half.x, f.uy * half.y, f.uz * half.z};
    const Vec3 v{f.vx * half.x, f.vy * half.y, f.vz * half.z};
    const Vec3 w{n.x * half.x, n.y * half.y, n.z * half.z};
    const Vec3 c0 = center - u - v + w;
    const Vec3 c1 = center + u - v + w;
    const Vec3 c2 = center + u + v + w;
    const Vec3 c3 = center - u + v + w;
    const Vec3 corners[6] = {c0, c1, c2, c0, c2, c3};

    for (const Vec3& p : corners) {
      pos.push_back(static_cast<float>(p.x));
      pos.push_back(static_cast<float>(p.y));
      pos.push_back(static_cast<float>(p.z));
      norm.push_back(static_cast<float>(n.x));
      norm.push_back(static_cast<float>(n.y));
      norm.push_back(static_cast<float>(n.z));
      col.push_back(cr);
      col.push_back(cg);
      col.push_back(cb);

      double wb = base_blend_b;
      if (blend_top_to_torso) {
        const double t = std::clamp((p.y - center.y) / std::max(1e-4, half.y), 0.0, 1.0);
        wb = base_blend_b * t;
      }
      const double wa = 1.0 - wb;
      skin_idx.push_back(static_cast<float>(bone_a));
      skin_idx.push_back(static_cast<float>(wb > 1e-4 ? bone_b : 0));
      skin_idx.push_back(0.0f);
      skin_idx.push_back(0.0f);
      skin_w.push_back(static_cast<float>(wa));
      skin_w.push_back(static_cast<float>(wb));
      skin_w.push_back(0.0f);
      skin_w.push_back(0.0f);
    }
  }
}

fs::GeometryPtr createHumanoidSkinnedGeometry() {
  std::vector<float> pos;
  std::vector<float> norm;
  std::vector<float> col;
  std::vector<float> skin_idx;
  std::vector<float> skin_w;
  pos.reserve(7u * 36u * 3u);
  norm.reserve(7u * 36u * 3u);
  col.reserve(7u * 36u * 3u);
  skin_idx.reserve(7u * 36u * 4u);
  skin_w.reserve(7u * 36u * 4u);

  // Bone 0 = Pelvis (lower body + legs), Bone 1 = Torso, Bone 2 = Head, Bone 3 = RightArm.
  // Legs (bone 0).
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {-0.095, 0.44, 0.0}, {0.070, 0.38, 0.080}, 0, 1, 0.0,
                    0.74f, 0.78f, 0.84f);
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {0.095, 0.44, 0.0}, {0.070, 0.38, 0.080}, 0, 1, 0.0,
                    0.74f, 0.78f, 0.84f);
  // Pelvis/hips (bone 0).
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {0.0, 0.92, 0.0}, {0.185, 0.13, 0.125}, 0, 1, 0.0,
                    0.84f, 0.88f, 0.93f);
  // Torso / armor vest (bone 1, lower edge blends toward pelvis).
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {0.0, 1.26, 0.0}, {0.21, 0.24, 0.13}, 1, 0, 0.45,
                    0.96f, 0.98f, 1.0f, true);
  // Left arm (bone 1).
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {-0.30, 1.28, 0.0}, {0.065, 0.25, 0.075}, 1, 0, 0.0,
                    0.78f, 0.82f, 0.88f);
  // Right arm (bone 3, shoulder blends to torso bone 1).
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {0.30, 1.32, -0.04}, {0.065, 0.25, 0.075}, 3, 1, 0.5,
                    0.86f, 0.90f, 0.95f, true);
  // Head (bone 2).
  appendWeightedBox(pos, norm, col, skin_idx, skin_w,
                    {0.0, 1.65, 0.0}, {0.115, 0.13, 0.115}, 2, 1, 0.0,
                    0.92f, 0.94f, 0.97f);

  auto geo = fs::make<fs::BufferGeometry>();
  geo->name = "skinned_humanoid_target_geometry";
  geo->setAttribute("position", fs::attr(std::move(pos), 3));
  geo->setAttribute("normal", fs::attr(std::move(norm), 3));
  geo->setAttribute("color", fs::attr(std::move(col), 3));
  geo->setAttribute("skinIndex", fs::attr(std::move(skin_idx), 4));
  geo->setAttribute("skinWeight", fs::attr(std::move(skin_w), 4));
  geo->computeBoundingBox();
  geo->computeBoundingSphere();
  return geo;
}

fs::AnimationClip createWalkSwayClip() {
  fs::AnimationClip clip{};
  clip.name = "target_walk_sway_loop";
  clip.duration = 0.8;
  clip.tracks.reserve(3u);

  auto makeRotZTrack = [](const std::string& node, double a0, double a1) {
    fs::AnimationTrack tr{};
    tr.targetNodeName = node;
    tr.path = fs::AnimPath::Rotation;
    tr.interpolation = fs::AnimInterpolation::Linear;
    tr.times = {0.0f, 0.8f};
    tr.values = {
        0.0f, 0.0f, static_cast<float>(std::sin(a0 * 0.5)), static_cast<float>(std::cos(a0 * 0.5)),
        0.0f, 0.0f, static_cast<float>(std::sin(a1 * 0.5)), static_cast<float>(std::cos(a1 * 0.5)),
    };
    return tr;
  };
  auto makeRotXTrack = [](const std::string& node, double a0, double a1) {
    fs::AnimationTrack tr{};
    tr.targetNodeName = node;
    tr.path = fs::AnimPath::Rotation;
    tr.interpolation = fs::AnimInterpolation::Linear;
    tr.times = {0.0f, 0.8f};
    tr.values = {
        static_cast<float>(std::sin(a0 * 0.5)), 0.0f, 0.0f, static_cast<float>(std::cos(a0 * 0.5)),
        static_cast<float>(std::sin(a1 * 0.5)), 0.0f, 0.0f, static_cast<float>(std::cos(a1 * 0.5)),
    };
    return tr;
  };
  auto makeTransYTrack = [](const std::string& node, double base_y, double dy0, double dy1) {
    fs::AnimationTrack tr{};
    tr.targetNodeName = node;
    tr.path = fs::AnimPath::Translation;
    tr.interpolation = fs::AnimInterpolation::Linear;
    tr.times = {0.0f, 0.8f};
    tr.values = {
        0.0f, static_cast<float>(base_y + dy0), 0.0f,
        0.0f, static_cast<float>(base_y + dy1), 0.0f,
    };
    return tr;
  };

  clip.tracks.push_back(makeTransYTrack("Pelvis", 0.95, 0.0, 0.035));
  clip.tracks.push_back(makeRotZTrack("Pelvis", 0.075, -0.075));
  clip.tracks.push_back(makeRotXTrack("Torso", -0.055, 0.055));
  return clip;
}

fs::SkinnedMeshPtr createSkinnedHumanoidRig(const fs::GeometryPtr& geometry,
                                           fs::Group& parent_group,
                                           std::size_t index,
                                           SkinnedTargetRig& out_rig) {
  auto root = fs::make<fs::Group>();
  root->name = "skinned_target_root_" + std::to_string(index);

  auto pelvis = fs::make<fs::Group>();
  pelvis->name = "Pelvis";
  pelvis->position.set(0.0, 0.95, 0.0);

  auto torso = fs::make<fs::Group>();
  torso->name = "Torso";
  torso->position.set(0.0, 0.30, 0.0);

  auto head = fs::make<fs::Group>();
  head->name = "Head";
  head->position.set(0.0, 0.42, 0.0);

  auto right_arm = fs::make<fs::Group>();
  right_arm->name = "RightArm";
  right_arm->position.set(0.30, 0.18, -0.05);

  torso->add(head, right_arm);
  pelvis->add(torso);
  root->add(pelvis);
  parent_group.add(root);
  root->updateMatrixWorld(true);

  auto skeleton = fs::make<fs::Skeleton>();
  std::vector<fs::ObjectPtr> bones = {pelvis, torso, head, right_arm};
  skeleton->bones = bones;
  skeleton->calculateInverses();

  auto material = fs::lambert({
      .color = fs::Color(0x3fb950),
      .vertexColors = true,
      .name = "skinned_target_humanoid",
  });
  auto skinned = fs::make<fs::SkinnedMesh>(geometry, material);
  skinned->name = "target_bot_skinned_" + std::to_string(index);
  skinned->castShadow = true;
  skinned->receiveShadow = true;
  skinned->frustumCulled = false;
  skinned->bind(skeleton, nullptr);
  parent_group.add(skinned);
  skeleton->update();

  out_rig.root_group = root;
  out_rig.skinned_mesh = skinned;
  out_rig.skeleton = skeleton;
  out_rig.bones = std::move(bones);
  out_rig.mixer.setNodes(out_rig.bones);
  out_rig.mixer.addLayer(createWalkSwayClip(), 1.0, true);
  out_rig.last_health = 100.0;
  out_rig.flinch_timer_s = 0.0;
  out_rig.flinch_strength = 0.0;
  out_rig.anim_time_s = 0.0;

  return skinned;
}
#endif

}  // namespace

#if SH_HAS_PROGRESSIVE_ENGINE

void SkinnedTargetRig::triggerFlinch(double damage) {
  const double clamped = std::clamp(damage / 40.0, 0.25, 1.0);
  flinch_strength = std::max(flinch_strength, clamped);
  flinch_timer_s = std::max(flinch_timer_s, 0.18 + 0.14 * clamped);
}

void SkinnedTargetRig::advance(double dt_s,
                               float health,
                               bool alive,
                               const Vec3& world_pos,
                               float yaw_rad) {
  if (!root_group || !skinned_mesh || !skeleton) {
    return;
  }
  const double dt = std::max(0.0, dt_s);
  anim_time_s += dt;

  if (!alive || health <= 0.0f) {
    root_group->position.set(world_pos.x, world_pos.y + 0.16, world_pos.z);
    root_group->rotation.set(0.0, static_cast<double>(yaw_rad), 1.45);
    root_group->scale.set(1.0, 0.85, 1.0);
    if (skinned_mesh->material) {
      skinned_mesh->material->color.setHex(0x484f58);
    }
    flinch_timer_s = 0.0;
    flinch_strength = 0.0;
    mixer.update(dt);
    root_group->updateMatrixWorld(true);
    skeleton->update();
    return;
  }

  root_group->position.set(world_pos.x, world_pos.y, world_pos.z);
  root_group->rotation.set(0.0, static_cast<double>(yaw_rad), 0.0);
  root_group->scale.set(1.0, 1.0, 1.0);
  if (skinned_mesh->material) {
    skinned_mesh->material->color.setHex(health >= 65.0f ? 0x3fb950 : 0xf0883e);
  }

  // Drive keyframed walk-sway clip on bones, then inject procedural flinch on bone 1 (Torso).
  mixer.update(dt);
  root_group->updateMatrixWorld(true);
  skeleton->update();

  if (flinch_timer_s > 0.0) {
    flinch_timer_s = std::max(0.0, flinch_timer_s - dt);
    const double alpha = std::clamp(
        (flinch_timer_s / 0.28) * flinch_strength, 0.0, 0.85);
    // Torso procedural flinch lean (blended onto bone index 1 via blendProceduralBone).
    const double roll = 0.36 * alpha;
    const double pitch = -0.24 * alpha;
    fs::Matrix4 flinch_mat;
    flinch_mat.makeRotationX(pitch);
    fs::Matrix4 roll_mat;
    roll_mat.makeRotationZ(roll);
    flinch_mat.multiply(roll_mat);
    fs::Matrix4 procedural;
    if (skeleton->bones.size() > 1 && skeleton->bones[1]) {
      procedural.multiplyMatrices(skeleton->bones[1]->matrixWorld, flinch_mat);
    } else {
      procedural = flinch_mat;
    }
    skeleton->blendProceduralBone(1, procedural, alpha, false);
    if (flinch_timer_s <= 0.0) {
      flinch_strength = 0.0;
    }
  }
}

void ShooterPeScene::syncFromWorld(const net::AuthoritativeCellWorld& world,
                                   const net::PredictedClient& client,
                                   bool show_debug_hitboxes,
                                   double rewind_preview_s,
                                   double dt_s) {
  if (!scene || !camera || !dynamic_group) {
    return;
  }

  if (!target_geometry) {
    target_geometry = createHumanoidSkinnedGeometry();
  }
  if (!grenade_geometry) {
    grenade_geometry = fs::sphereGeometry(0.08, 12, 8);
  }

  const EntityId local_id = client.localPredictedState().entity_id;

  // 1) Sync remote character/bot skinned humanoid targets with alive/damaged/dead colors.
  std::size_t remote_idx = 0;
  for (const auto& slot : world.players()) {
    const CharacterProxyState& ch = slot.character;
    if (ch.entity_id == local_id) {
      continue;
    }
    while (skinned_targets.size() <= remote_idx) {
      SkinnedTargetRig rig{};
      auto mesh = createSkinnedHumanoidRig(
          target_geometry, *dynamic_group, skinned_targets.size(), rig);
      target_meshes.push_back(std::move(mesh));
      skinned_targets.push_back(std::move(rig));
    }

    auto& rig = skinned_targets[remote_idx];
    auto& mesh = target_meshes[remote_idx];
    mesh->visible = true;
    rig.root_group->visible = true;

    const bool alive = (ch.alive && ch.health > 0.0f);
    if (rig.last_health > ch.health + 0.5f && alive) {
      rig.triggerFlinch(static_cast<double>(rig.last_health - ch.health));
    }
    rig.last_health = static_cast<double>(ch.health);
    rig.advance(dt_s, ch.health, alive, ch.position, ch.yaw_rad);

    if (alive && rig.skeleton != nullptr) {
      adapters::ArticulatedPose20 pose{};
      const double speed_norm =
          std::clamp(std::hypot(ch.velocity.x, ch.velocity.z) / 5.0, 0.0, 1.0);
      pose.root_position = {0.0, 0.0, 0.0};
      pose.yaw_rad = 0.0;
      pose.walk_phase_rad = rig.anim_time_s * 6.0;
      pose.walk_speed_norm = speed_norm;
      pose.aim_elevation_rad = static_cast<double>(ch.pitch_rad);
      pose.recoil_kick_rad = rig.flinch_strength * 0.35;
      pose.stance = ch.stance;
      rig_adapter.setArticulatedPose(pose);
      CharacterProxyState proxy_state = ch;
      proxy_state.yaw_rad = 0.0f;
      proxy_state.position = {0.0, 0.0, 0.0};
      rig_adapter.applyToPeSkeleton(proxy_state, *rig.skeleton);
    }

    mesh->userData["entity_id"] = static_cast<double>(ch.entity_id);
    mesh->userData["health"] = static_cast<double>(ch.health);
    mesh->userData["armor"] = static_cast<double>(ch.armor);
    mesh->userData["alive"] = ch.alive ? 1.0 : 0.0;
    ++remote_idx;
  }
  for (std::size_t i = remote_idx; i < target_meshes.size(); ++i) {
    target_meshes[i]->visible = false;
    skinned_targets[i].root_group->visible = false;
  }

  // 2) Sync active grenade spheres.
  const auto& active_grenades = world.grenades().active();
  for (std::size_t i = 0; i < active_grenades.size(); ++i) {
    const auto& g = active_grenades[i];
    while (grenade_meshes.size() <= i) {
      auto mat = fs::basic({
          .color = fs::Color(0xf85149),
          .name = "grenade_sphere",
      });
      auto mesh = fs::make<fs::Mesh>(grenade_geometry, mat);
      mesh->name = "active_grenade_" + std::to_string(i);
      mesh->castShadow = true;
      dynamic_group->add(mesh);
      grenade_meshes.push_back(std::move(mesh));
    }
    auto& mesh = grenade_meshes[i];
    mesh->visible = true;
    mesh->position.set(g.position.x, g.position.y, g.position.z);
    if (mesh->material) {
      std::uint32_t hex = 0xf85149u;
      if (g.kind == combat::GrenadeKind::Smoke) {
        hex = 0x8b949eu;
      } else if (g.kind == combat::GrenadeKind::Flash) {
        hex = 0xffd700u;
      }
      mesh->material->color.setHex(hex);
    }
    mesh->userData["fuse_remaining_s"] = g.fuse_remaining_s;
  }
  for (std::size_t i = active_grenades.size(); i < grenade_meshes.size(); ++i) {
    grenade_meshes[i]->visible = false;
  }

  // 3) Sync rolling ballistic tracer segments.
  const std::uint32_t cur_tick = world.currentTick();
  if (cur_tick != last_synced_tick_) {
    for (auto& rt : recent_tracers_) {
      rt.remaining_s -= kFixedDt;
    }
    recent_tracers_.erase(
        std::remove_if(recent_tracers_.begin(),
                       recent_tracers_.end(),
                       [](const RecentTracer& rt) { return rt.remaining_s <= 0.0; }),
        recent_tracers_.end());

    for (const auto& seg : world.lastTickTracers()) {
      recent_tracers_.push_back(RecentTracer{seg.start, seg.end, 0.16});
    }
    last_synced_tick_ = cur_tick;
  }

  if (tracer_lines && tracer_lines->geometry) {
    std::vector<float> tracer_pos;
    tracer_pos.reserve(recent_tracers_.size() * 6u);
    for (const auto& rt : recent_tracers_) {
      tracer_pos.push_back(static_cast<float>(rt.start.x));
      tracer_pos.push_back(static_cast<float>(rt.start.y));
      tracer_pos.push_back(static_cast<float>(rt.start.z));
      tracer_pos.push_back(static_cast<float>(rt.end.x));
      tracer_pos.push_back(static_cast<float>(rt.end.y));
      tracer_pos.push_back(static_cast<float>(rt.end.z));
    }
    const bool has_tracers = !tracer_pos.empty();
    setDynamicGeometryAttributes(*tracer_lines->geometry, std::move(tracer_pos), nullptr);
    tracer_lines->visible = has_tracers;
  }

  // 4) Optional debug hitbox wireframes: live server capsules + lag-comp ghosts.
  if (hitbox_lines && hitbox_lines->geometry) {
    if (!show_debug_hitboxes) {
      hitbox_lines->visible = false;
    } else {
      std::vector<float> hit_pos;
      std::vector<float> hit_col;
      const net::DefaultCharacterProxy proxy;
      std::vector<HitboxCapsule> capsules;
      std::vector<HitboxCapsule> ghost_capsules;

      for (const auto& slot : world.players()) {
        if (!slot.character.alive) {
          continue;
        }
        proxy.buildHitboxes(slot.character, capsules);
        for (const auto& hc : capsules) {
          appendCapsuleWireframe(hit_pos, hit_col, hc.capsule, 0.25f, 0.85f, 1.0f);
        }

        if (rewind_preview_s > 1e-4 && world.hitboxHistory().recordedFrames() > 0) {
          const double target_time_s = world.serverTimeSec() - rewind_preview_s;
          world.hitboxHistory().sampleHitboxesAt(
              target_time_s, slot.character.entity_id, ghost_capsules);
          for (const auto& hc : ghost_capsules) {
            appendCapsuleWireframe(hit_pos, hit_col, hc.capsule, 1.0f, 0.48f, 0.12f);
          }
        }
      }

      const bool has_hitboxes = !hit_pos.empty();
      setDynamicGeometryAttributes(
          *hitbox_lines->geometry, std::move(hit_pos), &hit_col);
      hitbox_lines->visible = has_hitboxes;
    }
  }

  // 5) Update first-person camera position, yaw/pitch orientation, and ADS FOV.
  const CharacterProxyState& local = client.localPredictedState();
  const net::DefaultCharacterProxy eye_proxy;
  const Vec3 eye = eye_proxy.eyePosition(local);
  camera->position.set(eye.x, eye.y, eye.z);
  camera->rotation.order(fs::Euler::YXZ);
  camera->rotation.set(
      static_cast<double>(local.pitch_rad),
      static_cast<double>(local.yaw_rad),
      0.0);

  const double ads_alpha =
      std::clamp(client.localWeaponState().ads_alpha, 0.0, 1.0);
  const double fov_deg = 75.0 + (48.0 - 75.0) * ads_alpha;
  if (std::abs(camera->fov - fov_deg) > 1e-4) {
    camera->fov = fov_deg;
    camera->updateProjectionMatrix();
  }
  camera->updateMatrixWorld(true);

  // 6) Sync combat VFX instances, tracers, and dynamic flash light.
  vfx.syncToScene();
  scene->updateMatrixWorld(true);
}

void ShooterPeScene::syncObjectivesAndLoot(
    const gameplay::GameModeController& modes,
    const gameplay::WorldLootRegistry& loot,
    double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }

  if (!zone_ring_geometry) {
    zone_ring_geometry = fs::cylinderGeometry(1.0, 1.0, 0.04, 24, 1, false);
  }
  if (!loot_crate_geometry) {
    loot_crate_geometry = fs::boxGeometry(0.45, 0.45, 0.45);
  }

  std::size_t zone_idx = 0;
  const auto& capture_zones = modes.captureZones();
  for (const gameplay::CaptureZone& z : capture_zones) {
    while (zone_meshes.size() <= zone_idx) {
      auto mat = fs::lambert({
          .color = fs::Color(0x94a3b8),
          .transparent = true,
          .opacity = 0.72,
          .name = "objective_zone_marker",
      });
      auto mesh = fs::make<fs::Mesh>(zone_ring_geometry, mat);
      mesh->name = "capture_zone_" + std::to_string(zone_idx);
      mesh->castShadow = false;
      mesh->receiveShadow = false;
      dynamic_group->add(mesh);
      zone_meshes.push_back(std::move(mesh));
    }

    auto& mesh = zone_meshes[zone_idx];
    mesh->visible = true;
    const double pulse_y =
        0.05 + 0.04 * std::sin(elapsed_s * 2.8 + static_cast<double>(z.id) * 1.1);
    mesh->position.set(z.position.x, z.position.y + pulse_y, z.position.z);
    mesh->scale.set(std::max(0.5, z.radius_m), 1.0, std::max(0.5, z.radius_m));

    std::uint32_t hex = 0x94a3b8u;
    if (z.contested) {
      hex = 0xf59e0bu;
    } else if (z.owner_team == 0) {
      hex = 0x3b82f6u;
    } else if (z.owner_team == 1) {
      hex = 0xef4444u;
    }
    if (mesh->material) {
      mesh->material->color.setHex(hex);
      mesh->material->opacity = z.contested ? (0.65 + 0.25 * std::sin(elapsed_s * 6.0)) : 0.78;
    }
    mesh->userData["zone_id"] = static_cast<double>(z.id);
    mesh->userData["owner_team"] = static_cast<double>(z.owner_team);
    mesh->userData["progress"] = z.progress;
    mesh->userData["contested"] = z.contested ? 1.0 : 0.0;
    ++zone_idx;
  }

  const auto& extraction_zones = modes.extractionZones();
  for (const gameplay::ExtractionZone& ez : extraction_zones) {
    while (zone_meshes.size() <= zone_idx) {
      auto mat = fs::lambert({
          .color = fs::Color(0x10b981),
          .transparent = true,
          .opacity = 0.65,
          .name = "extraction_beacon_pillar",
      });
      auto mesh = fs::make<fs::Mesh>(zone_ring_geometry, mat);
      mesh->name = "extraction_zone_" + std::to_string(zone_idx);
      mesh->castShadow = false;
      mesh->receiveShadow = false;
      dynamic_group->add(mesh);
      zone_meshes.push_back(std::move(mesh));
    }

    auto& mesh = zone_meshes[zone_idx];
    mesh->visible = true;
    constexpr double kPillarHeightM = 7.5;
    constexpr double kPillarRadius = 0.65;
    const double pulse_h =
        kPillarHeightM * (1.0 + 0.05 * std::sin(elapsed_s * 3.2 + static_cast<double>(ez.id)));
    const double y_scale = pulse_h / 0.04;
    mesh->position.set(ez.position.x, ez.position.y + pulse_h * 0.5, ez.position.z);
    mesh->scale.set(kPillarRadius, y_scale, kPillarRadius);
    if (mesh->material) {
      mesh->material->color.setHex(0x10b981u);
      mesh->material->opacity = 0.62 + 0.18 * std::sin(elapsed_s * 4.0);
    }
    mesh->userData["extraction_zone_id"] = static_cast<double>(ez.id);
    ++zone_idx;
  }

  for (std::size_t i = zone_idx; i < zone_meshes.size(); ++i) {
    zone_meshes[i]->visible = false;
  }

  const auto& drops = loot.drops();
  for (std::size_t i = 0; i < drops.size(); ++i) {
    const gameplay::WorldLootDrop& drop = drops[i];
    while (loot_meshes.size() <= i) {
      auto mat = fs::basic({
          .color = fs::Color(0xfde047),
          .name = "loot_drop_crate",
      });
      auto mesh = fs::make<fs::Mesh>(loot_crate_geometry, mat);
      mesh->name = "loot_crate_" + std::to_string(i);
      mesh->castShadow = true;
      mesh->receiveShadow = false;
      dynamic_group->add(mesh);
      loot_meshes.push_back(std::move(mesh));
    }

    auto& mesh = loot_meshes[i];
    if (drop.picked_up) {
      mesh->visible = false;
      if (i < loot_prop_groups.size() && loot_prop_groups[i]) {
        loot_prop_groups[i]->visible = false;
      }
      continue;
    }

    mesh->visible = true;
    const double phase = elapsed_s * 2.6 + static_cast<double>(drop.drop_id) * 0.9;
    const double bob_y = drop.position.y + 0.45 + 0.12 * std::sin(phase);
    mesh->position.set(drop.position.x, bob_y, drop.position.z);
    mesh->rotation.set(0.0, elapsed_s * 1.4 + static_cast<double>(drop.drop_id) * 0.7, 0.0);

    std::uint32_t hex = 0xfde047u;  // AmmoBox: yellow
    const char* prop_key = "ammo_box";
    switch (drop.item.kind) {
      case gameplay::LootItemKind::ValuableIntel:
        hex = 0xffd700u;  // gold
        prop_key = "binoculars";
        break;
      case gameplay::LootItemKind::Medkit:
        hex = 0x22c55eu;  // green
        prop_key = "medical_box";
        break;
      case gameplay::LootItemKind::ArmorPlate:
        hex = 0x22d3eeu;  // cyan
        prop_key = "old_gas_mask";
        break;
      case gameplay::LootItemKind::Attachment:
        hex = 0xf97316u;  // orange
        prop_key = "ammo_box";
        break;
      case gameplay::LootItemKind::AmmoBox:
      default:
        hex = 0xfde047u;  // yellow
        prop_key = "ammo_box";
        break;
    }
    if (mesh->material) {
      mesh->material->color.setHex(hex);
    }

    const auto prop_it = prop_models.find(prop_key);
    if (prop_it != prop_models.end()) {
      while (loot_prop_groups.size() <= i) {
        auto grp = fs::make<fs::Group>();
        grp->name = "loot_prop_group_" + std::to_string(loot_prop_groups.size());
        grp->visible = false;
        dynamic_group->add(grp);
        loot_prop_groups.push_back(std::move(grp));
      }
      auto& grp = loot_prop_groups[i];
      if (grp->children.empty()) {
        fs::ObjectPtr prop_obj = fs::gltf::buildObject(prop_it->second);
        if (prop_obj) {
          prop_obj->name = std::string("loot_prop_") + prop_key;
          grp->add(prop_obj);
        }
      }
      grp->visible = true;
      const double prop_scale = (std::string(prop_key) == "old_gas_mask")
                                    ? 0.55
                                    : ((std::string(prop_key) == "medical_box")
                                           ? 2.2
                                           : ((std::string(prop_key) == "binoculars")
                                                  ? 1.4
                                                  : 1.8));
      const double y_off = (std::string(prop_key) == "old_gas_mask") ? 0.58 : 0.0;
      grp->position.set(drop.position.x, drop.position.y + 0.35 + y_off, drop.position.z);
      grp->rotation.set(0.0, elapsed_s * 1.1 + static_cast<double>(drop.drop_id) * 0.7, 0.0);
      grp->scale.set(prop_scale, prop_scale, prop_scale);

      // Keep a glowing base marker beneath the floating Poly Haven prop.
      mesh->position.set(drop.position.x, drop.position.y + 0.14, drop.position.z);
      mesh->scale.set(0.55, 0.28, 0.55);
    } else {
      mesh->scale.set(1.0, 1.0, 1.0);
      if (i < loot_prop_groups.size() && loot_prop_groups[i]) {
        loot_prop_groups[i]->visible = false;
      }
    }
    mesh->userData["drop_id"] = static_cast<double>(drop.drop_id);
    mesh->userData["loot_kind"] = static_cast<double>(static_cast<std::uint8_t>(drop.item.kind));
  }

  for (std::size_t i = drops.size(); i < loot_meshes.size(); ++i) {
    loot_meshes[i]->visible = false;
  }
  for (std::size_t i = drops.size(); i < loot_prop_groups.size(); ++i) {
    if (loot_prop_groups[i]) {
      loot_prop_groups[i]->visible = false;
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::registerWorldTexture(const std::string& key,
                                          const fs::Image& img,
                                          double repeat_u,
                                          double repeat_v) {
  if (!scene || !img) {
    return;
  }

  auto tex = std::make_shared<fs::Texture>();
  tex->name = "world_tex_" + key;
  tex->image = img.handle;
  tex->width = img.width;
  tex->height = img.height;
  tex->srgb = true;
  tex->flipY = true;
  tex->wrapS = fs::Wrapping::Repeat;
  tex->wrapT = fs::Wrapping::Repeat;
  tex->repeat.set(repeat_u, repeat_v);
  tex->anisotropy = 4;
  tex->needsUpdate();
  world_textures[key] = tex;

  auto lowerOf = [](std::string s) {
    for (char& c : s) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
  };

  auto meshMatchesKey = [&](const fs::Mesh& mesh, const std::string& k) -> bool {
    const std::string nm = lowerOf(mesh.name);
    const std::string mname = mesh.material ? lowerOf(mesh.material->name) : std::string();
    const auto surf_it = mesh.userData.find("surface_id");
    const int surf = (surf_it != mesh.userData.end())
                         ? static_cast<int>(surf_it->second)
                         : -1;

    if (k == "concrete_floor") {
      if (nm.find("fs_drivable_deck_eg") != std::string::npos) {
        return false;  // EG deck receives asphalt_road texture.
      }
      if (surf == static_cast<int>(MaterialSurfaceId::Concrete)) {
        return nm.find("floor") != std::string::npos ||
               nm.find("deck") != std::string::npos ||
               nm.find("ramp") != std::string::npos;
      }
      return nm.find("floor") != std::string::npos ||
             nm.find("deck") != std::string::npos ||
             nm.find("ramp") != std::string::npos ||
             (nm.empty() && mname == "concrete");
    }
    if (k == "concrete_wall") {
      return nm.find("pillar") != std::string::npos ||
             nm.find("column") != std::string::npos ||
             nm.find("parapet") != std::string::npos ||
             nm.find("wall") != std::string::npos ||
             nm.find("backstop") != std::string::npos ||
             (surf == static_cast<int>(MaterialSurfaceId::Concrete) &&
              nm.find("floor") == std::string::npos &&
              nm.find("deck") == std::string::npos &&
              nm.find("ramp") == std::string::npos &&
              nm.find("glass") == std::string::npos &&
              nm.find("steel") == std::string::npos);
    }
    if (k == "rusty_metal") {
      return surf == static_cast<int>(MaterialSurfaceId::SteelRha) ||
             nm.find("steel") != std::string::npos ||
             nm.find("metal") != std::string::npos ||
             nm.find("rail") != std::string::npos ||
             mname.find("steel") != std::string::npos;
    }
    if (k == "asphalt_road") {
      return surf == static_cast<int>(MaterialSurfaceId::SoilAsphalt) ||
             nm.find("ground_floor") != std::string::npos ||
             nm.find("lane_floor") != std::string::npos ||
             nm.find("fs_drivable_deck_eg") != std::string::npos;
    }
    return false;
  };

  scene->traverse([&](fs::Object3D& obj) {
    if (!obj.isMesh() || !obj.visible) {
      return;
    }
    auto* mesh = dynamic_cast<fs::Mesh*>(&obj);
    if (!mesh || !mesh->material) {
      return;
    }
    // Skip dynamic/VFX/transparent/basic materials.
    if (mesh->material->transparent ||
        mesh->material->type == fs::MaterialType::Basic ||
        mesh->material->type == fs::MaterialType::Line ||
        mesh->material->type == fs::MaterialType::Sprite) {
      return;
    }
    if (mesh->name.rfind("loot_", 0) == 0 ||
        mesh->name.rfind("capture_zone_", 0) == 0 ||
        mesh->name.rfind("extraction_zone_", 0) == 0 ||
        mesh->material->name.rfind("cryo_", 0) == 0) {
      return;
    }
    if (!meshMatchesKey(*mesh, key)) {
      return;
    }
    if (mesh->geometry && !mesh->geometry->hasAttribute("uv")) {
      if (auto pos = mesh->geometry->position()) {
        std::vector<float> uvs;
        uvs.reserve(pos->count() * 2u);
        for (std::size_t vi = 0; vi < pos->count(); ++vi) {
          uvs.push_back(static_cast<float>(pos->getX(vi) * 0.25));
          uvs.push_back(static_cast<float>(pos->getY(vi) * 0.25 + pos->getZ(vi) * 0.25));
        }
        mesh->geometry->setAttribute("uv", fs::attr(std::move(uvs), 2));
        mesh->geometry->invalidateLayout();
      }
    }
    mesh->material->map = tex;
    // Preserve custom room palette tints on subterranean dungeon architecture!
    if (mesh->material->name.rfind("room_", 0) != 0) {
      mesh->material->color.setHex(0xffffffu);
    }
    mesh->material->needsUpdate();
  });
}

void ShooterPeScene::loadPolyHavenTexturesFromDir(const std::string& textures_dir) {
#ifndef __EMSCRIPTEN__
  if (!scene || textures_dir.empty()) {
    return;
  }
  struct TextureSpec {
    const char* key;
    const char* file_name;
    double repeat_u;
    double repeat_v;
  };
  const TextureSpec specs[] = {
      {"concrete_floor", "concrete_floor.jpg", 2.0, 2.0},
      {"concrete_wall", "concrete_wall.jpg", 2.0, 2.0},
      {"rusty_metal", "rusty_metal.jpg", 2.0, 2.0},
      {"asphalt_road", "asphalt_road.jpg", 2.0, 2.0},
  };
  for (const TextureSpec& s : specs) {
    const std::string path = textures_dir + "/" + s.file_name;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
      continue;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff sz = file.tellg();
    if (sz <= 0) {
      continue;
    }
    file.seekg(0, std::ios::beg);
    fs::Bytes bytes(static_cast<std::size_t>(sz));
    file.read(reinterpret_cast<char*>(bytes.data()), sz);
    if (!file) {
      continue;
    }
    const fs::Image img = fs::plat::native::wait(
        fs::decodeImage(std::move(bytes), "image/jpeg"));
    if (img) {
      registerWorldTexture(s.key, img, s.repeat_u, s.repeat_v);
    }
  }
#else
  (void)textures_dir;
#endif
}

bool ShooterPeScene::registerPropGlbBytes(const std::string& key,
                                          const fs::Bytes& glb_bytes) {
  if (key.empty() || glb_bytes.empty() || !fs::gltf::isGlb(glb_bytes)) {
    return false;
  }
  fs::gltf::Model model{};
  std::string why;
  if (!fs::gltf::parseGlb(glb_bytes, model, &why)) {
    return false;
  }
  prop_models[key] = std::move(model);
  return true;
}

void ShooterPeScene::loadPolyHavenPropsFromDir(const std::string& models_dir) {
#ifndef __EMSCRIPTEN__
  if (models_dir.empty()) {
    return;
  }
  struct PropSpec {
    const char* key;
    const char* file_name;
  };
  const PropSpec specs[] = {
      {"barrel_explosive", "barrel_explosive.glb"},
      {"ammo_box", "ammo_box.glb"},
      {"medical_box", "medical_box.glb"},
      {"old_gas_mask", "old_gas_mask.glb"},
      {"binoculars", "binoculars.glb"},
  };
  for (const PropSpec& s : specs) {
    const std::string path = models_dir + "/" + s.file_name;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
      continue;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff sz = file.tellg();
    if (sz <= 0) {
      continue;
    }
    file.seekg(0, std::ios::beg);
    fs::Bytes bytes(static_cast<std::size_t>(sz));
    file.read(reinterpret_cast<char*>(bytes.data()), sz);
    if (!file) {
      continue;
    }
    registerPropGlbBytes(s.key, bytes);
  }
#else
  (void)models_dir;
#endif
}

void ShooterPeScene::syncStep7WorldEffects(const gameplay::WorldCombatDirector& director,
                                           const gameplay::SquadCoordinator& squad,
                                           const gameplay::TacticalUtilitySystem& tactical,
                                           double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }

  if (!smoke_sphere_geometry) {
    smoke_sphere_geometry = fs::sphereGeometry(1.0, 14, 10);
  }
  if (!ping_beam_geometry) {
    ping_beam_geometry = fs::cylinderGeometry(0.065, 0.065, 5.0, 10, 1, false);
  }

  // 1) Expanding translucent smoke clouds.
  const auto& clouds = tactical.smokeClouds();
  for (std::size_t i = 0; i < clouds.size(); ++i) {
    const gameplay::SmokeCloud& cloud = clouds[i];
    while (smoke_meshes.size() <= i) {
      auto mat = fs::lambert({
          .color = fs::Color(0xcbd5e1),
          .transparent = true,
          .opacity = 0.70,
          .depthWrite = false,
          .name = "smoke_cloud_material",
      });
      auto mesh = fs::make<fs::Mesh>(smoke_sphere_geometry, mat);
      mesh->name = "smoke_cloud_" + std::to_string(i);
      mesh->castShadow = false;
      mesh->receiveShadow = false;

      // Layered billowing lobes attached as child spheres.
      const fs::Vector3 lobe_offsets[3] = {{-0.55, 0.15, -0.30},
                                           {0.52, 0.22, 0.28},
                                           {0.05, 0.42, -0.48}};
      for (int li = 0; li < 3; ++li) {
        auto lobe_mat = fs::lambert({
            .color = fs::Color(0xd6dde6),
            .transparent = true,
            .opacity = 0.45,
            .depthWrite = false,
            .name = "smoke_cloud_lobe",
        });
        auto lobe = fs::make<fs::Mesh>(smoke_sphere_geometry, lobe_mat);
        lobe->name = "smoke_lobe_" + std::to_string(li);
        lobe->position.set(lobe_offsets[li].x, lobe_offsets[li].y, lobe_offsets[li].z);
        lobe->scale.set(0.72, 0.68, 0.72);
        lobe->castShadow = false;
        lobe->receiveShadow = false;
        mesh->add(lobe);
      }

      dynamic_group->add(mesh);
      smoke_meshes.push_back(std::move(mesh));
    }

    auto& mesh = smoke_meshes[i];
    const double r = std::max(0.0, cloud.current_radius_m);
    mesh->visible = (r > 0.05);
    if (mesh->visible) {
      const double bob = 0.08 * std::sin(elapsed_s * 1.7 + static_cast<double>(cloud.id));
      mesh->position.set(cloud.center.x, cloud.center.y + r * 0.55 + bob, cloud.center.z);
      const double pulse = 1.0 + 0.04 * std::sin(elapsed_s * 2.3 + static_cast<double>(cloud.id) * 1.3);
      mesh->scale.set(r * 1.08 * pulse, r * 0.86 * pulse, r * 1.08 * pulse);
      mesh->rotation.set(0.0, elapsed_s * 0.35 + static_cast<double>(i), 0.0);

      double fade = 1.0;
      if (cloud.duration_s > 0.0) {
        const double rem = cloud.duration_s - cloud.age_s;
        if (rem < 2.0) {
          fade = std::clamp(rem / 2.0, 0.0, 1.0);
        }
      }
      if (mesh->material) {
        mesh->material->opacity = 0.72 * fade;
        mesh->material->needsUpdate();
      }
    }
  }
  for (std::size_t i = clouds.size(); i < smoke_meshes.size(); ++i) {
    smoke_meshes[i]->visible = false;
  }

  // 2) Tactical squad pings: vertical laser beam + floating diamond beacon.
  const auto& pings = squad.pings();
  for (std::size_t i = 0; i < pings.size(); ++i) {
    const gameplay::SquadPing& ping = pings[i];
    while (ping_meshes.size() <= i) {
      auto beam_mat = fs::basic({
          .color = fs::Color(0xf59e0b),
          .transparent = true,
          .opacity = 0.76,
          .depthWrite = false,
          .fog = false,
          .blending = fs::Blending::Additive,
          .name = "squad_ping_beam",
      });
      auto beam = fs::make<fs::Mesh>(ping_beam_geometry, beam_mat);
      beam->name = "squad_ping_" + std::to_string(i);
      beam->castShadow = false;
      beam->receiveShadow = false;

      auto diamond_geo = fs::polyhedronGeometry(
          {0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, -1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, -1.0, 0.0},
          {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1, 5, 2, 1, 5, 3, 2, 5, 4, 3, 5, 1, 4},
          0.32,
          0);
      auto diamond_mat = fs::basic({
          .color = fs::Color(0xf59e0b),
          .fog = false,
          .name = "squad_ping_diamond",
      });
      auto diamond = fs::make<fs::Mesh>(diamond_geo, diamond_mat);
      diamond->name = "squad_ping_diamond_" + std::to_string(i);
      diamond->castShadow = false;
      diamond->receiveShadow = false;
      diamond->position.set(0.0, -0.85, 0.0);
      beam->add(diamond);

      dynamic_group->add(beam);
      ping_meshes.push_back(std::move(beam));
    }

    auto& beam = ping_meshes[i];
    beam->visible = true;
    beam->position.set(ping.position.x, ping.position.y + 2.5, ping.position.z);

    std::uint32_t hex = 0xf59e0bu;  // amber
    if (ping.kind == gameplay::PingKind::Enemy ||
        ping.kind == gameplay::PingKind::Danger) {
      hex = 0xef4444u;  // crimson
    } else if (ping.kind == gameplay::PingKind::Loot) {
      hex = 0xfbbf24u;  // amber-gold
    }

    const double rem = std::max(0.0, ping.lifetime_s - ping.age_s);
    const double life_frac = (ping.lifetime_s > 1e-3)
                                 ? std::clamp(rem / ping.lifetime_s, 0.0, 1.0)
                                 : 1.0;
    const double pulse = 0.78 + 0.22 * std::sin(elapsed_s * 7.0 + static_cast<double>(i));
    if (beam->material) {
      beam->material->color.setHex(hex);
      beam->material->opacity = (0.45 + 0.45 * pulse) * std::min(1.0, life_frac * 2.5);
    }
    if (!beam->children.empty()) {
      if (auto* diamond = dynamic_cast<fs::Mesh*>(beam->children[0].get())) {
        diamond->position.set(0.0, -0.85 + 0.12 * std::sin(elapsed_s * 4.5 + static_cast<double>(i)), 0.0);
        diamond->rotation.set(0.0, elapsed_s * 2.6 + static_cast<double>(i) * 0.7, 0.0);
        if (diamond->material) {
          diamond->material->color.setHex(hex);
        }
      }
    }
  }
  for (std::size_t i = pings.size(); i < ping_meshes.size(); ++i) {
    ping_meshes[i]->visible = false;
  }

  // 3) Glowing emerald Safe Zone floor rings.
  const auto& safe_zones = director.safeZones();
  for (std::size_t i = 0; i < safe_zones.size(); ++i) {
    const gameplay::SafeZoneVolume& zone = safe_zones[i];
    while (safe_zone_meshes.size() <= i) {
      auto ring_geo = fs::torusGeometry(1.0, 0.055, 8, 40);
      ring_geo->rotateX(kPi * 0.5);
      auto ring_mat = fs::basic({
          .color = fs::Color(0x10b981),
          .transparent = true,
          .opacity = 0.88,
          .fog = false,
          .name = "safe_zone_emerald_ring",
      });
      auto ring = fs::make<fs::Mesh>(ring_geo, ring_mat);
      ring->name = "safe_zone_ring_" + std::to_string(i);
      ring->castShadow = false;
      ring->receiveShadow = false;
      dynamic_group->add(ring);
      safe_zone_meshes.push_back(std::move(ring));
    }

    auto& ring = safe_zone_meshes[i];
    ring->visible = true;
    const double r = std::max(0.5, zone.radius_m);
    const double pulse = 1.0 + 0.02 * std::sin(elapsed_s * 2.4 + static_cast<double>(zone.id));
    ring->position.set(zone.center.x, zone.center.y + 0.08, zone.center.z);
    ring->scale.set(r * pulse, 1.0, r * pulse);
    if (ring->material) {
      ring->material->color.setHex(0x10b981u);
      ring->material->opacity = 0.78 + 0.16 * std::sin(elapsed_s * 3.0 + static_cast<double>(zone.id));
    }
  }
  for (std::size_t i = safe_zones.size(); i < safe_zone_meshes.size(); ++i) {
    safe_zone_meshes[i]->visible = false;
  }

  // 4) Explosive red barrels (real Poly Haven `barrel_explosive.glb` or red hazard fallback).
  const auto& barrels = director.barrels();
  for (std::size_t i = 0; i < barrels.size(); ++i) {
    const gameplay::ExplosiveBarrel& barrel = barrels[i];
    while (barrel_groups.size() <= i) {
      auto grp = fs::make<fs::Group>();
      grp->name = "explosive_barrel_" + std::to_string(barrel_groups.size());
      const auto model_it = prop_models.find("barrel_explosive");
      if (model_it != prop_models.end()) {
        fs::ObjectPtr prop_obj = fs::gltf::buildObject(model_it->second);
        if (prop_obj) {
          prop_obj->name = "barrel_explosive_prop";
          prop_obj->position.set(0.0, 0.02, 0.0);
          grp->add(prop_obj);
        }
      } else {
        auto body_mat = fs::phong({
            .color = fs::Color(0xd63031),
            .specular = fs::Color(0xffaaaa),
            .shininess = 45.0,
            .name = "explosive_barrel_red",
        });
        auto body = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.28, 0.30, 0.88, 14, 1, false), body_mat);
        body->name = "barrel_cylinder";
        body->position.set(0.0, 0.44, 0.0);
        body->castShadow = true;
        grp->add(body);

        auto band_mat = fs::basic({
            .color = fs::Color(0xfacc15),
            .name = "explosive_barrel_hazard_band",
        });
        auto band = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.305, 0.305, 0.14, 14, 1, false), band_mat);
        band->name = "barrel_hazard_band";
        band->position.set(0.0, 0.48, 0.0);
        grp->add(band);
      }
      dynamic_group->add(grp);
      barrel_groups.push_back(std::move(grp));
    }

    auto& grp = barrel_groups[i];
    if (barrel.exploded) {
      grp->visible = false;
      continue;
    }
    grp->visible = true;
    grp->position.set(barrel.position.x, barrel.position.y, barrel.position.z);
    grp->rotation.set(0.0, 0.0, 0.0);
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["barrel_id"] = static_cast<double>(barrel.id);
    grp->userData["health"] = static_cast<double>(barrel.health);
  }
  for (std::size_t i = barrels.size(); i < barrel_groups.size(); ++i) {
    if (barrel_groups[i]) {
      barrel_groups[i]->visible = false;
    }
  }

  // 5) Hide shattered breakable glass panels in the static scene.
  const auto& glass_panels = director.glassPanels();
  if (!glass_panels.empty()) {
    scene->traverse([&](fs::Object3D& obj) {
      if (!obj.isMesh()) {
        return;
      }
      std::string nm = obj.name;
      for (char& c : nm) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      if (nm.find("glass") == std::string::npos ||
          nm.rfind("loot_", 0) == 0) {
        return;
      }
      std::size_t matched = 0u;
      std::size_t shattered = 0u;
      for (const gameplay::BreakableGlassPanel& panel : glass_panels) {
        const double dx = obj.position.x - panel.center.x;
        const double dy = obj.position.y - panel.center.y;
        const double dz = obj.position.z - panel.center.z;
        if ((dx * dx + dz * dz) <= 36.0 && std::abs(dy) <= 3.5) {
          ++matched;
          if (panel.shattered) {
            ++shattered;
          }
        }
      }
      if (matched > 0u) {
        obj.visible = (shattered < matched);
      }
    });
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncSafeZoneNpcs(
    const gameplay::SafeZoneNpcRegistry& npcs, double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }

  const auto& list = npcs.npcs();
  for (std::size_t i = 0; i < list.size(); ++i) {
    const gameplay::SafeZoneNpc& npc = list[i];

    std::uint32_t torso_hex = 0x7c5c2b;
    std::uint32_t vest_hex = 0xd97706;
    std::uint32_t cap_hex = 0xf59e0b;
    std::uint32_t beacon_hex = 0xf59e0b;
    switch (npc.role) {
      case gameplay::SafeZoneNpcRole::TraderGunsmith:
        torso_hex = 0x7c5c2b;   // olive / amber jacket
        vest_hex = 0xd97706;    // amber tactical vest
        cap_hex = 0xf59e0b;     // amber cap
        beacon_hex = 0xf59e0b;  // amber beacon
        break;
      case gameplay::SafeZoneNpcRole::CourierMail:
        torso_hex = 0x155e75;   // deep blue-cyan courier jacket
        vest_hex = 0x06b6d4;    // cyan tactical vest
        cap_hex = 0x38bdf8;     // sky blue cap
        beacon_hex = 0x22d3ee;  // cyan beacon
        break;
      case gameplay::SafeZoneNpcRole::QuestCommander:
        torso_hex = 0x991b1b;   // crimson commander coat
        vest_hex = 0xfacc15;    // gold tactical vest
        cap_hex = 0xdc2626;     // crimson beret
        beacon_hex = 0xfacc15;  // gold beacon
        break;
      default:
        break;
    }

    while (npc_groups.size() <= i) {
      auto grp = fs::make<fs::Group>();
      grp->name = "safe_zone_npc_" + std::to_string(npc_groups.size());

      // 0) Grounded base ring around feet.
      auto ring_geo = fs::torusGeometry(0.54, 0.035, 8, 28);
      ring_geo->rotateX(kPi * 0.5);
      auto ring_mat = fs::basic({
          .color = fs::Color(beacon_hex),
          .transparent = true,
          .opacity = 0.80,
          .fog = false,
          .name = "npc_base_ring",
      });
      auto ring = fs::make<fs::Mesh>(ring_geo, ring_mat);
      ring->name = "npc_base_ring";
      ring->position.set(0.0, 0.04, 0.0);
      ring->castShadow = false;
      ring->receiveShadow = false;
      grp->add(ring);

      // 1) Legs.
      auto legs_grp = fs::make<fs::Group>();
      legs_grp->name = "npc_legs";
      legs_grp->position.set(0.0, 0.05, 0.0);
      auto leg_geo = fs::boxGeometry(0.18, 0.82, 0.20);
      auto leg_mat = fs::lambert({
          .color = fs::Color(0x242c38),
          .name = "npc_leg_material",
      });
      auto left_leg = fs::make<fs::Mesh>(leg_geo, leg_mat);
      left_leg->name = "npc_left_leg";
      left_leg->position.set(-0.14, 0.41, 0.0);
      left_leg->castShadow = true;
      left_leg->receiveShadow = true;
      legs_grp->add(left_leg);

      auto right_leg = fs::make<fs::Mesh>(leg_geo, leg_mat);
      right_leg->name = "npc_right_leg";
      right_leg->position.set(0.14, 0.41, 0.0);
      right_leg->castShadow = true;
      right_leg->receiveShadow = true;
      legs_grp->add(right_leg);
      grp->add(legs_grp);

      // 2) Torso.
      auto torso_geo = fs::boxGeometry(0.52, 0.62, 0.28);
      auto torso_mat = fs::lambert({
          .color = fs::Color(torso_hex),
          .name = "npc_torso_material",
      });
      auto torso = fs::make<fs::Mesh>(torso_geo, torso_mat);
      torso->name = "npc_torso";
      torso->position.set(0.0, 1.19, 0.0);
      torso->castShadow = true;
      torso->receiveShadow = true;
      grp->add(torso);

      // 3) Tactical vest.
      auto vest_geo = fs::boxGeometry(0.58, 0.44, 0.34);
      auto vest_mat = fs::phong({
          .color = fs::Color(vest_hex),
          .specular = fs::Color(0x666666),
          .shininess = 32.0,
          .name = "npc_vest_material",
      });
      auto vest = fs::make<fs::Mesh>(vest_geo, vest_mat);
      vest->name = "npc_tactical_vest";
      vest->position.set(0.0, 1.24, 0.0);
      vest->castShadow = true;
      vest->receiveShadow = true;
      grp->add(vest);

      // 4) Head + cap/beret.
      auto head_grp = fs::make<fs::Group>();
      head_grp->name = "npc_head";
      head_grp->position.set(0.0, 1.66, 0.0);

      auto head_geo = fs::sphereGeometry(0.155, 14, 10);
      auto head_mat = fs::lambert({
          .color = fs::Color(0xd6b096),
          .name = "npc_head_material",
      });
      auto head = fs::make<fs::Mesh>(head_geo, head_mat);
      head->name = "npc_head_mesh";
      head->castShadow = true;
      head->receiveShadow = true;
      head_grp->add(head);

      auto cap_geo = fs::cylinderGeometry(0.17, 0.175, 0.11, 14, 1, false);
      auto cap_mat = fs::lambert({
          .color = fs::Color(cap_hex),
          .name = "npc_cap_material",
      });
      auto cap = fs::make<fs::Mesh>(cap_geo, cap_mat);
      cap->name = "npc_cap";
      cap->position.set(0.0, 0.16, 0.0);
      cap->castShadow = true;
      cap->receiveShadow = true;
      head_grp->add(cap);
      grp->add(head_grp);

      // 5) Floating glowing role diamond beacon above the head (y = 2.15 m).
      auto beacon_geo = fs::polyhedronGeometry(
          {0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, -1.0, 0.0, 0.0,
           0.0, 0.0, -1.0, 0.0, -1.0, 0.0},
          {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1, 5, 2, 1, 5, 3, 2, 5, 4, 3, 5, 1, 4},
          0.20,
          0);
      auto beacon_mat = fs::basic({
          .color = fs::Color(beacon_hex),
          .fog = false,
          .name = "npc_role_beacon",
      });
      auto beacon = fs::make<fs::Mesh>(beacon_geo, beacon_mat);
      beacon->name = "npc_role_beacon";
      beacon->position.set(0.0, 2.15, 0.0);
      beacon->castShadow = false;
      beacon->receiveShadow = false;
      grp->add(beacon);

      dynamic_group->add(grp);
      npc_groups.push_back(std::move(grp));
    }

    auto& grp = npc_groups[i];
    grp->visible = true;
    grp->position.set(npc.position.x, npc.position.y, npc.position.z);
    grp->rotation.set(0.0, npc.yaw_rad, 0.0);
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["npc_id"] = static_cast<double>(npc.npc_id);
    grp->userData["npc_role"] =
        static_cast<double>(static_cast<std::uint8_t>(npc.role));

    const double phase = elapsed_s * 2.6 + static_cast<double>(npc.npc_id) * 1.1;
    const double breathe = 1.0 + 0.018 * std::sin(phase);

    for (std::size_t c = 0; c < grp->children.size(); ++c) {
      fs::Object3D* child = grp->children[c].get();
      if (!child) {
        continue;
      }
      if (c == 0) {
        // Grounded base ring pulses subtly.
        const double ring_pulse = 1.0 + 0.04 * std::sin(elapsed_s * 3.0 + static_cast<double>(npc.npc_id));
        child->scale.set(ring_pulse, 1.0, ring_pulse);
      } else if (c == 2 || c == 3) {
        // Torso and vest breathe gently.
        child->scale.set(1.0, breathe, 1.0);
      } else if (c == 4) {
        // Head bobs gently with breathing and looks slightly left/right.
        child->position.set(
            0.0,
            1.66 + 0.012 * std::sin(phase),
            0.0);
        child->rotation.set(0.0, 0.10 * std::sin(elapsed_s * 0.9 + static_cast<double>(npc.npc_id)), 0.0);
      } else if (c == 5) {
        // Floating role diamond beacon gently bobs and spins at y = 2.15 m.
        const double bob_y = 2.15 + 0.08 * std::sin(elapsed_s * 2.8 + static_cast<double>(npc.npc_id));
        child->position.set(0.0, bob_y, 0.0);
        child->rotation.set(0.0, elapsed_s * 1.8 + static_cast<double>(npc.npc_id) * 0.7, 0.0);
        const double s = 1.0 + 0.10 * std::sin(elapsed_s * 4.2 + static_cast<double>(npc.npc_id));
        child->scale.set(s, s, s);
      }
    }
  }

  for (std::size_t i = list.size(); i < npc_groups.size(); ++i) {
    if (npc_groups[i]) {
      npc_groups[i]->visible = false;
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncInteractiveWorld(
    const gameplay::InteractiveWorldSystem& iw, double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }

  // 1) Interactive Doors: steel frame + hinged leaf panel + status LED.
  {
    const auto& doors = iw.doors();
    for (std::size_t i = 0; i < doors.size(); ++i) {
      const gameplay::InteractiveDoor& door = doors[i];

      while (door_groups.size() <= i) {
        auto grp = fs::make<fs::Group>();
        grp->name = "interactive_door_" + std::to_string(door_groups.size());

        auto mat_frame = fs::phong({
            .color = fs::Color(0x3b434f),
            .specular = fs::Color(0x9aa4b2),
            .shininess = 52.0,
            .name = "door_steel_frame",
        });
        auto mat_leaf = fs::phong({
            .color = fs::Color(0x556070),
            .specular = fs::Color(0xa6b2c2),
            .shininess = 44.0,
            .name = "door_armored_leaf",
        });
        auto mat_kick = fs::phong({
            .color = fs::Color(0x2d343e),
            .specular = fs::Color(0x8892a0),
            .shininess = 60.0,
            .name = "door_kick_plate",
        });
        auto mat_handle = fs::phong({
            .color = fs::Color(0xc8a14b),
            .specular = fs::Color(0xfff0c0),
            .shininess = 85.0,
            .name = "door_handle_brass",
        });

        // Child 0: steel door frame (posts + top lintel).
        auto frame_grp = fs::make<fs::Group>();
        frame_grp->name = "door_frame";
        {
          auto post_geo = fs::boxGeometry(0.11, 2.32, 0.19);
          auto left_post = fs::make<fs::Mesh>(post_geo, mat_frame);
          left_post->name = "door_frame_post_left";
          left_post->position.set(0.0, 1.16, 0.0);
          left_post->castShadow = true;
          left_post->receiveShadow = true;
          frame_grp->add(left_post);

          auto right_post = fs::make<fs::Mesh>(post_geo, mat_frame);
          right_post->name = "door_frame_post_right";
          right_post->position.set(1.24, 1.16, 0.0);
          right_post->castShadow = true;
          right_post->receiveShadow = true;
          frame_grp->add(right_post);

          auto lintel = fs::make<fs::Mesh>(
              fs::boxGeometry(1.36, 0.11, 0.19), mat_frame);
          lintel->name = "door_frame_lintel";
          lintel->position.set(0.62, 2.32, 0.0);
          lintel->castShadow = true;
          lintel->receiveShadow = true;
          frame_grp->add(lintel);
        }
        grp->add(frame_grp);

        // Child 1: hinged leaf panel pivoting by open_angle_rad around hinge origin.
        auto leaf_pivot = fs::make<fs::Group>();
        leaf_pivot->name = "door_leaf_pivot";
        {
          auto leaf_slab = fs::make<fs::Mesh>(
              fs::boxGeometry(1.10, 2.16, 0.11), mat_leaf);
          leaf_slab->name = "door_leaf_slab";
          leaf_slab->position.set(0.62, 1.13, 0.0);
          leaf_slab->castShadow = true;
          leaf_slab->receiveShadow = true;
          leaf_pivot->add(leaf_slab);

          auto kick_plate = fs::make<fs::Mesh>(
              fs::boxGeometry(1.00, 0.48, 0.125), mat_kick);
          kick_plate->name = "door_leaf_kick_plate";
          kick_plate->position.set(0.62, 0.30, 0.0);
          kick_plate->castShadow = true;
          kick_plate->receiveShadow = true;
          leaf_pivot->add(kick_plate);

          auto handle_geo = fs::boxGeometry(0.06, 0.18, 0.08);
          auto handle_front = fs::make<fs::Mesh>(handle_geo, mat_handle);
          handle_front->name = "door_handle_front";
          handle_front->position.set(1.10, 1.08, -0.10);
          leaf_pivot->add(handle_front);

          auto handle_back = fs::make<fs::Mesh>(handle_geo, mat_handle);
          handle_back->name = "door_handle_back";
          handle_back->position.set(1.10, 1.08, 0.10);
          leaf_pivot->add(handle_back);
        }
        grp->add(leaf_pivot);

        // Child 2: glowing status LED (red when locked, emerald when unlocked/open).
        auto led_mat = fs::basic({
            .color = fs::Color(0x22e06c),
            .fog = false,
            .name = "door_status_led",
        });
        auto led = fs::make<fs::Mesh>(
            fs::boxGeometry(0.14, 0.22, 0.04), led_mat);
        led->name = "door_status_led";
        led->position.set(1.24, 1.56, -0.115);
        led->castShadow = false;
        led->receiveShadow = false;
        grp->add(led);

        dynamic_group->add(grp);
        door_groups.push_back(std::move(grp));
      }

      auto& grp = door_groups[i];
      grp->visible = true;
      grp->position.set(door.hinge_pos.x, door.hinge_pos.y, door.hinge_pos.z);
      grp->rotation.set(0.0, door.base_yaw_rad, 0.0);
      grp->scale.set(
          std::max(0.25, door.half_extents.x / 0.62),
          std::max(0.25, door.half_extents.y / 1.15),
          std::max(0.25, door.half_extents.z / 0.08));
      grp->userData["door_id"] = static_cast<double>(door.door_id);
      grp->userData["is_open"] = door.is_open ? 1.0 : 0.0;
      grp->userData["locked"] = door.locked ? 1.0 : 0.0;
      grp->userData["base_yaw_rad"] = door.base_yaw_rad;
      grp->userData["open_angle_rad"] = door.open_angle_rad;

      if (grp->children.size() >= 3u && grp->children[0] && grp->children[1] &&
          grp->children[2]) {
        // Hinged leaf pivots by open_angle_rad relative to base_yaw_rad on root.
        grp->children[1]->rotation.set(0.0, door.open_angle_rad, 0.0);
        grp->children[1]->userData["open_angle_rad"] = door.open_angle_rad;
        grp->children[1]->userData["world_yaw_rad"] = door.base_yaw_rad + door.open_angle_rad;

        const std::uint32_t led_hex = door.locked ? 0xff3b30u : 0x22e06cu;
        if (auto led_mesh = std::dynamic_pointer_cast<fs::Mesh>(grp->children[2])) {
          if (led_mesh->material) {
            led_mesh->material->color.setHex(led_hex);
          }
        }
      }
    }
    for (std::size_t i = doors.size(); i < door_groups.size(); ++i) {
      if (door_groups[i]) {
        door_groups[i]->visible = false;
      }
    }
  }

  // 2) Floor Power Breakers: electrical cabinet + toggle lever + status LED.
  {
    const auto& breakers = iw.breakers();
    for (std::size_t i = 0; i < breakers.size(); ++i) {
      const gameplay::PowerBreakerBox& br = breakers[i];

      while (breaker_groups.size() <= i) {
        auto grp = fs::make<fs::Group>();
        grp->name = "power_breaker_" + std::to_string(breaker_groups.size());

        auto mat_cabinet = fs::phong({
            .color = fs::Color(0x353d48),
            .specular = fs::Color(0x8c96a4),
            .shininess = 40.0,
            .name = "breaker_cabinet_steel",
        });
        auto mat_warning = fs::lambert({
            .color = fs::Color(0xf5c518),
            .name = "breaker_warning_band",
        });
        auto mat_lever = fs::phong({
            .color = fs::Color(0xff7a1a),
            .specular = fs::Color(0xffd6a8),
            .shininess = 65.0,
            .name = "breaker_lever_handle",
        });
        auto mat_grip = fs::lambert({
            .color = fs::Color(0x1b1f26),
            .name = "breaker_lever_grip",
        });

        // Child 0: industrial cabinet body + hazard band.
        auto cabinet = fs::make<fs::Group>();
        cabinet->name = "breaker_cabinet";
        {
          auto body = fs::make<fs::Mesh>(
              fs::boxGeometry(0.58, 0.86, 0.32), mat_cabinet);
          body->name = "breaker_cabinet_body";
          body->position.set(0.0, 0.86, 0.0);
          body->castShadow = true;
          body->receiveShadow = true;
          cabinet->add(body);

          auto cap = fs::make<fs::Mesh>(
              fs::boxGeometry(0.66, 0.07, 0.38), mat_cabinet);
          cap->name = "breaker_cabinet_cap";
          cap->position.set(0.0, 1.32, 0.0);
          cap->castShadow = true;
          cap->receiveShadow = true;
          cabinet->add(cap);

          auto stripe = fs::make<fs::Mesh>(
              fs::boxGeometry(0.48, 0.14, 0.025), mat_warning);
          stripe->name = "breaker_warning_stripe";
          stripe->position.set(0.0, 0.56, -0.17);
          cabinet->add(stripe);
        }
        grp->add(cabinet);

        // Child 1: lever pivot handle (rotated up when powered, down when off).
        auto lever_pivot = fs::make<fs::Group>();
        lever_pivot->name = "breaker_lever_pivot";
        lever_pivot->position.set(0.0, 0.95, -0.18);
        {
          auto arm = fs::make<fs::Mesh>(
              fs::boxGeometry(0.065, 0.075, 0.14), mat_lever);
          arm->name = "breaker_lever_arm";
          arm->position.set(0.0, 0.0, -0.055);
          arm->castShadow = true;
          lever_pivot->add(arm);

          auto knob = fs::make<fs::Mesh>(
              fs::boxGeometry(0.13, 0.085, 0.06), mat_grip);
          knob->name = "breaker_lever_knob";
          knob->position.set(0.0, 0.0, -0.115);
          knob->castShadow = true;
          lever_pivot->add(knob);
        }
        grp->add(lever_pivot);

        // Child 2: glowing power status indicator (green ON, red OFF).
        auto ind_mat = fs::basic({
            .color = fs::Color(0x22e06c),
            .fog = false,
            .name = "breaker_status_indicator",
        });
        auto indicator = fs::make<fs::Mesh>(
            fs::boxGeometry(0.20, 0.10, 0.03), ind_mat);
        indicator->name = "breaker_status_indicator";
        indicator->position.set(0.0, 1.16, -0.18);
        indicator->castShadow = false;
        indicator->receiveShadow = false;
        grp->add(indicator);

        dynamic_group->add(grp);
        breaker_groups.push_back(std::move(grp));
      }

      auto& grp = breaker_groups[i];
      grp->visible = true;
      grp->position.set(br.position.x, br.position.y, br.position.z);
      grp->rotation.set(0.0, 0.0, 0.0);
      grp->scale.set(1.0, 1.0, 1.0);
      grp->userData["breaker_id"] = static_cast<double>(br.breaker_id);
      grp->userData["floor_index"] = static_cast<double>(br.floor_index);
      grp->userData["power_on"] = br.power_on ? 1.0 : 0.0;

      if (grp->children.size() >= 3u && grp->children[1] && grp->children[2]) {
        const double lever_angle = br.power_on ? 0.75 : -0.75;
        grp->children[1]->rotation.set(lever_angle, 0.0, 0.0);
        grp->children[1]->userData["power_on"] = br.power_on ? 1.0 : 0.0;

        const std::uint32_t ind_hex = br.power_on ? 0x22e06cu : 0xff3b30u;
        if (auto ind_mesh = std::dynamic_pointer_cast<fs::Mesh>(grp->children[2])) {
          if (ind_mesh->material) {
            ind_mesh->material->color.setHex(ind_hex);
          }
        }
      }
    }
    for (std::size_t i = breakers.size(); i < breaker_groups.size(); ++i) {
      if (breaker_groups[i]) {
        breaker_groups[i]->visible = false;
      }
    }
  }

  // 3) Hazard Zones: pulsing translucent perimeter cylinder + swirling inner core disc.
  {
    const auto& hazards = iw.hazards();
    for (std::size_t i = 0; i < hazards.size(); ++i) {
      const gameplay::HazardZone& hz = hazards[i];

      while (hazard_groups.size() <= i) {
        auto grp = fs::make<fs::Group>();
        grp->name = "hazard_zone_" + std::to_string(hazard_groups.size());

        auto perimeter_mat = fs::basic({
            .color = fs::Color(0x39ff14),
            .transparent = true,
            .opacity = 0.22,
            .side = fs::Side::Double,
            .depthWrite = false,
            .fog = false,
            .blending = fs::Blending::Additive,
            .name = "hazard_perimeter_cylinder",
        });
        auto perimeter = fs::make<fs::Mesh>(
            fs::cylinderGeometry(1.0, 1.0, 2.6, 28, 1, true),
            perimeter_mat);
        perimeter->name = "hazard_perimeter_cylinder";
        perimeter->position.set(0.0, 1.3, 0.0);
        perimeter->castShadow = false;
        perimeter->receiveShadow = false;
        grp->add(perimeter);

        auto core_mat = fs::basic({
            .color = fs::Color(0x39ff14),
            .transparent = true,
            .opacity = 0.38,
            .side = fs::Side::Double,
            .depthWrite = false,
            .fog = false,
            .blending = fs::Blending::Additive,
            .name = "hazard_inner_core_disc",
        });
        auto core_disc = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.62, 0.62, 0.14, 24, 1, false),
            core_mat);
        core_disc->name = "hazard_inner_core_disc";
        core_disc->position.set(0.0, 0.10, 0.0);
        core_disc->castShadow = false;
        core_disc->receiveShadow = false;
        grp->add(core_disc);

        auto swirl_mat = fs::basic({
            .color = fs::Color(0x39ff14),
            .transparent = true,
            .opacity = 0.26,
            .side = fs::Side::Double,
            .depthWrite = false,
            .fog = false,
            .blending = fs::Blending::Additive,
            .name = "hazard_inner_swirl",
        });
        auto swirl = fs::make<fs::Mesh>(
            fs::cylinderGeometry(0.36, 0.56, 1.85, 20, 1, true),
            swirl_mat);
        swirl->name = "hazard_inner_swirl";
        swirl->position.set(0.0, 1.02, 0.0);
        swirl->castShadow = false;
        swirl->receiveShadow = false;
        grp->add(swirl);

        dynamic_group->add(grp);
        hazard_groups.push_back(std::move(grp));
      }

      std::uint32_t hazard_hex = 0x39ff14u;  // toxic green
      double swirl_speed = 2.0;
      switch (hz.kind) {
        case gameplay::HazardKind::ToxicGas:
          hazard_hex = 0x39ff14u;
          swirl_speed = 1.7;
          break;
        case gameplay::HazardKind::Radiation:
          hazard_hex = 0xfacc15u;
          swirl_speed = 2.4;
          break;
        case gameplay::HazardKind::ElectricAnomaly:
          hazard_hex = 0x22d3eeu;
          swirl_speed = 4.6;
          break;
        default:
          break;
      }

      auto& grp = hazard_groups[i];
      const double rad = std::max(0.4, hz.radius_m);
      grp->visible = true;
      grp->position.set(hz.center.x, hz.center.y, hz.center.z);
      grp->rotation.set(0.0, 0.0, 0.0);
      grp->scale.set(rad, 1.0, rad);
      grp->userData["hazard_id"] = static_cast<double>(hz.hazard_id);
      grp->userData["hazard_kind"] =
          static_cast<double>(static_cast<std::uint8_t>(hz.kind));
      grp->userData["radius_m"] = hz.radius_m;

      const double phase = elapsed_s * 3.6 + static_cast<double>(hz.hazard_id) * 0.9;
      const double pulse = 0.5 + 0.5 * std::sin(phase);

      if (grp->children.size() >= 3u && grp->children[0] && grp->children[1] &&
          grp->children[2]) {
        // Perimeter cylinder pulses opacity and height subtly.
        grp->children[0]->scale.set(1.0 + 0.03 * pulse, 1.0 + 0.04 * pulse, 1.0 + 0.03 * pulse);
        if (auto perim = std::dynamic_pointer_cast<fs::Mesh>(grp->children[0])) {
          if (perim->material) {
            perim->material->color.setHex(hazard_hex);
            perim->material->opacity = 0.18 + 0.14 * pulse;
          }
        }

        // Inner core disc swirls continuously.
        grp->children[1]->rotation.set(0.0, elapsed_s * swirl_speed + static_cast<double>(i), 0.0);
        const double disc_s = 0.92 + 0.16 * pulse;
        grp->children[1]->scale.set(disc_s, 1.0, disc_s);
        if (auto disc = std::dynamic_pointer_cast<fs::Mesh>(grp->children[1])) {
          if (disc->material) {
            disc->material->color.setHex(hazard_hex);
            disc->material->opacity = 0.30 + 0.20 * pulse;
          }
        }

        // Inner swirl column rotates opposite direction with crackle pulse.
        grp->children[2]->rotation.set(0.0, -elapsed_s * swirl_speed * 1.35 - static_cast<double>(i), 0.0);
        const double swirl_s = 0.86 + 0.24 * pulse;
        grp->children[2]->scale.set(swirl_s, 1.0, swirl_s);
        if (auto sw = std::dynamic_pointer_cast<fs::Mesh>(grp->children[2])) {
          if (sw->material) {
            sw->material->color.setHex(hazard_hex);
            sw->material->opacity = 0.20 + 0.16 * pulse;
          }
        }
      }
    }
    for (std::size_t i = hazards.size(); i < hazard_groups.size(); ++i) {
      if (hazard_groups[i]) {
        hazard_groups[i]->visible = false;
      }
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

namespace {

constexpr double kHalfPi = 0.5 * kPi;
constexpr double kAirdropSmokeHeightM = 6.4;

std::shared_ptr<fs::Mesh> makeSceneBoxMesh(const fs::Vector3& center,
                                           const fs::Vector3& half_extents,
                                           const fs::MaterialPtr& material,
                                           const std::string& name,
                                           bool cast_shadow = true) {
  auto geometry = fs::boxGeometry(half_extents.x * 2.0,
                                  half_extents.y * 2.0,
                                  half_extents.z * 2.0);
  auto mesh = fs::make<fs::Mesh>(geometry, material);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = cast_shadow;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> makeSceneCylinderY(double radius_top,
                                             double radius_bottom,
                                             double height,
                                             const fs::Vector3& center,
                                             const fs::MaterialPtr& material,
                                             const std::string& name,
                                             int segments = 12) {
  auto geometry =
      fs::cylinderGeometry(radius_top, radius_bottom, height, segments, 1, false);
  auto mesh = fs::make<fs::Mesh>(geometry, material);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = true;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> makeSceneCylinderZ(double radius,
                                             double length,
                                             const fs::Vector3& center,
                                             const fs::MaterialPtr& material,
                                             const std::string& name,
                                             int segments = 12) {
  auto geometry = fs::cylinderGeometry(radius, radius, length, segments, 1, false);
  auto mesh = fs::make<fs::Mesh>(geometry, material);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->rotation.set(kHalfPi, 0.0, 0.0);
  mesh->castShadow = true;
  mesh->receiveShadow = false;
  return mesh;
}

std::shared_ptr<fs::Mesh> makeSceneSphere(double radius,
                                          const fs::Vector3& center,
                                          const fs::MaterialPtr& material,
                                          const std::string& name,
                                          int width_segments = 12,
                                          int height_segments = 10) {
  auto geometry = fs::sphereGeometry(radius, width_segments, height_segments);
  auto mesh = fs::make<fs::Mesh>(geometry, material);
  mesh->name = name;
  mesh->position.copy(center);
  mesh->castShadow = true;
  mesh->receiveShadow = false;
  return mesh;
}

/** Ceiling bracket (child 0) plus a pan/tilt head (child 1) carrying body, LED and vision cone. */
std::shared_ptr<fs::Group> buildSecurityCameraGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "security_camera_group";

  auto mat_bracket = fs::phong({
      .color = fs::Color(0x2c323b),
      .specular = fs::Color(0x7d8794),
      .shininess = 46.0,
      .name = "camera_ceiling_bracket",
  });
  auto mat_body = fs::phong({
      .color = fs::Color(0xd7dce3),
      .specular = fs::Color(0xf2f6fb),
      .shininess = 64.0,
      .name = "camera_body_shell",
  });
  auto mat_lens = fs::phong({
      .color = fs::Color(0x11161d),
      .specular = fs::Color(0x8fa8c8),
      .shininess = 96.0,
      .name = "camera_lens_glass",
  });
  auto mat_led = fs::basic({
      .color = fs::Color(0x22e06c),
      .fog = false,
      .name = "camera_status_led",
  });
  auto mat_cone = fs::basic({
      .color = fs::Color(0x35d07a),
      .transparent = true,
      .opacity = 0.10,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .name = "camera_vision_cone",
  });

  // 0) Ceiling mount plate, drop arm and pivot collar.
  auto bracket = fs::make<fs::Group>();
  bracket->name = "camera_ceiling_bracket";
  bracket->add(
      makeSceneBoxMesh({0.0, 0.02, 0.0}, {0.17, 0.025, 0.17}, mat_bracket,
                       "camera_mount_plate"),
      makeSceneCylinderY(0.032, 0.032, 0.26, {0.0, -0.13, 0.0}, mat_bracket,
                         "camera_drop_arm", 10),
      makeSceneCylinderY(0.085, 0.085, 0.05, {0.0, -0.27, 0.0}, mat_bracket,
                         "camera_pivot_collar", 12));
  group->add(bracket);

  // 1) Pan/tilt head: ball joint, housing, lens hood, glass, LED and vision cone.
  auto head = fs::make<fs::Group>();
  head->name = "camera_head";
  head->position.set(0.0, -0.30, 0.0);
  head->rotation.order(fs::Euler::YXZ);
  head->add(
      makeSceneSphere(0.048, {0.0, 0.0, 0.0}, mat_bracket, "camera_ball_joint", 10, 8),
      makeSceneBoxMesh({0.0, -0.02, -0.10}, {0.11, 0.085, 0.17}, mat_body,
                       "camera_housing"),
      makeSceneCylinderZ(0.072, 0.10, {0.0, -0.02, -0.30}, mat_body,
                         "camera_lens_hood", 12),
      makeSceneCylinderZ(0.056, 0.03, {0.0, -0.02, -0.355}, mat_lens,
                         "camera_lens_glass", 12));
  auto led = makeSceneSphere(0.026, {0.085, 0.055, -0.16}, mat_led,
                             "camera_status_led", 10, 8);
  led->castShadow = false;
  head->add(led);

  // Unit cone baked so its apex sits at the head origin and it opens along -Z.
  auto cone_geometry = fs::coneGeometry(1.0, 1.0, 22, 1, true);
  cone_geometry->rotateX(kHalfPi);
  cone_geometry->translate(0.0, 0.0, -0.5);
  auto cone = fs::make<fs::Mesh>(cone_geometry, mat_cone);
  cone->name = "camera_vision_cone";
  cone->position.set(0.0, -0.02, 0.0);
  cone->castShadow = false;
  cone->receiveShadow = false;
  head->add(cone);

  group->add(head);
  return group;
}

/** Heavy tripod base (child 0) plus a rotating armored head (child 1) with twin barrels. */
std::shared_ptr<fs::Group> buildAutoTurretGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "auto_turret_group";

  auto mat_frame = fs::phong({
      .color = fs::Color(0x39424d),
      .specular = fs::Color(0x9aa6b3),
      .shininess = 52.0,
      .name = "turret_tripod_frame",
  });
  auto mat_armor = fs::phong({
      .color = fs::Color(0x2b3138),
      .specular = fs::Color(0xa7b3c2),
      .shininess = 72.0,
      .name = "turret_armored_housing",
  });
  auto mat_barrel = fs::phong({
      .color = fs::Color(0x15181d),
      .specular = fs::Color(0x8b97a6),
      .shininess = 88.0,
      .name = "turret_twin_barrels",
  });
  auto mat_targeter = fs::basic({
      .color = fs::Color(0xffb020),
      .fog = false,
      .name = "turret_targeter_led",
  });

  // 0) Heavy tripod base: ground plate, pedestal and three splayed legs.
  auto base = fs::make<fs::Group>();
  base->name = "turret_tripod_base";
  base->add(
      makeSceneCylinderY(0.34, 0.40, 0.12, {0.0, 0.06, 0.0}, mat_frame,
                         "turret_base_plate", 16),
      makeSceneCylinderY(0.11, 0.16, 0.56, {0.0, 0.40, 0.0}, mat_frame,
                         "turret_pedestal", 12));
  for (int i = 0; i < 3; ++i) {
    auto leg_root = fs::make<fs::Group>();
    leg_root->name = "turret_leg_root_" + std::to_string(i);
    leg_root->rotation.set(0.0, 2.0943951023931953 * static_cast<double>(i) + 0.35, 0.0);
    auto leg = makeSceneCylinderY(0.040, 0.055, 0.86, {0.0, 0.34, 0.30}, mat_frame,
                                  "turret_tripod_leg_" + std::to_string(i), 8);
    leg->rotation.set(-0.62, 0.0, 0.0);
    auto foot = makeSceneBoxMesh({0.0, 0.03, 0.60}, {0.10, 0.03, 0.14}, mat_armor,
                                 "turret_tripod_foot_" + std::to_string(i));
    leg_root->add(leg, foot);
    base->add(leg_root);
  }
  group->add(base);

  // 1) Rotating head: yaw ring, armored housing, ammo feed, twin barrels and targeter LED.
  auto head = fs::make<fs::Group>();
  head->name = "turret_head";
  head->position.set(0.0, 0.72, 0.0);
  head->rotation.order(fs::Euler::YXZ);
  head->add(
      makeSceneCylinderY(0.16, 0.19, 0.10, {0.0, -0.05, 0.0}, mat_frame,
                         "turret_yaw_ring", 14),
      makeSceneBoxMesh({0.0, 0.10, 0.02}, {0.24, 0.16, 0.26}, mat_armor,
                       "turret_armored_housing"),
      makeSceneBoxMesh({0.0, 0.235, 0.10}, {0.17, 0.05, 0.15}, mat_armor,
                       "turret_ammo_feed"));
  const double barrel_xs[2] = {-0.095, 0.095};
  for (int i = 0; i < 2; ++i) {
    head->add(
        makeSceneCylinderZ(0.043, 0.60, {barrel_xs[i], 0.10, -0.52}, mat_barrel,
                           "turret_barrel_" + std::to_string(i), 10),
        makeSceneCylinderZ(0.057, 0.07, {barrel_xs[i], 0.10, -0.845}, mat_barrel,
                           "turret_muzzle_ring_" + std::to_string(i), 10));
  }
  auto targeter = makeSceneSphere(0.030, {0.0, 0.235, -0.22}, mat_targeter,
                                  "turret_targeter_led", 10, 8);
  targeter->castShadow = false;
  head->add(targeter);
  group->add(head);
  return group;
}

/** Military drop pallet (child 0) and parachute canopy (child 1, hidden after landing). */
std::shared_ptr<fs::Group> buildAirdropCrateGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "airdrop_crate_group";

  auto mat_pallet = fs::lambert({
      .color = fs::Color(0x4a3b28),
      .name = "airdrop_wood_pallet",
  });
  auto mat_crate = fs::lambert({
      .color = fs::Color(0x4e5a34),
      .name = "airdrop_olive_canvas",
  });
  auto mat_orange = fs::lambert({
      .color = fs::Color(0xd2691e),
      .name = "airdrop_orange_band",
  });
  auto mat_metal = fs::phong({
      .color = fs::Color(0x6a7078),
      .specular = fs::Color(0xc9d2dc),
      .shininess = 58.0,
      .name = "airdrop_steel_banding",
  });
  auto mat_chute = fs::lambert({
      .color = fs::Color(0xe8e2d4),
      .transparent = true,
      .opacity = 0.94,
      .side = fs::Side::Double,
      .name = "airdrop_parachute_canopy",
  });
  auto mat_cord = fs::lambert({
      .color = fs::Color(0x9aa0a6),
      .name = "airdrop_parachute_cord",
  });

  // 0) Drop pallet, olive crate body, orange ID bands and steel lid rim.
  auto body = fs::make<fs::Group>();
  body->name = "airdrop_crate_body";
  body->add(
      makeSceneBoxMesh({0.0, 0.07, 0.0}, {0.78, 0.07, 0.78}, mat_pallet,
                       "airdrop_drop_pallet"),
      makeSceneBoxMesh({0.0, 0.58, 0.0}, {0.52, 0.44, 0.52}, mat_crate,
                       "airdrop_crate_box"),
      makeSceneBoxMesh({0.0, 0.30, 0.0}, {0.535, 0.05, 0.535}, mat_orange,
                       "airdrop_orange_band_low"),
      makeSceneBoxMesh({0.0, 0.58, 0.0}, {0.545, 0.07, 0.545}, mat_orange,
                       "airdrop_orange_band_mid"),
      makeSceneBoxMesh({0.0, 0.86, 0.0}, {0.535, 0.05, 0.535}, mat_orange,
                       "airdrop_orange_band_high"),
      makeSceneBoxMesh({0.0, 1.03, 0.0}, {0.56, 0.03, 0.56}, mat_metal,
                       "airdrop_lid_rim"));
  group->add(body);

  // 1) Parachute canopy with four shroud lines down to the crate corners.
  auto chute = fs::make<fs::Group>();
  chute->name = "airdrop_parachute";
  chute->position.set(0.0, 4.36, 0.0);
  auto canopy = fs::make<fs::Mesh>(
      fs::sphereGeometry(2.30, 22, 12, 0.0, kPi * 2.0, 0.0, kHalfPi), mat_chute);
  canopy->name = "airdrop_canopy";
  canopy->castShadow = true;
  canopy->receiveShadow = false;
  chute->add(canopy);
  const double anchor_xz[4][2] = {{-0.62, -0.62}, {0.62, -0.62}, {0.62, 0.62}, {-0.62, 0.62}};
  for (int i = 0; i < 4; ++i) {
    chute->add(makeSceneCylinderY(0.012, 0.012, 3.40,
                                  {anchor_xz[i][0], -1.68, anchor_xz[i][1]}, mat_cord,
                                  "airdrop_shroud_" + std::to_string(i), 6));
  }
  group->add(chute);

  return group;
}

/** Tall translucent orange smoke beacon column marked from the landed crate. */
std::shared_ptr<fs::Mesh> buildAirdropSmokeColumn() {
  auto material = fs::basic({
      .color = fs::Color(0xf97316),
      .transparent = true,
      .opacity = 0.32,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .name = "airdrop_smoke_beacon",
  });
  auto mesh = fs::make<fs::Mesh>(
      fs::cylinderGeometry(0.45, 0.85, kAirdropSmokeHeightM, 18, 1, true), material);
  mesh->name = "airdrop_smoke_beacon";
  mesh->castShadow = false;
  mesh->receiveShadow = false;
  return mesh;
}

}  // namespace

void ShooterPeScene::syncSecurityAndEvents(
    const gameplay::SecurityAndEventsSystem& sec, double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }

  const double now_s = std::isfinite(elapsed_s) ? elapsed_s : 0.0;

  // 1) Ceiling security cameras: bracket, pan/tilt head, status LED and sweeping cone.
  {
    const auto& cameras = sec.cameras();
    if (camera_groups.size() != cameras.size()) {
      for (auto& existing : camera_groups) {
        if (existing) {
          existing->removeFromParent();
        }
      }
      camera_groups.clear();
      camera_groups.reserve(cameras.size());
      for (std::size_t i = 0; i < cameras.size(); ++i) {
        auto group = buildSecurityCameraGroup();
        group->name = "security_camera_" + std::to_string(i);
        dynamic_group->add(group);
        camera_groups.push_back(std::move(group));
      }
    }

    for (std::size_t i = 0; i < cameras.size(); ++i) {
      const gameplay::SecurityCamera& cam = cameras[i];
      auto& group = camera_groups[i];
      if (!group) {
        continue;
      }

      const bool online = cam.powered && !cam.destroyed;

      group->visible = true;
      group->position.set(cam.mount_pos.x, cam.mount_pos.y, cam.mount_pos.z);
      group->rotation.set(0.0, 0.0, 0.0);
      group->scale.set(1.0, 1.0, 1.0);
      group->userData["camera_id"] = static_cast<double>(cam.camera_id);
      group->userData["floor_index"] = static_cast<double>(cam.floor_index);
      group->userData["destroyed"] = cam.destroyed ? 1.0 : 0.0;
      group->userData["powered"] = cam.powered ? 1.0 : 0.0;
      group->userData["alerted"] = cam.alerted ? 1.0 : 0.0;
      group->userData["alert_level"] = cam.alert_level;
      group->userData["current_yaw_rad"] = cam.current_yaw_rad;
      group->userData["pitch_down_rad"] = cam.pitch_down_rad;
      group->userData["detection_range_m"] = cam.detection_range_m;
      group->userData["cone_half_angle_rad"] = cam.cone_half_angle_rad;

      if (group->children.size() < 2u || !group->children[1]) {
        continue;
      }
      fs::Object3D& head = *group->children[1];
      head.position.set(0.0, -0.30, 0.0);
      head.rotation.set(std::clamp(cam.pitch_down_rad, -1.15, 0.45),
                        cam.current_yaw_rad, 0.0);
      head.userData["yaw_rad"] = cam.current_yaw_rad;
      head.userData["pitch_rad"] = cam.pitch_down_rad;
      head.userData["powered"] = cam.powered ? 1.0 : 0.0;

      std::uint32_t led_hex = 0x2b3038u;
      std::uint32_t cone_hex = 0x35d07au;
      double cone_opacity = 0.0;
      if (online) {
        if (cam.alerted) {
          const double pulse =
              0.5 + 0.5 * std::sin(now_s * 11.0 + static_cast<double>(cam.camera_id) * 1.7);
          led_hex = 0xff2d2du;
          cone_hex = 0xff3b30u;
          cone_opacity = 0.10 + 0.12 * pulse;
        } else {
          led_hex = 0x22e06cu;
          cone_hex = 0x35d07au;
          cone_opacity =
              0.09 + 0.02 * std::sin(now_s * 2.2 + static_cast<double>(cam.camera_id));
        }
      }

      // Head children: 0 ball joint, 1 housing, 2 hood, 3 glass, 4 LED, 5 vision cone.
      if (head.children.size() >= 6u) {
        if (auto led = std::dynamic_pointer_cast<fs::Mesh>(head.children[4])) {
          if (led->material) {
            led->material->color.setHex(led_hex);
            led->material->opacity = online ? 1.0 : 0.55;
          }
        }
        if (auto cone = std::dynamic_pointer_cast<fs::Mesh>(head.children[5])) {
          const double range_m = std::max(1.0, cam.detection_range_m);
          const double half_angle =
              std::clamp(cam.cone_half_angle_rad, 0.05, 1.20);
          const double base_radius_m =
              std::max(0.35, std::tan(half_angle) * range_m);
          cone->visible = online;
          cone->position.set(0.0, -0.02, 0.0);
          cone->scale.set(base_radius_m, base_radius_m, range_m);
          if (cone->material) {
            cone->material->color.setHex(cone_hex);
            cone->material->opacity = cone_opacity;
          }
        }
      }
    }
  }

  // 2) Auto turrets: heavy tripod, rotating armored head, twin barrels and targeter LED.
  {
    const auto& turrets = sec.turrets();
    if (turret_groups.size() != turrets.size()) {
      for (auto& existing : turret_groups) {
        if (existing) {
          existing->removeFromParent();
        }
      }
      turret_groups.clear();
      turret_groups.reserve(turrets.size());
      for (std::size_t i = 0; i < turrets.size(); ++i) {
        auto group = buildAutoTurretGroup();
        group->name = "auto_turret_" + std::to_string(i);
        dynamic_group->add(group);
        turret_groups.push_back(std::move(group));
      }
    }

    for (std::size_t i = 0; i < turrets.size(); ++i) {
      const gameplay::AutoTurret& turret = turrets[i];
      auto& group = turret_groups[i];
      if (!group) {
        continue;
      }

      const bool online = turret.powered && !turret.destroyed;

      group->visible = true;
      group->position.set(turret.base_pos.x, turret.base_pos.y, turret.base_pos.z);
      group->rotation.set(0.0, 0.0, 0.0);
      group->scale.set(1.0, 1.0, 1.0);
      group->userData["turret_id"] = static_cast<double>(turret.turret_id);
      group->userData["floor_index"] = static_cast<double>(turret.floor_index);
      group->userData["destroyed"] = turret.destroyed ? 1.0 : 0.0;
      group->userData["powered"] = turret.powered ? 1.0 : 0.0;
      group->userData["locked_on"] = turret.locked_on ? 1.0 : 0.0;
      group->userData["yaw_rad"] = turret.yaw_rad;
      group->userData["pitch_rad"] = turret.pitch_rad;
      group->userData["range_m"] = turret.range_m;

      if (group->children.size() < 2u || !group->children[1]) {
        continue;
      }
      fs::Object3D& head = *group->children[1];
      head.position.set(0.0, 0.72, 0.0);
      if (online) {
        head.rotation.set(std::clamp(turret.pitch_rad, -0.75, 0.75), turret.yaw_rad, 0.0);
      } else {
        // Unpowered or wrecked turrets droop their barrels onto the deck.
        head.rotation.set(-0.55, turret.yaw_rad, 0.0);
      }
      head.userData["locked_on"] = turret.locked_on ? 1.0 : 0.0;
      head.userData["powered"] = turret.powered ? 1.0 : 0.0;
      head.userData["destroyed"] = turret.destroyed ? 1.0 : 0.0;

      std::uint32_t led_hex = 0x33383fu;
      double led_scale = 1.0;
      if (online) {
        if (turret.locked_on) {
          const double blink = 0.5 + 0.5 * std::sin(now_s * 18.0);
          led_hex = 0xff1a1au;
          led_scale = 1.15 + 0.35 * blink;
        } else {
          led_hex = 0xffb020u;
          led_scale = 1.0 + 0.10 * std::sin(now_s * 3.4);
        }
      }

      // Head children: 0 yaw ring, 1 housing, 2 ammo feed, 3-6 barrels/muzzles, 7 targeter.
      if (head.children.size() >= 8u) {
        if (auto targeter = std::dynamic_pointer_cast<fs::Mesh>(head.children[7])) {
          targeter->scale.set(led_scale, led_scale, led_scale);
          if (targeter->material) {
            targeter->material->color.setHex(led_hex);
            targeter->material->opacity = online ? 1.0 : 0.5;
          }
        }
      }
    }
  }

  // 3) Rooftop airdrop: descending pallet with a parachute, then a smoke beacon.
  {
    const gameplay::AirdropSupplyEvent& drop = sec.airdrop();
    if (drop.active) {
      if (!airdrop_group) {
        airdrop_group = buildAirdropCrateGroup();
        dynamic_group->add(airdrop_group);
      }
      airdrop_group->visible = true;
      airdrop_group->position.set(drop.position.x, drop.position.y, drop.position.z);
      const double chute_yaw = 0.42 * std::sin(now_s * 0.55);
      if (drop.landed) {
        airdrop_group->rotation.set(0.0, chute_yaw, 0.0);
      } else {
        airdrop_group->rotation.set(0.055 * std::sin(now_s * 1.35 + 0.7),
                                    chute_yaw,
                                    0.050 * std::cos(now_s * 1.70));
      }
      airdrop_group->userData["drop_id"] = static_cast<double>(drop.drop_id);
      airdrop_group->userData["landed"] = drop.landed ? 1.0 : 0.0;
      airdrop_group->userData["looted"] = drop.looted ? 1.0 : 0.0;
      airdrop_group->userData["smoke_remaining_s"] = drop.smoke_remaining_s;

      if (airdrop_group->children.size() >= 2u && airdrop_group->children[1]) {
        airdrop_group->children[1]->visible = !drop.landed;
        airdrop_group->children[1]->userData["landed"] = drop.landed ? 1.0 : 0.0;
      }

      if (!airdrop_smoke_mesh) {
        airdrop_smoke_mesh = buildAirdropSmokeColumn();
        dynamic_group->add(airdrop_smoke_mesh);
      }
      const bool smoke_active =
          drop.landed && !drop.looted && drop.smoke_remaining_s > 0.0;
      airdrop_smoke_mesh->visible = smoke_active;
      airdrop_smoke_mesh->userData["drop_id"] = static_cast<double>(drop.drop_id);
      airdrop_smoke_mesh->userData["smoke_remaining_s"] = drop.smoke_remaining_s;
      if (smoke_active) {
        const double ground_y =
            std::isfinite(drop.ground_y) ? drop.ground_y : drop.position.y;
        const double sway_x =
            0.28 * std::sin(now_s * 1.05) + 0.12 * std::sin(now_s * 2.30 + 1.1);
        const double sway_z = 0.18 * std::cos(now_s * 0.90);
        airdrop_smoke_mesh->position.set(drop.position.x + sway_x,
                                         ground_y + kAirdropSmokeHeightM * 0.5,
                                         drop.position.z + sway_z);
        airdrop_smoke_mesh->rotation.set(0.0, now_s * 0.55, 0.085 * std::sin(now_s * 1.40));
        const double pulse = 0.90 + 0.10 * std::sin(now_s * 2.60);
        airdrop_smoke_mesh->scale.set(pulse, 1.0, pulse);
        const double fade = std::clamp(drop.smoke_remaining_s / 6.0, 0.30, 1.0);
        if (airdrop_smoke_mesh->material) {
          airdrop_smoke_mesh->material->opacity = 0.10 + 0.26 * fade;
        }
      }
    } else {
      if (airdrop_group) {
        airdrop_group->visible = false;
      }
      if (airdrop_smoke_mesh) {
        airdrop_smoke_mesh->visible = false;
      }
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

std::size_t ShooterPeScene::initWetnessSurfaces(bool attach_micro_relief) {
  wetness_system.clear();
  if (!scene) {
    return 0;
  }

  auto lowerCopy = [](std::string value) {
    for (char& c : value) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
  };

  // Dynamic entities (characters, tracers, UI markers, VFX) must never be darkened as
  // if they were static wet concrete, so the `dynamic_group` subtree plus the VFX and
  // character rig roots are skipped entirely.
  auto insideDynamicSubtrees = [&](const fs::Object3D& obj) {
    for (const fs::Object3D* node = &obj; node != nullptr; node = node->parent) {
      if (dynamic_group && node == dynamic_group.get()) {
        return true;
      }
      const std::string& node_name = node->name;
      if (node_name == "combat_vfx_group" ||
          node_name == "third_person_operator_root" ||
          node_name == "third_person_world_props" ||
          node_name.rfind("weapon_viewmodel", 0) == 0) {
        return true;
      }
    }
    return false;
  };

  scene->traverse([&](fs::Object3D& obj) {
    if (!obj.isMesh() || !obj.visible || insideDynamicSubtrees(obj)) {
      return;
    }
    auto* mesh = dynamic_cast<fs::Mesh*>(&obj);
    if (!mesh || !mesh->material) {
      return;
    }
    if (obj.type == fs::ObjectType::SkinnedMesh) {
      return;
    }
    const fs::MaterialPtr& material = mesh->material;
    if (material->transparent ||
        (material->type != fs::MaterialType::Lambert &&
         material->type != fs::MaterialType::Phong)) {
      return;
    }
    const std::string mesh_name = lowerCopy(mesh->name);
    const bool metal_like = mesh_name.find("steel") != std::string::npos ||
                            mesh_name.find("metal") != std::string::npos ||
                            mesh_name.find("rail") != std::string::npos ||
                            mesh_name.find("plate") != std::string::npos;
    const double porosity = metal_like ? 0.30 : 0.86;
    const double max_shininess = metal_like ? 120.0 : 165.0;
    wetness_system.registerMaterial(material, porosity, max_shininess,
                                    attach_micro_relief);
  });

  return wetness_system.trackedMaterialCount();
}

void ShooterPeScene::updateSurfaceWetness(double dt_s, double rain_intensity) {
  wetness_system.update(dt_s, rain_intensity);
}

void ShooterPeScene::syncRemotePlayers3P(
    const std::vector<net::ReplicatedEntityState>& remotes,
    EntityId local_id,
    double dt_s) {
  if (!scene || !dynamic_group) {
    return;
  }

  const double dt = std::clamp(dt_s, 0.0, 0.1);

  // Track accumulated walk-cycle phase per remote entity without mutating header layout.
  static std::unordered_map<EntityId, double> s_remote_walk_phase;
  static std::unordered_map<const ShooterPeScene*, EntityId> s_last_local_id;
  if (s_last_local_id.find(this) == s_last_local_id.end() ||
      s_last_local_id[this] != local_id) {
    s_remote_walk_phase.clear();
    s_last_local_id[this] = local_id;
  }

  auto buildRemoteLoadout = [](std::uint8_t active_weapon_id) {
    const std::uint16_t active_id =
        (active_weapon_id >= 1u && active_weapon_id <= 7u)
            ? static_cast<std::uint16_t>(active_weapon_id)
            : 4u;
    const char* active_label = "BOLT RIFLE 7.62";
    switch (active_id) {
      case 1: active_label = "CARBINE 5.56"; break;
      case 2: active_label = "PISTOL 9MM"; break;
      case 3: active_label = "DMR 7.62"; break;
      case 4: active_label = "BOLT RIFLE 7.62"; break;
      case 5: active_label = "SHOTGUN 12G"; break;
      case 6: active_label = "SMG 9MM"; break;
      case 7: active_label = "LAUNCHER 40MM"; break;
      default: active_label = "BOLT RIFLE 7.62"; break;
    }
    std::vector<gameplay::CarriedWeaponEntry> carried;
    carried.reserve(2u);
    carried.push_back(gameplay::CarriedWeaponEntry{
        active_id, gameplay::WeaponMountSlot::ActiveHands, active_label});
    if (active_id == 6u) {
      carried.push_back(gameplay::CarriedWeaponEntry{
          1, gameplay::WeaponMountSlot::BackLeft, "CARBINE 5.56"});
    } else {
      carried.push_back(gameplay::CarriedWeaponEntry{
          6, gameplay::WeaponMountSlot::ChestRig, "SMG 9MM"});
    }
    return carried;
  };

  std::vector<EntityId> active_ids;
  active_ids.reserve(remotes.size());

  for (const net::ReplicatedEntityState& ch : remotes) {
    if (ch.entity_id == local_id || ch.entity_id == kInvalidEntityId) {
      continue;
    }
    active_ids.push_back(ch.entity_id);

    auto it = remote_player_rigs.find(ch.entity_id);
    if (it == remote_player_rigs.end()) {
      render::ThirdPersonCharacterRig rig{};
      rig.init(scene);
      auto inserted = remote_player_rigs.emplace(ch.entity_id, std::move(rig));
      it = inserted.first;
      s_remote_walk_phase[ch.entity_id] = 0.0;
    }

    const std::uint16_t flags = ch.tactical_flags;
    const bool aiming_ads = (flags & net::TacticalNetFlag::kAds) != 0u;
    const bool flashlight_on = (flags & net::TacticalNetFlag::kFlashlight) != 0u;
    const bool laser_on = (flags & net::TacticalNetFlag::kLaser) != 0u;
    const bool blind_fire_active = (flags & net::TacticalNetFlag::kBlindFire) != 0u;
    const bool canted_sight = (flags & net::TacticalNetFlag::kCantedSight) != 0u;
    const bool on_ladder = (flags & net::TacticalNetFlag::kOnLadder) != 0u;
    const bool on_zipline = (flags & net::TacticalNetFlag::kOnZipline) != 0u;
    const bool scoping_glint = (flags & net::TacticalNetFlag::kScopingGlint) != 0u;
    const bool sliding = (flags & net::TacticalNetFlag::kSliding) != 0u;
    const bool weapon_mounted = (flags & net::TacticalNetFlag::kMounted) != 0u;
    const double lean_amount =
        std::clamp(static_cast<double>(ch.lean_q) / 100.0, -1.0, 1.0);
    const double cover_peek_y_m = std::clamp(
        (static_cast<double>(ch.peek_y_q) / 255.0) * 0.60, 0.0, 0.60);

    const bool alive = (ch.alive && ch.health > 0.0f);
    const double horiz_speed = std::hypot(ch.velocity.x, ch.velocity.z);
    double& phase = s_remote_walk_phase[ch.entity_id];
    if (alive && horiz_speed > 0.05) {
      phase += horiz_speed * dt * 2.4;
    }

    render::ThirdPersonPoseInput pose{};
    pose.position = ch.position;
    pose.yaw_rad = static_cast<double>(ch.yaw_rad);
    pose.pitch_rad = static_cast<double>(ch.pitch_rad);
    pose.horiz_speed_mps = alive ? horiz_speed : 0.0;
    pose.walk_phase_rad = phase;
    pose.stance = ch.stance;
    pose.grounded = !(on_ladder || on_zipline);
    pose.aiming_ads = aiming_ads;
    pose.visible = alive;
    pose.lean_amount = lean_amount;
    pose.sliding = sliding;
    pose.weapon_mounted = weapon_mounted;
    pose.blind_fire_active = blind_fire_active;
    pose.blind_fire_side = (lean_amount < -0.15) ? -1.0 : ((lean_amount > 0.15) ? 1.0 : 0.0);
    pose.cover_peek_y_m = cover_peek_y_m;
    pose.canted_sight = canted_sight;
    pose.on_ladder = on_ladder;
    pose.on_zipline = on_zipline;
    pose.flashlight_on = flashlight_on;
    pose.laser_on = laser_on;
    pose.scoping_glint = scoping_glint;
    pose.carried_weapons = buildRemoteLoadout(ch.active_weapon_id);

    it->second.update(pose, dt);
  }

  // Hide and remove rigs for disconnected / stale remote entity IDs cleanly.
  for (auto it = remote_player_rigs.begin(); it != remote_player_rigs.end();) {
    if (std::find(active_ids.begin(), active_ids.end(), it->first) == active_ids.end()) {
      render::ThirdPersonPoseInput hidden_pose{};
      hidden_pose.visible = false;
      hidden_pose.horiz_speed_mps = 0.0;
      hidden_pose.carried_weapons = buildRemoteLoadout(4u);
      it->second.update(hidden_pose, dt);
      s_remote_walk_phase.erase(it->first);
      it = remote_player_rigs.erase(it);
    } else {
      ++it;
    }
  }

  scene->updateMatrixWorld(true);
}

namespace {

std::shared_ptr<fs::Group> buildFpvDroneGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "fpv_recon_drone";

  auto mat_carbon = fs::phong({
      .color = fs::Color(0x20252c),
      .specular = fs::Color(0x8b96a6),
      .shininess = 72.0,
      .name = "drone_carbon_frame",
  });
  auto mat_battery = fs::phong({
      .color = fs::Color(0x3b4654),
      .specular = fs::Color(0x9daabb),
      .shininess = 48.0,
      .name = "drone_battery_pack",
  });
  auto mat_rotor = fs::basic({
      .color = fs::Color(0x9ab0c8),
      .transparent = true,
      .opacity = 0.60,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .name = "drone_rotor_disc",
  });
  auto mat_blade = fs::basic({
      .color = fs::Color(0xd9e6f7),
      .fog = false,
      .name = "drone_rotor_blade",
  });
  auto mat_lens = fs::basic({
      .color = fs::Color(0x22d3ee),
      .fog = false,
      .name = "drone_front_camera_lens",
  });

  // Central carbon body and flight battery pack.
  group->add(makeSceneBoxMesh({0.0, 0.0, 0.0}, {0.15, 0.055, 0.22}, mat_carbon,
                              "drone_central_body"),
             makeSceneBoxMesh({0.0, 0.075, -0.01}, {0.095, 0.028, 0.13}, mat_battery,
                              "drone_avionics_pack"));

  // Four diagonal rotor arms, motor hubs and spinning rotor discs.
  const double arm_angles[4] = {0.7853981633974483, 2.356194490192345,
                                3.9269908169872414, 5.497787143782138};
  const double spin_dirs[4] = {1.0, -1.0, -1.0, 1.0};
  for (int i = 0; i < 4; ++i) {
    const double a = arm_angles[i];
    const double sx = std::sin(a);
    const double cz = std::cos(a);
    auto arm = makeSceneBoxMesh({sx * 0.18, 0.015, cz * 0.18},
                                {0.020, 0.015, 0.22}, mat_carbon,
                                "drone_arm_" + std::to_string(i));
    arm->rotation.set(0.0, a, 0.0);
    group->add(arm);

    const double mx = sx * 0.34;
    const double mz = cz * 0.34;
    group->add(makeSceneCylinderY(0.028, 0.032, 0.065, {mx, 0.025, mz}, mat_carbon,
                                  "drone_motor_" + std::to_string(i), 10));

    auto rotor = fs::make<fs::Group>();
    rotor->name = "drone_rotor_" + std::to_string(i);
    rotor->position.set(mx, 0.068, mz);
    auto disc = makeSceneCylinderY(0.155, 0.155, 0.008, {0.0, 0.0, 0.0}, mat_rotor,
                                   "drone_rotor_disc_" + std::to_string(i), 14);
    disc->castShadow = false;
    auto blade = makeSceneBoxMesh({0.0, 0.006, 0.0}, {0.145, 0.004, 0.012}, mat_blade,
                                  "drone_rotor_blade_" + std::to_string(i), false);
    rotor->add(disc, blade);
    rotor->userData["spin_dir"] = spin_dirs[i];
    group->add(rotor);
  }

  // Front camera gimbal and cyan lens facing forward (-Z).
  auto lens = makeSceneCylinderZ(0.032, 0.055, {0.0, -0.025, -0.265}, mat_lens,
                                 "drone_camera_lens", 12);
  lens->castShadow = false;
  group->add(makeSceneBoxMesh({0.0, -0.025, -0.22}, {0.068, 0.050, 0.050}, mat_carbon,
                              "drone_camera_gimbal"),
             lens);

  return group;
}

std::shared_ptr<fs::Group> buildTripwireMineGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "tripwire_mine_group";

  auto mat_olive = fs::phong({
      .color = fs::Color(0x4b5f32),
      .specular = fs::Color(0x8c9b74),
      .shininess = 36.0,
      .name = "tripwire_olive_body",
  });
  auto mat_amber = fs::basic({
      .color = fs::Color(0xd29922),
      .fog = false,
      .name = "tripwire_hazard_band",
  });
  auto mat_led = fs::basic({
      .color = fs::Color(0xff2d2d),
      .fog = false,
      .name = "tripwire_armed_led",
  });
  auto mat_beam = fs::basic({
      .color = fs::Color(0xff2a2a),
      .transparent = true,
      .opacity = 0.82,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .name = "tripwire_laser_beam",
  });

  // Olive mine emitter body at local origin (anchor_pos).
  group->add(
      makeSceneBoxMesh({0.0, 0.0, 0.0}, {0.11, 0.065, 0.08}, mat_olive, "tripwire_body"),
      makeSceneBoxMesh({0.0, 0.0, -0.085}, {0.095, 0.020, 0.012}, mat_amber,
                       "tripwire_emitter_band", false));
  auto led = makeSceneSphere(0.022, {0.0, 0.078, 0.0}, mat_led, "tripwire_status_led", 10, 8);
  led->castShadow = false;
  group->add(led);

  // Unit-length laser beam extending along local +Z from 0 to 1.
  auto beam_geo = fs::cylinderGeometry(0.014, 0.014, 1.0, 8, 1, false);
  beam_geo->rotateX(kHalfPi);
  beam_geo->translate(0.0, 0.0, 0.5);
  auto beam = fs::make<fs::Mesh>(beam_geo, mat_beam);
  beam->name = "tripwire_laser_beam";
  beam->castShadow = false;
  beam->receiveShadow = false;
  group->add(beam);

  return group;
}

std::shared_ptr<fs::Group> buildRemoteC4Group() {
  auto group = fs::make<fs::Group>();
  group->name = "remote_c4_group";

  auto mat_brick = fs::phong({
      .color = fs::Color(0x1d2128),
      .specular = fs::Color(0x6e7a88),
      .shininess = 38.0,
      .name = "remote_c4_dark_brick",
  });
  auto mat_strap = fs::lambert({
      .color = fs::Color(0x7c6a2c),
      .name = "remote_c4_strap",
  });
  auto mat_led = fs::basic({
      .color = fs::Color(0xff2d2d),
      .fog = false,
      .name = "remote_c4_pulsing_led",
  });

  // Dark explosive brick with adhesive backing strap.
  group->add(
      makeSceneBoxMesh({0.0, 0.045, 0.0}, {0.12, 0.045, 0.08}, mat_brick,
                       "remote_c4_brick"),
      makeSceneBoxMesh({0.0, 0.045, 0.0}, {0.125, 0.018, 0.085}, mat_strap,
                       "remote_c4_strap", false));
  auto led = makeSceneSphere(0.028, {0.055, 0.095, -0.025}, mat_led,
                             "remote_c4_led", 10, 8);
  led->castShadow = false;
  group->add(led);
  return group;
}

std::shared_ptr<fs::Group> buildDestructibleLightGroup(std::uint32_t color_hex) {
  auto group = fs::make<fs::Group>();
  group->name = "destructible_light_group";

  auto mat_housing = fs::phong({
      .color = fs::Color(0x333a44),
      .specular = fs::Color(0x9aa6b5),
      .shininess = 56.0,
      .name = "ceiling_light_metal_housing",
  });
  auto mat_diffuser = fs::phong({
      .color = fs::Color(color_hex),
      .emissive = fs::Color(color_hex),
      .emissiveIntensity = 1.5,
      .specular = fs::Color(0xffffff),
      .shininess = 80.0,
      .name = "ceiling_light_emissive_diffuser",
  });
  auto mat_mount = fs::phong({
      .color = fs::Color(0x262c34),
      .specular = fs::Color(0x6f7b88),
      .shininess = 40.0,
      .name = "ceiling_light_mount_bracket",
  });

  // 0: metal housing. 1: glowing emissive glass diffuser tube. 2-3: mounting brackets.
  group->add(makeSceneBoxMesh({0.0, 0.075, 0.0}, {0.46, 0.045, 0.17}, mat_housing,
                              "ceiling_light_housing"));
  group->add(makeSceneBoxMesh({0.0, 0.0, 0.0}, {0.38, 0.035, 0.125}, mat_diffuser,
                              "ceiling_light_diffuser", false));
  group->add(makeSceneBoxMesh({-0.40, 0.12, 0.0}, {0.04, 0.02, 0.20}, mat_mount,
                              "ceiling_light_mount_left"),
             makeSceneBoxMesh({0.40, 0.12, 0.0}, {0.04, 0.02, 0.20}, mat_mount,
                              "ceiling_light_mount_right"));
  return group;
}

std::shared_ptr<fs::Group> buildSecurityTerminalGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "security_terminal_group";

  auto mat_frame = fs::phong({
      .color = fs::Color(0x2f3640),
      .specular = fs::Color(0x9aa6b8),
      .shininess = 52.0,
      .name = "terminal_armored_frame",
  });
  auto mat_panel = fs::lambert({
      .color = fs::Color(0x1b2028),
      .name = "terminal_keypad_panel",
  });
  auto mat_screen = fs::basic({
      .color = fs::Color(0x22d3ee),
      .fog = false,
      .name = "terminal_glowing_screen",
  });
  auto mat_strip = fs::basic({
      .color = fs::Color(0x22d3ee),
      .fog = false,
      .name = "terminal_status_strip",
  });

  // 0: kiosk pedestal with keypad deck.
  group->add(
      makeSceneBoxMesh({0.0, 0.42, 0.0}, {0.36, 0.42, 0.22}, mat_frame, "terminal_pedestal"),
      makeSceneBoxMesh({0.0, 0.42, -0.225}, {0.28, 0.14, 0.015}, mat_panel,
                       "terminal_keypad_deck", false));
  // 1: angled screen head carrying glowing screen (child 1).
  auto head = fs::make<fs::Group>();
  head->name = "terminal_screen_head";
  head->position.set(0.0, 1.02, 0.02);
  head->rotation.set(-0.24, 0.0, 0.0);
  head->add(makeSceneBoxMesh({0.0, 0.0, 0.0}, {0.36, 0.24, 0.08}, mat_frame,
                             "terminal_screen_housing"));
  head->add(makeSceneBoxMesh({0.0, 0.0, -0.088}, {0.28, 0.17, 0.012}, mat_screen,
                             "terminal_glowing_screen", false));
  group->add(head);

  // 2: status light strip above the screen.
  group->add(makeSceneBoxMesh({0.0, 1.30, -0.01}, {0.30, 0.03, 0.03}, mat_strip,
                              "terminal_status_strip", false));
  return group;
}

std::shared_ptr<fs::Group> buildKillhouseTargetGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "killhouse_target_group";

  auto mat_steel = fs::phong({
      .color = fs::Color(0x4b5563),
      .specular = fs::Color(0xb5c0cf),
      .shininess = 54.0,
      .name = "killhouse_steel_stand",
  });
  auto mat_plate = fs::phong({
      .color = fs::Color(0xf97316),
      .specular = fs::Color(0xffd0b0),
      .shininess = 36.0,
      .name = "killhouse_silhouette_plate",
  });

  // 0: base foot, 1: vertical post, 2: torso silhouette plate, 3: silhouette head disc.
  group->add(
      makeSceneBoxMesh({0.0, 0.03, 0.0}, {0.30, 0.03, 0.18}, mat_steel,
                       "killhouse_base_foot"),
      makeSceneBoxMesh({0.0, 0.28, 0.0}, {0.035, 0.24, 0.035}, mat_steel,
                       "killhouse_stand_post"));
  group->add(makeSceneBoxMesh({0.0, 0.96, 0.0}, {0.29, 0.46, 0.018}, mat_plate,
                              "killhouse_silhouette_torso"));
  auto head = makeSceneSphere(0.145, {0.0, 1.54, 0.0}, mat_plate,
                              "killhouse_silhouette_head", 12, 10);
  head->scale.set(1.0, 1.15, 0.25);
  group->add(head);

  return group;
}

bool isSkippedLodNode(const fs::Object3D& obj, const GroupPtr& dynamic_group) {
  if (dynamic_group && &obj == dynamic_group.get()) {
    return true;
  }
  if (obj.type == fs::ObjectType::Light || obj.type == fs::ObjectType::Camera ||
      obj.type == fs::ObjectType::Sprite || obj.type == fs::ObjectType::Line ||
      obj.type == fs::ObjectType::LineSegments || obj.type == fs::ObjectType::Points ||
      obj.type == fs::ObjectType::SkinnedMesh) {
    return true;
  }
  std::string nm = obj.name;
  for (char& c : nm) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  const char* const skip_tokens[] = {
      "dynamic", "sky", "dome", "vfx", "third_person", "operator", "viewmodel",
      "rig", "player", "loot_prop"};
  for (const char* token : skip_tokens) {
    if (nm.find(token) != std::string::npos) {
      return true;
    }
  }
  return false;
}

}  // namespace

void ShooterPeScene::syncGadgetsAndLights(
    const gameplay::GadgetsAndReconSystem& gadgets,
    double elapsed_s,
    bool hide_drone_mesh) {
  if (!scene || !dynamic_group) {
    return;
  }
  const double now_s = std::isfinite(elapsed_s) ? elapsed_s : 0.0;

  // 1) FPV Recon Drone quadcopter.
  if (!drone_group) {
    drone_group = buildFpvDroneGroup();
    dynamic_group->add(drone_group);
  }
  {
    const gameplay::FpvReconDrone& d = gadgets.drone();
    drone_group->visible = d.active && !hide_drone_mesh;
    drone_group->userData["active"] = d.active ? 1.0 : 0.0;
    drone_group->userData["battery_ratio"] = d.battery_ratio;
    drone_group->userData["spotted_count"] =
        static_cast<double>(d.spotted_entities.size());
    if (d.active) {
      drone_group->position.set(d.position.x, d.position.y, d.position.z);
      drone_group->rotation.order(fs::Euler::YXZ);
      drone_group->rotation.set(d.pitch_rad, d.yaw_rad, 0.0);
      for (const auto& child : drone_group->children) {
        if (!child || child->name.rfind("drone_rotor_", 0) != 0) {
          continue;
        }
        const double dir =
            (child->userData.count("spin_dir") > 0) ? child->userData["spin_dir"] : 1.0;
        child->rotation.set(0.0, now_s * 28.0 * dir, 0.0);
      }
    }
  }

  // 2) Laser Tripwire Mines.
  {
    const auto& tripwires = gadgets.tripwires();
    if (tripwire_groups.size() != tripwires.size()) {
      for (auto& existing : tripwire_groups) {
        if (existing) {
          existing->removeFromParent();
        }
      }
      tripwire_groups.clear();
      tripwire_groups.reserve(tripwires.size());
      for (std::size_t i = 0; i < tripwires.size(); ++i) {
        auto grp = buildTripwireMineGroup();
        grp->name = "tripwire_mine_" + std::to_string(i);
        dynamic_group->add(grp);
        tripwire_groups.push_back(std::move(grp));
      }
    }
    for (std::size_t i = 0; i < tripwires.size(); ++i) {
      const gameplay::TripwireMine& mine = tripwires[i];
      auto& grp = tripwire_groups[i];
      if (!grp) {
        continue;
      }
      grp->visible = !mine.detonated;
      grp->position.set(mine.anchor_pos.x, mine.anchor_pos.y, mine.anchor_pos.z);
      grp->rotation.set(0.0, 0.0, 0.0);
      grp->scale.set(1.0, 1.0, 1.0);
      grp->userData["mine_id"] = static_cast<double>(mine.mine_id);
      grp->userData["armed"] = mine.armed ? 1.0 : 0.0;
      grp->userData["detonated"] = mine.detonated ? 1.0 : 0.0;

      if (grp->children.size() >= 4u && grp->children[3]) {
        fs::Object3D& beam = *grp->children[3];
        const Vec3 delta = mine.beam_end_pos - mine.anchor_pos;
        const double dist = length(delta);
        const bool beam_visible = !mine.detonated && mine.armed && dist > 0.02;
        beam.visible = beam_visible;
        if (beam_visible) {
          const Vec3 fwd = delta * (1.0 / dist);
          const double yaw = std::atan2(fwd.x, fwd.z);
          const double pitch = -std::asin(std::clamp(fwd.y, -1.0, 1.0));
          beam.rotation.order(fs::Euler::YXZ);
          beam.rotation.set(pitch, yaw, 0.0);
          beam.scale.set(1.0, 1.0, dist);
          if (auto beam_mesh = std::dynamic_pointer_cast<fs::Mesh>(grp->children[3])) {
            if (beam_mesh->material) {
              const double pulse =
                  0.5 + 0.5 * std::sin(now_s * 10.0 + static_cast<double>(i) * 1.1);
              beam_mesh->material->opacity = 0.68 + 0.20 * pulse;
            }
          }
        }
      }
    }
  }

  // 3) Remote C4 Charges.
  {
    const auto& charges = gadgets.c4Charges();
    if (c4_groups.size() != charges.size()) {
      for (auto& existing : c4_groups) {
        if (existing) {
          existing->removeFromParent();
        }
      }
      c4_groups.clear();
      c4_groups.reserve(charges.size());
      for (std::size_t i = 0; i < charges.size(); ++i) {
        auto grp = buildRemoteC4Group();
        grp->name = "remote_c4_" + std::to_string(i);
        dynamic_group->add(grp);
        c4_groups.push_back(std::move(grp));
      }
    }
    for (std::size_t i = 0; i < charges.size(); ++i) {
      const gameplay::RemoteC4Charge& c4 = charges[i];
      auto& grp = c4_groups[i];
      if (!grp) {
        continue;
      }
      grp->visible = !c4.detonated;
      grp->position.set(c4.position.x, c4.position.y, c4.position.z);
      grp->scale.set(1.0, 1.0, 1.0);
      const Vec3 n = normalized(c4.surface_normal, {0.0, 1.0, 0.0});
      fs::Quaternion q;
      q.setFromUnitVectors(fs::Vector3(0.0, 1.0, 0.0), fs::Vector3(n.x, n.y, n.z));
      grp->quaternion.copy(q);
      grp->userData["charge_id"] = static_cast<double>(c4.charge_id);
      grp->userData["armed"] = c4.armed ? 1.0 : 0.0;
      grp->userData["detonated"] = c4.detonated ? 1.0 : 0.0;

      if (grp->children.size() >= 3u && grp->children[2]) {
        if (auto led = std::dynamic_pointer_cast<fs::Mesh>(grp->children[2])) {
          const double freq = c4.armed ? 14.0 : 4.0;
          const double pulse =
              0.5 + 0.5 * std::sin(now_s * freq + static_cast<double>(c4.charge_id) * 1.3);
          const double s = 0.85 + 0.45 * pulse;
          led->scale.set(s, s, s);
          if (led->material) {
            led->material->color.set(1.0, 0.18 + 0.52 * pulse, 0.05);
          }
        }
      }
    }
  }

  // 4) Destructible Ceiling Lights with real PointLights.
  {
    const auto& lights = gadgets.lights();
    if (destructible_light_groups.size() != lights.size() ||
        destructible_point_lights.size() != lights.size()) {
      for (auto& existing : destructible_light_groups) {
        if (existing) {
          existing->removeFromParent();
        }
      }
      for (auto& existing_light : destructible_point_lights) {
        if (existing_light) {
          existing_light->removeFromParent();
        }
      }
      destructible_light_groups.clear();
      destructible_point_lights.clear();
      destructible_light_groups.reserve(lights.size());
      destructible_point_lights.reserve(lights.size());
      for (std::size_t i = 0; i < lights.size(); ++i) {
        const gameplay::DestructibleLightFixture& l = lights[i];
        auto grp = buildDestructibleLightGroup(l.color_hex);
        grp->name = "destructible_light_" + std::to_string(i);
        dynamic_group->add(grp);
        destructible_light_groups.push_back(std::move(grp));

        auto pl = fs::pointLight(fs::Color(l.color_hex), l.base_intensity, l.radius_m, 2.0);
        pl->name = "destructible_point_light_" + std::to_string(i);
        pl->position.set(l.position.x, l.position.y - 0.18, l.position.z);
        dynamic_group->add(pl);
        destructible_point_lights.push_back(std::move(pl));
      }
    }

    for (std::size_t i = 0; i < lights.size(); ++i) {
      const gameplay::DestructibleLightFixture& l = lights[i];
      auto& grp = destructible_light_groups[i];
      auto& pl = destructible_point_lights[i];
      if (!grp || !pl) {
        continue;
      }
      grp->visible = true;
      grp->position.set(l.position.x, l.position.y, l.position.z);
      grp->rotation.set(0.0, 0.0, 0.0);
      grp->scale.set(1.0, 1.0, 1.0);
      grp->userData["light_id"] = static_cast<double>(l.light_id);
      grp->userData["floor_index"] = static_cast<double>(l.floor_index);
      grp->userData["destroyed"] = l.destroyed ? 1.0 : 0.0;
      grp->userData["base_intensity"] = l.base_intensity;

      pl->position.set(l.position.x, l.position.y - 0.18, l.position.z);
      if (l.destroyed) {
        pl->intensity = 0.0;
        // Keep pl->visible = true so numPointLights stays constant; toggling
        // light visibility changes the shader permutation and forces WebGL 2
        // to synchronously recompile every lit GLSL shader on the main thread.
        pl->visible = true;
        if (grp->children.size() >= 2u && grp->children[1]) {
          grp->children[1]->scale.set(1.0, 0.35, 0.85);
          if (auto diffuser = std::dynamic_pointer_cast<fs::Mesh>(grp->children[1])) {
            if (diffuser->material) {
              diffuser->material->color.setHex(0x33373du);
              diffuser->material->emissive.setHex(0x000000u);
              diffuser->material->emissiveIntensity = 0.0;
            }
          }
        }
      } else {
        const double flicker =
            0.97 + 0.03 * std::sin(now_s * 5.3 + static_cast<double>(i) * 1.7);
        pl->visible = true;
        pl->color.setHex(l.color_hex);
        pl->intensity = l.base_intensity * flicker;
        pl->distance = l.radius_m;
        if (grp->children.size() >= 2u && grp->children[1]) {
          grp->children[1]->scale.set(1.0, 1.0, 1.0);
          if (auto diffuser = std::dynamic_pointer_cast<fs::Mesh>(grp->children[1])) {
            if (diffuser->material) {
              diffuser->material->color.setHex(l.color_hex);
              diffuser->material->emissive.setHex(l.color_hex);
              diffuser->material->emissiveIntensity = 1.45 * flicker;
            }
          }
        }
      }
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncSquadAndContracts(
    const gameplay::SquadAiAndContractsSystem& sc,
    double elapsed_s,
    double dt_s) {
  if (!scene || !dynamic_group) {
    return;
  }
  const double now_s = std::isfinite(elapsed_s) ? elapsed_s : 0.0;
  const double dt = std::isfinite(dt_s) ? std::clamp(dt_s, 0.0, 0.1) : kFixedDt;

  // 1) Allied Squadmate (ALPHA-2) third-person rig.
  {
    const gameplay::AlliedSquadmate& ally = sc.squadmate();
    if (!allied_squadmate_rig.isInitialized() && ally.active) {
      allied_squadmate_rig.init(scene);
    }
    if (allied_squadmate_rig.isInitialized()) {
      const bool alive = ally.active && ally.alive;
      const double horiz_speed =
          alive ? std::hypot(ally.velocity.x, ally.velocity.z) : 0.0;
      double& phase = dynamic_group->userData["allied_walk_phase"];
      if (alive && horiz_speed > 0.05) {
        phase += horiz_speed * dt * 2.4;
      }
      render::ThirdPersonPoseInput pose{};
      pose.position = ally.position;
      pose.yaw_rad = std::isfinite(ally.yaw_rad) ? ally.yaw_rad : 0.0;
      pose.pitch_rad = std::isfinite(ally.pitch_rad) ? ally.pitch_rad : 0.0;
      pose.horiz_speed_mps = horiz_speed;
      pose.walk_phase_rad = phase;
      pose.stance = Stance::Standing;
      pose.grounded = true;
      pose.aiming_ads = false;
      pose.visible = alive;
      if (alive) {
        pose.carried_weapons.push_back(gameplay::CarriedWeaponEntry{
            1, gameplay::WeaponMountSlot::ActiveHands, "CARBINE 5.56"});
      }
      allied_squadmate_rig.update(pose, dt);
    }
  }

  // 2) Hackable Security Terminal kiosk.
  {
    if (!terminal_group) {
      terminal_group = buildSecurityTerminalGroup();
      dynamic_group->add(terminal_group);
    }
    const gameplay::RaidContractState& contract = sc.contract();
    const bool visible = (contract.stage != gameplay::RaidContractStage::Inactive);
    terminal_group->visible = visible;
    terminal_group->position.set(contract.terminal_pos.x,
                                 contract.terminal_pos.y,
                                 contract.terminal_pos.z);
    terminal_group->rotation.set(0.0, 0.0, 0.0);
    terminal_group->scale.set(1.0, 1.0, 1.0);
    terminal_group->userData["stage"] = static_cast<double>(contract.stage);
    terminal_group->userData["hack_elapsed_s"] = contract.hack_elapsed_s;

    if (visible) {
      std::uint32_t screen_hex = 0x22d3eeu;  // cyan idle
      double pulse = 0.25 + 0.25 * std::sin(now_s * 2.4);
      if (contract.stage == gameplay::RaidContractStage::HackTerminal) {
        screen_hex = 0xffb020u;  // pulsing amber during hack
        pulse = 0.5 + 0.5 * std::sin(now_s * 9.0);
      } else if (contract.stage == gameplay::RaidContractStage::ExtractRooftop ||
                 contract.stage == gameplay::RaidContractStage::Completed) {
        screen_hex = 0x10b981u;  // emerald when extract ready or completed
        pulse = 0.35 + 0.25 * std::sin(now_s * 3.5);
      }

      auto updateScreenMesh = [&](fs::Mesh* mesh, double scale_y) {
        if (!mesh) {
          return;
        }
        mesh->scale.set(1.0, scale_y, 1.0);
        if (mesh->material) {
          mesh->material->color.setHex(screen_hex);
          mesh->material->opacity = 0.78 + 0.22 * pulse;
        }
      };
      if (terminal_group->children.size() >= 2u && terminal_group->children[1] &&
          terminal_group->children[1]->children.size() >= 2u) {
        updateScreenMesh(
            dynamic_cast<fs::Mesh*>(terminal_group->children[1]->children[1].get()),
            1.0 + 0.05 * pulse);
      }
      if (terminal_group->children.size() >= 3u) {
        updateScreenMesh(
            dynamic_cast<fs::Mesh*>(terminal_group->children[2].get()),
            1.0 + 0.15 * pulse);
      }
    }
  }

  // 3) Killhouse Targets (hostile red/orange vs no-shoot sky blue; tip back on hit).
  {
    const auto& targets = sc.killhouse().targets;
    if (killhouse_groups.size() != targets.size()) {
      for (auto& existing : killhouse_groups) {
        if (existing) {
          existing->removeFromParent();
        }
      }
      killhouse_groups.clear();
      killhouse_groups.reserve(targets.size());
      for (std::size_t i = 0; i < targets.size(); ++i) {
        auto grp = buildKillhouseTargetGroup();
        grp->name = "killhouse_target_" + std::to_string(i);
        dynamic_group->add(grp);
        killhouse_groups.push_back(std::move(grp));
      }
    }
    for (std::size_t i = 0; i < targets.size(); ++i) {
      const gameplay::KillhouseTarget& t = targets[i];
      auto& grp = killhouse_groups[i];
      if (!grp) {
        continue;
      }
      grp->visible = true;
      grp->position.set(t.position.x, t.position.y, t.position.z);
      grp->rotation.set(t.hit ? -1.45 : 0.0, 0.0, 0.0);
      grp->scale.set(1.0, 1.0, 1.0);
      grp->userData["target_id"] = static_cast<double>(t.target_id);
      grp->userData["is_no_shoot"] = t.is_no_shoot ? 1.0 : 0.0;
      grp->userData["hit"] = t.hit ? 1.0 : 0.0;

      const std::uint32_t plate_hex = t.is_no_shoot ? 0x38bdf8u : 0xf97316u;
      if (grp->children.size() >= 3u && grp->children[2]) {
        if (auto plate = std::dynamic_pointer_cast<fs::Mesh>(grp->children[2])) {
          if (plate->material) {
            plate->material->color.setHex(plate_hex);
          }
        }
      }
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

namespace {

/**
 * Concrete box helper for the fortified tactical window structure: keeps UVs in
 * step with the real box size so the `concrete_wall` texture tiles at a stable
 * density instead of stretching across the sill, jambs, and lintel.
 */
std::shared_ptr<fs::Mesh> makeWindowConcreteBox(const fs::Vector3& center,
                                                const fs::Vector3& half_extents,
                                                const fs::MaterialPtr& material,
                                                const std::string& name) {
  auto mesh = makeSceneBoxMesh(center, half_extents, material, name, true);
  mesh->receiveShadow = true;
  mesh->userData["surface_id"] =
      static_cast<double>(static_cast<int>(MaterialSurfaceId::Concrete));
  mesh->userData["is_window_concrete"] = 1.0;
  if (mesh->geometry) {
    if (auto uv_attr = mesh->geometry->uv()) {
      const double span_u =
          std::max(1.0, std::round((half_extents.x * 2.0 + half_extents.z * 2.0) / 1.6));
      const double span_v =
          std::max(1.0, std::round((half_extents.z * 2.0 + half_extents.y * 2.0) / 1.6));
      for (std::size_t k = 0; k < uv_attr->count(); ++k) {
        uv_attr->setXY(k, uv_attr->getX(k) * span_u, uv_attr->getY(k) * span_v);
      }
    }
  }
  return mesh;
}

/**
 * Builds a detailed fortified concrete window frame in local space (origin at the
 * base floor center of the wall, aperture looking down local -Z/+Z, width along X):
 * lower sill wall + bevelled weapon-rest ledge cap, left/right jamb pillars, top
 * lintel header, dark steel aperture trim bars, and a translucent breakable pane.
 *
 * The solid parts match `gameplay::TacticalWindowProp` BVH dimensions exactly so the
 * visual frame never disagrees with the bullet-collision triangles.
 */
std::shared_ptr<fs::Group> buildTacticalWindowGroup(const gameplay::TacticalWindowProp& win,
                                                    const fs::TexturePtr& concrete_map) {
  const double width = std::max(0.40, win.width_m);
  const double thickness = std::clamp(win.thickness_m, 0.06, 1.20);
  const double wall_h = std::max(0.60, win.wall_height_m);
  const double aperture_w =
      std::clamp(win.aperture_width_m, 0.20, std::max(0.22, width - 0.10));
  const double sill_h = std::clamp(win.sill_height_m, 0.05, std::max(0.06, wall_h - 0.30));
  const double aperture_h = std::clamp(win.aperture_height_m,
                                       0.20,
                                       std::max(0.21, wall_h - sill_h - 0.10));
  const double lintel_h = std::max(0.10, wall_h - sill_h - aperture_h);
  const double jamb_w = std::max(0.05, 0.5 * (width - aperture_w));
  const double aperture_top = sill_h + aperture_h;

  auto group = fs::make<fs::Group>();
  group->name = "tactical_window_frame";

  // Weathered structural concrete (Poly Haven `concrete_wall` when it is loaded).
  auto mat_concrete = fs::lambert({
      .color = fs::Color(concrete_map ? 0xffffffu : 0x8b8477u),
      .map = concrete_map,
      .name = "window_weathered_concrete",
  });
  // Contrasting bevelled sill ledge: cold cast concrete with a steel sheen so the
  // weapon rest reads instantly in the scene.
  auto mat_ledge = fs::phong({
      .color = fs::Color(0x7d838cu),
      .specular = fs::Color(0xd2dae6),
      .shininess = 72.0,
      .name = "window_sill_ledge_cap",
  });
  auto mat_ledge_top = fs::phong({
      .color = fs::Color(0x565c66u),
      .specular = fs::Color(0x9fb0c6),
      .shininess = 46.0,
      .name = "window_sill_ledge_inset",
  });
  // Dark steel aperture trim lining the inside of the opening.
  auto mat_steel = fs::phong({
      .color = fs::Color(0x262b33u),
      .specular = fs::Color(0x9aa6b8),
      .shininess = 58.0,
      .name = "window_steel_trim",
  });
  // Translucent light-blue breakable pane.
  auto mat_glass = fs::lambert({
      .color = fs::Color(0x9fd8ffu),
      .transparent = true,
      .opacity = 0.28,
      .side = fs::Side::Double,
      .depthWrite = false,
      .name = "glass_pane",
  });

  const double half_t = thickness * 0.5;

  // 0) Lower concrete sill wall: the solid breast of the window the player rests on.
  group->add(makeWindowConcreteBox({0.0, sill_h * 0.5, 0.0},
                                   {width * 0.5, sill_h * 0.5, half_t},
                                   mat_concrete, "window_concrete_sill"));
  // 1) Contrasting bevelled ledge cap: a real raised weapon-rest lip standing proud
  //    of the sill on every side, so the shooting rest reads instantly in the scene.
  const double ledge_top = sill_h + 0.060;
  group->add(makeSceneBoxMesh({0.0, sill_h + 0.030, 0.0},
                              {width * 0.515, 0.030, half_t * 1.18},
                              mat_ledge, "window_sill_ledge_cap", true));
  // Dark inset rest strip inlaid in the top of the cap (the exact lip the gun rides).
  group->add(makeSceneBoxMesh({0.0, ledge_top + 0.004, 0.0},
                              {aperture_w * 0.5, 0.007, half_t * 0.52},
                              mat_ledge_top, "window_sill_ledge_inset", true));

  // 2) Left and right vertical concrete jamb pillars framing the aperture.
  const double jamb_cx = 0.5 * (aperture_w + jamb_w);
  group->add(makeWindowConcreteBox({-jamb_cx, sill_h + aperture_h * 0.5, 0.0},
                                   {jamb_w * 0.5, aperture_h * 0.5, half_t},
                                   mat_concrete, "window_jamb_left"),
             makeWindowConcreteBox({jamb_cx, sill_h + aperture_h * 0.5, 0.0},
                                   {jamb_w * 0.5, aperture_h * 0.5, half_t},
                                   mat_concrete, "window_jamb_right"));

  // 3) Top concrete lintel header closing the frame above the opening.
  group->add(makeWindowConcreteBox({0.0, aperture_top + lintel_h * 0.5, 0.0},
                                   {width * 0.5, lintel_h * 0.5, half_t},
                                   mat_concrete, "window_lintel_header"));

  // 4) Dark steel window frame trim lining the inside of the aperture. The vertical
  //    bars start above the ledge cap and the sill bar is the cap inlay, so no bar
  //    is ever buried inside the concrete.
  const double trim_r = std::max(0.012, 0.024 * std::min(1.0, thickness / 0.24));
  const double trim_z = half_t * 0.66;
  const double trim_bottom = ledge_top + 0.012;
  const double trim_height = std::max(0.02, aperture_top - trim_bottom);
  group->add(makeSceneBoxMesh({0.0, aperture_top - trim_r, 0.0},
                              {aperture_w * 0.5, trim_r, trim_z},
                              mat_steel, "window_trim_lintel_bar", true),
             makeSceneBoxMesh({-(aperture_w * 0.5 - trim_r),
                               trim_bottom + trim_height * 0.5, 0.0},
                              {trim_r, trim_height * 0.5, trim_z},
                              mat_steel, "window_trim_jamb_left_bar", true),
             makeSceneBoxMesh({aperture_w * 0.5 - trim_r,
                               trim_bottom + trim_height * 0.5, 0.0},
                              {trim_r, trim_height * 0.5, trim_z},
                              mat_steel, "window_trim_jamb_right_bar", true));

  // 5) Central translucent light-blue glass pane (hidden once it is shot out).
  const double glass_w = std::max(0.05, aperture_w - 2.0 * trim_r);
  const double glass_bottom = trim_bottom + trim_r;
  const double glass_h = std::max(0.05, aperture_top - trim_r - glass_bottom);
  auto glass_geo = fs::boxGeometry(glass_w, glass_h, 0.012);
  auto glass = fs::make<fs::Mesh>(glass_geo, mat_glass);
  glass->name = "glass_pane";
  glass->position.set(0.0, glass_bottom + glass_h * 0.5, 0.0);
  glass->castShadow = false;
  glass->receiveShadow = false;
  glass->userData["is_glass_pane"] = 1.0;
  group->add(glass);

  group->userData["wall_width_m"] = width;
  group->userData["sill_height_m"] = sill_h;
  group->userData["aperture_top_m"] = aperture_top;
  group->userData["aperture_width_m"] = aperture_w;
  return group;
}

}  // namespace

void ShooterPeScene::syncTacticalWindows(const std::vector<gameplay::TacticalWindowProp>& windows) {
  if (!scene || !dynamic_group) {
    return;
  }

  fs::TexturePtr concrete_map;
  const auto tex_it = world_textures.find("concrete_wall");
  if (tex_it != world_textures.end()) {
    concrete_map = tex_it->second;
  }

  // Rebuild the whole pool when the prop count changes so stale frames never linger.
  if (window_frame_groups.size() != windows.size()) {
    for (auto& existing : window_frame_groups) {
      if (existing) {
        existing->removeFromParent();
      }
    }
    window_frame_groups.clear();
    window_frame_groups.reserve(windows.size());
    for (std::size_t i = 0; i < windows.size(); ++i) {
      auto grp = buildTacticalWindowGroup(windows[i], concrete_map);
      grp->name = "tactical_window_frame_" + std::to_string(i);
      dynamic_group->add(grp);
      window_frame_groups.push_back(std::move(grp));
    }
  }

  for (std::size_t i = 0; i < windows.size(); ++i) {
    const gameplay::TacticalWindowProp& win = windows[i];
    auto& grp = window_frame_groups[i];
    if (!grp) {
      continue;
    }
    grp->visible = true;
    grp->position.set(win.center.x, win.center.y, win.center.z);
    grp->rotation.order(fs::Euler::YXZ);
    grp->rotation.set(0.0, win.yaw_rad, 0.0);
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["prop_id"] = static_cast<double>(win.prop_id);
    grp->userData["glass_broken"] = win.glass_broken ? 1.0 : 0.0;
    grp->userData["has_glass"] = win.has_glass ? 1.0 : 0.0;
    grp->userData["linked_glass_id"] = static_cast<double>(win.linked_glass_id);
    grp->userData["yaw_rad"] = win.yaw_rad;

    // Late-loaded `concrete_wall` texture: the frames may have been built before the
    // Poly Haven atlas finished decoding, so paint the structural concrete on demand.
    if (concrete_map && grp->userData["concrete_map_applied"] != 1.0) {
      for (auto& child : grp->children) {
        if (!child || child->userData.find("is_window_concrete") == child->userData.end()) {
          continue;
        }
        if (auto concrete_mesh = std::dynamic_pointer_cast<fs::Mesh>(child);
            concrete_mesh && concrete_mesh->material) {
          concrete_mesh->material->map = concrete_map;
          concrete_mesh->material->color.setHex(0xffffffu);
          concrete_mesh->material->needsUpdate();
        }
      }
      grp->userData["concrete_map_applied"] = 1.0;
    }

    // Hide the pane once the glass has been shot out (or when the frame was
    // authored as an open, glass-less aperture).
    const bool glass_visible = win.has_glass && !win.glass_broken;
    for (auto& child : grp->children) {
      if (!child || child->name != "glass_pane") {
        continue;
      }
      child->visible = glass_visible;
      if (auto glass_mesh = std::dynamic_pointer_cast<fs::Mesh>(child);
          glass_mesh && glass_mesh->material) {
        glass_mesh->material->opacity = glass_visible ? 0.28 : 0.0;
        glass_mesh->material->transparent = true;
      }
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncCoverDebugLines(const gameplay::CoverApertureCombatState& cover,
                                         const Vec3& eye_pos,
                                         bool show_debug) {
  if (!scene || !dynamic_group) {
    return;
  }

  // Lazily create the cover/aperture debug overlay once.
  if (!cover_debug_lines) {
    auto geo = fs::make<fs::BufferGeometry>();
    auto pos_attr = fs::attr(std::vector<float>{}, 3);
    pos_attr->setDynamic();
    geo->setAttribute("position", std::move(pos_attr));

    auto mat = fs::lineBasic({
        .color = fs::Color(0x55e8ffu),
        .fog = false,
        .name = "cover_aperture_debug",
    });
    cover_debug_lines = fs::make<fs::LineSegments>(geo, mat);
    cover_debug_lines->name = "cover_aperture_debug";
    cover_debug_lines->frustumCulled = false;
    cover_debug_lines->visible = false;
    dynamic_group->add(cover_debug_lines);
  }

  if (!show_debug || (!cover.in_cover && !cover.bore_blocked)) {
    cover_debug_lines->visible = false;
    return;
  }

  std::vector<float> segments;
  segments.reserve(6u * 12u);

  auto appendSegment = [&segments](const Vec3& a, const Vec3& b) {
    if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
        !std::isfinite(b.x) || !std::isfinite(b.y) || !std::isfinite(b.z)) {
      return;
    }
    segments.push_back(static_cast<float>(a.x));
    segments.push_back(static_cast<float>(a.y));
    segments.push_back(static_cast<float>(a.z));
    segments.push_back(static_cast<float>(b.x));
    segments.push_back(static_cast<float>(b.y));
    segments.push_back(static_cast<float>(b.z));
  };

  // Small 3-axis cross marking an exact world anchor (cover lip / corner jamb).
  auto appendCross = [&appendSegment](const Vec3& c, double radius) {
    appendSegment(c + Vec3{-radius, 0.0, 0.0}, c + Vec3{radius, 0.0, 0.0});
    appendSegment(c + Vec3{0.0, -radius, 0.0}, c + Vec3{0.0, radius, 0.0});
    appendSegment(c + Vec3{0.0, 0.0, -radius}, c + Vec3{0.0, 0.0, radius});
  };

  // Crisp 3D X star so Height-over-Bore collisions are readable from any angle.
  auto appendStar = [&appendSegment](const Vec3& c, double radius) {
    const double d = radius * 0.70710678118654752;
    appendSegment(c + Vec3{-d, -d, 0.0}, c + Vec3{d, d, 0.0});
    appendSegment(c + Vec3{-d, d, 0.0}, c + Vec3{d, -d, 0.0});
    appendSegment(c + Vec3{-d, 0.0, -d}, c + Vec3{d, 0.0, d});
    appendSegment(c + Vec3{-d, 0.0, d}, c + Vec3{d, 0.0, -d});
    appendSegment(c + Vec3{0.0, -d, -d}, c + Vec3{0.0, d, d});
    appendSegment(c + Vec3{0.0, -d, d}, c + Vec3{0.0, d, -d});
  };

  const bool has_cover_point = distance(eye_pos, cover.cover_hit_point) > 1e-4;
  const bool has_brace_point = distance(eye_pos, cover.brace_point) > 1e-4;

  // 1) Eye -> cover lip ray: the exact sightline the aperture lets through.
  if (has_cover_point) {
    appendSegment(eye_pos, cover.cover_hit_point);
    appendCross(cover.cover_hit_point, 0.07);
  }
  // 2) Brace anchor cross: where the weapon physically rests on the sill or jamb.
  if (has_brace_point) {
    appendCross(cover.brace_point, 0.085);
  }
  // 3) Auto-peek vector: from the sheltered eye to the peeked-out eye position.
  const double peek_len = length(cover.peek_eye_offset);
  if (cover.auto_peeking && peek_len > 1e-4) {
    const Vec3 peek_eye = eye_pos + cover.peek_eye_offset;
    appendSegment(eye_pos, peek_eye);
    appendCross(peek_eye, 0.05);
  }
  // 4) Height-over-Bore block: a 3D X star on the sill/jamb the barrel hits.
  if (cover.bore_blocked) {
    appendStar(cover.bore_block_point, 0.11);
    if (has_brace_point) {
      appendSegment(cover.brace_point, cover.bore_block_point);
    }
  }

  setDynamicGeometryAttributes(*cover_debug_lines->geometry, std::move(segments), nullptr);
  cover_debug_lines->visible = true;
}

namespace {

bool isFiniteVec3(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vec3 sampleZiplinePoint(const Vec3& a, const Vec3& b, double sag, double t) noexcept {
  const Vec3 chord = lerp(a, b, t);
  return Vec3{chord.x, chord.y - 4.0 * sag * t * (1.0 - t), chord.z};
}

void populateLadderGroup(fs::Group& grp, double height_m, double width_m) {
  grp.clear();
  const double h = std::max(0.5, height_m);
  const double w = std::max(0.35, width_m);
  const double half_w = w * 0.5;

  auto mat_rail = fs::phong({
      .color = fs::Color(0x2c323cu),
      .specular = fs::Color(0xa4b0c0u),
      .shininess = 64.0,
      .name = "ladder_dark_steel_rail",
  });
  auto mat_rung = fs::phong({
      .color = fs::Color(0x3d4550u),
      .specular = fs::Color(0xb8c4d4u),
      .shininess = 56.0,
      .name = "ladder_dark_steel_rung",
  });
  auto mat_stripe = fs::lambert({
      .color = fs::Color(0xe8b616u),
      .name = "ladder_top_safety_stripe",
  });

  // Two dark-steel vertical side rails.
  const double rail_half_x = 0.026;
  const double rail_half_z = 0.032;
  grp.add(
      makeSceneBoxMesh({-half_w, h * 0.5, 0.0}, {rail_half_x, h * 0.5, rail_half_z},
                       mat_rail, "ladder_rail_left"),
      makeSceneBoxMesh({half_w, h * 0.5, 0.0}, {rail_half_x, h * 0.5, rail_half_z},
                       mat_rail, "ladder_rail_right"));

  // Evenly spaced horizontal rungs every 0.36 m.
  constexpr double kRungSpacingM = 0.36;
  double top_rung_y = 0.18;
  int rung_idx = 0;
  for (double ry = 0.18; ry <= h - 0.08 + 1e-6; ry += kRungSpacingM) {
    auto rung = makeSceneCylinderY(0.018, 0.018, w, {0.0, ry, 0.0}, mat_rung,
                                   "ladder_rung_" + std::to_string(rung_idx), 8);
    rung->rotation.set(0.0, 0.0, kHalfPi);
    grp.add(rung);
    top_rung_y = ry;
    ++rung_idx;
  }
  if (rung_idx == 0) {
    auto rung = makeSceneCylinderY(0.018, 0.018, w, {0.0, h * 0.5, 0.0}, mat_rung,
                                   "ladder_rung_0", 8);
    rung->rotation.set(0.0, 0.0, kHalfPi);
    grp.add(rung);
    top_rung_y = h * 0.5;
  }

  // Subtle yellow safety stripe on the top rung and rail caps.
  grp.add(makeSceneBoxMesh({0.0, top_rung_y, 0.030},
                           {half_w * 0.94, 0.020, 0.010},
                           mat_stripe, "ladder_top_safety_stripe", false),
          makeSceneBoxMesh({0.0, std::max(top_rung_y, h - 0.06), 0.0},
                           {half_w, 0.020, rail_half_z + 0.004},
                           mat_stripe, "ladder_top_cap_stripe", false));

  grp.userData["built_height_m"] = h;
  grp.userData["built_width_m"] = w;
}

std::shared_ptr<fs::Group> buildZiplineAnchorPylon(const fs::MaterialPtr& mat_steel,
                                                   const fs::MaterialPtr& mat_accent,
                                                   const std::string& name) {
  auto pylon = fs::make<fs::Group>();
  pylon->name = name;
  // Anchor head sits at local origin (matches start_pos / end_pos); mast descends 2.4 m.
  pylon->add(
      makeSceneBoxMesh({0.0, -2.36, 0.0}, {0.22, 0.04, 0.22}, mat_steel,
                       name + "_base_plate"),
      makeSceneBoxMesh({0.0, -1.16, 0.0}, {0.10, 1.20, 0.10}, mat_steel,
                       name + "_mast"),
      makeSceneBoxMesh({0.0, -0.55, 0.0}, {0.145, 0.04, 0.145}, mat_accent,
                       name + "_collar"),
      makeSceneBoxMesh({0.0, 0.02, 0.0}, {0.18, 0.075, 0.18}, mat_accent,
                       name + "_anchor_head"));
  auto clevis = makeSceneCylinderZ(0.060, 0.24, {0.0, 0.02, 0.0}, mat_steel,
                                   name + "_anchor_clevis", 10);
  clevis->castShadow = true;
  pylon->add(clevis);
  return pylon;
}

std::shared_ptr<fs::Group> buildZiplineStartPulley(const fs::MaterialPtr& mat_orange,
                                                   const fs::MaterialPtr& mat_dark) {
  auto pulley = fs::make<fs::Group>();
  pulley->name = "zipline_start_pulley";
  auto body = makeSceneBoxMesh({0.0, 0.0, 0.0}, {0.11, 0.045, 0.07}, mat_orange,
                               "zipline_pulley_body");
  auto wheel = makeSceneCylinderZ(0.068, 0.05, {0.0, -0.045, 0.0}, mat_dark,
                                  "zipline_pulley_wheel", 12);
  auto stem = makeSceneBoxMesh({0.0, -0.18, 0.0}, {0.018, 0.13, 0.018}, mat_orange,
                               "zipline_pulley_handle_stem");
  auto grip = makeSceneBoxMesh({0.0, -0.31, 0.0}, {0.095, 0.022, 0.022}, mat_orange,
                               "zipline_pulley_handle");
  body->castShadow = false;
  wheel->castShadow = false;
  stem->castShadow = false;
  grip->castShadow = false;
  pulley->add(body, wheel, stem, grip);
  return pulley;
}

std::shared_ptr<fs::Group> createZiplinePooledSlot(std::size_t index) {
  auto grp = fs::make<fs::Group>();
  grp->name = "vertical_zipline_" + std::to_string(index);
  grp->visible = false;

  auto mat_steel = fs::phong({
      .color = fs::Color(0x343c47u),
      .specular = fs::Color(0xa8b4c4u),
      .shininess = 64.0,
      .name = "zipline_pylon_steel",
  });
  auto mat_accent = fs::phong({
      .color = fs::Color(0x4a5564u),
      .specular = fs::Color(0xc2cedd),
      .shininess = 54.0,
      .name = "zipline_pylon_collar",
  });
  auto mat_cable = fs::phong({
      .color = fs::Color(0x5a6472u),
      .specular = fs::Color(0xd0dae6u),
      .shininess = 72.0,
      .name = "zipline_cable_steel",
  });
  auto mat_orange = fs::phong({
      .color = fs::Color(0xff7a1au),
      .emissive = fs::Color(0x5a2000u),
      .emissiveIntensity = 0.45,
      .specular = fs::Color(0xffd0a0u),
      .shininess = 48.0,
      .name = "zipline_pulley_orange",
  });  auto mat_dark = fs::phong({
      .color = fs::Color(0x252b33u),
      .specular = fs::Color(0x8d98a8u),
      .shininess = 58.0,
      .name = "zipline_pulley_wheel_dark",
  });

  grp->add(buildZiplineAnchorPylon(mat_steel, mat_accent, "zipline_pylon_start"));
  grp->add(buildZiplineAnchorPylon(mat_steel, mat_accent, "zipline_pylon_end"));

  // 8 segmented catenary-sagged cable beams using unit Y cylinders.
  auto seg_geo = fs::cylinderGeometry(0.028, 0.028, 1.0, 8, 1, false);
  for (int k = 0; k < 8; ++k) {
    auto seg = fs::make<fs::Mesh>(seg_geo, mat_cable);
    seg->name = "zipline_cable_seg_" + std::to_string(k);
    seg->castShadow = false;
    seg->receiveShadow = false;
    grp->add(seg);
  }

  auto pulley = buildZiplineStartPulley(mat_orange, mat_dark);
  pulley->position.set(0.0, -0.10, 0.0);
  grp->add(pulley);
  return grp;
}

void updateZiplineCableTransforms(fs::Group& grp, const Vec3& delta, double sag) {
  if (grp.children.size() < 11u) {
    return;
  }
  // Child 1 is end pylon; children 2..9 are the 8 cable segments.
  if (grp.children[1]) {
    grp.children[1]->position.set(delta.x, delta.y, delta.z);
  }
  const Vec3 origin{0.0, 0.0, 0.0};
  for (int k = 0; k < 8; ++k) {
    const double t0 = static_cast<double>(k) / 8.0;
    const double t1 = static_cast<double>(k + 1) / 8.0;
    const Vec3 p0 = sampleZiplinePoint(origin, delta, sag, t0);
    const Vec3 p1 = sampleZiplinePoint(origin, delta, sag, t1);
    const Vec3 mid = (p0 + p1) * 0.5;
    const Vec3 seg_vec = p1 - p0;
    const double seg_len = std::max(0.01, length(seg_vec));
    const Vec3 dir = normalized(seg_vec, {0.0, -1.0, 0.0});
    auto& seg = grp.children[2u + static_cast<std::size_t>(k)];
    if (!seg) {
      continue;
    }
    seg->position.set(mid.x, mid.y, mid.z);
    fs::Quaternion q;
    q.setFromUnitVectors(fs::Vector3(0.0, 1.0, 0.0),
                         fs::Vector3(dir.x, dir.y, dir.z));
    seg->quaternion.copy(q);
    seg->scale.set(1.0, seg_len, 1.0);
  }
}

fs::GeometryPtr makeScopeGlintStarGeometry() {
  auto bar_vertical = fs::boxGeometry(0.13, 1.0, 0.13)->toNonIndexed();
  auto bar_horizontal = fs::boxGeometry(1.0, 0.13, 0.13)->toNonIndexed();
  auto diag_a = fs::boxGeometry(0.70, 0.075, 0.075)->toNonIndexed();
  diag_a->rotateZ(kPi * 0.25);
  auto diag_b = fs::boxGeometry(0.70, 0.075, 0.075)->toNonIndexed();
  diag_b->rotateZ(-kPi * 0.25);

  const std::vector<double> diamond_verts = {
      0.0, 0.65, 0.0,   0.65, 0.0, 0.0,   0.0, 0.0, 0.65,
      -0.65, 0.0, 0.0,  0.0, 0.0, -0.65, 0.0, -0.65, 0.0,
  };
  const std::vector<int> diamond_indices = {
      0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1,
      5, 2, 1, 5, 3, 2, 5, 4, 3, 5, 1, 4,
  };
  auto diamond = fs::polyhedronGeometry(diamond_verts, diamond_indices, 0.42, 0)->toNonIndexed();

  auto merged = fs::mergeGeometries({bar_vertical, bar_horizontal, diag_a, diag_b, diamond}, false);
  if (merged) {
    return merged;
  }
  return bar_vertical;
}

std::shared_ptr<fs::Group> buildBotFlashlightGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "bot_tactical_flashlight";
  group->rotation.order(fs::Euler::YXZ);

  auto mat_lens = fs::basic({
      .color = fs::Color(0xfff3c8u),
      .fog = false,
      .emissive = fs::Color(0xfff3c8u),
      .name = "bot_flashlight_lens",
  });
  auto mat_cone = fs::basic({
      .color = fs::Color(0xffeab0u),
      .transparent = true,
      .opacity = 0.16,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .name = "bot_flashlight_cone",
  });

  auto lens = makeSceneCylinderZ(0.048, 0.030, {0.0, 0.0, -0.03}, mat_lens,
                                 "bot_flashlight_lens_disc", 12);
  lens->castShadow = false;
  lens->receiveShadow = false;

  // Unit cone baked so its apex sits at the eye origin and opens along -Z.
  auto cone_geo = fs::coneGeometry(1.0, 1.0, 20, 1, true);
  cone_geo->rotateX(kHalfPi);
  cone_geo->translate(0.0, 0.0, -0.5);
  auto beam = fs::make<fs::Mesh>(cone_geo, mat_cone);
  beam->name = "bot_flashlight_beam_cone";
  beam->position.set(0.0, 0.0, 0.0);
  beam->scale.set(1.75, 1.75, 13.0);
  beam->castShadow = false;
  beam->receiveShadow = false;
  beam->frustumCulled = false;

  group->add(lens, beam);
  return group;
}

fs::GeometryPtr makeOptiwandDiamondOctagonGeometry() {
  std::vector<double> verts;
  verts.reserve(10u * 3u);
  for (int k = 0; k < 8; ++k) {
    const double ang = (2.0 * kPi * static_cast<double>(k)) / 8.0;
    verts.push_back(std::cos(ang));
    verts.push_back(0.0);
    verts.push_back(std::sin(ang));
  }
  // Top pole (8) and bottom pole (9).
  verts.push_back(0.0);
  verts.push_back(1.0);
  verts.push_back(0.0);
  verts.push_back(0.0);
  verts.push_back(-1.0);
  verts.push_back(0.0);

  std::vector<int> indices;
  indices.reserve(16u * 3u);
  for (int k = 0; k < 8; ++k) {
    const int kn = (k + 1) % 8;
    indices.push_back(8);
    indices.push_back(kn);
    indices.push_back(k);
    indices.push_back(9);
    indices.push_back(k);
    indices.push_back(kn);
  }
  auto geo = fs::polyhedronGeometry(verts, indices, 0.25, 0);
  geo->scale(1.0, 1.42, 1.0);
  return geo;
}

std::uint32_t radioPingColorHex(gameplay::TacticalRadioPingKind kind) noexcept {
  switch (kind) {
    case gameplay::TacticalRadioPingKind::Enemy:
      return 0xef4444u;  // Red
    case gameplay::TacticalRadioPingKind::Sniper:
      return 0xf59e0bu;  // Amber
    case gameplay::TacticalRadioPingKind::Breach:
      return 0xf97316u;  // Orange
    case gameplay::TacticalRadioPingKind::Extract:
      return 0x10b981u;  // Emerald
    case gameplay::TacticalRadioPingKind::NeedHelp:
      return 0x22d3eeu;  // Cyan
  }
  return 0xef4444u;
}

std::shared_ptr<fs::Group> buildRadioPingGroup() {
  auto group = fs::make<fs::Group>();
  group->name = "tactical_radio_ping_beacon";

  auto mat_pillar = fs::basic({
      .color = fs::Color(0xef4444u),
      .transparent = true,
      .opacity = 0.34,
      .side = fs::Side::Double,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0xef4444u),
      .name = "radio_ping_pillar",
  });
  auto pillar_geo = fs::cylinderGeometry(0.11, 0.19, 4.4, 14, 1, true);
  auto pillar = fs::make<fs::Mesh>(pillar_geo, mat_pillar);
  pillar->name = "radio_ping_pillar";
  pillar->position.set(0.0, 2.2, 0.0);
  pillar->castShadow = false;
  pillar->receiveShadow = false;
  pillar->frustumCulled = false;

  auto mat_ring = fs::basic({
      .color = fs::Color(0xef4444u),
      .transparent = true,
      .opacity = 0.85,
      .depthWrite = false,
      .fog = false,
      .blending = fs::Blending::Additive,
      .emissive = fs::Color(0xef4444u),
      .name = "radio_ping_ring",
  });
  auto ring_geo = fs::torusGeometry(0.50, 0.042, 8, 28);
  ring_geo->rotateX(kHalfPi);
  auto ring = fs::make<fs::Mesh>(ring_geo, mat_ring);
  ring->name = "radio_ping_ring";
  ring->position.set(0.0, 0.35, 0.0);
  ring->castShadow = false;
  ring->receiveShadow = false;
  ring->frustumCulled = false;

  group->add(pillar, ring);
  return group;
}

}  // namespace

void ShooterPeScene::syncVerticalRig(const std::vector<gameplay::LadderProp>& ladders,
                                     const std::vector<gameplay::ZiplineProp>& ziplines) {
  if (!scene || !dynamic_group) {
    return;
  }

  // 1) Steel ladders: reuse/grow pool and rebuild children only when dimensions change.
  while (ladder_groups.size() < ladders.size()) {
    auto grp = fs::make<fs::Group>();
    grp->name = "vertical_ladder_" + std::to_string(ladder_groups.size());
    grp->rotation.order(fs::Euler::YXZ);
    grp->visible = false;
    dynamic_group->add(grp);
    ladder_groups.push_back(std::move(grp));
  }

  for (std::size_t i = 0; i < ladders.size(); ++i) {
    const gameplay::LadderProp& ladder = ladders[i];
    auto& grp = ladder_groups[i];
    if (!grp) {
      continue;
    }
    if (!isFiniteVec3(ladder.bottom_pos)) {
      grp->visible = false;
      continue;
    }
    const double h = std::isfinite(ladder.height_m) ? std::max(0.5, ladder.height_m) : 4.0;
    const double w = std::isfinite(ladder.width_m) ? std::max(0.35, ladder.width_m) : 0.72;

    const auto h_it = grp->userData.find("built_height_m");
    const auto w_it = grp->userData.find("built_width_m");
    const bool needs_rebuild =
        (h_it == grp->userData.end() || w_it == grp->userData.end() ||
         std::abs(h_it->second - h) > 1e-4 || std::abs(w_it->second - w) > 1e-4 ||
         grp->children.empty());
    if (needs_rebuild) {
      populateLadderGroup(*grp, h, w);
    }

    grp->visible = true;
    grp->position.set(ladder.bottom_pos.x, ladder.bottom_pos.y, ladder.bottom_pos.z);
    const Vec3 fn = ladder.facing_normal;
    const double nx = std::isfinite(fn.x) ? fn.x : 0.0;
    const double nz = std::isfinite(fn.z) ? fn.z : 0.0;
    const double yaw = (nx * nx + nz * nz > 1e-8) ? std::atan2(nx, nz) : 0.0;
    if (std::abs(static_cast<double>(grp->rotation.y) - yaw) > 1e-6) {
      grp->rotation.set(0.0, yaw, 0.0);
    }
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["ladder_id"] = static_cast<double>(ladder.id);
    grp->userData["height_m"] = h;
    grp->userData["width_m"] = w;
    grp->userData["yaw_rad"] = yaw;
  }
  for (std::size_t i = ladders.size(); i < ladder_groups.size(); ++i) {
    if (ladder_groups[i]) {
      ladder_groups[i]->visible = false;
    }
  }

  // 2) Catenary-sagged tactical ziplines with steel anchor pylons and orange start pulley.
  while (zipline_groups.size() < ziplines.size()) {
    auto grp = createZiplinePooledSlot(zipline_groups.size());
    grp->userData["cached_dx"] = std::numeric_limits<double>::quiet_NaN();
    grp->userData["cached_dy"] = std::numeric_limits<double>::quiet_NaN();
    grp->userData["cached_dz"] = std::numeric_limits<double>::quiet_NaN();
    grp->userData["cached_sag"] = std::numeric_limits<double>::quiet_NaN();
    dynamic_group->add(grp);
    zipline_groups.push_back(std::move(grp));
  }

  for (std::size_t i = 0; i < ziplines.size(); ++i) {
    const gameplay::ZiplineProp& zip = ziplines[i];
    auto& grp = zipline_groups[i];
    if (!grp) {
      continue;
    }
    if (!isFiniteVec3(zip.start_pos) || !isFiniteVec3(zip.end_pos)) {
      grp->visible = false;
      continue;
    }
    const double sag = (std::isfinite(zip.sag_m) && zip.sag_m >= 0.0) ? zip.sag_m : 0.55;
    const Vec3 delta = zip.end_pos - zip.start_pos;
    const double cdx = grp->userData["cached_dx"];
    const double cdy = grp->userData["cached_dy"];
    const double cdz = grp->userData["cached_dz"];
    const double csag = grp->userData["cached_sag"];
    const bool cache_mismatch =
        !(std::abs(cdx - delta.x) <= 1e-4 && std::abs(cdy - delta.y) <= 1e-4 &&
          std::abs(cdz - delta.z) <= 1e-4 && std::abs(csag - sag) <= 1e-4);
    if (cache_mismatch) {
      updateZiplineCableTransforms(*grp, delta, sag);
      grp->userData["cached_dx"] = delta.x;
      grp->userData["cached_dy"] = delta.y;
      grp->userData["cached_dz"] = delta.z;
      grp->userData["cached_sag"] = sag;
    }

    grp->visible = true;
    grp->position.set(zip.start_pos.x, zip.start_pos.y, zip.start_pos.z);
    grp->rotation.set(0.0, 0.0, 0.0);
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["zipline_id"] = static_cast<double>(zip.id);
    grp->userData["sag_m"] = sag;
  }
  for (std::size_t i = ziplines.size(); i < zipline_groups.size(); ++i) {
    if (zipline_groups[i]) {
      zipline_groups[i]->visible = false;
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncScopeGlints(const std::vector<gameplay::ScopeGlintSource>& glints,
                                     const Vec3& viewer_eye,
                                     double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }
  const double now_s = std::isfinite(elapsed_s) ? elapsed_s : 0.0;

  while (scope_glint_meshes.size() < glints.size()) {
    auto mat = fs::basic({
        .color = fs::Color(0xfff8dcu),
        .transparent = true,
        .opacity = 0.0,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Additive,
        .emissive = fs::Color(0xfff8dcu),
        .emissiveIntensity = 1.5,
        .name = "scope_glint_flare",
    });
    auto geo = makeScopeGlintStarGeometry();
    auto mesh = fs::make<fs::Mesh>(geo, mat);
    mesh->name = "scope_glint_star_" + std::to_string(scope_glint_meshes.size());
    mesh->castShadow = false;
    mesh->receiveShadow = false;
    mesh->frustumCulled = false;
    mesh->visible = false;
    dynamic_group->add(mesh);
    scope_glint_meshes.push_back(std::move(mesh));
  }

  const bool viewer_finite = isFiniteVec3(viewer_eye);
  for (std::size_t i = 0; i < glints.size(); ++i) {
    const gameplay::ScopeGlintSource& glint = glints[i];
    auto& mesh = scope_glint_meshes[i];
    if (!mesh) {
      continue;
    }
    const double intensity = std::isfinite(glint.glint_intensity)
                                 ? std::clamp(glint.glint_intensity, 0.0, 1.0)
                                 : 0.0;
    const bool visible = (intensity > 0.05) && viewer_finite && isFiniteVec3(glint.eye_pos);
    mesh->visible = visible;
    if (!visible) {
      continue;
    }

    const Vec3 to_viewer = viewer_eye - glint.eye_pos;
    const Vec3 dir = normalized(to_viewer, {0.0, 0.0, 1.0});
    const Vec3 pos = glint.eye_pos + dir * 0.25;
    mesh->position.set(pos.x, pos.y, pos.z);

    const double pulse =
        0.5 + 0.5 * std::sin(now_s * 6.5 + static_cast<double>(i) * 1.1);
    const double scale_m = std::clamp(
        0.14 + 0.12 * intensity + 0.08 * pulse * (0.35 + 0.65 * intensity), 0.14, 0.34);
    mesh->scale.set(scale_m, scale_m, scale_m);
    mesh->rotation.set(0.30 + 0.15 * std::sin(now_s * 3.0 + static_cast<double>(i)),
                       now_s * 1.4 + static_cast<double>(i) * 0.7,
                       0.25);
    if (mesh->material) {
      mesh->material->opacity = intensity;
      mesh->material->color.setHex(0xfff8dcu);
      mesh->material->emissive.setHex(0xfff8dcu);
      mesh->material->emissiveIntensity = 1.2 + 0.6 * pulse;
    }
    mesh->userData["owner_id"] = static_cast<double>(glint.owner_id);
    mesh->userData["glint_intensity"] = intensity;
  }
  for (std::size_t i = glints.size(); i < scope_glint_meshes.size(); ++i) {
    if (scope_glint_meshes[i]) {
      scope_glint_meshes[i]->visible = false;
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncBotFlashlights(const std::vector<ai::SquadBotDirective>& directives,
                                        const std::vector<CharacterProxyState>& combatants) {
  if (!scene || !dynamic_group) {
    return;
  }

  std::size_t slot_idx = 0;
  for (const ai::SquadBotDirective& dir : directives) {
    if (!dir.flashlight_on) {
      continue;
    }
    const CharacterProxyState* bot = nullptr;
    for (const CharacterProxyState& ch : combatants) {
      if (ch.entity_id == dir.entity_id) {
        bot = &ch;
        break;
      }
    }
    if (bot == nullptr || !bot->alive || !(bot->health > 0.0f) ||
        !isFiniteVec3(bot->position)) {
      continue;
    }

    while (bot_flashlight_groups.size() <= slot_idx) {
      auto grp = buildBotFlashlightGroup();
      grp->name = "bot_flashlight_" + std::to_string(bot_flashlight_groups.size());
      grp->visible = false;
      dynamic_group->add(grp);
      bot_flashlight_groups.push_back(std::move(grp));
    }

    auto& grp = bot_flashlight_groups[slot_idx];
    ++slot_idx;
    if (!grp) {
      continue;
    }

    const Vec3 eye{bot->position.x, bot->position.y + 1.48, bot->position.z};
    Vec3 look_dir{};
    const Vec3 to_target = dir.look_target - eye;
    if (isFiniteVec3(dir.look_target) && lengthSq(to_target) > 1e-6) {
      look_dir = normalized(to_target, {0.0, 0.0, -1.0});
    } else {
      const double yaw = std::isfinite(bot->yaw_rad) ? static_cast<double>(bot->yaw_rad) : 0.0;
      const double pitch =
          std::isfinite(bot->pitch_rad) ? static_cast<double>(bot->pitch_rad) : 0.0;
      look_dir = lookDirection(yaw, pitch);
    }
    const double yaw = std::atan2(-look_dir.x, -look_dir.z);
    const double pitch = std::asin(std::clamp(look_dir.y, -1.0, 1.0));

    grp->visible = true;
    grp->position.set(eye.x, eye.y, eye.z);
    grp->rotation.set(pitch, yaw, 0.0);
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["entity_id"] = static_cast<double>(dir.entity_id);
    grp->userData["role"] = static_cast<double>(static_cast<int>(dir.role));
  }

  for (std::size_t i = slot_idx; i < bot_flashlight_groups.size(); ++i) {
    if (bot_flashlight_groups[i]) {
      bot_flashlight_groups[i]->visible = false;
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncOptiwandAndRadioPings(
    const std::vector<gameplay::OptiwandMarkedTarget>& tags,
    const std::vector<gameplay::TacticalRadioPing>& pings,
    double elapsed_s) {
  if (!scene || !dynamic_group) {
    return;
  }
  const double now_s = std::isfinite(elapsed_s) ? elapsed_s : 0.0;

  // 1) Optiwand 3D floating spinning diamond-octagon tag markers.
  while (optiwand_marker_meshes.size() < tags.size()) {
    auto mat = fs::basic({
        .color = fs::Color(0xf59e0bu),
        .transparent = true,
        .opacity = 0.92,
        .depthWrite = false,
        .fog = false,
        .blending = fs::Blending::Additive,
        .emissive = fs::Color(0xf59e0bu),
        .name = "optiwand_tag_marker",
    });
    auto geo = makeOptiwandDiamondOctagonGeometry();
    auto mesh = fs::make<fs::Mesh>(geo, mat);
    mesh->name = "optiwand_tag_marker_" + std::to_string(optiwand_marker_meshes.size());
    mesh->castShadow = false;
    mesh->receiveShadow = false;
    mesh->frustumCulled = false;
    mesh->visible = false;
    dynamic_group->add(mesh);
    optiwand_marker_meshes.push_back(std::move(mesh));
  }

  for (std::size_t i = 0; i < tags.size(); ++i) {
    const gameplay::OptiwandMarkedTarget& tag = tags[i];
    auto& mesh = optiwand_marker_meshes[i];
    if (!mesh) {
      continue;
    }
    if (!isFiniteVec3(tag.position)) {
      mesh->visible = false;
      continue;
    }
    const std::uint32_t hex = tag.is_gadget ? 0x22d3eeu : 0xf59e0bu;
    const double bob = 0.06 * std::sin(now_s * 4.2 + static_cast<double>(i) * 0.9);
    const double scale_pulse = 1.0 + 0.08 * std::sin(now_s * 5.0 + static_cast<double>(i));

    mesh->visible = true;
    mesh->position.set(tag.position.x, tag.position.y + 0.60 + bob, tag.position.z);
    mesh->rotation.set(0.0, now_s * 2.8 + static_cast<double>(i) * 0.7, 0.0);
    mesh->scale.set(scale_pulse, scale_pulse, scale_pulse);
    if (mesh->material) {
      mesh->material->color.setHex(hex);
      mesh->material->emissive.setHex(hex);
    }
    mesh->userData["tag_id"] = static_cast<double>(tag.tag_id);
    mesh->userData["is_gadget"] = tag.is_gadget ? 1.0 : 0.0;
    mesh->userData["remaining_s"] = tag.remaining_s;
  }
  for (std::size_t i = tags.size(); i < optiwand_marker_meshes.size(); ++i) {
    if (optiwand_marker_meshes[i]) {
      optiwand_marker_meshes[i]->visible = false;
    }
  }

  // 2) 3D tactical radio ping beacons: glowing pillar + floating ring.
  while (radio_ping_groups.size() < pings.size()) {
    auto grp = buildRadioPingGroup();
    grp->name = "radio_ping_beacon_" + std::to_string(radio_ping_groups.size());
    grp->visible = false;
    dynamic_group->add(grp);
    radio_ping_groups.push_back(std::move(grp));
  }

  for (std::size_t i = 0; i < pings.size(); ++i) {
    const gameplay::TacticalRadioPing& ping = pings[i];
    auto& grp = radio_ping_groups[i];
    if (!grp) {
      continue;
    }
    const bool expired =
        (ping.lifetime_s > 0.0 && std::isfinite(ping.age_s) && ping.age_s >= ping.lifetime_s);
    if (!isFiniteVec3(ping.position) || expired) {
      grp->visible = false;
      continue;
    }

    const std::uint32_t hex = radioPingColorHex(ping.kind);
    const double rem = std::max(0.0, ping.lifetime_s - ping.age_s);
    const double life_frac =
        (ping.lifetime_s > 1e-3) ? std::clamp(rem / ping.lifetime_s, 0.0, 1.0) : 1.0;
    const double fade = std::min(1.0, life_frac * 3.0);
    const double pulse =
        0.82 + 0.18 * std::sin(now_s * 5.5 + static_cast<double>(i) * 1.1);

    grp->visible = true;
    grp->position.set(ping.position.x, ping.position.y, ping.position.z);
    grp->rotation.set(0.0, 0.0, 0.0);
    grp->scale.set(1.0, 1.0, 1.0);
    grp->userData["ping_id"] = static_cast<double>(ping.ping_id);
    grp->userData["ping_kind"] = static_cast<double>(static_cast<int>(ping.kind));
    grp->userData["age_s"] = ping.age_s;
    grp->userData["lifetime_s"] = ping.lifetime_s;

    if (grp->children.size() >= 2u && grp->children[0] && grp->children[1]) {
      fs::Object3D& pillar = *grp->children[0];
      fs::Object3D& ring = *grp->children[1];
      if (auto pillar_mesh = std::dynamic_pointer_cast<fs::Mesh>(grp->children[0]);
          pillar_mesh && pillar_mesh->material) {
        pillar_mesh->material->color.setHex(hex);
        pillar_mesh->material->emissive.setHex(hex);
        pillar_mesh->material->opacity = (0.26 + 0.18 * pulse) * fade;
      }
      if (auto ring_mesh = std::dynamic_pointer_cast<fs::Mesh>(grp->children[1]);
          ring_mesh && ring_mesh->material) {
        ring_mesh->material->color.setHex(hex);
        ring_mesh->material->emissive.setHex(hex);
        ring_mesh->material->opacity = (0.62 + 0.32 * pulse) * fade;
      }
      const double ring_bob =
          0.35 + 0.16 * std::sin(now_s * 3.4 + static_cast<double>(i) * 1.2);
      const double ring_scale = 0.94 + 0.14 * pulse;
      ring.position.set(0.0, ring_bob, 0.0);
      ring.rotation.set(0.0, now_s * 1.4 + static_cast<double>(i), 0.0);
      ring.scale.set(ring_scale, 1.0, ring_scale);
      pillar.scale.set(1.0 + 0.04 * pulse, 1.0, 1.0 + 0.04 * pulse);
    }
  }
  for (std::size_t i = pings.size(); i < radio_ping_groups.size(); ++i) {
    if (radio_ping_groups[i]) {
      radio_ping_groups[i]->visible = false;
    }
  }

  dynamic_group->updateMatrixWorld(true);
}

bool ShooterPeScene::registerMobGlbBytes(gameplay::MobKind kind,
                                         const fs::Bytes& glb_bytes,
                                         std::string* why) {
  return mob_renderer.registerMobGlbBytes(kind, glb_bytes, why);
}

bool ShooterPeScene::registerLairGlbBytes(const fs::Bytes& glb_bytes,
                                          std::string* why) {
  return mob_renderer.registerLairGlbBytes(glb_bytes, why);
}

std::size_t ShooterPeScene::loadMobModelsFromDir(const std::string& mobs_dir) {
  return mob_renderer.loadMobModelsFromDir(mobs_dir);
}

void ShooterPeScene::syncMobsAndLairs(const gameplay::MobsAndLairsSystem& mobs,
                                     bool thermal_active,
                                     double elapsed_s,
                                     double dt_s) {
  if (!scene) {
    return;
  }
  if (!mob_renderer.isInitialized()) {
    mob_renderer.init(scene);
  }
  mob_renderer.sync(mobs, thermal_active, elapsed_s, dt_s);
  if (dynamic_group) {
    dynamic_group->updateMatrixWorld(true);
  }
}

bool ShooterPeScene::registerHeroGlbBytes(render::HeroEntityKind kind,
                                          const fs::Bytes& glb_bytes,
                                          std::string* why) {
  return hero_renderer.registerHeroGlbBytes(kind, glb_bytes, why);
}

std::size_t ShooterPeScene::loadHeroModelsFromModelsDir(
    const std::string& assets_models_dir) {
  return hero_renderer.loadHeroModelsFromModelsDir(assets_models_dir);
}

void ShooterPeScene::syncHeroEntities(
    const std::vector<render::HeroEntityVisualState>& entities,
    bool thermal_active,
    double elapsed_s,
    double dt_s) {
  if (!scene) {
    return;
  }
  if (!hero_renderer.isInitialized() || hero_renderer.attachedScene() != scene.get()) {
    hero_renderer.init(scene);
  }
  hero_renderer.sync(entities, thermal_active, elapsed_s, dt_s);
  if (auto hr = hero_renderer.root()) {
    hr->updateMatrixWorld(true);
  }
  if (dynamic_group) {
    dynamic_group->updateMatrixWorld(true);
  }
}

bool ShooterPeScene::registerDungeonPropGlbBytes(const std::string& key,
                                                 const fs::Bytes& glb_bytes,
                                                 std::string* why) {
  return dungeon_props.registerPropGlbBytesByKey(key, glb_bytes, why);
}

std::size_t ShooterPeScene::loadDungeonPropsFromModelsDir(
    const std::string& assets_models_dir) {
  if (assets_models_dir.empty()) {
    return 0u;
  }
  return dungeon_props.loadAllFromDungeonPropsDir(
      assets_models_dir + "/dungeon_props");
}

void ShooterPeScene::syncExpeditionStagingProps(const Vec3& anchor_pos) {
  if (!scene) {
    return;
  }
  const std::size_t avail = dungeon_props.loadedPropCount();
  const bool scene_changed = (expedition_staging_scene_ptr != scene.get());
  if (avail == 0u || (!scene_changed && avail == expedition_staging_prop_count)) {
    return;
  }
  if (!expedition_staging_group || scene_changed) {
    if (expedition_staging_group) {
      expedition_staging_group->removeFromParent();
    }
    expedition_staging_group = fs::make<fs::Group>();
    expedition_staging_group->name = "phase3_expedition_staging_props";
    scene->add(expedition_staging_group);
    expedition_staging_scene_ptr = scene.get();
  } else {
    expedition_staging_group->clear();
  }
  struct StagingPlacement {
    render::DungeonPropKind kind;
    Vec3 offset;
    double yaw;
    double scale;
  };
  const StagingPlacement placements[] = {
      {render::DungeonPropKind::FloodLights, {3.6, 0.0, -7.4}, -0.65, 1.0},
      {render::DungeonPropKind::BarrelStove, {2.3, 0.0, -7.0}, 0.35, 1.0},
      {render::DungeonPropKind::OldMilitaryCrate, {3.1, 0.0, -5.8}, -0.25, 1.0},
      {render::DungeonPropKind::PortableGenerator, {4.4, 0.0, -6.8}, 0.50, 1.0},
      {render::DungeonPropKind::ConcreteRoadBarrier, {-3.4, 0.0, -7.8}, 0.25, 1.0},
      {render::DungeonPropKind::ModularChainlinkFence, {7.6, 0.0, -10.5}, -0.40, 1.0},
      {render::DungeonPropKind::RockFace01, {-9.5, 0.0, -16.5}, 0.45, 1.0},
      {render::DungeonPropKind::Boulder01, {-6.2, 0.0, -13.0}, 0.80, 1.0},
  };
  for (const auto& sp : placements) {
    if (!dungeon_props.hasProp(sp.kind)) {
      continue;
    }
    if (auto node = dungeon_props.instantiateProp(
            sp.kind, anchor_pos + sp.offset, sp.yaw, sp.scale)) {
      expedition_staging_group->add(node);
    }
  }
  expedition_staging_prop_count = avail;
  expedition_staging_group->updateMatrixWorld(true);
}

void ShooterPeScene::syncDungeon(const gameplay::DungeonSystem& dungeon,
                                 double elapsed_s) {
  if (!scene || !dungeon.isActive()) {
    return;
  }
  if (!dungeon_renderer.isInitialized() ||
      dungeon_renderer.attachedScene() != scene.get()) {
    dungeon_renderer.init(scene);
    if (const auto* fl = dungeon.currentFloor()) {
      dungeon_renderer.rebuildFloor(*fl, &dungeon_props, &world_textures);
    }
  }
  dungeon_renderer.sync(dungeon, &dungeon_props, elapsed_s);
  if (auto dr = dungeon_renderer.root()) {
    dr->updateMatrixWorld(true);
  }
}

namespace {

[[nodiscard]] fs::env::Season toPeBiomeSeason(gameplay::SeasonKind season) noexcept {
  switch (season) {
    case gameplay::SeasonKind::Spring:
      return fs::env::Season::Spring;
    case gameplay::SeasonKind::Summer:
      return fs::env::Season::Summer;
    case gameplay::SeasonKind::Autumn:
      return fs::env::Season::Autumn;
    case gameplay::SeasonKind::Winter:
      return fs::env::Season::Winter;
  }
  return fs::env::Season::Spring;
}

[[nodiscard]] fs::Color blendFogColor(const fs::Color& a, const fs::Color& b, double t) noexcept {
  const double k = std::clamp(std::isfinite(t) ? t : 0.0, 0.0, 1.0);
  const double ar = std::isfinite(a.r) ? a.r : 0.7;
  const double ag = std::isfinite(a.g) ? a.g : 0.8;
  const double ab = std::isfinite(a.b) ? a.b : 0.9;
  const double br = std::isfinite(b.r) ? b.r : ar;
  const double bg = std::isfinite(b.g) ? b.g : ag;
  const double bb = std::isfinite(b.b) ? b.b : ab;
  return fs::Color(ar + (br - ar) * k, ag + (bg - ag) * k, ab + (bb - ab) * k);
}

}  // namespace

void ShooterPeScene::initBiomeAtmosphere(const gameplay::BiomeWorldSystem& biomes) {
  biome_atmosphere.clear();
  if (!scene) {
    biome_atmosphere_initialized = false;
    return;
  }

  // Register 7 distinct biome atmosphere profiles matching BiomeKind 0..6.
  std::array<std::size_t, gameplay::kBiomeKindCount> profile_indices{};

  auto add_profile_for = [&](gameplay::BiomeKind kind,
                             fs::env::BiomeAtmosphereProfile prof) -> std::size_t {
    const std::size_t idx = biome_atmosphere.addProfile(prof);
    profile_indices[static_cast<std::size_t>(kind)] = idx;
    return idx;
  };

  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "natural_overgrowth";
    p.zenith_tint = fs::Color(0x3a78cc);
    p.horizon_tint = fs::Color(0xc8dcf0);
    p.fog_tint = fs::Color(0xc2d6ea);
    p.hemi_sky_tint = fs::Color(0xc4dcff);
    p.hemi_ground_tint = fs::Color(0x5c7a46);
    p.ambient_particle_color = fs::Color(0xe6ffb8);
    p.sky_tint_strength = 0.28;
    p.fog_near_scale = 1.0;
    p.fog_far_scale = 1.0;
    p.sun_intensity_scale = 1.0;
    p.particle_density = 0.32;
    p.acoustic_reverb = 0.15;
    p.melt_snow = false;
    p.ambient_style = fs::env::BiomeAmbientStyle::Spores;
    add_profile_for(gameplay::BiomeKind::Natural, p);
  }
  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "chemical_acid_basin";
    p.zenith_tint = fs::Color(0x3b5c34);
    p.horizon_tint = fs::Color(0x9ec46c);
    p.fog_tint = fs::Color(0x86b858);
    p.hemi_sky_tint = fs::Color(0xa8d878);
    p.hemi_ground_tint = fs::Color(0x3b4d22);
    p.ambient_particle_color = fs::Color(0xb6ff59);
    p.sky_tint_strength = 0.72;
    p.fog_near_scale = 0.62;
    p.fog_far_scale = 0.72;
    p.sun_intensity_scale = 0.86;
    p.particle_density = 0.75;
    p.acoustic_reverb = 0.25;
    p.melt_snow = true;
    p.ambient_style = fs::env::BiomeAmbientStyle::Spores;
    add_profile_for(gameplay::BiomeKind::Acid, p);
  }
  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "power_grid_arc";
    p.zenith_tint = fs::Color(0x283b66);
    p.horizon_tint = fs::Color(0x6fa8dc);
    p.fog_tint = fs::Color(0x587ea8);
    p.hemi_sky_tint = fs::Color(0x88beff);
    p.hemi_ground_tint = fs::Color(0x303d52);
    p.ambient_particle_color = fs::Color(0x7dd3fc);
    p.sky_tint_strength = 0.65;
    p.fog_near_scale = 0.78;
    p.fog_far_scale = 0.84;
    p.sun_intensity_scale = 0.80;
    p.particle_density = 0.72;
    p.acoustic_reverb = 0.22;
    p.melt_snow = true;
    p.ambient_style = fs::env::BiomeAmbientStyle::Sparks;
    add_profile_for(gameplay::BiomeKind::Electric, p);
  }
  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "steel_foundry";
    p.zenith_tint = fs::Color(0x3c3338);
    p.horizon_tint = fs::Color(0xb88a64);
    p.fog_tint = fs::Color(0x967458);
    p.hemi_sky_tint = fs::Color(0xc8a484);
    p.hemi_ground_tint = fs::Color(0x453b36);
    p.ambient_particle_color = fs::Color(0xff8c3a);
    p.sky_tint_strength = 0.62;
    p.fog_near_scale = 0.74;
    p.fog_far_scale = 0.82;
    p.sun_intensity_scale = 0.84;
    p.particle_density = 0.76;
    p.acoustic_reverb = 0.48;
    p.melt_snow = true;
    p.ambient_style = fs::env::BiomeAmbientStyle::FoundryEmbers;
    add_profile_for(gameplay::BiomeKind::Metallic, p);
  }
  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "basalt_quarry";
    p.zenith_tint = fs::Color(0x4f515c);
    p.horizon_tint = fs::Color(0xc4b294);
    p.fog_tint = fs::Color(0xb4a388);
    p.hemi_sky_tint = fs::Color(0xd2c4aa);
    p.hemi_ground_tint = fs::Color(0x665c4c);
    p.ambient_particle_color = fs::Color(0xd9c49a);
    p.sky_tint_strength = 0.48;
    p.fog_near_scale = 0.80;
    p.fog_far_scale = 0.88;
    p.sun_intensity_scale = 0.94;
    p.particle_density = 0.58;
    p.acoustic_reverb = 0.42;
    p.melt_snow = false;
    p.ambient_style = fs::env::BiomeAmbientStyle::StoneDust;
    add_profile_for(gameplay::BiomeKind::Stone, p);
  }
  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "arcane_rift_campus";
    p.zenith_tint = fs::Color(0x2d174d);
    p.horizon_tint = fs::Color(0x9d70d8);
    p.fog_tint = fs::Color(0x744ea8);
    p.hemi_sky_tint = fs::Color(0xc69bff);
    p.hemi_ground_tint = fs::Color(0x382254);
    p.ambient_particle_color = fs::Color(0xd8a8ff);
    p.sky_tint_strength = 0.78;
    p.fog_near_scale = 0.66;
    p.fog_far_scale = 0.78;
    p.sun_intensity_scale = 0.72;
    p.particle_density = 0.80;
    p.acoustic_reverb = 0.62;
    p.melt_snow = true;
    p.ambient_style = fs::env::BiomeAmbientStyle::ArcaneMotes;
    add_profile_for(gameplay::BiomeKind::Arcane, p);
  }
  {
    fs::env::BiomeAtmosphereProfile p{};
    p.id = "deep_rift_chasm";
    p.zenith_tint = fs::Color(0x3b0f24);
    p.horizon_tint = fs::Color(0x8c2444);
    p.fog_tint = fs::Color(0x58142e);
    p.hemi_sky_tint = fs::Color(0xc44a72);
    p.hemi_ground_tint = fs::Color(0x2d1528);
    p.ambient_particle_color = fs::Color(0xff4d79);
    p.sky_tint_strength = 0.85;
    p.fog_near_scale = 0.42;
    p.fog_far_scale = 0.54;
    p.sun_intensity_scale = 0.46;
    p.particle_density = 0.88;
    p.acoustic_reverb = 0.78;
    p.melt_snow = true;
    p.ambient_style = fs::env::BiomeAmbientStyle::RiftAsh;
    add_profile_for(gameplay::BiomeKind::RiftChasm, p);
  }

  biome_atmosphere.setDefaultProfileIndex(profile_indices[0u]);

  // Mirror every BiomeWorldSystem region as a 3D BiomeZoneVolume.
  for (const gameplay::BiomeRegionDef& region : biomes.regions()) {
    const std::size_t kind_idx = static_cast<std::size_t>(region.kind);
    if (kind_idx >= gameplay::kBiomeKindCount) {
      continue;
    }
    fs::env::BiomeZoneVolume zone{};
    zone.profile_index = profile_indices[kind_idx];
    zone.center.set(region.center.x, region.center.y, region.center.z);
    zone.radius_m = region.radius_m;
    zone.blend_width_m = region.blend_width_m;
    zone.min_y = region.min_y;
    zone.max_y = region.max_y;
    zone.y_blend_m = (region.kind == gameplay::BiomeKind::RiftChasm) ? 2.0 : 4.0;
    zone.priority = region.priority;
    biome_atmosphere.addZone(zone);
  }

  biome_atmosphere.setSeason(toPeBiomeSeason(biomes.season()));
  // Attaches a single pooled LineSegments mesh; allocates ZERO dynamic fs::Light objects.
  biome_atmosphere.attachToScene(scene);
  biome_atmosphere_initialized = true;
}

void ShooterPeScene::syncBiomesAndSeason(const gameplay::BiomeWorldSystem& biomes,
                                         const gameplay::BiomeTickOutput& tick,
                                         const Vec3& focus_pos,
                                         double elapsed_s,
                                         double dt_s,
                                         fs::env::DayNightSky* day_night_sky) {
  if (!scene) {
    return;
  }
  if (!mob_renderer.isInitialized()) {
    mob_renderer.init(scene);
  }
  if (!biome_atmosphere_initialized ||
      biome_atmosphere.zoneCount() != biomes.regions().size()) {
    initBiomeAtmosphere(biomes);
  }

  biome_atmosphere.setSeason(toPeBiomeSeason(biomes.season()));
  biome_visuals.sync(biomes, tick, elapsed_s, dt_s);

  const fs::Vector3 focus_vec(focus_pos.x, focus_pos.y, focus_pos.z);
  if (camera) {
    const fs::env::BlendedBiomeAtmosphere sample = biome_atmosphere.update(
        dt_s, *camera, focus_vec, day_night_sky, 120.0, 520.0);
    if (scene->fog) {
      if (day_night_sky != nullptr && day_night_sky->fog) {
        if (day_night_sky->fog != scene->fog) {
          scene->fog->color = day_night_sky->fog->color;
          scene->fog->near = day_night_sky->fog->near;
          scene->fog->far = day_night_sky->fog->far;
        }
      } else {
        const double near_base = 120.0;
        const double far_base = 520.0;
        const double snow = std::isfinite(sample.snow_cover)
                                ? std::clamp(sample.snow_cover, 0.0, 1.0)
                                : 0.0;
        const double fog_mix = std::clamp(
            (std::isfinite(sample.sky_tint_strength) ? sample.sky_tint_strength : 0.0) * 0.85 +
                0.35 * snow,
            0.0,
            1.0);
        scene->fog->color = blendFogColor(scene->fog->color, sample.fog_tint, fog_mix);
        const double fn_scale = (std::isfinite(sample.fog_near_scale) && sample.fog_near_scale > 0.05)
                                    ? sample.fog_near_scale
                                    : 1.0;
        const double ff_scale = (std::isfinite(sample.fog_far_scale) && sample.fog_far_scale > 0.05)
                                    ? sample.fog_far_scale
                                    : 1.0;
        const double fn = std::clamp(near_base * fn_scale, 1.0, 400.0);
        const double ff = std::clamp(far_base * ff_scale, fn + 4.0, 2000.0);
        scene->fog->near = fn;
        scene->fog->far = ff;
      }
    }
  }

  for (const Vec3& origin : tick.seismic_wave_origins) {
    mob_renderer.spawnShockwaveRing(origin, 18.0, 0xf59e0b, 1.15);
  }

  if (scene) {
    scene->updateMatrixWorld(true);
  }
}

void ShooterPeScene::syncFromReplayPlayback(const fs::replay::ReplayPlayback& playback,
                                            double dt_s) {
  if (!playback.active() || !camera || !scene) {
    return;
  }
  const double dt = std::isfinite(dt_s) ? std::clamp(dt_s, 0.0, 0.1) : kFixedDt;
  auto finiteOr = [](float v, double fallback) {
    return std::isfinite(v) ? static_cast<double>(v) : fallback;
  };

  const fs::replay::Pose7 pose = playback.sampleSubjectPose();
  const double px = finiteOr(pose[0], 0.0);
  const double py = finiteOr(pose[1], 0.0);
  const double pz = finiteOr(pose[2], 0.0);

  fs::Quaternion subject_q(finiteOr(pose[3], 0.0),
                           finiteOr(pose[4], 0.0),
                           finiteOr(pose[5], 0.0),
                           finiteOr(pose[6], 1.0));
  if (!(subject_q.lengthSq() > 1e-12) || !std::isfinite(subject_q.lengthSq())) {
    subject_q.identity();
  } else {
    subject_q.normalize();
  }

  // 1) Replay camera positioning across all three camera modes.
  double target_fov = 75.0;
  switch (playback.cameraMode()) {
    case fs::replay::ReplayCameraMode::FirstPerson: {
      camera->position.set(px, py + 1.62, pz);
      camera->rotation.order(fs::Euler::YXZ);
      camera->rotation.setFromQuaternion(subject_q);
      break;
    }
    case fs::replay::ReplayCameraMode::FollowBehind: {
      fs::Vector3 fwd(0.0, 0.0, -1.0);
      fwd.applyQuaternion(subject_q);
      double fx = fwd.x;
      double fz = fwd.z;
      const double hlen = std::hypot(fx, fz);
      if (hlen > 1e-6 && std::isfinite(hlen)) {
        fx /= hlen;
        fz /= hlen;
      } else {
        fx = 0.0;
        fz = -1.0;
      }
      camera->position.set(px - fx * 4.2, py + 2.2, pz - fz * 4.2);
      camera->lookAt(px, py + 1.20, pz);
      break;
    }
    case fs::replay::ReplayCameraMode::FreeCam: {
      const auto& fcp = playback.free_cam_pos;
      const double cx = std::isfinite(fcp[0]) ? fcp[0] : 0.0;
      const double cy = std::isfinite(fcp[1]) ? fcp[1] : 2.5;
      const double cz = std::isfinite(fcp[2]) ? fcp[2] : 8.0;
      const double yaw =
          std::isfinite(playback.free_cam_yaw_rad) ? playback.free_cam_yaw_rad : 0.0;
      const double pitch =
          std::isfinite(playback.free_cam_pitch_rad) ? playback.free_cam_pitch_rad : 0.0;
      camera->position.set(cx, cy, cz);
      camera->rotation.order(fs::Euler::YXZ);
      camera->rotation.set(std::clamp(pitch, -1.48, 1.48), yaw, 0.0);
      target_fov = 70.0;
      break;
    }
  }
  if (std::abs(camera->fov - target_fov) > 1e-4) {
    camera->fov = target_fov;
    camera->updateProjectionMatrix();
  }
  camera->updateMatrixWorld(true);

  // 2) Interpolated replay entities rendered via articulated 3rd-person rigs.
  const std::vector<fs::replay::ReplayEntitySample> entities = playback.sampleEntities();
  auto buildReplayLoadout = []() {
    std::vector<gameplay::CarriedWeaponEntry> carried;
    carried.reserve(2u);
    carried.push_back(gameplay::CarriedWeaponEntry{
        1, gameplay::WeaponMountSlot::ActiveHands, "CARBINE 5.56"});
    carried.push_back(gameplay::CarriedWeaponEntry{
        6, gameplay::WeaponMountSlot::BackLeft, "SMG 9MM"});
    return carried;
  };

  std::vector<EntityId> active_ids;
  active_ids.reserve(entities.size());
  for (const fs::replay::ReplayEntitySample& ent : entities) {
    active_ids.push_back(ent.entity_id);
    auto it = remote_player_rigs.find(ent.entity_id);
    if (it == remote_player_rigs.end()) {
      render::ThirdPersonCharacterRig rig{};
      rig.init(scene);
      it = remote_player_rigs.emplace(ent.entity_id, std::move(rig)).first;
    }

    const std::string id_str = std::to_string(ent.entity_id);
    const std::string key_px = "replay_prev_x_" + id_str;
    const std::string key_pz = "replay_prev_z_" + id_str;
    const std::string key_phase = "replay_phase_" + id_str;

    const double ex = finiteOr(ent.pose[0], 0.0);
    const double ey = finiteOr(ent.pose[1], 0.0);
    const double ez = finiteOr(ent.pose[2], 0.0);
    const bool alive = ent.alive && std::isfinite(ent.health) && ent.health > 0.0f;

    double speed_mps = 0.0;
    double& phase = scene->userData[key_phase];
    const auto prev_x_it = scene->userData.find(key_px);
    const auto prev_z_it = scene->userData.find(key_pz);
    if (prev_x_it != scene->userData.end() && prev_z_it != scene->userData.end()) {
      const double dx = ex - prev_x_it->second;
      const double dz = ez - prev_z_it->second;
      const double dist_xz = std::hypot(dx, dz);
      if (alive && dist_xz > 1e-4 && dist_xz < 10.0) {
        phase += dist_xz * 2.4;
        if (dt > 1e-4) {
          speed_mps = std::clamp(dist_xz / dt, 0.0, 12.0);
        }
      }
    }
    scene->userData[key_px] = ex;
    scene->userData[key_pz] = ez;

    const std::uint8_t raw_stance = ent.stance;
    const Stance stance = (raw_stance <= 2u)
                              ? static_cast<Stance>(raw_stance)
                              : Stance::Standing;

    render::ThirdPersonPoseInput tp_pose{};
    tp_pose.position = Vec3{ex, ey, ez};
    tp_pose.yaw_rad = std::isfinite(ent.yaw_rad) ? static_cast<double>(ent.yaw_rad) : 0.0;
    tp_pose.pitch_rad =
        std::isfinite(ent.pitch_rad) ? static_cast<double>(ent.pitch_rad) : 0.0;
    tp_pose.horiz_speed_mps = alive ? speed_mps : 0.0;
    tp_pose.walk_phase_rad = phase;
    tp_pose.stance = stance;
    tp_pose.grounded = true;
    tp_pose.aiming_ads = false;
    tp_pose.visible = alive;
    tp_pose.carried_weapons = buildReplayLoadout();

    it->second.update(tp_pose, dt);
  }

  // Hide and remove rigs for entities absent from the current replay sample.
  for (auto it = remote_player_rigs.begin(); it != remote_player_rigs.end();) {
    if (std::find(active_ids.begin(), active_ids.end(), it->first) == active_ids.end()) {
      render::ThirdPersonPoseInput hidden_pose{};
      hidden_pose.visible = false;
      hidden_pose.horiz_speed_mps = 0.0;
      hidden_pose.carried_weapons = buildReplayLoadout();
      it->second.update(hidden_pose, dt);
      const std::string id_str = std::to_string(it->first);
      scene->userData.erase("replay_prev_x_" + id_str);
      scene->userData.erase("replay_prev_z_" + id_str);
      scene->userData.erase("replay_phase_" + id_str);
      it = remote_player_rigs.erase(it);
    } else {
      ++it;
    }
  }

  // 3) Draw recent replay tracers into the ballistic tracer LineSegments.
  if (tracer_lines && tracer_lines->geometry) {
    const std::vector<fs::replay::ReplayTracerSample> tracers =
        playback.sampleRecentTracers(0.35);
    std::vector<float> tracer_pos;
    tracer_pos.reserve(tracers.size() * 6u);
    for (const fs::replay::ReplayTracerSample& tr : tracers) {
      if (!std::isfinite(tr.x0) || !std::isfinite(tr.y0) || !std::isfinite(tr.z0) ||
          !std::isfinite(tr.x1) || !std::isfinite(tr.y1) || !std::isfinite(tr.z1)) {
        continue;
      }
      tracer_pos.push_back(tr.x0);
      tracer_pos.push_back(tr.y0);
      tracer_pos.push_back(tr.z0);
      tracer_pos.push_back(tr.x1);
      tracer_pos.push_back(tr.y1);
      tracer_pos.push_back(tr.z1);
    }
    const bool has_tracers = !tracer_pos.empty();
    setDynamicGeometryAttributes(*tracer_lines->geometry, std::move(tracer_pos), nullptr);
    tracer_lines->visible = has_tracers;
  }

  if (dynamic_group) {
    dynamic_group->updateMatrixWorld(true);
  }
  scene->updateMatrixWorld(true);
}

std::size_t ShooterPeScene::initLodStreaming() {
  lod_streamer.clear();
  if (!scene) {
    return 0;
  }
  scene->updateMatrixWorld(true);

  std::vector<fs::ObjectPtr> candidates;
  for (const auto& child : scene->children) {
    if (!child || !child->visible || isSkippedLodNode(*child, dynamic_group)) {
      continue;
    }
    const bool is_static_container =
        child->type == fs::ObjectType::Group &&
        (child->name == "arena_static_geometry" ||
         child->name.find("static_geometry") != std::string::npos);
    if (is_static_container) {
      for (const auto& sub : child->children) {
        if (!sub || !sub->visible || isSkippedLodNode(*sub, dynamic_group)) {
          continue;
        }
        if (sub->isMesh() || sub->type == fs::ObjectType::Group) {
          candidates.push_back(sub);
        }
      }
    } else if (child->isMesh() || child->type == fs::ObjectType::Group) {
      candidates.push_back(child);
    }
  }

  for (const auto& obj : candidates) {
    if (!obj) {
      continue;
    }
    fs::Box3 bounds;
    bounds.setFromObject(*obj, false);
    if (bounds.isEmpty()) {
      const fs::Vector3 p = obj->position;
      bounds.set(fs::Vector3(p.x - 0.5, p.y - 0.5, p.z - 0.5),
                 fs::Vector3(p.x + 0.5, p.y + 0.5, p.z + 0.5));
    }
    fs::spatial::LodChunkDesc desc{};
    desc.name = obj->name.empty()
                    ? ("lod_static_chunk_" + std::to_string(lod_streamer.chunkCount()))
                    : obj->name;
    desc.bounds = bounds;
    desc.high_dist_m = 45.0;
    desc.med_dist_m = 110.0;
    desc.cull_dist_m = 220.0;
    desc.high_obj = obj;
    const std::uint32_t chunk_id = lod_streamer.registerChunk(desc);
    lod_streamer.markChunkLoaded(chunk_id, true);
  }
  return lod_streamer.chunkCount();
}

fs::spatial::LodStreamStepResult ShooterPeScene::updateLodStreaming(
    const Vec3& viewer_pos, double now_s) {
  return lod_streamer.update(fs::Vector3(viewer_pos.x, viewer_pos.y, viewer_pos.z), now_s);
}

namespace {

double computeIndoorReverbFactor(const spatial::Bvh3D& bvh, const Vec3& listener_pos) noexcept {
  double indoor = 0.22;
  if (!bvh.empty()) {
    RayQuery up_q{};
    up_q.origin = listener_pos;
    up_q.dir = {0.0, 1.0, 0.0};
    up_q.t_min = 0.1;
    up_q.t_max = 4.5;
    up_q.layer_mask = CollisionLayer::kSoundOcclusion;
    up_q.backface_cull = false;
    if (bvh.anyHit(up_q)) {
      indoor = 0.75;
    }
  }
  if (listener_pos.y >= 3.8 && listener_pos.y <= 6.5 &&
      std::abs(listener_pos.x) > 6.2 && listener_pos.z > -24.5 &&
      listener_pos.z < -5.5) {
    indoor = std::max(indoor, 0.85);
  }
  if (listener_pos.z < -25.0 && std::abs(listener_pos.x) <= 6.2) {
    indoor = std::max(indoor, 0.60);
  }
  return indoor;
}

double computeWallOcclusion(const spatial::Bvh3D& bvh,
                            const Vec3& listener_pos,
                            const Vec3& source_pos) noexcept {
  const Vec3 delta = source_pos - listener_pos;
  const double dist = length(delta);
  if (dist <= 0.25 || bvh.empty()) {
    return 0.0;
  }
  RayQuery q{};
  q.origin = listener_pos;
  q.dir = delta * (1.0 / dist);
  q.t_min = 0.08;
  q.t_max = std::max(0.09, dist - 0.12);
  q.layer_mask = CollisionLayer::kSoundOcclusion;
  q.backface_cull = false;
  return bvh.anyHit(q) ? 0.85 : 0.0;
}

const char* gunshotClipForWeapon(std::uint16_t weapon_id) noexcept {
  switch (weapon_id) {
    case 2:
      return "gunshot_pistol9mm";
    case 3:
      return "gunshot_dmr762";
    case 1:
    default:
      return "gunshot_carbine556";
  }
}

const char* impactClipForMaterial(MaterialSurfaceId material) noexcept {
  switch (material) {
    case MaterialSurfaceId::WoodTimber:
      return "impact_wood";
    case MaterialSurfaceId::SteelRha:
    case MaterialSurfaceId::ArmorCeramic:
      return "impact_steel";
    case MaterialSurfaceId::GlassSodaLime:
      return "impact_glass";
    case MaterialSurfaceId::SoftTissue:
      return "impact_flesh";
    case MaterialSurfaceId::Concrete:
    case MaterialSurfaceId::BrickMasonry:
    case MaterialSurfaceId::SoilAsphalt:
    case MaterialSurfaceId::Generic:
    default:
      return "impact_concrete";
  }
}

}  // namespace

void ShooterPeScene::processCombatEvents(
    const std::vector<net::ShotFiredNetEvent>& shots,
    const std::vector<combat::TracerSegment>& tracers,
    const std::vector<combat::ProjectileImpactEvent>& impacts,
    const std::vector<combat::GrenadeDetonationEvent>& detonations,
    const spatial::Bvh3D& bvh,
    const Vec3& listener_pos,
    const Vec3& listener_fwd,
    fs::audio::SpatialAudioEngine* audio,
    double indoor_reverb_factor,
    const std::vector<fs::audio::AcousticDoorObstacle>* door_obstacles) {
  (void)listener_fwd;
  const bool audio_ready = (audio != nullptr && audio->initialized());
  double indoor_factor = std::clamp(indoor_reverb_factor, 0.0, 1.0);
  if (indoor_factor <= 0.0) {
    // No live acoustic-zone profile was supplied: fall back to the BVH overhead and
    // corridor probe so legacy call sites keep their concrete-garage reverb send.
    indoor_factor = computeIndoorReverbFactor(bvh, listener_pos);
  }

  // Closed doors between a source and the listener muffle the dry signal on top of
  // the BVH wall occlusion, so a shot fired behind a shut door reads as occluded.
  auto doorOcclusionFor = [&](const Vec3& source_pos) -> double {
    if (door_obstacles == nullptr || door_obstacles->empty()) {
      return 0.0;
    }
    const fs::Vector3 src{source_pos.x, source_pos.y, source_pos.z};
    const fs::Vector3 listener{listener_pos.x, listener_pos.y, listener_pos.z};
    return fs::audio::evaluateDoorAcousticOcclusion(src, listener, *door_obstacles);
  };

  // 1) Muzzle flashes, sparks, ejected brass casings, and gunshot / shell audio.
  for (const auto& shot : shots) {
    vfx.spawnMuzzleFlash(shot.muzzle_pos, shot.dir);
    if (audio_ready) {
      const double wall_occ = computeWallOcclusion(bvh, listener_pos, shot.muzzle_pos);
      const double occ = std::clamp(wall_occ + doorOcclusionFor(shot.muzzle_pos), 0.0, 0.96);
      const double dist = distance(listener_pos, shot.muzzle_pos);
      fs::audio::SpatialSourceParams gun{};
      gun.position = fs::Vector3(shot.muzzle_pos.x, shot.muzzle_pos.y, shot.muzzle_pos.z);
      gun.gain = 1.0;
      gun.refDistance = 3.0;
      gun.maxDistance = 180.0;
      gun.occlusion = occ;
      gun.indoorFactor = indoor_factor;
      gun.enableSpeedOfSoundDelay = (dist > 12.0);
      audio->playClip3D(gunshotClipForWeapon(shot.weapon_id), gun);

      fs::audio::SpatialSourceParams shell{};
      shell.position = fs::Vector3(shot.muzzle_pos.x + 0.16,
                                   std::max(0.04, shot.muzzle_pos.y - 0.45),
                                   shot.muzzle_pos.z);
      shell.gain = 0.55;
      shell.refDistance = 1.5;
      shell.maxDistance = 40.0;
      shell.occlusion = occ;
      shell.indoorFactor = indoor_factor;
      shell.enableDoppler = false;
      audio->playClip3D("shell_casing", shell);
    }
  }

  // 2) Timed tracers and supersonic bullet-crack flyby detection for non-local shots.
  for (const auto& tracer : tracers) {
    vfx.addTracer(tracer.start, tracer.end);
    if (!audio_ready) {
      continue;
    }
    const Vec3 seg = tracer.end - tracer.start;
    const double len_sq = lengthSq(seg);
    Vec3 closest = tracer.start;
    if (len_sq > 1e-12) {
      const double t =
          std::clamp(dot(listener_pos - tracer.start, seg) / len_sq, 0.0, 1.0);
      closest = tracer.start + seg * t;
    }
    const double closest_dist = distance(listener_pos, closest);
    const bool is_local_tracer = distance(listener_pos, tracer.start) < 1.2;
    if (!is_local_tracer && closest_dist >= 0.12 && closest_dist <= 4.0) {
      fs::audio::SpatialSourceParams crack{};
      crack.position = fs::Vector3(closest.x, closest.y, closest.z);
      crack.gain = 1.35;
      crack.refDistance = 2.0;
      crack.maxDistance = 40.0;
      crack.occlusion = 0.0;
      crack.indoorFactor = 0.0;
      crack.enableDoppler = false;
      audio->playClip3D("supersonic_crack", crack);
    }
  }

  // 3) Impact decals, debris/sparks, optional ricochet spark burst, and surface impact audio.
  for (const auto& imp : impacts) {
    vfx.spawnImpact(imp.point, imp.normal, imp.material);
    if (imp.ricocheted) {
      vfx.spawnRicochet(imp.point, imp.normal, imp.material);
    }
    if (audio_ready) {
      const double wall_occ = computeWallOcclusion(bvh, listener_pos, imp.point);
      fs::audio::SpatialSourceParams hit{};
      hit.position = fs::Vector3(imp.point.x, imp.point.y, imp.point.z);
      hit.gain = 0.9;
      hit.refDistance = 2.5;
      hit.maxDistance = 120.0;
      hit.occlusion =
          std::clamp(wall_occ + doorOcclusionFor(imp.point), 0.0, 0.96);
      hit.indoorFactor = indoor_factor;
      audio->playClip3D(impactClipForMaterial(imp.material), hit);
    }
  }

  // 4) Explosion VFX cloud and 3D explosion audio with speed-of-sound delay.
  for (const auto& det : detonations) {
    vfx.spawnExplosion(det.position, det.blast_radius_m);
    if (audio_ready) {
      const double wall_occ = computeWallOcclusion(bvh, listener_pos, det.position);
      fs::audio::SpatialSourceParams exp{};
      exp.position = fs::Vector3(det.position.x, det.position.y, det.position.z);
      exp.gain = 1.45;
      exp.refDistance = 5.0;
      exp.maxDistance = 220.0;
      exp.occlusion =
          std::clamp(wall_occ + doorOcclusionFor(det.position), 0.0, 0.96);
      exp.indoorFactor = std::max(indoor_factor, 0.65);
      exp.enableSpeedOfSoundDelay = true;
      audio->playClip3D("explosion", exp);
    }
  }

  vfx.syncToScene();
}

void ShooterPeScene::processCombatEvents(
    const std::vector<net::AuthoritativeCellWorld::ShotFiredRecord>& shots,
    const std::vector<combat::TracerSegment>& tracers,
    const std::vector<combat::ProjectileImpactEvent>& impacts,
    const std::vector<combat::GrenadeDetonationEvent>& detonations,
    const spatial::Bvh3D& bvh,
    const Vec3& listener_pos,
    const Vec3& listener_fwd,
    fs::audio::SpatialAudioEngine* audio,
    double indoor_reverb_factor,
    const std::vector<fs::audio::AcousticDoorObstacle>* door_obstacles) {
  std::vector<net::ShotFiredNetEvent> converted;
  converted.reserve(shots.size());
  for (const auto& s : shots) {
    converted.push_back(net::ShotFiredNetEvent{
        .shooter_id = s.shooter_id,
        .weapon_id = s.weapon_id,
        .muzzle_pos = s.muzzle_pos,
        .dir = s.dir,
    });
  }
  processCombatEvents(converted,
                      tracers,
                      impacts,
                      detonations,
                      bvh,
                      listener_pos,
                      listener_fwd,
                      audio,
                      indoor_reverb_factor,
                      door_obstacles);
}

void ShooterPeScene::syncFromRemoteEntities(const net::PredictedClient& client,
                                            const spatial::Bvh3D* world_bvh,
                                            bool show_debug_hitboxes,
                                            double rewind_preview_s,
                                            double dt_s) {
  (void)rewind_preview_s;
  if (!scene || !camera || !dynamic_group) {
    return;
  }

  if (!target_geometry) {
    target_geometry = createHumanoidSkinnedGeometry();
  }

  const auto& remote = client.remoteEntities();
  for (std::size_t i = 0; i < remote.size(); ++i) {
    const net::ReplicatedEntityState& ch = remote[i];
    while (skinned_targets.size() <= i) {
      SkinnedTargetRig rig{};
      auto mesh = createSkinnedHumanoidRig(
          target_geometry, *dynamic_group, skinned_targets.size(), rig);
      target_meshes.push_back(std::move(mesh));
      skinned_targets.push_back(std::move(rig));
    }

    auto& rig = skinned_targets[i];
    auto& mesh = target_meshes[i];
    mesh->visible = true;
    rig.root_group->visible = true;

    const bool alive = (ch.alive && ch.health > 0.0f);
    if (rig.last_health > ch.health + 0.5f && alive) {
      rig.triggerFlinch(static_cast<double>(rig.last_health - ch.health));
    }
    rig.last_health = static_cast<double>(ch.health);
    rig.advance(dt_s, ch.health, alive, ch.position, ch.yaw_rad);

    if (alive && rig.skeleton != nullptr) {
      adapters::ArticulatedPose20 pose{};
      const double speed_norm =
          std::clamp(std::hypot(ch.velocity.x, ch.velocity.z) / 5.0, 0.0, 1.0);
      pose.root_position = {0.0, 0.0, 0.0};
      pose.yaw_rad = 0.0;
      pose.walk_phase_rad = rig.anim_time_s * 6.0;
      pose.walk_speed_norm = speed_norm;
      pose.aim_elevation_rad = static_cast<double>(ch.pitch_rad);
      pose.recoil_kick_rad = rig.flinch_strength * 0.35;
      pose.stance = ch.stance;
      rig_adapter.setArticulatedPose(pose);
      CharacterProxyState proxy_state{};
      proxy_state.entity_id = ch.entity_id;
      proxy_state.position = {};
      proxy_state.velocity = ch.velocity;
      proxy_state.yaw_rad = 0.0f;
      proxy_state.pitch_rad = ch.pitch_rad;
      proxy_state.stance = ch.stance;
      proxy_state.alive = ch.alive;
      rig_adapter.applyToPeSkeleton(proxy_state, *rig.skeleton);
    }

    mesh->userData["entity_id"] = static_cast<double>(ch.entity_id);
    mesh->userData["health"] = static_cast<double>(ch.health);
    mesh->userData["armor"] = static_cast<double>(ch.armor);
    mesh->userData["alive"] = ch.alive ? 1.0 : 0.0;
  }
  for (std::size_t i = remote.size(); i < target_meshes.size(); ++i) {
    target_meshes[i]->visible = false;
    skinned_targets[i].root_group->visible = false;
  }

  // Active grenades are not carried in base delta snapshots; keep prior spheres hidden.
  for (auto& gm : grenade_meshes) {
    gm->visible = false;
  }

  // Optional debug hitbox wireframes from replicated remote entities.
  if (hitbox_lines && hitbox_lines->geometry) {
    if (!show_debug_hitboxes || world_bvh == nullptr) {
      hitbox_lines->visible = false;
    } else {
      std::vector<float> hit_pos;
      std::vector<float> hit_col;
      const net::DefaultCharacterProxy proxy;
      std::vector<HitboxCapsule> capsules;
      for (const auto& ch : remote) {
        if (!ch.alive || ch.health <= 0.0f) {
          continue;
        }
        CharacterProxyState state{};
        state.entity_id = ch.entity_id;
        state.position = ch.position;
        state.velocity = ch.velocity;
        state.yaw_rad = ch.yaw_rad;
        state.pitch_rad = ch.pitch_rad;
        state.stance = ch.stance;
        state.health = ch.health;
        state.armor = ch.armor;
        state.alive = ch.alive;
        proxy.buildHitboxes(state, capsules);
        for (const auto& hc : capsules) {
          appendCapsuleWireframe(hit_pos, hit_col, hc.capsule, 0.25f, 0.85f, 1.0f);
        }
      }
      const bool has_hitboxes = !hit_pos.empty();
      setDynamicGeometryAttributes(
          *hitbox_lines->geometry, std::move(hit_pos), &hit_col);
      hitbox_lines->visible = has_hitboxes;
    }
  }

  // Update first-person camera from predicted client state.
  const CharacterProxyState& local = client.localPredictedState();
  const net::DefaultCharacterProxy eye_proxy;
  const Vec3 eye = eye_proxy.eyePosition(local);
  camera->position.set(eye.x, eye.y, eye.z);
  camera->rotation.order(fs::Euler::YXZ);
  camera->rotation.set(
      static_cast<double>(local.pitch_rad),
      static_cast<double>(local.yaw_rad),
      0.0);
  const double ads_alpha =
      std::clamp(client.localWeaponState().ads_alpha, 0.0, 1.0);
  const double fov_deg = 75.0 + (48.0 - 75.0) * ads_alpha;
  if (std::abs(camera->fov - fov_deg) > 1e-4) {
    camera->fov = fov_deg;
    camera->updateProjectionMatrix();
  }
  camera->updateMatrixWorld(true);
  vfx.syncToScene();
  scene->updateMatrixWorld(true);
}

ArenaGeometrySpec buildMultiStoryRangeArena(spatial::Bvh3D& out_bvh,
                                            ShooterPeScene* out_scene,
                                            const std::string& optional_glb_path) {
  ArenaBuilder builder(out_scene);

  constexpr std::uint32_t kStaticWalk =
      CollisionLayer::kWorldStatic | CollisionLayer::kDrivable |
      CollisionLayer::kSoundOcclusion;
  constexpr std::uint32_t kStaticSolid =
      CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
  constexpr std::uint32_t kStaticOnly = CollisionLayer::kWorldStatic;
  constexpr std::uint32_t kPenetrable =
      CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
      CollisionLayer::kSoundOcclusion;

  // 1) Ground floor: 50x50 m main arena plus enclosed central 65 m firing lane.
  builder.addBox({0.0, -0.20, 0.0}, {25.0, 0.20, 25.0},
                 1001, kStaticWalk, MaterialSurfaceId::Concrete, 0.40,
                 0x30363d, "ground_floor_50x50");
  builder.addBox({0.0, -0.20, -38.5}, {6.0, 0.20, 13.5},
                 1002, kStaticWalk, MaterialSurfaceId::Concrete, 0.40,
                 0x262c35, "range_lane_floor");

  // Distance marker stripes along the central firing lane (visual only).
  const double marker_zs[4] = {4.0, -16.0, -36.0, -49.0};
  for (int i = 0; i < 4; ++i) {
    builder.addVisualStrip({0.0, 0.005, marker_zs[i]}, {5.5, 0.005, 0.10},
                           0xd29922u, "range_distance_marker_" + std::to_string(i));
  }

  // 2) Second-floor gallery decks (left and right) with a rear connecting catwalk.
  const double deck_y = 3.85;  // top surface at y = 4.0, thickness 0.3 m.
  builder.addBox({-15.75, deck_y, -15.25}, {8.75, 0.15, 9.25},
                 2001, kStaticWalk, MaterialSurfaceId::Concrete, 0.30,
                 0x3d4654, "upper_deck_left");
  builder.addBox({15.75, deck_y, -15.25}, {8.75, 0.15, 9.25},
                 2002, kStaticWalk, MaterialSurfaceId::Concrete, 0.30,
                 0x3d4654, "upper_deck_right");
  builder.addBox({0.0, deck_y, -23.5}, {7.0, 0.15, 1.0},
                 2003, kStaticWalk, MaterialSurfaceId::Concrete, 0.30,
                 0x3d4654, "upper_deck_bridge");

  // Second-floor firing parapets / railings.
  builder.addBox({-7.0, 4.275, -15.25}, {0.15, 0.275, 9.25},
                 2011, kStaticSolid, MaterialSurfaceId::Concrete, 0.25,
                 0x586675, "upper_parapet_left");
  builder.addBox({7.0, 4.275, -15.25}, {0.15, 0.275, 9.25},
                 2012, kStaticSolid, MaterialSurfaceId::Concrete, 0.25,
                 0x586675, "upper_parapet_right");
  builder.addBox({0.0, 4.275, -22.55}, {7.0, 0.275, 0.15},
                 2013, kStaticSolid, MaterialSurfaceId::Concrete, 0.25,
                 0x586675, "upper_parapet_bridge");

  // Inclined access ramp connecting ground floor to the right second-floor deck.
  builder.addRamp({17.0, 0.0, 6.0}, {17.0, 4.0, -6.0}, 4.0, 0.30,
                  2020, kStaticWalk, MaterialSurfaceId::Concrete,
                  0x4a5565, "upper_access_ramp");

  // 3) Six concrete cover columns supporting the upper deck layout.
  struct ColumnPos {
    double x;
    double z;
  };
  const ColumnPos columns[6] = {
      {-14.0, -4.0},
      {-14.0, -15.0},
      {14.0, -4.0},
      {14.0, -15.0},
      {-9.5, -21.0},
      {9.5, -21.0},
  };
  for (std::size_t i = 0; i < 6; ++i) {
    builder.addBox({columns[i].x, 2.0, columns[i].z}, {0.65, 2.0, 0.65},
                   3000 + static_cast<EntityId>(i), kStaticSolid,
                   MaterialSurfaceId::Concrete, 0.65,
                   0x5c6672, "cover_column_" + std::to_string(i));
  }
  builder.spec.cover_column_count = 6;

  // 4) Penetrable timber barrier.
  builder.addBox({-4.0, 0.90, -10.0}, {1.80, 0.90, 0.12},
                 4001, kPenetrable, MaterialSurfaceId::WoodTimber, 0.12,
                 0xa0673a, "penetrable_timber_barrier");

  // 5) Thin RHA steel target plate.
  builder.addBox({4.5, 1.25, -14.0}, {1.20, 1.25, 0.004},
                 5001, kStaticOnly, MaterialSurfaceId::SteelRha, 0.008,
                 0x8b95a5, "thin_rha_steel_plate", false, true);

  // 6) Soda-lime glass pane.
  builder.addBox({-4.5, 1.30, -15.0}, {1.40, 1.30, 0.008},
                 5002, kStaticSolid, MaterialSurfaceId::GlassSodaLime, 0.016,
                 0x7fd6ea, "soda_lime_glass_pane", true, false);

  // 7) Perimeter backstop walls around the 50x50 m hall and extended 65 m lane.
  const double wall_h = 2.5;  // height 5.0 m
  builder.addBox({0.0, wall_h, 25.25}, {25.25, wall_h, 0.25},
                 6001, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x3a424f, "perimeter_backstop_south");
  builder.addBox({-25.25, wall_h, 0.0}, {0.25, wall_h, 25.25},
                 6002, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x3a424f, "perimeter_backstop_west");
  builder.addBox({25.25, wall_h, 0.0}, {0.25, wall_h, 25.25},
                 6003, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x3a424f, "perimeter_backstop_east");
  builder.addBox({-15.625, wall_h, -25.25}, {9.625, wall_h, 0.25},
                 6004, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x3a424f, "perimeter_backstop_north_west");
  builder.addBox({15.625, wall_h, -25.25}, {9.625, wall_h, 0.25},
                 6005, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x3a424f, "perimeter_backstop_north_east");
  builder.addBox({-6.25, wall_h, -39.0}, {0.25, wall_h, 14.0},
                 6006, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x323945, "range_lane_wall_west");
  builder.addBox({6.25, wall_h, -39.0}, {0.25, wall_h, 14.0},
                 6007, kStaticSolid, MaterialSurfaceId::Concrete, 0.50,
                 0x323945, "range_lane_wall_east");
  builder.addBox({0.0, wall_h, -52.5}, {6.5, wall_h, 0.50},
                 6008, kStaticSolid, MaterialSurfaceId::Concrete, 0.85,
                 0x2c323c, "range_far_backstop");

  // 8) Optional GLB asset ingestion into both PE Scene and collision BVH.
  if (!optional_glb_path.empty()) {
    std::ifstream glb_file(optional_glb_path, std::ios::binary);
    if (glb_file) {
      glb_file.seekg(0, std::ios::end);
      const std::streamoff file_size = glb_file.tellg();
      if (file_size > 0) {
        glb_file.seekg(0, std::ios::beg);
        fs::Bytes bytes(static_cast<std::size_t>(file_size));
        glb_file.read(reinterpret_cast<char*>(bytes.data()), file_size);
        if (glb_file) {
          fs::gltf::Model model{};
          std::string why;
          if (fs::gltf::parseGlb(bytes, model, &why)) {
            const std::size_t tri_before = builder.tris.size();
            spatial::appendFromGltfModel(
                builder.tris, model, 9001, MaterialSurfaceId::Concrete, {}, true);
            builder.spec.glb_triangle_count = builder.tris.size() - tri_before;
            builder.spec.glb_loaded = true;
            if (builder.static_group != nullptr) {
              fs::ObjectPtr glb_obj = fs::gltf::buildObject(model);
              if (glb_obj) {
                glb_obj->name = "glb_optional_prop";
                builder.static_group->add(glb_obj);
                ++builder.spec.pe_static_mesh_count;
              }
            }
            // Step 16: the GLB path re-anchors the mob renderer onto the same
            // scene so mobs, lairs, beams and shockwaves also draw over props.
            if (out_scene != nullptr) {
              out_scene->mob_renderer.init(out_scene->scene);
              out_scene->hero_renderer.init(out_scene->scene);
            }
          }
        }
      }
    }
  }

  // 9) Upload finalized triangle set into the 3D binned-SAH BVH.
  builder.spec.bvh_triangle_count = builder.tris.size();
  out_bvh.build(std::move(builder.tris));

  if (out_scene != nullptr && out_scene->scene) {
    // Step 16: guarantees the mob / lair renderer exists on the synthetic path too.
    out_scene->mob_renderer.init(out_scene->scene);
    out_scene->hero_renderer.init(out_scene->scene);
    out_scene->scene->updateMatrixWorld(true);
  }
  return builder.spec;
}

#else

ArenaGeometrySpec buildMultiStoryRangeArena(spatial::Bvh3D& out_bvh,
                                            void* out_scene,
                                            const std::string& optional_glb_path) {
  (void)out_scene;
  (void)optional_glb_path;
  ArenaBuilder builder(nullptr);
  constexpr std::uint32_t kStaticWalk =
      CollisionLayer::kWorldStatic | CollisionLayer::kDrivable |
      CollisionLayer::kSoundOcclusion;
  constexpr std::uint32_t kStaticSolid =
      CollisionLayer::kWorldStatic | CollisionLayer::kSoundOcclusion;
  constexpr std::uint32_t kStaticOnly = CollisionLayer::kWorldStatic;
  constexpr std::uint32_t kPenetrable =
      CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
      CollisionLayer::kSoundOcclusion;

  builder.addBox({0.0, -0.20, 0.0}, {25.0, 0.20, 25.0},
                 1001, kStaticWalk, MaterialSurfaceId::Concrete, 0.40, 0, "");
  builder.addBox({0.0, -0.20, -38.5}, {6.0, 0.20, 13.5},
                 1002, kStaticWalk, MaterialSurfaceId::Concrete, 0.40, 0, "");
  const double deck_y = 3.85;
  builder.addBox({-15.75, deck_y, -15.25}, {8.75, 0.15, 9.25},
                 2001, kStaticWalk, MaterialSurfaceId::Concrete, 0.30, 0, "");
  builder.addBox({15.75, deck_y, -15.25}, {8.75, 0.15, 9.25},
                 2002, kStaticWalk, MaterialSurfaceId::Concrete, 0.30, 0, "");
  builder.addBox({0.0, deck_y, -23.5}, {7.0, 0.15, 1.0},
                 2003, kStaticWalk, MaterialSurfaceId::Concrete, 0.30, 0, "");
  builder.addBox({-7.0, 4.275, -15.25}, {0.15, 0.275, 9.25},
                 2011, kStaticSolid, MaterialSurfaceId::Concrete, 0.25, 0, "");
  builder.addBox({7.0, 4.275, -15.25}, {0.15, 0.275, 9.25},
                 2012, kStaticSolid, MaterialSurfaceId::Concrete, 0.25, 0, "");
  builder.addBox({0.0, 4.275, -22.55}, {7.0, 0.275, 0.15},
                 2013, kStaticSolid, MaterialSurfaceId::Concrete, 0.25, 0, "");
  builder.addRamp({17.0, 0.0, 6.0}, {17.0, 4.0, -6.0}, 4.0, 0.30,
                  2020, kStaticWalk, MaterialSurfaceId::Concrete, 0, "");

  struct ColumnPos {
    double x;
    double z;
  };
  const ColumnPos columns[6] = {
      {-14.0, -4.0}, {-14.0, -15.0}, {14.0, -4.0},
      {14.0, -15.0}, {-9.5, -21.0}, {9.5, -21.0},
  };
  for (std::size_t i = 0; i < 6; ++i) {
    builder.addBox({columns[i].x, 2.0, columns[i].z}, {0.65, 2.0, 0.65},
                   3000 + static_cast<EntityId>(i), kStaticSolid,
                   MaterialSurfaceId::Concrete, 0.65, 0, "");
  }
  builder.spec.cover_column_count = 6;
  builder.addBox({-4.0, 0.90, -10.0}, {1.80, 0.90, 0.12},
                 4001, kPenetrable, MaterialSurfaceId::WoodTimber, 0.12, 0, "");
  builder.addBox({4.5, 1.25, -14.0}, {1.20, 1.25, 0.004},
                 5001, kStaticOnly, MaterialSurfaceId::SteelRha, 0.008, 0, "");
  builder.addBox({-4.5, 1.30, -15.0}, {1.40, 1.30, 0.008},
                 5002, kStaticSolid, MaterialSurfaceId::GlassSodaLime, 0.016, 0, "");

  const double wall_h = 2.5;
  builder.addBox({0.0, wall_h, 25.25}, {25.25, wall_h, 0.25},
                 6001, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({-25.25, wall_h, 0.0}, {0.25, wall_h, 25.25},
                 6002, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({25.25, wall_h, 0.0}, {0.25, wall_h, 25.25},
                 6003, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({-15.625, wall_h, -25.25}, {9.625, wall_h, 0.25},
                 6004, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({15.625, wall_h, -25.25}, {9.625, wall_h, 0.25},
                 6005, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({-6.25, wall_h, -39.0}, {0.25, wall_h, 14.0},
                 6006, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({6.25, wall_h, -39.0}, {0.25, wall_h, 14.0},
                 6007, kStaticSolid, MaterialSurfaceId::Concrete, 0.50, 0, "");
  builder.addBox({0.0, wall_h, -52.5}, {6.5, wall_h, 0.50},
                 6008, kStaticSolid, MaterialSurfaceId::Concrete, 0.85, 0, "");

  builder.spec.bvh_triangle_count = builder.tris.size();
  out_bvh.build(std::move(builder.tris));
  return builder.spec;
}

#endif

}  // namespace shooter
