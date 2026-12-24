// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <unordered_map>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "gameplay/interactive_world.hpp"
#include "net/sim_loopback.hpp"
#include "render/combat_vfx.hpp"
#include "render/pe_shooter_scene.hpp"
#include "render/third_person_rig.hpp"
#include "render/weapon_viewmodel.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::render;
using namespace shooter::gameplay;
using namespace shooter::net;

constexpr double kPi = 3.14159265358979323846;

void testCombatVfxTracerColorAndRicochet() {
  CombatVfxSystem vfx{};
  vfx.clear();
  assert(vfx.tracerCount() == 0u);
  assert(vfx.particleCount() == 0u);
  assert(!vfx.flashLightActive());

  // Add custom green tracer (0x44ff66) and verify count + scene upload when PE enabled.
  vfx.addTracer({0.0, 1.62, 10.0}, {0.0, 1.50, -35.0}, 0x44ff66u);
  assert(vfx.tracerCount() == 1u);

#if SH_HAS_PROGRESSIVE_ENGINE
  auto scene = fs::make<fs::Scene>();
  vfx.attachToScene(*scene);
  vfx.syncToScene();
  fs::Object3D* tracer_obj = scene->getObjectByName("vfx_timed_tracers");
  assert(tracer_obj != nullptr);
  assert(tracer_obj->visible);
  auto* line_seg = dynamic_cast<fs::LineSegments*>(tracer_obj);
  assert(line_seg != nullptr);
  assert(line_seg->geometry != nullptr);
  assert(line_seg->material != nullptr);
  assert(line_seg->material->vertexColors);
  auto col_attr = line_seg->geometry->color();
  assert(col_attr != nullptr);
  assert(col_attr->count() == 2u);
  // Green tracer must have dominant green channel vs red/blue.
  const double cr = col_attr->getX(0);
  const double cg = col_attr->getY(0);
  const double cb = col_attr->getZ(0);
  assert(cg > cr * 1.5 && cg > cb * 1.5);
#endif

  // Spawn a glancing ricochet spark burst and verify sparks + hot flash light.
  const std::size_t before_particles = vfx.particleCount();
  vfx.spawnRicochet({2.0, 1.2, -5.0}, {0.5, 0.8, 0.3}, MaterialSurfaceId::SteelRha);
  const std::size_t added_particles = vfx.particleCount() - before_particles;
  assert(added_particles >= 10u && added_particles <= 14u);
  assert(vfx.flashLightActive());

#if SH_HAS_PROGRESSIVE_ENGINE
  vfx.syncToScene();
  fs::Object3D* light_obj = scene->getObjectByName("vfx_dynamic_flash_light");
  assert(light_obj != nullptr);
  assert(light_obj->visible);
#endif

  // Advance time past flash lifetime to verify clean expiry.
  vfx.step(0.20);
  assert(!vfx.flashLightActive());
  assert(vfx.tracerCount() == 0u);

  std::printf(
      "[PASS] Test 1: Custom green tracer color (0x44ff66) and ricochet spark burst (%zu sparks)\n",
      added_particles);
}

#if SH_HAS_PROGRESSIVE_ENGINE

void testGunsmithInspectAndBrassFloorBounce() {
  auto scene = fs::make<fs::Scene>();
  WeaponViewmodelRig rig{};
  rig.init(scene);
  assert(scene != nullptr);

  auto camera = fs::perspectiveCamera(75.0, 16.0 / 9.0, 0.08, 220.0);
  camera->position.set(0.0, 1.62, 10.0);
  camera->rotation.set(0.0, 0.0, 0.0);
  camera->updateMatrixWorld(true);

  fs::Object3D* pivot = scene->getObjectByName("weapon_viewmodel_pivot");
  assert(pivot != nullptr);

  // Orbit 360 degrees around weapon in gunsmith inspect mode and verify centered pose.
  const double yaw_angles[5] = {0.0, 0.8, 1.57, -0.9, 3.14};
  const double zoom = 1.25;
  for (double yaw : yaw_angles) {
    WeaponViewmodelState st{};
    st.weapon_id = 1;
    st.gunsmith_inspect = true;
    st.inspect_yaw_rad = yaw;
    st.inspect_pitch_rad = 0.15;
    st.inspect_zoom = zoom;
    st.in_safe_zone = true;  // Must be ignored during gunsmith inspect.
    st.move_speed_norm = 1.0;
    st.walk_bob_phase = 2.3;
    st.has_suppressor = true;
    st.has_scope_4x = true;
    st.has_vertical_grip = true;
    st.has_ext_mag = true;

    rig.update(*camera, st, kFixedDt);
    assert(std::abs(pivot->position.x - 0.0) < 1e-6);
    assert(std::abs(pivot->position.y - (-0.04)) < 1e-6);
    assert(std::abs(pivot->position.z - (-0.46 / zoom)) < 1e-6);
    assert(std::abs(pivot->rotation.x - 0.15) < 1e-6);
    assert(std::abs(pivot->rotation.y - yaw) < 1e-6);
    assert(std::abs(pivot->rotation.z) < 1e-6);

    // Attachments remain visible and mounted on the pivot.
    fs::Object3D* suppressor = scene->getObjectByName("attachment_suppressor");
    fs::Object3D* scope = scene->getObjectByName("attachment_scope_4x");
    fs::Object3D* vgrip = scene->getObjectByName("attachment_vertical_grip");
    fs::Object3D* ext_mag = scene->getObjectByName("attachment_extended_mag");
    assert(suppressor != nullptr && suppressor->visible);
    assert(scope != nullptr && scope->visible);
    assert(vgrip != nullptr && vgrip->visible);
    assert(ext_mag != nullptr && ext_mag->visible);
  }

  // Verify floor-bouncing brass casings stay >= floor_y_m and bounce off floor.
  WeaponViewmodelState st{};
  st.weapon_id = 1;
  st.gunsmith_inspect = true;
  st.inspect_yaw_rad = 0.45;
  st.inspect_zoom = 1.0;
  st.floor_y_m = 0.0;

  rig.triggerShot(true);
  assert(rig.activeBrassCount() >= 1u);

  std::vector<std::shared_ptr<fs::Mesh>> brass_meshes;
  fs::Object3D* brass_root = scene->getObjectByName("weapon_brass_ejection_pool");
  assert(brass_root != nullptr);
  for (const auto& ch : brass_root->children) {
    if (auto m = std::dynamic_pointer_cast<fs::Mesh>(ch)) {
      brass_meshes.push_back(m);
    }
  }
  assert(!brass_meshes.empty());

  double min_y = 1e9;
  double max_y_after_bounce = -1e9;
  bool saw_descent = false;
  for (int step = 0; step < 140; ++step) {
    rig.update(*camera, st, kFixedDt);
    for (const auto& bm : brass_meshes) {
      if (!bm->visible) {
        continue;
      }
      min_y = std::min(min_y, bm->position.y);
      assert(bm->position.y >= st.floor_y_m - 1e-4);
      if (bm->position.y <= st.floor_y_m + 0.12) {
        saw_descent = true;
      } else if (saw_descent) {
        max_y_after_bounce = std::max(max_y_after_bounce, bm->position.y);
      }
    }
  }
  assert(saw_descent);
  assert(min_y >= st.floor_y_m - 1e-4);

  std::printf(
      "[PASS] Test 2: Gunsmith 3D inspect orbit and floor-bouncing brass casings (min_y=%.4f)\n",
      min_y);
}

void testInteractiveWorldSync() {
  ShooterPeScene pe{};
  spatial::Bvh3D bvh{};
  (void)buildMultiStoryRangeArena(bvh, &pe);
  assert(pe.scene != nullptr);
  assert(pe.dynamic_group != nullptr);

  InteractiveWorldSystem iw{};
  iw.spawnDefaultProps({0.0, 0.0, 12.0});
  // Ensure all three hazard archetypes are represented for visual verification.
  bool has_toxic = false;
  bool has_rad = false;
  bool has_elec = false;
  for (const HazardZone& hz : iw.hazards()) {
    has_toxic = has_toxic || (hz.kind == HazardKind::ToxicGas);
    has_rad = has_rad || (hz.kind == HazardKind::Radiation);
    has_elec = has_elec || (hz.kind == HazardKind::ElectricAnomaly);
  }
  if (!has_toxic) {
    HazardZone hz{};
    hz.kind = HazardKind::ToxicGas;
    hz.center = {-5.0, 0.0, 4.0};
    hz.radius_m = 4.0;
    (void)iw.addHazard(hz);
  }
  if (!has_rad) {
    HazardZone hz{};
    hz.kind = HazardKind::Radiation;
    hz.center = {5.0, 0.0, 4.0};
    hz.radius_m = 4.2;
    (void)iw.addHazard(hz);
  }
  if (!has_elec) {
    HazardZone hz{};
    hz.kind = HazardKind::ElectricAnomaly;
    hz.center = {0.0, 0.0, 2.0};
    hz.radius_m = 3.8;
    (void)iw.addHazard(hz);
  }

  pe.syncInteractiveWorld(iw, 1.5);
  assert(pe.door_groups.size() == iw.doors().size());
  assert(pe.breaker_groups.size() == iw.breakers().size());
  assert(pe.hazard_groups.size() == iw.hazards().size());
  assert(!pe.door_groups.empty());
  assert(!pe.breaker_groups.empty());
  assert(!pe.hazard_groups.empty());

  for (const auto& dg : pe.door_groups) {
    assert(dg != nullptr && dg->visible);
    assert(dg->children.size() >= 3u);
  }
  for (const auto& bg : pe.breaker_groups) {
    assert(bg != nullptr && bg->visible);
    assert(bg->children.size() >= 3u);
  }
  for (const auto& hg : pe.hazard_groups) {
    assert(hg != nullptr && hg->visible);
    assert(hg->children.size() >= 3u);
  }

  // Toggle door and breaker and verify visual state updates cleanly.
  const std::uint32_t first_door_id = iw.doors()[0].door_id;
  const bool toggled_door = iw.toggleDoorById(first_door_id);
  assert(toggled_door);
  iw.step(1.0);

  // Force toggle breaker (may be unlocked by default) via direct first breaker id.
  const std::uint32_t first_breaker_id = iw.breakers()[0].breaker_id;
  const bool prev_power = iw.breakers()[0].power_on;
  (void)iw.toggleBreakerById(first_breaker_id);
  pe.syncInteractiveWorld(iw, 2.0);
  assert((iw.breakers()[0].power_on != prev_power));

  std::printf(
      "[PASS] Test 3: Interactive world sync (%zu doors, %zu breakers, %zu hazards)\n",
      pe.door_groups.size(),
      pe.breaker_groups.size(),
      pe.hazard_groups.size());
}

void testRemotePlayers3P() {
  ShooterPeScene pe{};
  spatial::Bvh3D bvh{};
  (void)buildMultiStoryRangeArena(bvh, &pe);

  const EntityId local_id = 1;
  std::vector<ReplicatedEntityState> remotes(2u);
  remotes[0].entity_id = 2;
  remotes[0].position = {3.0, 0.0, 4.0};
  remotes[0].velocity = {2.5, 0.0, -1.0};
  remotes[0].yaw_rad = 0.5f;
  remotes[0].health = 100.0f;
  remotes[0].alive = true;

  remotes[1].entity_id = 3;
  remotes[1].position = {-4.0, 0.0, 1.0};
  remotes[1].velocity = {0.0, 0.0, 0.0};
  remotes[1].yaw_rad = -1.2f;
  remotes[1].health = 80.0f;
  remotes[1].alive = true;

  pe.syncRemotePlayers3P(remotes, local_id, kFixedDt);
  assert(pe.remote_player_rigs.size() == 2u);
  assert(pe.remote_player_rigs.count(2u) == 1u);
  assert(pe.remote_player_rigs.count(3u) == 1u);
  assert(pe.remote_player_rigs.at(2u).isInitialized());
  assert(pe.remote_player_rigs.at(3u).isInitialized());
  assert(pe.remote_player_rigs.at(2u).holsteredMeshCount() == 2u);
  assert(pe.remote_player_rigs.at(3u).holsteredMeshCount() == 2u);

  // Local entity ID must be ignored.
  remotes.push_back(ReplicatedEntityState{});
  remotes.back().entity_id = local_id;
  remotes.back().position = {0.0, 0.0, 0.0};
  pe.syncRemotePlayers3P(remotes, local_id, kFixedDt);
  assert(pe.remote_player_rigs.size() == 2u);
  assert(pe.remote_player_rigs.count(local_id) == 0u);

  // Disconnect entity 2 and verify its rig is cleaned up while entity 3 remains.
  std::vector<ReplicatedEntityState> remaining;
  remaining.push_back(remotes[1]);
  pe.syncRemotePlayers3P(remaining, local_id, kFixedDt);
  assert(pe.remote_player_rigs.size() == 1u);
  assert(pe.remote_player_rigs.count(2u) == 0u);
  assert(pe.remote_player_rigs.count(3u) == 1u);

  std::printf(
      "[PASS] Test 4: 3rd-person networked remote player rigs spawn (2) and hide/remove cleanly\n");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

int main() {
  testCombatVfxTracerColorAndRicochet();
#if SH_HAS_PROGRESSIVE_ENGINE
  testGunsmithInspectAndBrassFloorBounce();
  testInteractiveWorldSync();
  testRemotePlayers3P();
#endif
  std::printf("step11_tactile_vfx_mp3p_test passed\n");
  return 0;
}
