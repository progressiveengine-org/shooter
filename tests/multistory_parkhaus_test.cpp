// SPDX-License-Identifier: AGPL-3.0-only

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "adapters/ecosystem_bridges.hpp"
#include "ai/tactical_ai_alife.hpp"
#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"
#include "spatial/parkhaus_glb.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/gltf.h"
#include "render/pe_shooter_scene.hpp"
#endif

namespace {

using namespace shooter;

int g_fails = 0;

#define CHECK(cond, ...)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d] %s: ", __FILE__, __LINE__, #cond); \
      std::fprintf(stderr, __VA_ARGS__);                                     \
      std::fprintf(stderr, "\n");                                            \
      ++g_fails;                                                             \
    }                                                                        \
  } while (0)

std::uint32_t readLe32(const std::vector<std::uint8_t>& bytes,
                       std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset + 0]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

bool approx(double a, double b, double eps = 1e-2) {
  return std::abs(a - b) <= eps;
}

void testGlbBinaryValidityAndParse() {
  const spatial::ParkhausSpec spec{};
  const std::vector<std::uint8_t> glb =
      spatial::generateParkhausGlbBytes(spec);

  CHECK(glb.size() > 4096u, "GLB should be non-trivial size (got %zu)",
        glb.size());

  // Header validation: magic "glTF", version 2, total length matches buffer.
  CHECK(readLe32(glb, 0) == 0x46546C67u, "magic must be glTF (0x%08x)",
        readLe32(glb, 0));
  CHECK(readLe32(glb, 4) == 2u, "version must be 2 (got %u)",
        readLe32(glb, 4));
  CHECK(readLe32(glb, 8) == glb.size(),
        "total length header (%u) must match actual size (%zu)",
        readLe32(glb, 8), glb.size());

  // Chunk 0: JSON (4-byte aligned, space-padded).
  const std::uint32_t json_len = readLe32(glb, 12);
  const std::uint32_t json_type = readLe32(glb, 16);
  CHECK(json_type == 0x4E4F534Au, "chunk 0 must be JSON (0x%08x)", json_type);
  CHECK(json_len % 4u == 0u, "JSON chunk must be 4-byte aligned (%u)", json_len);

  // Chunk 1: BIN (4-byte aligned, zero-padded).
  const std::size_t bin_hdr_off = 20u + json_len;
  CHECK(bin_hdr_off + 8u <= glb.size(), "BIN chunk header in bounds");
  const std::uint32_t bin_len = readLe32(glb, bin_hdr_off);
  const std::uint32_t bin_type = readLe32(glb, bin_hdr_off + 4u);
  CHECK(bin_type == 0x004E4942u, "chunk 1 must be BIN\\0 (0x%08x)", bin_type);
  CHECK(bin_len % 4u == 0u, "BIN chunk must be 4-byte aligned (%u)", bin_len);
  CHECK(bin_hdr_off + 8u + bin_len == glb.size(),
        "BIN chunk reaches end of GLB cleanly");

#if SH_HAS_PROGRESSIVE_ENGINE
  // Round-trip parse through Progressive Engine's flattened glTF parser.
  fs::gltf::Model model{};
  std::string why;
  const bool parsed = fs::gltf::parseGlb(glb, model, &why);
  CHECK(parsed, "fs::gltf::parseGlb must succeed (%s)", why.c_str());
  CHECK(model.materials.size() == 3u,
        "expected 3 PBR materials, got %zu", model.materials.size());
  CHECK(model.prims.size() == 11u,
        "expected 11 primitive nodes (4 decks + 3 ramps + 4 colliders), got %zu",
        model.prims.size());
  CHECK(model.triangles > 200u,
        "expected > 200 triangles in parsed Model (got %zu)", model.triangles);

  // Preserve node/mesh names via HierarchyModel parser as well.
  fs::gltf::HierarchyModel hierarchy{};
  std::string hwhy;
  const bool hparsed = fs::gltf::parseGlbHierarchy(glb, hierarchy, &hwhy);
  CHECK(hparsed, "fs::gltf::parseGlbHierarchy must succeed (%s)", hwhy.c_str());
  CHECK(hierarchy.meshes.size() >= 6u,
        "hierarchy meshes.size() >= 6 (got %zu)", hierarchy.meshes.size());
  CHECK(hierarchy.nodes.size() >= 6u,
        "hierarchy nodes.size() >= 6 (got %zu)", hierarchy.nodes.size());
  CHECK(hierarchy.materials.size() == 3u,
        "hierarchy materials.size() == 3 (got %zu)", hierarchy.materials.size());
#endif

  std::printf(
      "[PASS] Test 1: GLB container validity & parse (%zu bytes)\n",
      glb.size());
}

void testFourFloorVerticalSampling(const spatial::Bvh3D& bvh,
                                   const spatial::ParkhausArenaInfo& info,
                                   const spatial::ParkhausSpec& spec) {
  CHECK(info.floor_y_m.size() == static_cast<std::size_t>(spec.floor_count),
        "floor_y_m size == %d (got %zu)", spec.floor_count,
        info.floor_y_m.size());
  CHECK(info.bvh_triangle_count > 100u,
        "bvh_triangle_count > 100 (got %zu)", info.bvh_triangle_count);
  CHECK(bvh.stats().triangle_count == info.bvh_triangle_count,
        "bvh stats matches info triangle count");

  const double expected_ys[4] = {0.0, 3.2, 6.4, 9.6};
  for (int k = 0; k < 4; ++k) {
    const double yk = expected_ys[k];
    CHECK(approx(info.floor_y_m[static_cast<std::size_t>(k)], yk, 1e-6),
          "floor %d y == %.2f (got %.4f)", k, yk,
          info.floor_y_m[static_cast<std::size_t>(k)]);

    // Sample interior deck point (0, y, 0), clear of pillars/glass/ramp cutout.
    RayQuery rq{};
    rq.origin = {0.0, yk + 1.5, 0.0};
    rq.dir = {0.0, -1.0, 0.0};
    rq.t_min = 0.0;
    rq.t_max = 2.0;
    rq.layer_mask = CollisionLayer::kAll;
    rq.backface_cull = false;
    const RayHit hit = bvh.raycast(rq);
    CHECK(hit.hit, "downward raycast on floor %d must hit deck", k);
    CHECK(approx(hit.point.y, yk, 1e-2),
          "floor %d hit y=%.4f within 1e-2 of %.4f", k, hit.point.y, yk);
    CHECK(hit.material == MaterialSurfaceId::Concrete,
          "floor %d deck material is Concrete", k);
    CHECK((hit.layer_mask & CollisionLayer::kDrivable) != 0u,
          "floor %d deck has kDrivable layer", k);
  }

  // Verify pillar cover and glass stairwell are present in BVH bounds.
  const Aabb3 wb = bvh.worldBounds();
  CHECK(wb.min.x <= -17.9 && wb.max.x >= 17.9,
        "BVH spans full garage width X (got [%.2f, %.2f])", wb.min.x,
        wb.max.x);
  CHECK(wb.min.y <= -0.2 && wb.max.y >= 10.5,
        "BVH spans vertical 4-story range Y (got [%.2f, %.2f])", wb.min.y,
        wb.max.y);

  std::printf(
      "[PASS] Test 2: 4-floor vertical BVH sampling (0.0, 3.2, 6.4, 9.6 m; "
      "%zu tris)\n",
      info.bvh_triangle_count);
}

bool climbRampLeg(const spatial::Bvh3D& bvh,
                  double ramp_center_x,
                  double ramp_bottom_z,
                  double start_y,
                  double target_y,
                  double landing_z,
                  const char* label,
                  double& out_final_y) {
  CharacterProxyState ch{};
  ch.entity_id = 1;
  ch.position = {ramp_center_x, start_y, ramp_bottom_z};
  ch.velocity = {};
  ch.yaw_rad = 0.0f;  // yaw=0 looks along -Z (North, up the ramp).
  ch.pitch_rad = 0.0f;
  ch.stance = Stance::Standing;
  ch.grounded = true;
  ch.alive = true;
  ch.health = 100.0f;

  InputCmd cmd{};
  cmd.tick = 1;
  cmd.sequence = 1;
  cmd.move_forward = 1.0f;
  cmd.move_right = 0.0f;
  cmd.yaw_rad = 0.0f;
  cmd.pitch_rad = 0.0f;
  cmd.buttons = InputButton::kNone;

  double min_y = start_y;
  bool reached_top = false;
  int ticks = 0;
  for (; ticks < 240; ++ticks) {
    cmd.tick = static_cast<Tick>(ticks + 1);
    cmd.sequence = static_cast<std::uint32_t>(ticks + 1);
    net::stepCharacterKinematics(ch, cmd, bvh, kFixedDt);
    min_y = std::min(min_y, ch.position.y);
    if (ch.position.z <= landing_z && ch.grounded) {
      reached_top = true;
      break;
    }
  }

  out_final_y = ch.position.y;
  CHECK(reached_top,
        "%s: did not reach top landing z<=%.2f (ended at x=%.2f y=%.3f z=%.2f "
        "grounded=%d after %d ticks)",
        label, landing_z, ch.position.x, ch.position.y, ch.position.z,
        ch.grounded ? 1 : 0, ticks);
  CHECK(ch.position.y >= target_y,
        "%s: reached top elevation y>=%.2f (got %.3f)", label, target_y,
        ch.position.y);
  CHECK(std::abs(ch.position.x - ramp_center_x) < 0.25,
        "%s: stayed centered on ramp x=%.2f (got %.2f)", label,
        ramp_center_x, ch.position.x);
  CHECK(min_y >= start_y - 0.15,
        "%s: no floor clipping below start_y=%.2f (min_y=%.3f)", label,
        start_y, min_y);
  return reached_top;
}

void testContinuousRampClimbing(const spatial::Bvh3D& bvh,
                                const spatial::ParkhausArenaInfo& info,
                                const spatial::ParkhausSpec& spec) {
  CHECK(info.ramp_waypoints.size() == 6u,
        "expected 6 ramp waypoints for 3 ramps (got %zu)",
        info.ramp_waypoints.size());

  const double ramp_cx = 0.5 * (info.ramp_waypoints[0].x +
                                info.ramp_waypoints[1].x);
  const double ramp_half_z = info.ramp_waypoints[0].z;
  const double landing_z = -ramp_half_z - 1.0;

  double final_y_01 = 0.0;
  double final_y_12 = 0.0;
  double final_y_23 = 0.0;

  // EG (y=0.0) -> OG1 (y=3.2)
  climbRampLeg(bvh, ramp_cx, ramp_half_z + 1.0, 0.0, 3.2, landing_z,
               "Ramp 0->1", final_y_01);
  // OG1 (y=3.2) -> OG2 (y=6.4)
  climbRampLeg(bvh, ramp_cx, ramp_half_z + 1.0, 3.2, 6.4, landing_z,
               "Ramp 1->2", final_y_12);
  // OG2 (y=6.4) -> Roof (y=9.6)
  climbRampLeg(bvh, ramp_cx, ramp_half_z + 1.0, 6.4, 9.6, landing_z,
               "Ramp 2->3", final_y_23);

  CHECK(approx(final_y_01, 3.2, 0.05),
        "Ramp 0->1 settles at OG1 y=3.2 (got %.3f)", final_y_01);
  CHECK(approx(final_y_12, 6.4, 0.05),
        "Ramp 1->2 settles at OG2 y=6.4 (got %.3f)", final_y_12);
  CHECK(approx(final_y_23, 9.6, 0.05),
        "Ramp 2->3 settles at Roof y=9.6 (got %.3f)", final_y_23);

  (void)spec;
  std::printf(
      "[PASS] Test 3: Continuous ramp climbing EG->OG1(%.2f)->OG2(%.2f)->Roof(%.2f)\n",
      final_y_01, final_y_12, final_y_23);
}

void testInteriorMaterialBallistics(const spatial::Bvh3D& bvh,
                                    const spatial::ParkhausArenaInfo& info) {
  adapters::CalibratedBallisticsAdapter ballistics{};

  // Shot A: Vertical downward shot from OG1 (y=4.2) through solid 24 cm concrete
  // deck toward EG (y=1.0) must be STOPPED by the concrete floor slab.
  {
    combat::ProjectilePool pool;
    std::vector<combat::ProjectileImpactEvent> impacts;
    std::vector<combat::TracerSegment> tracers;

    combat::ProjectileSpawnParams sp{};
    sp.owner_id = 10;
    sp.caliber_id = 1;  // 5.56 mm
    sp.origin = {0.0, 4.2, 0.0};
    sp.velocity = {0.0, -850.0, 0.0};
    sp.mass_kg = 0.004;
    sp.base_damage = 34.0;
    pool.spawn(sp);

    for (int i = 0; i < 5; ++i) {
      pool.stepWorldOnly(bvh, ballistics, kFixedDt, impacts, tracers);
    }

    CHECK(!impacts.empty(), "Shot A: concrete deck impact recorded");
    bool saw_concrete_stop = false;
    bool penetrated_to_eg = false;
    double stop_y = 99.0;
    for (const auto& ev : impacts) {
      if (ev.material == MaterialSurfaceId::Concrete) {
        if (!ev.penetrated && !ev.ricocheted) {
          saw_concrete_stop = true;
          stop_y = std::min(stop_y, ev.point.y);
        }
        if (ev.penetrated && ev.point.y < 1.5) {
          penetrated_to_eg = true;
        }
      }
    }
    CHECK(saw_concrete_stop,
          "Shot A: 24 cm concrete slab stops 5.56 mm round");
    CHECK(!penetrated_to_eg && stop_y > 3.0,
          "Shot A: projectile never penetrates to EG (stop_y=%.3f)", stop_y);
    CHECK(approx(stop_y, 3.2, 0.05),
          "Shot A: stopped at OG1 deck top y=3.2 (got %.3f)", stop_y);
    CHECK(pool.activeCount() == 0u,
          "Shot A: projectile stopped and removed from pool");
  }

  // Shot B: Horizontal shot through GlassSodaLime stairwell panel at x=-12.5
  // (0.04 m thick) PENETRATES with reduced velocity and continues past glass.
  {
    combat::ProjectilePool pool;
    std::vector<combat::ProjectileImpactEvent> impacts;
    std::vector<combat::TracerSegment> tracers;

    combat::ProjectileSpawnParams sp{};
    sp.owner_id = 11;
    sp.caliber_id = 1;  // 5.56 mm
    sp.origin = {-14.0, 1.2, 1.2};
    sp.velocity = {850.0, 0.0, 0.0};
    sp.mass_kg = 0.004;
    sp.base_damage = 34.0;
    pool.spawn(sp);

    pool.stepWorldOnly(bvh, ballistics, kFixedDt, impacts, tracers);

    bool saw_glass_pen = false;
    for (const auto& ev : impacts) {
      if (ev.material == MaterialSurfaceId::GlassSodaLime) {
        CHECK(ev.penetrated && !ev.ricocheted,
              "Shot B: glass panel penetrated (not ricocheted)");
        CHECK(approx(ev.point.x, -12.5, 0.1),
              "Shot B: glass impact at x=-12.5 (got %.3f)", ev.point.x);
        saw_glass_pen = true;
      }
    }
    CHECK(saw_glass_pen, "Shot B: GlassSodaLime impact event observed");
    CHECK(pool.activeCount() == 1u,
          "Shot B: projectile survives and continues past glass (active=%zu)",
          pool.activeCount());
    if (pool.activeCount() == 1u) {
      const auto& p = pool.active()[0];
      CHECK(p.position.x > -12.4,
            "Shot B: projectile exited east side of glass (x=%.3f)",
            p.position.x);
      const double speed_after = length(p.velocity);
      CHECK(speed_after > 300.0 && speed_after < 849.0,
            "Shot B: velocity reduced after glass (speed=%.1f m/s)",
            speed_after);
    }
  }

  // Shot C: Grazing shot (~78 deg incidence) against a SteelRha ramp guard rail
  // RICOCHETS.
  {
    // Inner guard rail on Ramp 0->1 sits just west of cut_x0 (ramp_cx - ramp_w/2).
    const double ramp_cx = info.ramp_waypoints[0].x;
    const double cut_x0 = ramp_cx - 2.3;  // ramp_w = 4.6 -> cut_x0 = 12.4
    const double rail_west_x = cut_x0 - 0.06;
    const double deg_to_rad = 3.14159265358979323846 / 180.0;
    const double ang = 12.0 * deg_to_rad;  // 90 - 78 deg from face tangent
    const Vec3 dir{std::sin(ang), 0.0, -std::cos(ang)};

    // Confirm via raycast that this shot hits SteelRha first.
    RayQuery probe{};
    probe.origin = {rail_west_x - 0.30, 1.35, 4.5};
    probe.dir = dir;
    probe.t_min = 0.0;
    probe.t_max = 2.0;
    probe.layer_mask = CollisionLayer::kAll;
    const RayHit probe_hit = bvh.raycast(probe);
    CHECK(probe_hit.hit, "Shot C: probe ray hits ramp guard rail");
    CHECK(probe_hit.material == MaterialSurfaceId::SteelRha,
          "Shot C: probe hits SteelRha (got mat %u)",
          static_cast<unsigned>(probe_hit.material));

    combat::ProjectilePool pool;
    std::vector<combat::ProjectileImpactEvent> impacts;
    std::vector<combat::TracerSegment> tracers;

    combat::ProjectileSpawnParams sp{};
    sp.owner_id = 12;
    sp.caliber_id = 1;  // 5.56 mm
    sp.origin = probe.origin;
    sp.velocity = dir * 850.0;
    sp.mass_kg = 0.004;
    sp.base_damage = 34.0;
    pool.spawn(sp);

    pool.stepWorldOnly(bvh, ballistics, kFixedDt, impacts, tracers);

    bool saw_steel_ricochet = false;
    for (const auto& ev : impacts) {
      if (ev.material == MaterialSurfaceId::SteelRha) {
        CHECK(ev.ricocheted && !ev.penetrated,
              "Shot C: grazing steel guard rail ricochets");
        saw_steel_ricochet = true;
        break;
      }
    }
    CHECK(saw_steel_ricochet, "Shot C: SteelRha ricochet event observed");
    CHECK(pool.activeCount() == 1u,
          "Shot C: projectile continues after ricochet (active=%zu)",
          pool.activeCount());
    if (pool.activeCount() == 1u) {
      const auto& p = pool.active()[0];
      CHECK(p.velocity.x < 0.0,
            "Shot C: ricochet velocity deflected back west (-X), got %.1f",
            p.velocity.x);
      const double speed_after = length(p.velocity);
      CHECK(speed_after < 600.0 && speed_after > 100.0,
            "Shot C: ricochet speed reduced (~52%%), got %.1f m/s",
            speed_after);
    }
  }

  std::printf(
      "[PASS] Test 4: Interior ballistics (concrete stop, glass pen, steel ricochet)\n");
}

void testMultiFloorTacticalAiCoverAndLos(const spatial::Bvh3D& bvh,
                                         const spatial::ParkhausArenaInfo& info) {
  CHECK(info.cover_pillars.size() >= 12u,
        "expected >= 12 cover pillars across 4 floors (got %zu)",
        info.cover_pillars.size());
  CHECK(info.bot_spawns.size() >= 4u,
        "expected >= 4 bot spawns across floors (got %zu)",
        info.bot_spawns.size());
  CHECK(info.domination_zones.size() == 3u,
        "expected 3 domination zones (got %zu)", info.domination_zones.size());
  CHECK(!info.loot_spawns.empty(), "expected loot spawns populated");

  // 1) Bot on OG1 (y=3.2) has blocked LOS to player directly underneath on EG
  // (y=0.0) because the OG1 concrete slab occludes the vertical line.
  {
    const Vec3 bot_og1{0.0, 3.2, 0.0};
    const Vec3 player_eg{0.0, 0.0, 0.0};
    const Vec3 from = bot_og1 + Vec3{0.0, 1.45, 0.0};
    const Vec3 to = player_eg + Vec3{0.0, 1.25, 0.0};
    const Vec3 delta = to - from;
    const double dist = length(delta);
    RayQuery rq{};
    rq.origin = from;
    rq.dir = delta * (1.0 / dist);
    rq.t_min = 0.0;
    rq.t_max = dist;
    rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
    CHECK(bvh.anyHit(rq),
          "OG1 bot LOS to EG player directly underneath must be blocked");
  }

  // 2) Clear LOS + valid cover selection behind an OG1 pillar when a threat
  // stands on the OG1 landing at (-4.5, 3.2, 0.0) and bot is tightly behind
  // the pillar at (4.4, 3.2, 0.0) (pillar at x=3.5, z=0.0, 0.8x0.8 m).
  {
    const Vec3 bot_pos{4.4, 3.2, 0.0};
    const Vec3 threat_pos{-4.5, 3.2, 0.0};

    // Crouch-chest behind pillar is occluded from threat eye.
    const Vec3 bot_crouch = bot_pos + Vec3{0.0, 1.0, 0.0};
    const Vec3 threat_eye = threat_pos + Vec3{0.0, 1.5, 0.0};
    const Vec3 d_block = threat_eye - bot_crouch;
    const double dist_block = length(d_block);
    RayQuery rq_block{};
    rq_block.origin = bot_crouch;
    rq_block.dir = d_block * (1.0 / dist_block);
    rq_block.t_min = 0.0;
    rq_block.t_max = dist_block;
    rq_block.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
    CHECK(bvh.anyHit(rq_block),
          "OG1 crouch-chest behind pillar is occluded from OG1 threat");

    // Clear LOS when bot is offset laterally (z=2.0) away from the pillar.
    const Vec3 bot_open{4.4, 3.2, 2.0};
    const Vec3 bot_eye = bot_open + Vec3{0.0, 1.45, 0.0};
    const Vec3 threat_chest = threat_pos + Vec3{0.0, 1.25, 0.0};
    const Vec3 d_clear = threat_chest - bot_eye;
    const double dist_clear = length(d_clear);
    RayQuery rq_clear{};
    rq_clear.origin = bot_eye;
    rq_clear.dir = d_clear * (1.0 / dist_clear);
    rq_clear.t_min = 0.0;
    rq_clear.t_max = dist_clear;
    rq_clear.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
    CHECK(!bvh.anyHit(rq_clear),
          "OG1 open-lane bot has clear LOS to OG1 threat");

    // TacticalCombatBrain selects valid protected cover with clear peek.
    const ai::CoverSpot cover =
        ai::TacticalCombatBrain::findBestCover(bot_pos, threat_pos, bvh, 3.0);
    CHECK(cover.valid, "TacticalCombatBrain finds valid OG1 pillar cover");
    CHECK(cover.score >= 140.0,
          "OG1 pillar cover includes peek bonus (score=%.2f >= 140)",
          cover.score);
    CHECK(approx(cover.position.y, 3.2, 0.05),
          "OG1 cover spot stays on OG1 level y=3.2 (got %.3f)",
          cover.position.y);
  }

  std::printf(
      "[PASS] Test 5: Multi-floor TacticalCombatBrain LOS & OG1 pillar cover\n");
}

}  // namespace

int main() {
  const spatial::ParkhausSpec spec{};
  spatial::Bvh3D bvh;
#if SH_HAS_PROGRESSIVE_ENGINE
  ShooterPeScene pe{};
  const spatial::ParkhausArenaInfo info =
      spatial::buildParkhausArena(bvh, &pe, spec);

  CHECK(info.glb_byte_size > 4096u, "glb_byte_size populated");
  CHECK(info.static_mesh_count >= 11u,
        "static_mesh_count >= 11 (got %zu)", info.static_mesh_count);
  CHECK(pe.scene != nullptr, "ShooterPeScene initialized with lit scene");
  CHECK(pe.camera != nullptr, "ShooterPeScene initialized camera");
  CHECK(pe.dynamic_group != nullptr, "ShooterPeScene initialized dynamic_group");
  CHECK(pe.tracer_lines != nullptr, "ShooterPeScene initialized tracer_lines");
  CHECK(pe.hitbox_lines != nullptr, "ShooterPeScene initialized hitbox_lines");
  CHECK(pe.scene->getObjectByName("parkhaus_static_geometry") != nullptr,
        "GLB static geometry added to PE scene");
  CHECK(pe.scene->getObjectByName("parkhaus_ambient_light") != nullptr,
        "AmbientLight added to PE scene");
  CHECK(pe.scene->getObjectByName("parkhaus_sun_light") != nullptr,
        "DirectionalLight added to PE scene");
  CHECK(pe.scene->getObjectByName("parkhaus_hemisphere_light") != nullptr,
        "HemisphereLight added to PE scene");
#else
  const spatial::ParkhausArenaInfo info =
      spatial::buildParkhausArena(bvh, nullptr, spec);
#endif

  testGlbBinaryValidityAndParse();
  testFourFloorVerticalSampling(bvh, info, spec);
  testContinuousRampClimbing(bvh, info, spec);
  testInteriorMaterialBallistics(bvh, info);
  testMultiFloorTacticalAiCoverAndLos(bvh, info);

  if (g_fails > 0) {
    std::fprintf(stderr, "TOTAL FAILURES: %d\n", g_fails);
    return 1;
  }
  std::printf("ALL multi-story Parkhaus tests passed.\n");
  return 0;
}
