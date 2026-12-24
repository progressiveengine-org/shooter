// SPDX-License-Identifier: AGPL-3.0-only
#include "render/pe_shooter_scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "net/sim_loopback.hpp"
#include "platform/plat.h"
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
      pe_scene->scene->background = fs::Color(0x121820);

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
      pe_scene->recent_tracers_.clear();
      pe_scene->last_synced_tick_ = 0xFFFFFFFFu;
      pe_scene->target_geometry = nullptr;
      pe_scene->grenade_geometry = nullptr;
      pe_scene->zone_ring_geometry = nullptr;
      pe_scene->loot_crate_geometry = nullptr;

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
      positions.reserve((tris.size() - tri_start) * 9u);
      for (std::size_t i = tri_start; i < tris.size(); ++i) {
        const auto& t = tris[i];
        positions.push_back(static_cast<float>(t.v0.x));
        positions.push_back(static_cast<float>(t.v0.y));
        positions.push_back(static_cast<float>(t.v0.z));
        positions.push_back(static_cast<float>(t.v1.x));
        positions.push_back(static_cast<float>(t.v1.y));
        positions.push_back(static_cast<float>(t.v1.z));
        positions.push_back(static_cast<float>(t.v2.x));
        positions.push_back(static_cast<float>(t.v2.y));
        positions.push_back(static_cast<float>(t.v2.z));
      }
      auto geo = fs::make<fs::BufferGeometry>();
      geo->setAttribute("position", fs::attr(std::move(positions), 3));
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
      continue;
    }

    mesh->visible = true;
    const double phase = elapsed_s * 2.6 + static_cast<double>(drop.drop_id) * 0.9;
    const double bob_y = drop.position.y + 0.45 + 0.12 * std::sin(phase);
    mesh->position.set(drop.position.x, bob_y, drop.position.z);
    mesh->rotation.set(0.0, elapsed_s * 1.4 + static_cast<double>(drop.drop_id) * 0.7, 0.0);

    std::uint32_t hex = 0xfde047u;  // AmmoBox: yellow
    switch (drop.item.kind) {
      case gameplay::LootItemKind::ValuableIntel:
        hex = 0xffd700u;  // gold
        break;
      case gameplay::LootItemKind::Medkit:
        hex = 0x22c55eu;  // green
        break;
      case gameplay::LootItemKind::ArmorPlate:
        hex = 0x22d3eeu;  // cyan
        break;
      case gameplay::LootItemKind::Attachment:
        hex = 0xf97316u;  // orange
        break;
      case gameplay::LootItemKind::AmmoBox:
      default:
        hex = 0xfde047u;  // yellow
        break;
    }
    if (mesh->material) {
      mesh->material->color.setHex(hex);
    }
    mesh->userData["drop_id"] = static_cast<double>(drop.drop_id);
    mesh->userData["loot_kind"] = static_cast<double>(static_cast<std::uint8_t>(drop.item.kind));
  }

  for (std::size_t i = drops.size(); i < loot_meshes.size(); ++i) {
    loot_meshes[i]->visible = false;
  }

  dynamic_group->updateMatrixWorld(true);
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
    fs::audio::SpatialAudioEngine* audio) {
  (void)listener_fwd;
  const bool audio_ready = (audio != nullptr && audio->initialized());
  const double indoor_factor =
      computeIndoorReverbFactor(bvh, listener_pos);

  // 1) Muzzle flashes, sparks, ejected brass casings, and gunshot / shell audio.
  for (const auto& shot : shots) {
    vfx.spawnMuzzleFlash(shot.muzzle_pos, shot.dir);
    if (audio_ready) {
      const double occ = computeWallOcclusion(bvh, listener_pos, shot.muzzle_pos);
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
      shell.occlusion = 0.0;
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

  // 3) Impact decals, debris/sparks, and surface impact audio.
  for (const auto& imp : impacts) {
    vfx.spawnImpact(imp.point, imp.normal, imp.material);
    if (audio_ready) {
      const double occ = computeWallOcclusion(bvh, listener_pos, imp.point);
      fs::audio::SpatialSourceParams hit{};
      hit.position = fs::Vector3(imp.point.x, imp.point.y, imp.point.z);
      hit.gain = 0.9;
      hit.refDistance = 2.5;
      hit.maxDistance = 120.0;
      hit.occlusion = occ;
      hit.indoorFactor = indoor_factor;
      audio->playClip3D(impactClipForMaterial(imp.material), hit);
    }
  }

  // 4) Explosion VFX cloud and 3D explosion audio with speed-of-sound delay.
  for (const auto& det : detonations) {
    vfx.spawnExplosion(det.position, det.blast_radius_m);
    if (audio_ready) {
      const double occ = computeWallOcclusion(bvh, listener_pos, det.position);
      fs::audio::SpatialSourceParams exp{};
      exp.position = fs::Vector3(det.position.x, det.position.y, det.position.z);
      exp.gain = 1.45;
      exp.refDistance = 5.0;
      exp.maxDistance = 220.0;
      exp.occlusion = occ;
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
    fs::audio::SpatialAudioEngine* audio) {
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
  processCombatEvents(
      converted, tracers, impacts, detonations, bvh, listener_pos, listener_fwd, audio);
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
          }
        }
      }
    }
  }

  // 9) Upload finalized triangle set into the 3D binned-SAH BVH.
  builder.spec.bvh_triangle_count = builder.tris.size();
  out_bvh.build(std::move(builder.tris));

  if (out_scene != nullptr && out_scene->scene) {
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
