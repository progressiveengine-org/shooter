// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/economy_and_gunsmith.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/respawn_and_stealth.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"
#include "spatial/parkhaus_glb.hpp"

namespace {

using namespace shooter;
using namespace shooter::spatial;
using namespace shooter::gameplay;
using namespace shooter::net;

void testParkhausNavMeshAndPathfinding() {
#if SH_HAS_PROGRESSIVE_ENGINE
  const ParkhausSpec spec{};
  const std::vector<std::uint8_t> glb = generateParkhausGlbBytes(spec);
  assert(glb.size() > 4096u);

  Bvh3D bvh{};
  const ParkhausArenaInfo info = buildParkhausArena(bvh, nullptr, spec);
  assert(info.bvh_triangle_count > 100u);
  assert(info.floor_y_m.size() == 4u);

  WorldCombatDirector director{};
  const Vec3 min_bounds{-18.5, -0.5, -12.5};
  const Vec3 max_bounds{18.5, 11.0, 12.5};
  director.buildNavMeshFromBvh(bvh, min_bounds, max_bounds, 1.6);

  assert(director.hasNavMesh());
  const fs::spatial::NavMeshStats& stats = director.navMesh().stats();
  assert(stats.node_count > 100u);
  assert((stats.max_y - stats.min_y) > 6.0);

  // Path from Ground Floor (EG) up ramps to Upper Floor (OG1 / OG2).
  const Vec3 eg_start{0.0, 0.0, 0.0};
  const Vec3 og2_goal{0.0, 6.4, 0.0};
  std::vector<Vec3> waypoints;
  const bool found = director.findNavPath(eg_start, og2_goal, waypoints);
  assert(found);
  assert(!waypoints.empty());

  double max_path_y = -1e9;
  for (const Vec3& wp : waypoints) {
    if (wp.y > max_path_y) {
      max_path_y = wp.y;
    }
  }
  assert(max_path_y > 6.0);
  assert(std::abs(waypoints.back().y - 6.4) < 1.0);
  std::printf("[PASS] Multi-floor Parkhaus NavMesh (stats: %zu nodes, y=[%.2f, %.2f], %zu waypoints)\n",
              stats.node_count, stats.min_y, stats.max_y, waypoints.size());
#else
  std::printf("[SKIP] Multi-floor Parkhaus NavMesh (SH_HAS_PROGRESSIVE_ENGINE=0)\n");
#endif
}

void testStealthSensorModel() {
  Bvh3D open_bvh{};
  std::vector<Triangle> floor_tris;
  appendBoxTriangles(floor_tris, {0.0, -0.5, 0.0}, {50.0, 0.5, 50.0}, 1,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  open_bvh.build(std::move(floor_tris));

  const Vec3 observer_eye{0.0, 1.62, 0.0};
  const Vec3 target_30m{30.0, 1.62, 0.0};
  const Vec3 target_25m{25.0, 1.62, 0.0};

  // 1) Daytime open sightline at 30 m -> visually detected.
  {
    StealthEnvironmentParams p{};
    p.ambient_darkness = 0.0;
    const StealthDetectionResult res =
        StealthSensorModel::evaluate(observer_eye, target_30m, open_bvh, nullptr, p);
    assert(res.visually_detected);
  }

  // 2) Nighttime crouching without flashlight at 25 m -> NOT visually detected.
  {
    StealthEnvironmentParams p{};
    p.ambient_darkness = 1.0;
    p.target_crouching = true;
    p.target_flashlight_on = false;
    const StealthDetectionResult res =
        StealthSensorModel::evaluate(observer_eye, target_25m, open_bvh, nullptr, p);
    assert(res.effective_vision_range_m < 25.0);
    assert(!res.visually_detected);
  }

  // 3) Nighttime with flashlight ON at 25 m -> visually detected.
  {
    StealthEnvironmentParams p{};
    p.ambient_darkness = 1.0;
    p.target_crouching = true;
    p.target_flashlight_on = true;
    const StealthDetectionResult res =
        StealthSensorModel::evaluate(observer_eye, target_25m, open_bvh, nullptr, p);
    assert(res.effective_vision_range_m >= 25.0);
    assert(res.visually_detected);
  }

  // 4) Firing unsuppressed vs suppressed at 30 m behind cover.
  {
    std::vector<Triangle> cover_tris = open_bvh.triangles();
    appendBoxTriangles(cover_tris, {12.0, 1.5, 0.0}, {0.3, 1.5, 3.0}, 2,
                       CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.6);
    Bvh3D cover_bvh{};
    cover_bvh.build(std::move(cover_tris));

    StealthEnvironmentParams unsuppressed{};
    unsuppressed.ambient_darkness = 0.0;
    unsuppressed.target_firing_recently = true;
    unsuppressed.target_suppressed = false;
    unsuppressed.base_hearing_range_m = 50.0;
    const StealthDetectionResult r_unsup = StealthSensorModel::evaluate(
        observer_eye, target_30m, cover_bvh, nullptr, unsuppressed);
    assert(!r_unsup.visually_detected);
    assert(r_unsup.acoustically_detected);

    StealthEnvironmentParams suppressed = unsuppressed;
    suppressed.target_suppressed = true;
    const StealthDetectionResult r_sup = StealthSensorModel::evaluate(
        observer_eye, target_30m, cover_bvh, nullptr, suppressed);
    assert(!r_sup.visually_detected);
    assert(!r_sup.acoustically_detected);
  }

  std::printf("[PASS] StealthSensorModel day/night, crouch, flashlight, suppressor checks\n");
}

void testRespawnSystemReviveInsuranceAndBeacons() {
  // --- Part A: Downed -> Ally Revive restores 45 HP and Alive phase ---
  {
    AuthoritativeCellWorld world{};
    const EntityId player_id = world.spawnPlayer({10.0, 0.0, 0.0}, 0);

    RespawnSystem respawn{};
    respawn.registerPlayer(player_id, "ALPHA");

    respawn.enterDowned(player_id, 15.0);
    const PlayerLifeState* st = respawn.findPlayerState(player_id);
    assert(st != nullptr);
    assert(st->phase == PlayerLifePhase::Downed);
    assert(std::abs(st->bleedout_remaining_s - 15.0) < 1e-6);

    const Vec3 downed_pos{10.0, 0.0, 0.0};
    const Vec3 ally_pos{11.5, 0.0, 0.0};  // Within 2.8 m.

    bool revived = false;
    for (int i = 0; i < 180 && !revived; ++i) {
      revived = respawn.stepAllyRevive(player_id, downed_pos, ally_pos, true, kFixedDt, world);
    }
    assert(revived);
    st = respawn.findPlayerState(player_id);
    assert(st != nullptr);
    assert(st->phase == PlayerLifePhase::Alive);
    assert(st->spawn_grace_remaining_s > 1.0);
    const auto* slot = world.findPlayer(player_id);
    assert(slot != nullptr);
    assert(slot->character.alive);
    assert(std::abs(slot->character.health - 45.0f) < 1e-3f);
  }

  // --- Part B: Downed -> Bleedout expiry -> DeadAwaitingRespawn + insured loot mail ---
  {
    AuthoritativeCellWorld world{};
    const EntityId player_id = world.spawnPlayer({0.0, 0.0, 0.0}, 0);

    RespawnSystem respawn{};
    respawn.registerPlayer(player_id, "BRAVO");

    std::uint32_t wallet = 1000u;
    std::uint32_t cost = 0u;
    // backpack_value 1000 -> 18% = 180 credits.
    assert(respawn.purchaseGearInsurance(player_id, 1000u, wallet, &cost));
    assert(cost == 180u);
    assert(wallet == 820u);
    const PlayerLifeState* st = respawn.findPlayerState(player_id);
    assert(st != nullptr && st->gear_insured);

    PlayerInventory inv{};
    LootItem intel{};
    intel.item_id = 77;
    intel.kind = LootItemKind::ValuableIntel;
    intel.quantity = 1;
    intel.value_credits = 1000;
    intel.label = "Gas Mask Intel";
    inv.backpack.push_back(intel);

    ParcelMailBox mail_box{};
    respawn.enterDowned(player_id, 1.0);

    double now_s = 0.0;
    for (int i = 0; i < 90; ++i) {
      now_s += kFixedDt;
      respawn.step(kFixedDt, world, &inv, &mail_box, now_s);
    }

    st = respawn.findPlayerState(player_id);
    assert(st != nullptr);
    assert(st->phase == PlayerLifePhase::DeadAwaitingRespawn);
    assert(!st->gear_insured);
    assert(inv.backpack.empty());

    const std::vector<MailParcel> inbox = mail_box.inboxFor("BRAVO");
    assert(inbox.size() == 1u);
    assert(inbox[0].kind == ParcelKind::InsuranceReturn);
    assert(inbox[0].sender == "RECOVERY DRONE");
    assert(inbox[0].subject == "INSURED GEAR RECOVERY");
    assert(inbox[0].items.size() == 1u);

    std::uint32_t claim_wallet = 0u;
    assert(mail_box.claimParcel(inbox[0].parcel_id, "BRAVO", inv, claim_wallet));
    assert(inv.backpack.size() == 1u);
    assert(inv.backpack[0].item_id == 77u);
  }

  // --- Part C: Deploy Squad Rally, available beacons, respawn at rally + cooldown ---
  {
    AuthoritativeCellWorld world{};
    const EntityId player_id = world.spawnPlayer({0.0, 0.0, 20.0}, 0);

    RespawnSystem respawn{};
    respawn.registerPlayer(player_id, "CHARLIE");

    (void)respawn.registerBeacon(RespawnBeaconKind::SafeCamp, "SAFE CAMP",
                                 {0.0, 0.0, 0.0}, 0, kInvalidEntityId, 5.0, 0u);
    (void)respawn.registerBeacon(RespawnBeaconKind::Clinic, "FIELD CLINIC",
                                 {4.0, 0.0, 0.0}, 0, kInvalidEntityId, 8.0, 50u);
    const std::uint32_t rally_id = respawn.deploySquadRallyBeacon(
        player_id, 0, {12.0, 0.0, 5.0}, 10.0);
    assert(rally_id != 0u);

    const std::vector<RespawnBeacon> avail = respawn.availableBeaconsForTeam(0);
    assert(avail.size() == 3u);

    bool has_safe_camp = false;
    bool has_rally = false;
    bool has_clinic = false;
    for (const RespawnBeacon& b : avail) {
      if (b.kind == RespawnBeaconKind::SafeCamp) has_safe_camp = true;
      if (b.kind == RespawnBeaconKind::SquadRally) has_rally = true;
      if (b.kind == RespawnBeaconKind::Clinic) has_clinic = true;
    }
    assert(has_safe_camp && has_rally && has_clinic);

    respawn.confirmDeath(player_id, nullptr, nullptr, 0.0, 2.0);
    std::string msg;
    // Lockout active -> respawn must be refused.
    assert(!respawn.respawnAtBeacon(player_id, rally_id, world, nullptr, 3.0, &msg));

    for (int i = 0; i < 130; ++i) {
      respawn.step(kFixedDt, world);
    }

    std::uint32_t wallet = 100u;
    assert(respawn.respawnAtBeacon(player_id, rally_id, world, &wallet, 3.0, &msg));

    const auto* slot = world.findPlayer(player_id);
    assert(slot != nullptr);
    assert(std::abs(slot->character.position.x - 12.0) < 1e-6);
    assert(std::abs(slot->character.position.z - 5.0) < 1e-6);
    assert(slot->character.alive);
    assert(respawn.isInSpawnGrace(player_id));
    const PlayerLifeState* st = respawn.findPlayerState(player_id);
    assert(st != nullptr && st->phase == PlayerLifePhase::Alive);
    assert(std::abs(st->spawn_grace_remaining_s - 3.0) < 1e-6);

    for (const RespawnBeacon& b : respawn.beacons()) {
      if (b.beacon_id == rally_id) {
        assert(b.remaining_cooldown_s > 9.0);
      }
    }

    // Second immediate respawn must fail due to rally cooldown.
    respawn.confirmDeath(player_id, nullptr, nullptr, 1.0, 0.0);
    assert(!respawn.respawnAtBeacon(player_id, rally_id, world, &wallet, 3.0, &msg));
  }

  std::printf("[PASS] RespawnSystem revive, bleedout insurance mail, rally beacon & cooldown\n");
}

}  // namespace

int main() {
  testParkhausNavMeshAndPathfinding();
  testStealthSensorModel();
  testRespawnSystemReviveInsuranceAndBeacons();
  std::printf("respawn_navmesh_stealth_test passed\n");
  return 0;
}
