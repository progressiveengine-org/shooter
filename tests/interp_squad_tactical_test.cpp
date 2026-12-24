// SPDX-License-Identifier: AGPL-3.0-only

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "gameplay/squad_and_tactical.hpp"
#include "net/client_interp.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::net;
using namespace shooter::gameplay;
using namespace shooter::spatial;

inline constexpr double kEps = 1e-6;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (0)

[[nodiscard]] inline bool approxEqual(double a, double b, double eps = kEps) noexcept {
  return std::abs(a - b) <= eps;
}

[[nodiscard]] inline bool approxVec(const Vec3& a, const Vec3& b, double eps = kEps) noexcept {
  return approxEqual(a.x, b.x, eps) && approxEqual(a.y, b.y, eps) &&
         approxEqual(a.z, b.z, eps);
}

[[nodiscard]] inline double angleDiffRad(double a, double b) noexcept {
  return std::remainder(a - b, 6.283185307179586476925286766559);
}

ReplicatedEntityState makeRemote(EntityId id, const Vec3& pos, const Vec3& vel) {
  ReplicatedEntityState e{};
  e.entity_id = id;
  e.position = pos;
  e.velocity = vel;
  e.yaw_rad = 0.0f;
  e.pitch_rad = 0.0f;
  e.stance = Stance::Standing;
  e.health = 100.0f;
  e.armor = 50.0f;
  e.alive = true;
  e.team_id = 1;
  return e;
}

void testInterpolatorMidpointTeleportAndExtrapolation() {
  SnapshotInterpolator interp;
  interp.clear();
  std::vector<InterpEntityView> views;

  // Empty history yields empty output and zero sync time.
  CHECK(!std::isfinite(interp.estimatedServerTime(1.0)) ||
        approxEqual(interp.estimatedServerTime(1.0), 0.0));
  interp.sample(1.0, 1, views);
  CHECK(views.empty());

  constexpr EntityId kLocalId = 1;
  constexpr EntityId kRemoteId = 2;
  constexpr EntityId kTeleportId = 3;
  constexpr EntityId kDeadId = 4;

  // Snapshot 1 at server t = 10.0, local recv t = 2.0 (offset = +8.0).
  WorldSnapshotPacket s1{};
  s1.server_time_s = 10.0;
  {
    ReplicatedEntityState local = makeRemote(kLocalId, {50.0, 0.0, 0.0}, {10.0, 0.0, 0.0});
    ReplicatedEntityState rem = makeRemote(kRemoteId, {0.0, 0.0, 0.0}, {2.0, 0.0, 0.0});
    rem.yaw_rad = 3.0f;  // +171.9 deg -> will wrap across +pi to -3.0 rad
    rem.pitch_rad = 0.1f;
    rem.stance = Stance::Crouching;
    rem.health = 80.0f;
    rem.armor = 25.0f;
    rem.team_id = 2;

    ReplicatedEntityState tp = makeRemote(kTeleportId, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0});
    ReplicatedEntityState dead = makeRemote(kDeadId, {1.0, 0.0, 1.0}, {20.0, 0.0, 0.0});
    dead.alive = false;

    s1.entities = {local, rem, tp, dead};
  }
  interp.pushSnapshot(s1, 2.0);
  CHECK(interp.bufferedCount() == 1u);
  CHECK(approxEqual(interp.estimatedServerTime(2.0), 10.0));

  // Out-of-order older snapshot must be dropped.
  WorldSnapshotPacket stale{};
  stale.server_time_s = 9.5;
  interp.pushSnapshot(stale, 2.05);
  CHECK(interp.bufferedCount() == 1u);

  // Snapshot 2 at server t = 10.2, local recv t = 2.2.
  WorldSnapshotPacket s2{};
  s2.server_time_s = 10.2;
  {
    ReplicatedEntityState local = makeRemote(kLocalId, {52.0, 0.0, 0.0}, {10.0, 0.0, 0.0});
    ReplicatedEntityState rem = makeRemote(kRemoteId, {4.0, 2.0, 0.0}, {6.0, 4.0, 0.0});
    rem.yaw_rad = -3.0f;  // shortest arc from +3.0 to -3.0 is +0.283 rad across +/-pi
    rem.pitch_rad = 0.5f;
    rem.stance = Stance::Prone;
    rem.health = 55.0f;
    rem.armor = 15.0f;
    rem.team_id = 3;

    // Teleport distance = 20 m > snap_distance_m (12 m)
    ReplicatedEntityState tp = makeRemote(kTeleportId, {20.0, 0.0, 0.0}, {0.0, 0.0, 0.0});
    ReplicatedEntityState dead = makeRemote(kDeadId, {1.0, 0.0, 1.0}, {20.0, 0.0, 0.0});
    dead.alive = false;

    s2.entities = {local, rem, tp, dead};
  }
  interp.pushSnapshot(s2, 2.2);
  CHECK(interp.bufferedCount() == 2u);
  // Smooth clock offset tracking: 0.85 * 8.0 + 0.15 * 8.0 = 8.0.
  CHECK(approxEqual(interp.estimatedServerTime(2.2), 10.2));

  // Configure delay = 0.1 s so local_now = 2.2 gives target_t = 10.2 - 0.1 = 10.1 (midpoint).
  InterpolatorConfig cfg{};
  cfg.interp_delay_s = 0.1;
  cfg.max_extrapolation_s = 0.12;
  cfg.snap_distance_m = 12.0;
  interp.configure(cfg);

  interp.sample(2.2, kLocalId, views);
  CHECK(views.size() == 3u);  // local entity excluded

  const InterpEntityView* rem_v = nullptr;
  const InterpEntityView* tp_v = nullptr;
  const InterpEntityView* dead_v = nullptr;
  for (const InterpEntityView& v : views) {
    if (v.entity_id == kLocalId) {
      CHECK(false);
    }
    if (v.entity_id == kRemoteId) rem_v = &v;
    if (v.entity_id == kTeleportId) tp_v = &v;
    if (v.entity_id == kDeadId) dead_v = &v;
  }
  CHECK(rem_v != nullptr && tp_v != nullptr && dead_v != nullptr);

  // Exact midpoint position and velocity.
  CHECK(approxVec(rem_v->position, {2.0, 1.0, 0.0}, 1e-6));
  CHECK(approxVec(rem_v->velocity, {4.0, 2.0, 0.0}, 1e-6));
  CHECK(!rem_v->extrapolated);

  // Shortest-arc yaw across +/-pi: midpoint must be near +/-pi, NOT near 0!
  CHECK(approxEqual(std::abs(static_cast<double>(rem_v->yaw_rad)), 3.14159265, 1e-3));
  CHECK(approxEqual(angleDiffRad(rem_v->yaw_rad, 3.0), 0.14159265, 1e-3));
  CHECK(approxEqual(rem_v->pitch_rad, 0.3, 1e-5));
  CHECK(rem_v->stance == Stance::Prone);
  CHECK(approxEqual(rem_v->health, 55.0, 1e-5));
  CHECK(approxEqual(rem_v->armor, 15.0, 1e-5));
  CHECK(rem_v->team_id == 3u);

  // Teleport snap: must equal destination, not interpolated midpoint.
  CHECK(approxVec(tp_v->position, {20.0, 0.0, 0.0}, 1e-6));
  CHECK(!tp_v->extrapolated);

  // Extrapolation test: push snapshot 3 at t = 10.2 (same time, updated local recv 2.4)
  // so estimated_server_time(3.4) = 11.4 => target_t = 11.3, dt_extra raw = 1.1 s
  // clamped to max_extrapolation_s = 0.12 s.
  // First verify dead entity at target_t > back.
  interp.sample(3.5, kLocalId, views);
  CHECK(views.size() == 3u);
  for (const InterpEntityView& v : views) {
    if (v.entity_id == kRemoteId) {
      // back pos (4,2,0) + vel (6,4,0) * 0.12 = (4.72, 2.48, 0.0)
      CHECK(approxVec(v.position, {4.72, 2.48, 0.0}, 1e-6));
      CHECK(v.extrapolated);
    } else if (v.entity_id == kDeadId) {
      // Dead entity must not dead-reckon beyond its recorded position.
      CHECK(approxVec(v.position, {1.0, 0.0, 1.0}, 1e-6));
      CHECK(v.extrapolated);
    }
  }

  // Before earliest snapshot check.
  interp.sample(0.0, kLocalId, views);
  CHECK(views.size() == 3u);
  for (const InterpEntityView& v : views) {
    if (v.entity_id == kRemoteId) {
      CHECK(approxVec(v.position, {0.0, 0.0, 0.0}, 1e-6));
      CHECK(!v.extrapolated);
    }
  }

  // Clock snap on large drift (> 0.5 s) and ring buffer cap.
  SnapshotInterpolator capped;
  InterpolatorConfig cap_cfg{};
  cap_cfg.max_buffered_snapshots = 4;
  capped.configure(cap_cfg);
  for (int i = 0; i < 10; ++i) {
    WorldSnapshotPacket sp{};
    sp.server_time_s = 20.0 + static_cast<double>(i) * 0.05;
    capped.pushSnapshot(sp, static_cast<double>(i) * 0.05);
  }
  CHECK(capped.bufferedCount() == 4u);

  capped.clear();
  CHECK(capped.bufferedCount() == 0u);
  CHECK(approxEqual(capped.estimatedServerTime(5.0), 0.0));

  std::printf("[test1] SnapshotInterpolator interpolation/teleport/extrapolation PASS\n");
}

void testSquadCoordinatorPingAndRoster() {
  SquadCoordinator squad;
  squad.clear();

  // Build BVH with a wall at z = -10.0 (front face at z = -9.5).
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, {0.0, 2.0, -10.0}, {5.0, 2.0, 0.5},
                     101, CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete);
  Bvh3D bvh;
  bvh.build(tris);

  // Roster insert and update.
  SquadMemberStatus m1{};
  m1.entity_id = 10;
  m1.callsign = "ALPHA";
  m1.position = {0.0, 0.0, 0.0};
  m1.is_leader = true;
  squad.setMember(m1);

  SquadMemberStatus m2{};
  m2.entity_id = 20;
  m2.callsign = "BRAVO";
  m2.position = {3.0, 0.0, 4.0};
  squad.setMember(m2);
  CHECK(squad.members().size() == 2u);

  // Update existing member from state.
  CharacterProxyState st{};
  st.entity_id = 20;
  st.position = {3.0, 4.0, 0.0};  // distance from (0,0,0) = 5.0 m
  st.health = 72.5f;
  st.armor = 30.0f;
  st.alive = true;
  squad.updateMemberFromState(st, {0.0, 0.0, 0.0});
  CHECK(squad.members().size() == 2u);
  CHECK(squad.members()[1].entity_id == 20u);
  CHECK(approxVec(squad.members()[1].position, {3.0, 4.0, 0.0}, 1e-6));
  CHECK(approxEqual(squad.members()[1].health, 72.5, 1e-5));
  CHECK(approxEqual(squad.members()[1].armor, 30.0, 1e-5));
  CHECK(approxEqual(squad.members()[1].distance_m, 5.0, 1e-6));

  // Raycast ping hitting concrete wall (wall front face at z = -9.5).
  const Vec3 eye{0.0, 1.5, 0.0};
  const SquadPing wall_ping = squad.placePingRaycast(
      10, 1, PingKind::Enemy, eye, {0.0, 0.0, -2.0}, bvh, 100.0);
  CHECK(wall_ping.label == "ENEMY");
  CHECK(approxVec(wall_ping.position, {0.0, 1.5, -9.5}, 1e-5));
  CHECK(wall_ping.ping_id == 1u);

  // Raycast ping missing BVH returns eye + dir * max_range.
  const SquadPing miss_ping = squad.placePingRaycast(
      10, 1, PingKind::Move, eye, {1.0, 0.0, 0.0}, bvh, 50.0);
  CHECK(miss_ping.label == "MOVE");
  CHECK(approxVec(miss_ping.position, {50.0, 1.5, 0.0}, 1e-5));

  // Cap at 8 active pings (oldest dropped).
  for (int i = 0; i < 10; ++i) {
    squad.placePingRaycast(10, 1, PingKind::Danger, eye, {0.0, 0.0, 1.0}, bvh, 10.0);
  }
  CHECK(squad.pings().size() == 8u);

  // Automatic expiration after lifetime_s (10.0 s).
  squad.step(5.0);
  CHECK(squad.pings().size() == 8u);
  squad.step(5.0);
  CHECK(squad.pings().empty());

  squad.clear();
  CHECK(squad.members().empty());
  CHECK(squad.pings().empty());

  std::printf("[test2] SquadCoordinator raycast ping/roster/expiration PASS\n");
}

void testTacticalUtilitySmokeFlashAndSuppression() {
  TacticalUtilitySystem util;
  util.clear();

  // --- Smoke expansion, occlusion, and expiration ---
  const Vec3 smoke_pos{0.0, 1.5, -5.0};
  const std::uint32_t smoke_id = util.deploySmoke(smoke_pos, 4.5, 14.0);
  CHECK(smoke_id == 1u);
  CHECK(util.smokeClouds().size() == 1u);
  CHECK(approxEqual(util.smokeClouds()[0].current_radius_m, 0.6, 1e-3));

  // Segment passing through an expanded cloud is occluded; outside is clear.
  util.step(2.0);  // Fully expanded to 4.5 m
  CHECK(approxEqual(util.smokeClouds()[0].current_radius_m, 4.5, 1e-3));
  CHECK(util.isLineOccludedBySmoke({0.0, 1.5, 0.0}, {0.0, 1.5, -10.0}));

  // Segment well outside radius 4.5 m (z fixed at -5, x = 8 -> dist = 8 > 4.5)
  CHECK(!util.isLineOccludedBySmoke({8.0, 1.5, -5.0}, {12.0, 1.5, -5.0}));

  // Advance to midpoint of final fade window (13.0 s into 14.0 s duration): radius shrinks.
  util.step(11.0);
  CHECK(util.smokeClouds().size() == 1u);
  CHECK(util.smokeClouds()[0].current_radius_m < 2.5);
  util.step(1.0);  // age = 14.0 s -> expires
  CHECK(util.smokeClouds().empty());
  CHECK(!util.isLineOccludedBySmoke({0.0, 1.5, 0.0}, {0.0, 1.5, -10.0}));

  // --- Flashbang facing / peripheral / BVH occlusion ---
  std::vector<Triangle> wall_tris;
  appendBoxTriangles(wall_tris, {0.0, 2.0, -3.0}, {4.0, 2.0, 0.25},
                     202, CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete);
  Bvh3D wall_bvh;
  wall_bvh.build(wall_tris);

  const Vec3 viewer_eye{0.0, 1.6, 0.0};
  const Vec3 flash_unblocked{0.0, 1.6, 6.0};  // 6 m in front (+Z), no wall in between
  const Vec3 forward_toward{0.0, 0.0, 1.0};
  const Vec3 forward_away{0.0, 0.0, -1.0};

  const FlashbangResult facing_res = TacticalUtilitySystem::evaluateFlashbang(
      flash_unblocked, viewer_eye, forward_toward, wall_bvh, 16.0);
  const FlashbangResult away_res = TacticalUtilitySystem::evaluateFlashbang(
      flash_unblocked, viewer_eye, forward_away, wall_bvh, 16.0);
  CHECK(facing_res.blind_intensity > 0.5);
  CHECK(approxEqual(facing_res.ear_ring_intensity,
                    facing_res.blind_intensity * 0.9, 0.05));
  CHECK(away_res.blind_intensity > 0.0);
  CHECK(away_res.blind_intensity < facing_res.blind_intensity * 0.45);
  CHECK(approxEqual(away_res.blind_intensity,
                    facing_res.blind_intensity * 0.25, 0.05));

  // Behind concrete wall at z = -3.0: full occlusion -> zero blind and zero ring.
  const Vec3 flash_behind_wall{0.0, 1.6, -8.0};
  const FlashbangResult occluded_res = TacticalUtilitySystem::evaluateFlashbang(
      flash_behind_wall, viewer_eye, forward_away, wall_bvh, 16.0);
  CHECK(approxEqual(occluded_res.blind_intensity, 0.0));
  CHECK(approxEqual(occluded_res.ear_ring_intensity, 0.0));

  // Out of radius -> zero.
  const FlashbangResult far_res = TacticalUtilitySystem::evaluateFlashbang(
      {0.0, 1.6, 30.0}, viewer_eye, forward_toward, wall_bvh, 16.0);
  CHECK(approxEqual(far_res.blind_intensity, 0.0));
  CHECK(approxEqual(far_res.ear_ring_intensity, 0.0));

  // Apply flash and verify decay (~0.35/s).
  util.applyFlash(facing_res);
  CHECK(approxEqual(util.flashAlpha(), facing_res.blind_intensity, 1e-6));
  const double before_flash = util.flashAlpha();
  util.step(0.5);
  CHECK(util.flashAlpha() < before_flash);
  CHECK(approxEqual(util.flashAlpha(), std::max(0.0, before_flash - 0.35 * 0.5), 1e-5));
  util.step(5.0);
  CHECK(approxEqual(util.flashAlpha(), 0.0));

  // --- Near-miss bullet suppression accumulation and decay ---
  // Bullet passes 0.0 m from listener eye (max suppression add 0.45).
  util.registerNearMiss({-5.0, 1.6, 0.0}, {5.0, 1.6, 0.0}, viewer_eye, 3.0);
  CHECK(approxEqual(util.suppressionAlpha(), 0.45, 1e-5));
  // Second flyby at distance 1.5 m -> add (1 - 0.5) * 0.45 = 0.225 => 0.675.
  util.registerNearMiss({-5.0, 3.1, 0.0}, {5.0, 3.1, 0.0}, viewer_eye, 3.0);
  CHECK(approxEqual(util.suppressionAlpha(), 0.675, 1e-5));
  // Far bullet ignored.
  util.registerNearMiss({-5.0, 10.0, 0.0}, {5.0, 10.0, 0.0}, viewer_eye, 3.0);
  CHECK(approxEqual(util.suppressionAlpha(), 0.675, 1e-5));
  // Decay over 1.0 s at 0.55/s => 0.125.
  util.step(1.0);
  CHECK(approxEqual(util.suppressionAlpha(), 0.125, 1e-5));
  util.step(1.0);
  CHECK(approxEqual(util.suppressionAlpha(), 0.0));

  std::printf("[test3] TacticalUtilitySystem smoke/flash/suppression PASS\n");
}

}  // namespace

int main() {
  testInterpolatorMidpointTeleportAndExtrapolation();
  testSquadCoordinatorPingAndRoster();
  testTacticalUtilitySmokeFlashAndSuppression();
  std::printf("ALL INTERP/SQUAD/TACTICAL TESTS PASSED\n");
  return 0;
}
