// SPDX-License-Identifier: AGPL-3.0-only

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/squad_ai_and_contracts.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::spatial;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (0)

[[nodiscard]] bool approx(double a, double b, double eps = 1e-4) noexcept {
  return std::abs(a - b) <= eps;
}

[[nodiscard]] bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

/** Large walkable concrete floor with its top surface at y = 0. */
void appendFloor(std::vector<Triangle>& tris) {
  appendBoxTriangles(tris, Vec3{0.0, -0.25, 0.0}, Vec3{30.0, 0.25, 30.0}, 9000,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
}

void appendBox(std::vector<Triangle>& tris,
               const Vec3& center,
               const Vec3& half_extents,
               EntityId id) {
  appendBoxTriangles(tris, center, half_extents, id, CollisionLayer::kWorldStatic,
                     MaterialSurfaceId::Concrete, half_extents.z * 2.0);
}

// ---------------------------------------------------------------------------
// 1. Squad Order Names, ALPHA-2 Follow, Commo-Rose Orders, Combat & Revive
// ---------------------------------------------------------------------------

void testSquadmateOrdersFollowCombatAndRevive() {
  CHECK(std::string(squadOrderName(SquadOrderKind::Follow)) == "FOLLOW");
  CHECK(std::string(squadOrderName(SquadOrderKind::HoldPosition)) == "HOLD POSITION");
  CHECK(std::string(squadOrderName(SquadOrderKind::Assault)) == "ASSAULT");
  CHECK(std::string(squadOrderName(SquadOrderKind::CoverSector)) == "COVER SECTOR");
  CHECK(std::string(squadOrderName(SquadOrderKind::RevivePlayer)) == "REVIVE ME");

  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  SquadAiAndContractsSystem sys;
  sys.initForArena(Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 3.2, -14.0}, Vec3{0.0, 6.4, -26.0});

  const AlliedSquadmate& ally = sys.squadmate();
  CHECK(ally.active);
  CHECK(ally.alive);
  CHECK(ally.callsign == "ALPHA-2");
  CHECK(approx(ally.health, 120.0));
  CHECK(ally.order == SquadOrderKind::Follow);
  CHECK(approx(distance(ally.position, Vec3{0.0, 0.0, 0.0}), 2.5, 0.1));

  // Follow order should move ALPHA-2 when the player moves forward.
  const Vec3 player_moved{0.0, 0.0, -6.0};
  for (int i = 0; i < 90; ++i) {
    sys.step(1.0 / 60.0, player_moved, true, false, bvh);
  }
  CHECK(distance(sys.squadmate().position, player_moved + Vec3{0.0, 0.0, 2.8}) < 1.2);

  // Issue all 5 Commo-Rose orders and verify radio replies and anchors.
  const std::string reply_follow =
      sys.issueSquadOrder(SquadOrderKind::Follow, player_moved, Vec3{0.0, 0.0, -10.0});
  CHECK(contains(reply_follow, "ALPHA-2: ROGER"));
  CHECK(sys.squadmate().order == SquadOrderKind::Follow);
  CHECK(approx(distance(sys.squadmate().order_anchor, player_moved), 0.0, 1e-6));

  const std::string reply_hold =
      sys.issueSquadOrder(SquadOrderKind::HoldPosition, player_moved, Vec3{3.0, 0.0, -5.0});
  CHECK(contains(reply_hold, "HOLDING SECTOR"));
  CHECK(approx(distance(sys.squadmate().order_anchor, Vec3{3.0, 0.0, -5.0}), 0.0, 1e-6));

  const std::string reply_assault =
      sys.issueSquadOrder(SquadOrderKind::Assault, player_moved, Vec3{4.0, 0.0, -8.0});
  CHECK(contains(reply_assault, "MOVING TO ASSAULT"));
  CHECK(approx(distance(sys.squadmate().order_anchor, Vec3{4.0, 0.0, -8.0}), 0.0, 1e-6));

  const std::string reply_cover =
      sys.issueSquadOrder(SquadOrderKind::CoverSector, player_moved, Vec3{-2.0, 0.0, -7.0});
  CHECK(contains(reply_cover, "COVERING LINE OF FIRE"));
  CHECK(approx(distance(sys.squadmate().order_anchor, Vec3{-2.0, 0.0, -7.0}), 0.0, 1e-6));

  const std::string reply_revive =
      sys.issueSquadOrder(SquadOrderKind::RevivePlayer, player_moved, Vec3{0.0, 0.0, 0.0});
  CHECK(contains(reply_revive, "MOVING TO REVIVE"));
  CHECK(approx(distance(sys.squadmate().order_anchor, player_moved), 0.0, 1e-6));

  // Combat support: ALPHA-2 turns toward and shoots a hostile bot in AuthoritativeCellWorld.
  sys.issueSquadOrder(SquadOrderKind::HoldPosition, player_moved, Vec3{0.0, 0.0, -6.0});
  net::AuthoritativeCellWorld world;
  const EntityId bot_id = world.spawnPatrolBot(Vec3{0.0, 0.0, -6.0}, Vec3{0.0, 0.0, -12.0}, 0.0, 1);
  // Move ALPHA-2 to a known spot near the player.
  sys.respawnSquadmate(Vec3{-2.0, 0.0, -6.0});
  sys.issueSquadOrder(SquadOrderKind::HoldPosition, Vec3{-2.0, 0.0, -6.0},
                      sys.squadmate().position);

  const float bot_hp_start = world.findPlayer(bot_id)->character.health;
  bool fired_any = false;
  for (int i = 0; i < 40; ++i) {
    const SquadContractTickOutput out =
        sys.step(1.0 / 60.0, Vec3{-2.0, 0.0, -6.0}, true, false, bvh, nullptr, &world);
    if (out.squadmate_fired) {
      fired_any = true;
      CHECK(approx(distance(out.squadmate_target, Vec3{0.0, 1.25, -6.0}), 0.0, 0.05));
    }
  }
  CHECK(fired_any);
  const auto* bot_after = world.findPlayer(bot_id);
  CHECK(bot_after != nullptr);
  CHECK(bot_after->character.health < bot_hp_start);

  // Revive downed operator: ALPHA-2 sprints over and revives within ~2.8s.
  const Vec3 downed_pos{6.0, 0.0, 2.0};
  bool revived = false;
  bool revive_log_seen = false;
  for (int i = 0; i < 480 && !revived; ++i) {
    const SquadContractTickOutput out =
        sys.step(1.0 / 60.0, downed_pos, false, true, bvh, nullptr, nullptr);
    if (out.player_revived_by_ally) {
      revived = true;
      for (const std::string& msg : out.log_messages) {
        if (contains(msg, "OPERATOR REVIVED")) {
          revive_log_seen = true;
        }
      }
    }
  }
  CHECK(revived);
  CHECK(revive_log_seen);

  // Simulate death and respawn near player.
  sys.issueSquadOrder(SquadOrderKind::HoldPosition, downed_pos, downed_pos);
  sys.respawnSquadmate(downed_pos);
  CHECK(sys.squadmate().alive);
  CHECK(approx(sys.squadmate().health, 120.0));
  CHECK(distance(sys.squadmate().position, downed_pos + Vec3{2.0, 0.0, 1.5}) < 1e-4);

  std::printf("[PASS] ALPHA-2 orders, follow, combat support, revive, and respawn\n");
}

// ---------------------------------------------------------------------------
// 2. Multi-Stage Raid Contract Progression
// ---------------------------------------------------------------------------

void testMultiStageRaidContract() {
  std::vector<Triangle> tris;
  appendFloor(tris);
  Bvh3D bvh;
  bvh.build(std::move(tris));

  InteractiveWorldSystem iw;
  SquadAiAndContractsSystem sys;
  const Vec3 spawn_pos{0.0, 0.0, 0.0};
  const Vec3 mid_floor_pos{0.0, 3.2, -14.0};
  const Vec3 rooftop_pos{0.0, 6.4, -26.0};
  sys.initForArena(spawn_pos, mid_floor_pos, rooftop_pos);

  CHECK(sys.contract().stage == RaidContractStage::Inactive);
  CHECK(approx(sys.contractProgressRatio(), 0.0, 1e-6));

  const std::string start_msg = sys.startRaidContract();
  CHECK(contains(start_msg, "STAGE 1/3"));
  CHECK(sys.contract().stage == RaidContractStage::FindKeycard);
  CHECK(approx(sys.contractProgressRatio(), 0.15, 1e-6));

  // Stage 1: walk near the keycard position.
  const Vec3 keycard_pos = sys.contract().keycard_pos;
  const SquadContractTickOutput s1 =
      sys.step(0.1, keycard_pos, true, false, bvh, &iw);
  CHECK(sys.contract().stage == RaidContractStage::HackTerminal);
  CHECK(sys.contract().keycard_collected);
  CHECK(iw.hasKeycard(101));
  CHECK(s1.contract_stage_advanced);
  CHECK(contains(sys.contractObjectiveLabel(), "DEFEND SECURITY TERMINAL"));
  CHECK(approx(sys.contractProgressRatio(), 0.33, 1e-3));

  // Stage 2: stay within 8.5 m of the terminal for 25s, verifying defense waves trigger.
  int wave_triggers = 0;
  bool reached_extract = false;
  for (int i = 0; i < 300; ++i) {
    const SquadContractTickOutput out = sys.step(0.1, mid_floor_pos, true, false, bvh, &iw);
    if (out.spawn_defense_wave_now) {
      ++wave_triggers;
      CHECK(distance(out.defense_wave_pos, mid_floor_pos) < 1e-4);
    }
    if (sys.contract().stage == RaidContractStage::ExtractRooftop) {
      reached_extract = true;
    }
  }
  CHECK(reached_extract);
  CHECK(wave_triggers == 3);
  CHECK(contains(sys.contractObjectiveLabel(), "ROOFTOP EXTRACTION"));
  CHECK(approx(sys.contractProgressRatio(), 0.85, 1e-6));

  // Stage 3: reach rooftop extraction.
  const SquadContractTickOutput s3 =
      sys.step(0.1, rooftop_pos, true, false, bvh, &iw);
  CHECK(sys.contract().stage == RaidContractStage::Completed);
  CHECK(s3.contract_completed_now);
  CHECK(approx(sys.contractProgressRatio(), 1.0, 1e-6));
  bool complete_log = false;
  for (const std::string& msg : s3.log_messages) {
    if (contains(msg, "CONTRACT COMPLETE") && contains(msg, "+1500 CR") &&
        contains(msg, "+450 XP")) {
      complete_log = true;
    }
  }
  CHECK(complete_log);

  std::printf("[PASS] Multi-stage Raid Contract progression\n");
}

// ---------------------------------------------------------------------------
// 3. Killhouse Time-Trial Shooting Course + No-Shoot Penalty
// ---------------------------------------------------------------------------

void testKillhouseTrialAndNoShootPenalty() {
  SquadAiAndContractsSystem sys;
  const Vec3 origin{0.0, 1.5, 0.0};
  const std::string start_msg = sys.startKillhouseTrial(origin, 0.0);
  CHECK(contains(start_msg, "KILLHOUSE"));
  CHECK(sys.killhouse().active);
  CHECK(!sys.killhouse().finished);
  CHECK(sys.killhouse().targets.size() == 6);
  CHECK(sys.remainingKillhouseHostiles() == 4);

  // Advance timer a bit with Bvh3D empty.
  Bvh3D empty_bvh;
  for (int i = 0; i < 20; ++i) {
    sys.step(0.1, origin, true, false, empty_bvh);
  }
  CHECK(approx(sys.killhouse().elapsed_s, 2.0, 1e-4));

  // Hit a no-shoot target first to test +3.0s penalty.
  Vec3 no_shoot_pos{};
  for (const KillhouseTarget& t : sys.killhouse().targets) {
    if (t.is_no_shoot) {
      no_shoot_pos = t.position;
      break;
    }
  }
  const Vec3 to_no_shoot = normalized(no_shoot_pos - origin);
  std::string log_msg;
  const bool hit_penalty = sys.recordKillhouseShot(origin, to_no_shoot, 100.0, &log_msg);
  CHECK(hit_penalty);
  CHECK(sys.killhouse().no_shoot_hits == 1);
  CHECK(approx(sys.killhouse().penalty_s, 3.0, 1e-6));
  CHECK(contains(log_msg, "NO-SHOOT PENALTY +3.0s"));
  CHECK(sys.remainingKillhouseHostiles() == 4);

  // Shoot all 4 hostile targets (slightly off-center on the first to check MOA > 0).
  int hostile_idx = 0;
  for (const KillhouseTarget& t : sys.killhouse().targets) {
    if (t.is_no_shoot) {
      continue;
    }
    Vec3 dir = normalized(t.position - origin);
    if (hostile_idx == 0) {
      // Aim slightly off center inside the 0.42 m sphere to produce non-zero MOA.
      const Vec3 right = normalized(cross(dir, {0.0, 1.0, 0.0}), {1.0, 0.0, 0.0});
      const Vec3 off_target = t.position + right * 0.08;
      dir = normalized(off_target - origin);
    }
    const bool hit = sys.recordKillhouseShot(origin, dir, 100.0, &log_msg);
    CHECK(hit);
    ++hostile_idx;
  }

  CHECK(sys.killhouse().finished);
  CHECK(!sys.killhouse().active);
  CHECK(sys.killhouse().hostile_hits == 4);
  CHECK(sys.remainingKillhouseHostiles() == 0);
  CHECK(sys.killhouse().shots_fired == 5);
  CHECK(sys.killhouse().computed_moa > 0.0);
  CHECK(std::isfinite(sys.killhouse().computed_moa));
  CHECK(approx(sys.killhouse().elapsed_s, 2.0, 1e-4));

  // Further shots after finishing are rejected.
  CHECK(!sys.recordKillhouseShot(origin, {0.0, 0.0, -1.0}, 100.0, nullptr));

  std::printf("[PASS] Killhouse Time-Trial targets, MOA, and no-shoot penalty\n");
}

// ---------------------------------------------------------------------------
// 4. Server / Room Browser Catalog
// ---------------------------------------------------------------------------

void testServerBrowserCatalog() {
  SquadAiAndContractsSystem sys;
  sys.initForArena(Vec3{0.0, 0.0, 0.0}, Vec3{0.0, 3.2, -14.0}, Vec3{0.0, 6.4, -26.0});

  const auto& servers = sys.serverBrowser();
  CHECK(servers.size() == 4);
  bool found_solo = false;
  bool found_local_ws = false;
  bool found_bau = false;
  bool found_prk = false;

  for (const ServerBrowserEntry& entry : servers) {
    CHECK(!entry.room_code.empty());
    CHECK(!entry.name.empty());
    CHECK(!entry.map_name.empty());
    CHECK(!entry.ws_url.empty());
    CHECK(entry.players >= 1);
    CHECK(entry.max_players >= entry.players);
    CHECK(entry.ping_ms >= 1);

    if (entry.room_code == "SOLO-01" && entry.is_local) {
      found_solo = true;
    }
    if (entry.room_code == "LOCAL-WS" && entry.ws_url == "ws://127.0.0.1:27016") {
      found_local_ws = true;
    }
    if (entry.room_code == "BAU-EXT") {
      found_bau = true;
    }
    if (entry.room_code == "PRK-TAC") {
      found_prk = true;
    }
  }
  CHECK(found_solo);
  CHECK(found_local_ws);
  CHECK(found_bau);
  CHECK(found_prk);

  std::printf("[PASS] Server Browser 4 default room entries\n");
}

}  // namespace

int main() {
  testSquadmateOrdersFollowCombatAndRevive();
  testMultiStageRaidContract();
  testKillhouseTrialAndNoShootPenalty();
  testServerBrowserCatalog();
  std::printf("ALL squad_ai_and_contracts tests PASSED.\n");
  return 0;
}
