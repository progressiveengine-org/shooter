// SPDX-License-Identifier: AGPL-3.0-only
//
// Step-14 cover & aperture scene regression coverage:
// - Fortified concrete tactical window frames (sill + ledge cap, jambs, lintel,
//   steel trim, translucent breakable glass pane) driven by `syncTacticalWindows`,
// - Cover aperture debug overlay (cover lip ray, brace anchor cross, auto-peek
//   vector, Height-over-Bore star) driven by `syncCoverDebugLines`,
// - First-person viewmodel close-wall tuck / cover bracing / blind-fire thrust,
// - Third-person operator blind-fire and sill-peek poses.
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/cover_and_aperture.hpp"
#include "render/pe_shooter_scene.hpp"
#include "render/third_person_rig.hpp"
#include "render/weapon_viewmodel.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;

#if SH_HAS_PROGRESSIVE_ENGINE

bool finiteObject(const fs::Object3D& obj) {
  const double numbers[9] = {static_cast<double>(obj.position.x),
                             static_cast<double>(obj.position.y),
                             static_cast<double>(obj.position.z),
                             static_cast<double>(obj.rotation.x),
                             static_cast<double>(obj.rotation.y),
                             static_cast<double>(obj.rotation.z),
                             static_cast<double>(obj.scale.x),
                             static_cast<double>(obj.scale.y),
                             static_cast<double>(obj.scale.z)};
  for (double v : numbers) {
    if (!std::isfinite(v)) {
      return false;
    }
  }
  for (const auto& child : obj.children) {
    if (child && !finiteObject(*child)) {
      return false;
    }
  }
  return true;
}

/** Finds the direct `glass_pane` child of a window frame group (nullptr if absent). */
fs::Object3D* findGlassPane(const GroupPtr& group) {
  if (!group) {
    return nullptr;
  }
  for (const auto& child : group->children) {
    if (child && child->name == "glass_pane") {
      return child.get();
    }
  }
  return nullptr;
}

std::size_t lineVertexCount(const LineSegmentsPtr& lines) {
  if (!lines || !lines->geometry) {
    return 0u;
  }
  const auto pos = lines->geometry->position();
  return pos ? pos->count() : 0u;
}

void testTacticalWindowFrames() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(spec.bvh_triangle_count > 0u);
  assert(pe_scene.scene != nullptr);
  assert(pe_scene.dynamic_group != nullptr);

  // Window A: intact light-blue glass pane standing on the arena floor.
  TacticalWindowProp intact{};
  intact.prop_id = 41u;
  intact.center = Vec3{-4.0, 0.0, -6.0};
  intact.yaw_rad = 0.0;
  intact.has_glass = true;
  intact.glass_broken = false;
  intact.linked_glass_id = 7u;

  // Window B: same frame, but the pane has already been shot out.
  TacticalWindowProp broken = intact;
  broken.prop_id = 42u;
  broken.center = Vec3{4.0, 0.0, -6.0};
  broken.yaw_rad = 0.35;
  broken.glass_broken = true;

  const std::vector<TacticalWindowProp> windows{intact, broken};
  pe_scene.syncTacticalWindows(windows);

  assert(pe_scene.window_frame_groups.size() == 2u);
  assert(pe_scene.window_frame_groups[0] != nullptr);
  assert(pe_scene.window_frame_groups[1] != nullptr);

  const GroupPtr& frame_a = pe_scene.window_frame_groups[0];
  const GroupPtr& frame_b = pe_scene.window_frame_groups[1];

  // Position, yaw, and prop identity all follow the gameplay props exactly.
  assert(std::abs(frame_a->position.x - (-4.0)) < 1e-9);
  assert(std::abs(frame_a->position.y - 0.0) < 1e-9);
  assert(std::abs(frame_a->position.z - (-6.0)) < 1e-9);
  assert(std::abs(static_cast<double>(frame_a->rotation.y) - 0.0) < 1e-9);
  assert(std::abs(frame_b->position.x - 4.0) < 1e-9);
  assert(std::abs(static_cast<double>(frame_b->rotation.y) - 0.35) < 1e-9);
  assert(frame_a->userData.at("prop_id") == 41.0);
  assert(frame_b->userData.at("prop_id") == 42.0);
  assert(frame_a->userData.at("glass_broken") == 0.0);
  assert(frame_b->userData.at("glass_broken") == 1.0);

  // The fortified concrete structure is present and named for tooling/inspection.
  assert(frame_a->getObjectByName("window_concrete_sill") != nullptr);
  assert(frame_a->getObjectByName("window_sill_ledge_cap") != nullptr);
  assert(frame_a->getObjectByName("window_jamb_left") != nullptr);
  assert(frame_a->getObjectByName("window_jamb_right") != nullptr);
  assert(frame_a->getObjectByName("window_lintel_header") != nullptr);
  assert(frame_a->getObjectByName("window_trim_jamb_left_bar") != nullptr);
  assert(frame_a->getObjectByName("window_trim_jamb_right_bar") != nullptr);
  assert(frame_a->getObjectByName("window_trim_lintel_bar") != nullptr);

  // Glass pane visibility: intact = drawn, broken = hidden.
  fs::Object3D* glass_a = findGlassPane(frame_a);
  fs::Object3D* glass_b = findGlassPane(frame_b);
  assert(glass_a != nullptr);
  assert(glass_b != nullptr);
  assert(glass_a->visible);
  assert(!glass_b->visible);

  // The pane material is the requested translucent glass at 0.28 opacity.
  assert(glass_a->type == fs::ObjectType::Mesh);
  const auto* glass_a_raw = dynamic_cast<const fs::Mesh*>(glass_a);
  assert(glass_a_raw != nullptr);
  assert(glass_a_raw->material != nullptr);
  assert(glass_a_raw->material->transparent);
  assert(std::abs(glass_a_raw->material->opacity - 0.28) < 1e-9);
  assert(glass_a_raw->material->name == "glass_pane");

  // Sill height metadata matches the prop (weapon-rest anchor for cover logic).
  assert(std::abs(frame_a->userData.at("sill_height_m") - intact.sill_height_m) < 1e-9);

  // Re-sync with the pane now broken in place: the existing group is reused.
  std::vector<TacticalWindowProp> broken_both = windows;
  broken_both[0].glass_broken = true;
  pe_scene.syncTacticalWindows(broken_both);
  assert(pe_scene.window_frame_groups.size() == 2u);
  assert(pe_scene.window_frame_groups[0] == frame_a);
  assert(!findGlassPane(frame_a)->visible);
  assert(frame_a->userData.at("glass_broken") == 1.0);

  // Shrinking the prop list rebuilds the pool and drops stale frames.
  pe_scene.syncTacticalWindows({intact});
  assert(pe_scene.window_frame_groups.size() == 1u);
  assert(findGlassPane(pe_scene.window_frame_groups[0])->visible);

  // A `concrete_wall` texture registered after the first sync is painted on demand
  // so the structural concrete never stays a flat untextured block.
  if (pe_scene.world_textures.count("concrete_wall") == 0u) {
    pe_scene.world_textures["concrete_wall"] = std::make_shared<fs::Texture>();
  }
  pe_scene.syncTacticalWindows({intact});
  const fs::Object3D* concrete_sill =
      pe_scene.window_frame_groups[0]->getObjectByName("window_concrete_sill");
  assert(concrete_sill != nullptr);
  const auto* concrete_sill_mesh = dynamic_cast<const fs::Mesh*>(concrete_sill);
  assert(concrete_sill_mesh != nullptr);
  assert(concrete_sill_mesh->material != nullptr);
  assert(concrete_sill_mesh->material->map == pe_scene.world_textures["concrete_wall"]);

  assert(finiteObject(*pe_scene.scene));

  // Empty list clears every frame; null scene/group guards are clean.
  pe_scene.syncTacticalWindows({});
  assert(pe_scene.window_frame_groups.empty());

  ShooterPeScene empty_scene;
  empty_scene.syncTacticalWindows(windows);
  assert(empty_scene.window_frame_groups.empty());

  std::printf(
      "[PASS] Test 1: %zu fortified window frames synced (intact pane visible, broken pane hidden)\n",
      std::size_t{2});
}

void testCoverDebugLines() {
  spatial::Bvh3D bvh;
  ShooterPeScene pe_scene;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, &pe_scene);
  assert(spec.bvh_triangle_count > 0u);

  CoverApertureCombatState cover{};
  cover.cover_type = CoverApertureType::WindowSill;
  cover.in_cover = true;
  cover.auto_peeking = true;
  cover.peek_alpha = 0.85;
  cover.cover_braced = true;
  cover.bore_blocked = true;
  const Vec3 eye_pos{0.0, 1.62, -4.0};
  cover.cover_hit_point = Vec3{0.0, 1.05, -6.0};
  cover.brace_point = Vec3{0.0, 1.05, -6.2};
  cover.peek_eye_offset = Vec3{0.0, 0.28, 0.0};
  cover.bore_block_point = Vec3{0.0, 1.18, -6.1};
  cover.sill_height_m = 1.05;
  cover.aperture_top_m = 2.10;

  // 1) Debug disabled: overlay is created lazily and stays hidden.
  pe_scene.syncCoverDebugLines(cover, eye_pos, false);
  assert(pe_scene.cover_debug_lines != nullptr);
  assert(!pe_scene.cover_debug_lines->visible);
  // Always drawn outside the frustum test so devs never lose the overlay.
  assert(pe_scene.cover_debug_lines->frustumCulled == false);
  assert(pe_scene.cover_debug_lines->type == fs::ObjectType::LineSegments);

  // 2) Debug enabled with an active WindowSill cover + blocked bore: visible 3D lines.
  pe_scene.syncCoverDebugLines(cover, eye_pos, true);
  assert(pe_scene.cover_debug_lines->visible);
  const std::size_t vertices = lineVertexCount(pe_scene.cover_debug_lines);
  assert(vertices > 0u);
  assert(vertices % 2u == 0u);

  const auto pos = pe_scene.cover_debug_lines->geometry->position();
  assert(pos != nullptr);
  for (std::size_t i = 0; i < pos->count(); ++i) {
    assert(std::isfinite(pos->getX(i)));
    assert(std::isfinite(pos->getY(i)));
    assert(std::isfinite(pos->getZ(i)));
  }

  // The overlay color is the crisp developer cyan used across the debug HUD.
  assert(pe_scene.cover_debug_lines->material != nullptr);
  assert(pe_scene.cover_debug_lines->material->type == fs::MaterialType::Line);
  assert(pe_scene.cover_debug_lines->material->name == "cover_aperture_debug");

  // 3) Leaving cover with a clear bore hides the overlay again.
  CoverApertureCombatState idle{};
  idle.cover_type = CoverApertureType::None;
  pe_scene.syncCoverDebugLines(idle, eye_pos, true);
  assert(!pe_scene.cover_debug_lines->visible);

  // 4) A bare bore block (no cover) still draws the Height-over-Bore star.
  CoverApertureCombatState bore_only{};
  bore_only.bore_blocked = true;
  bore_only.bore_block_point = Vec3{0.0, 0.98, -5.0};
  pe_scene.syncCoverDebugLines(bore_only, eye_pos, true);
  assert(pe_scene.cover_debug_lines->visible);
  assert(lineVertexCount(pe_scene.cover_debug_lines) > 0u);

  // 5) Non-finite input never reaches the GPU buffer.
  CoverApertureCombatState nan_cover{};
  nan_cover.in_cover = true;
  nan_cover.bore_blocked = true;
  nan_cover.cover_hit_point = Vec3{0.0, std::nan(""), -6.0};
  nan_cover.brace_point = Vec3{0.0, 1.05, -6.0};
  nan_cover.bore_block_point = Vec3{0.0, 1.05, -6.05};
  pe_scene.syncCoverDebugLines(nan_cover, eye_pos, true);
  const auto nan_pos = pe_scene.cover_debug_lines->geometry->position();
  for (std::size_t i = 0; i < nan_pos->count(); ++i) {
    assert(std::isfinite(nan_pos->getX(i)));
    assert(std::isfinite(nan_pos->getY(i)));
    assert(std::isfinite(nan_pos->getZ(i)));
  }

  // Null scene guard returns cleanly without creating the overlay.
  ShooterPeScene empty_scene;
  empty_scene.syncCoverDebugLines(cover, eye_pos, true);
  assert(empty_scene.cover_debug_lines == nullptr);
  assert(finiteObject(*pe_scene.scene));

  std::printf("[PASS] Test 2: cover debug lines (visible %zu vertices, bore star, nan-safe)\n",
              vertices);
}

void testViewmodelCoverStates() {
  auto scene = fs::make<fs::Scene>();
  render::WeaponViewmodelRig rig{};
  rig.init(scene);
  assert(scene != nullptr);

  auto camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
  camera->position.set(0.0, 1.62, 0.0);
  camera->rotation.order(fs::Euler::YXZ);
  camera->rotation.set(0.0, 0.0, 0.0);
  camera->updateMatrixWorld(true);

  render::WeaponViewmodelState st{};
  st.weapon_id = 1;  // carbine
  st.has_round_in_chamber = true;
  st.wall_tuck_alpha = 0.8;
  st.cover_braced = true;
  st.blind_fire_active = true;
  st.move_speed_norm = 0.6;
  st.walk_bob_phase = 1.1;

  // Overhead blind-fire over a window sill (side = 0).
  st.blind_fire_side = 0.0;
  for (int i = 0; i < 45; ++i) {
    st.walk_bob_phase += 0.21;
    rig.update(*camera, st, kFixedDt);
    assert(finiteObject(*scene));
  }
  const fs::Object3D* pivot = scene->getObjectByName("weapon_viewmodel_pivot");
  assert(pivot != nullptr);
  // Overhead over the sill: the weapon is lifted clear of the cover top edge and
  // canted, so it sits higher than the corner pose that swings it sideways.
  const double sill_side_y = static_cast<double>(pivot->position.y);
  const double sill_side_z = static_cast<double>(pivot->position.z);

  // Corner blind-fire around a right jamb (side = 1).
  st.blind_fire_side = 1.0;
  for (int i = 0; i < 45; ++i) {
    st.walk_bob_phase += 0.21;
    rig.update(*camera, st, kFixedDt);
    assert(finiteObject(*scene));
  }
  assert(std::isfinite(static_cast<double>(pivot->position.x)));
  assert(std::isfinite(static_cast<double>(pivot->position.y)));
  assert(std::isfinite(static_cast<double>(pivot->position.z)));
  // Swinging around the jamb moves the weapon laterally away from the overhead pose,
  // and the overhead blind-fire pose rides clearly higher above the cover.
  assert(std::abs(static_cast<double>(pivot->position.x)) > 0.1);
  assert(sill_side_y - static_cast<double>(pivot->position.y) > 0.15);
  assert(std::abs(sill_side_z - static_cast<double>(pivot->position.z)) < 0.40);

  // Left corner blind-fire (side = -1) mirrors cleanly.
  st.blind_fire_side = -1.0;
  rig.update(*camera, st, kFixedDt);
  assert(finiteObject(*scene));

  // Releasing blind-fire but keeping the tuck + brace is stable too.
  st.blind_fire_active = false;
  st.blind_fire_side = 0.0;
  for (int i = 0; i < 20; ++i) {
    rig.update(*camera, st, kFixedDt);
    assert(finiteObject(*scene));
  }

  std::printf(
      "[PASS] Test 3: viewmodel tuck=0.8 braced blind-fire (sill y=%.3f, corner y=%.3f) NaN-free\n",
      sill_side_y, static_cast<double>(pivot->position.y));
}

void testThirdPersonBlindFireAndPeek() {
  auto scene = fs::make<fs::Scene>();
  scene->name = "step14_cover_render_test_scene";

  render::ThirdPersonCharacterRig rig{};
  rig.init(scene);
  assert(rig.isInitialized());

  render::ThirdPersonPoseInput pose{};
  pose.position = Vec3{0.0, 0.0, -5.0};
  pose.yaw_rad = 0.2;
  pose.pitch_rad = 0.0;
  pose.horiz_speed_mps = 0.0;
  pose.walk_phase_rad = 0.0;
  pose.stance = Stance::Crouching;
  pose.grounded = true;
  pose.aiming_ads = false;
  pose.visible = true;
  pose.blind_fire_active = true;
  pose.blind_fire_side = 0.0;
  pose.cover_peek_y_m = 0.25;

  for (int i = 0; i < 30; ++i) {
    rig.update(pose, kFixedDt);
    assert(finiteObject(*scene));
  }

  // Corner blind-fire variants stay finite through the whole transition.
  pose.blind_fire_side = 1.0;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));
  pose.blind_fire_side = -1.0;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));

  // Standing sill peek with the same rise, ADS engaged.
  pose.stance = Stance::Standing;
  pose.aiming_ads = true;
  pose.blind_fire_side = 0.0;
  for (int i = 0; i < 15; ++i) {
    rig.update(pose, kFixedDt);
    assert(finiteObject(*scene));
  }
  pose.blind_fire_active = false;
  pose.cover_peek_y_m = 0.0;
  rig.update(pose, kFixedDt);
  assert(finiteObject(*scene));

  scene->traverse([](fs::Object3D& obj) {
    assert(std::isfinite(obj.position.x) && std::isfinite(obj.position.y) &&
           std::isfinite(obj.position.z));
  });

  std::printf("[PASS] Test 4: third-person blind-fire + 0.25 m sill peek transforms finite\n");
}

#else

void testHeadlessFallback() {
  spatial::Bvh3D bvh;
  const ArenaGeometrySpec spec = buildMultiStoryRangeArena(bvh, nullptr);
  assert(spec.bvh_triangle_count > 0u);

  std::printf("[PASS] Headless build: Step-14 arena BVH remains valid\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
#if SH_HAS_PROGRESSIVE_ENGINE
  testTacticalWindowFrames();
  testCoverDebugLines();
  testViewmodelCoverStates();
  testThirdPersonBlindFireAndPeek();
#else
  testHeadlessFallback();
#endif
  std::printf("[PASS] step14_cover_render_test completed\n");
  return 0;
}
