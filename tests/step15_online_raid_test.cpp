// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/online_raid_ux.hpp"
#include "net/bitstream.hpp"
#include "net/net_protocol.hpp"
#include "net/sim_loopback.hpp"

namespace {

using namespace shooter;
using namespace shooter::net;
using namespace shooter::gameplay;

bool nearlyEqual(double a, double b, double eps) {
  return std::abs(a - b) <= eps;
}

void testTacticalBitpackReplication() {
  // 1) Full snapshot bitpack round-trip with all tactical flags active.
  WorldSnapshotPacket full_snap{};
  full_snap.server_tick = 420;
  full_snap.server_time_s = 7.0;
  full_snap.last_processed_input_seq = 99;

  for (EntityId id = 1; id <= 8; ++id) {
    ReplicatedEntityState e{};
    e.entity_id = id;
    e.position = {static_cast<double>(id) * 2.0 - 6.0, 0.5, -3.25};
    e.velocity = {0.5, -0.1, 1.25};
    e.yaw_rad = 0.4f;
    e.pitch_rad = -0.2f;
    e.stance = Stance::Standing;
    e.health = 100.0f;
    e.armor = 50.0f;
    e.alive = true;
    e.team_id = static_cast<std::uint8_t>(id % 2);
    e.ammo_in_mag = 30;
    e.round_in_chamber = true;
    e.weapon_phase = weapons::WeaponPhase::Ready;
    if (id % 2 == 0) {
      e.tactical_flags = static_cast<std::uint16_t>(
          TacticalNetFlag::kAutoPeek | TacticalNetFlag::kBlindFire |
          TacticalNetFlag::kCantedSight | TacticalNetFlag::kFlashlight |
          TacticalNetFlag::kLaser | TacticalNetFlag::kOnLadder |
          TacticalNetFlag::kOnZipline | TacticalNetFlag::kScopingGlint);
      e.lean_q = static_cast<std::int8_t>(-100 + static_cast<int>(id) * 20);
      e.peek_y_q = static_cast<std::uint8_t>(id * 30);
      e.active_weapon_id = static_cast<std::uint8_t>(1u + (id % 7u));
    }
    full_snap.entities.push_back(e);
  }

  BitWriter full_writer;
  encodeSnapshot(full_snap, full_writer);
  const double bytes_per_entity =
      static_cast<double>(full_writer.byteLength()) /
      static_cast<double>(full_snap.entities.size());
  std::printf("[step15_net] full snapshot = %zu bytes for %zu entities (%.2f B/entity)\n",
              full_writer.byteLength(), full_snap.entities.size(), bytes_per_entity);
  assert(bytes_per_entity < 40.0);

  WorldSnapshotPacket decoded_full{};
  BitReader full_reader(full_writer.bytes());
  assert(decodeSnapshot(full_reader, decoded_full));
  assert(!full_reader.overflow());
  assert(decoded_full.entities.size() == full_snap.entities.size());
  for (std::size_t i = 0; i < full_snap.entities.size(); ++i) {
    const auto& a = full_snap.entities[i];
    const auto& b = decoded_full.entities[i];
    assert(a.entity_id == b.entity_id);
    assert(a.tactical_flags == b.tactical_flags);
    assert(a.lean_q == b.lean_q);
    assert(a.peek_y_q == b.peek_y_q);
    assert(a.active_weapon_id == b.active_weapon_id);
  }

  // 2) Delta snapshot: unchanged entity takes zero extra tactical bytes.
  WorldSnapshotPacket base_snap{};
  base_snap.server_tick = 100;
  base_snap.server_time_s = 1.666;
  base_snap.last_processed_input_seq = 10;

  ReplicatedEntityState base_ent{};
  base_ent.entity_id = 77;
  base_ent.position = {4.0, 0.0, -2.0};
  base_ent.velocity = {0.0, 0.0, 0.0};
  base_ent.yaw_rad = 0.5f;
  base_ent.pitch_rad = -0.1f;
  base_ent.stance = Stance::Crouching;
  base_ent.health = 90.0f;
  base_ent.armor = 40.0f;
  base_ent.alive = true;
  base_ent.team_id = 0;
  base_ent.ammo_in_mag = 20;
  base_ent.round_in_chamber = true;
  base_ent.weapon_phase = weapons::WeaponPhase::Ready;
  base_ent.tactical_flags = static_cast<std::uint16_t>(
      TacticalNetFlag::kAutoPeek | TacticalNetFlag::kCantedSight |
      TacticalNetFlag::kLaser);
  base_ent.lean_q = 67;
  base_ent.peek_y_q = 140;
  base_ent.active_weapon_id = 3;
  base_snap.entities.push_back(base_ent);

  BitWriter base_writer;
  encodeDeltaSnapshot(base_snap, nullptr, base_writer);
  WorldSnapshotPacket decoded_base{};
  BitReader base_reader(base_writer.bytes());
  assert(decodeDeltaSnapshot(base_reader, nullptr, decoded_base));
  assert(!base_reader.overflow());
  assert(decoded_base.entities.size() == 1u);
  assert(decoded_base.entities[0].tactical_flags == base_ent.tactical_flags);
  assert(decoded_base.entities[0].lean_q == base_ent.lean_q);
  assert(decoded_base.entities[0].peek_y_q == base_ent.peek_y_q);
  assert(decoded_base.entities[0].active_weapon_id == base_ent.active_weapon_id);

  // Unchanged delta snapshot against baseline.
  WorldSnapshotPacket unchanged_snap = base_snap;
  unchanged_snap.server_tick = 101;
  BitWriter unchanged_delta_writer;
  encodeDeltaSnapshot(unchanged_snap, &base_snap, unchanged_delta_writer);
  WorldSnapshotPacket decoded_unchanged{};
  BitReader unchanged_reader(unchanged_delta_writer.bytes());
  assert(decodeDeltaSnapshot(unchanged_reader, &base_snap, decoded_unchanged));
  assert(!unchanged_reader.overflow());
  // Single-entity delta omits all unchanged body/tactical fields (still smaller than baseline).
  assert(unchanged_delta_writer.byteLength() < base_writer.byteLength());
  assert(decoded_unchanged.entities.size() == 1u);
  assert(decoded_unchanged.entities[0].tactical_flags == base_ent.tactical_flags);
  assert(decoded_unchanged.entities[0].lean_q == base_ent.lean_q);
  assert(decoded_unchanged.entities[0].peek_y_q == base_ent.peek_y_q);
  assert(decoded_unchanged.entities[0].active_weapon_id == base_ent.active_weapon_id);

  // Multi-entity unchanged delta compression (< 50% of full baseline snapshot).
  WorldSnapshotPacket multi_next = full_snap;
  multi_next.server_tick = 421;
  BitWriter multi_base_writer;
  encodeDeltaSnapshot(full_snap, nullptr, multi_base_writer);
  BitWriter multi_delta_writer;
  encodeDeltaSnapshot(multi_next, &full_snap, multi_delta_writer);
  assert(multi_delta_writer.byteLength() < multi_base_writer.byteLength() / 2u);

  // Changed tactical delta snapshot.
  WorldSnapshotPacket changed_snap = base_snap;
  changed_snap.server_tick = 102;
  changed_snap.entities[0].tactical_flags = static_cast<std::uint16_t>(
      TacticalNetFlag::kBlindFire | TacticalNetFlag::kFlashlight |
      TacticalNetFlag::kOnLadder | TacticalNetFlag::kOnZipline |
      TacticalNetFlag::kScopingGlint);
  changed_snap.entities[0].lean_q = -88;
  changed_snap.entities[0].peek_y_q = 255;
  changed_snap.entities[0].active_weapon_id = 7;

  BitWriter changed_delta_writer;
  encodeDeltaSnapshot(changed_snap, &base_snap, changed_delta_writer);
  WorldSnapshotPacket decoded_changed{};
  BitReader changed_reader(changed_delta_writer.bytes());
  assert(decodeDeltaSnapshot(changed_reader, &base_snap, decoded_changed));
  assert(!changed_reader.overflow());
  assert(changed_delta_writer.byteLength() > unchanged_delta_writer.byteLength());
  assert(decoded_changed.entities.size() == 1u);
  assert(decoded_changed.entities[0].tactical_flags ==
         changed_snap.entities[0].tactical_flags);
  assert(decoded_changed.entities[0].lean_q == changed_snap.entities[0].lean_q);
  assert(decoded_changed.entities[0].peek_y_q == changed_snap.entities[0].peek_y_q);
  assert(decoded_changed.entities[0].active_weapon_id ==
         changed_snap.entities[0].active_weapon_id);

  // 3) AuthoritativeCellWorld setPlayerTacticalState + ADS input reflection.
  AuthoritativeCellWorld world;
  const EntityId pid = world.spawnPlayer({0.0, 0.0, 0.0}, 0);
  world.setPlayerTacticalState(
      pid,
      static_cast<std::uint16_t>(TacticalNetFlag::kAutoPeek |
                                 TacticalNetFlag::kScopingGlint),
      45, 120);
  const WorldSnapshotPacket snap1 = world.buildSnapshotFor(pid);
  assert(snap1.entities.size() == 1u);
  assert(snap1.entities[0].tactical_flags ==
         static_cast<std::uint16_t>(TacticalNetFlag::kAutoPeek |
                                    TacticalNetFlag::kScopingGlint));
  assert(snap1.entities[0].lean_q == 45);
  assert(snap1.entities[0].peek_y_q == 120);
  assert(snap1.entities[0].active_weapon_id == 1u);

  InputCmd ads_cmd{};
  ads_cmd.tick = world.currentTick();
  ads_cmd.sequence = 1;
  ads_cmd.buttons = InputButton::kAds;
  world.submitInput(pid, ads_cmd);
  world.stepTick();
  const WorldSnapshotPacket snap2 = world.buildSnapshotFor(pid);
  assert(snap2.entities.size() == 1u);
  assert((snap2.entities[0].tactical_flags & TacticalNetFlag::kAds) != 0u);
  assert((snap2.entities[0].tactical_flags & TacticalNetFlag::kAutoPeek) != 0u);
}

void testWorldSyncEventsStep15() {
  ServerWorldEventsPacket pkt{};
  pkt.server_tick = 512;

  const WorldSyncEventKind step15_kinds[] = {
      WorldSyncEventKind::WindowShattered,
      WorldSyncEventKind::LightShattered,
      WorldSyncEventKind::GadgetPlaced,
      WorldSyncEventKind::DoorBreached,
      WorldSyncEventKind::TacticalRadioPing,
      WorldSyncEventKind::ModeChanged,
      WorldSyncEventKind::DroneTelemetry,
  };

  std::uint32_t target = 100;
  for (WorldSyncEventKind kind : step15_kinds) {
    WorldSyncEvent ev{};
    ev.kind = kind;
    ev.target_id = target++;
    ev.actor_id = static_cast<EntityId>(target * 3u);
    ev.position = {static_cast<double>(target) * 0.5,
                   static_cast<double>(target) * 0.25,
                   -static_cast<double>(target) * 0.125};
    ev.team_id = static_cast<std::uint8_t>(target % 3u);
    pkt.events.push_back(ev);
  }

  BitWriter writer;
  encodeWorldEvents(pkt, writer);
  ServerWorldEventsPacket decoded{};
  BitReader reader(writer.bytes());
  assert(decodeWorldEvents(reader, decoded));
  assert(!reader.overflow());
  assert(decoded.server_tick == pkt.server_tick);
  assert(decoded.events.size() == pkt.events.size());
  for (std::size_t i = 0; i < pkt.events.size(); ++i) {
    assert(decoded.events[i].kind == pkt.events[i].kind);
    assert(decoded.events[i].target_id == pkt.events[i].target_id);
    assert(decoded.events[i].actor_id == pkt.events[i].actor_id);
    assert(nearlyEqual(decoded.events[i].position.x, pkt.events[i].position.x, 1e-4));
    assert(nearlyEqual(decoded.events[i].position.y, pkt.events[i].position.y, 1e-4));
    assert(nearlyEqual(decoded.events[i].position.z, pkt.events[i].position.z, 1e-4));
    assert(decoded.events[i].team_id == pkt.events[i].team_id);
  }
}

void testOnlineRaidUxSystem() {
  OnlineRaidUxSystem ux;
  ux.reset("BAUNATAL ZOB");
  assert(ux.lobby().map_name == "BAUNATAL ZOB");
  assert(ux.lobby().selected_mode == OnlineMatchMode::PvPvEExtraction);
  assert(ux.lobby().max_players == 16);

  assert(std::string(onlineMatchModeName(OnlineMatchMode::CoopRaid)) == "CO-OP RAID");
  assert(std::string(onlineMatchModeName(OnlineMatchMode::PvPvEExtraction)) ==
         "PvPvE EXTRACTION");
  assert(std::string(onlineMatchModeName(OnlineMatchMode::Domination4v4)) ==
         "4v4 DOMINATION");
  assert(std::string(onlineMatchModeName(OnlineMatchMode::SniperDuel)) ==
         "SNIPER DUEL");
  assert(std::string(onlineMatchModeName(OnlineMatchMode::LairPurge)) ==
         "LAIR PURGE");
  assert(std::string(onlineMatchModeSummary(OnlineMatchMode::LairPurge)) ==
         "Destroy all anomalous mob lairs and eliminate the Grav-Behemoth");
  assert(onlineMatchModeSummary(OnlineMatchMode::CoopRaid)[0] != '\0');
  assert(onlineMatchModeSummary(OnlineMatchMode::SniperDuel)[0] != '\0');

  assert(std::string(tacticalRadioPingLabel(TacticalRadioPingKind::Enemy)) == "ENEMY");
  assert(std::string(tacticalRadioPingLabel(TacticalRadioPingKind::Sniper)) == "SNIPER");
  assert(std::string(tacticalRadioPingLabel(TacticalRadioPingKind::Breach)) == "BREACH");
  assert(std::string(tacticalRadioPingLabel(TacticalRadioPingKind::Extract)) == "EXTRACT");
  assert(std::string(tacticalRadioPingLabel(TacticalRadioPingKind::NeedHelp)) ==
         "NEED HELP");

  // Mode cycling across all 5 modes.
  assert(ux.cycleMatchMode() == "4v4 DOMINATION");
  assert(ux.cycleMatchMode() == "SNIPER DUEL");
  assert(ux.cycleMatchMode() == "LAIR PURGE");
  assert(ux.lobby().selected_mode == OnlineMatchMode::LairPurge);
  assert(ux.lobby().max_players == 4);
  assert(ux.cycleMatchMode() == "CO-OP RAID");
  assert(ux.cycleMatchMode() == "PvPvE EXTRACTION");
  assert(ux.selectMatchMode(OnlineMatchMode::CoopRaid) == "CO-OP RAID");
  assert(ux.lobby().selected_mode == OnlineMatchMode::CoopRaid);
  assert(ux.lobby().max_players == 4);

  // Room code generation & validation.
  const std::string code_a = ux.regenerateRoomCode(123456789ULL);
  const std::string code_b = ux.regenerateRoomCode(123456789ULL);
  const std::string code_c = ux.regenerateRoomCode(987654321ULL);
  assert(code_a == code_b);
  assert(code_a != code_c);
  assert(code_a.size() == 7u);
  assert(code_a.rfind("PE-", 0) == 0u);
  for (std::size_t i = 3; i < 7; ++i) {
    assert(code_a[i] >= '0' && code_a[i] <= '9');
  }
  assert(ux.lobby().room_code == code_c);
  ux.setRoomCode("  pe-9001  ");
  assert(ux.lobby().room_code == "PE-9001");

  // Scoreboard upsert, kill recording, and sorting.
  ScoreboardRow local_row{};
  local_row.entity_id = 1;
  local_row.callsign = "ALPHA-1";
  local_row.team_id = 0;
  local_row.role_tag = "LEADER";
  local_row.is_local = true;
  ux.upsertScoreboardRow(local_row);
  local_row.assists = 1;
  ux.upsertScoreboardRow(local_row);
  assert(ux.scoreboard().size() == 1u);
  assert(ux.scoreboard()[0].assists == 1u);

  ux.recordKill(1, 2, true, "ALPHA-1", "RAIDER-2");
  ux.recordKill(2, 3, false, "RAIDER-2", "ALPHA-3");
  ux.recordKill(2, 1, true, "RAIDER-2", "ALPHA-1");
  ux.recordKill(3, 2, false, "ALPHA-3", "RAIDER-2");

  // Ensure entity 2 has team 1 and entity 3 has team 0 via upsert.
  for (const auto& row : ux.scoreboard()) {
    if (row.entity_id == 2 || row.entity_id == 3) {
      ScoreboardRow updated = row;
      updated.team_id = (row.entity_id == 2u) ? 1u : 0u;
      ux.upsertScoreboardRow(updated);
    }
  }

  ux.sortScoreboard();
  assert(ux.scoreboard().size() == 3u);
  // Team 0 rows first (entities 1 and 3), then team 1.
  assert(ux.scoreboard()[0].team_id == 0u);
  assert(ux.scoreboard()[1].team_id == 0u);
  assert(ux.scoreboard()[2].team_id == 1u);
  // Within team 0: entity 1 has 1 kill + 1 headshot + 1 assist = 165,
  // entity 3 has 1 kill = 100.
  assert(ux.scoreboard()[0].entity_id == 1u);
  assert(ux.scoreboard()[0].kills == 1u);
  assert(ux.scoreboard()[0].headshots == 1u);
  assert(ux.scoreboard()[0].deaths == 1u);
  assert(ux.scoreboard()[1].entity_id == 3u);
  assert(ux.scoreboard()[1].kills == 1u);
  assert(ux.scoreboard()[1].deaths == 1u);
  assert(ux.scoreboard()[2].entity_id == 2u);
  assert(ux.scoreboard()[2].kills == 2u);
  assert(ux.scoreboard()[2].headshots == 1u);
  assert(ux.scoreboard()[2].deaths == 2u);
  assert(!ux.scoreboard()[2].alive);

  // Radio ping cap (8 active pings) and feed cap (12 lines).
  for (int i = 0; i < 10; ++i) {
    TacticalRadioPingKind kind =
        static_cast<TacticalRadioPingKind>(i % 5);
    const TacticalRadioPing ping = ux.addRadioPing(
        kind, static_cast<EntityId>(100 + i), "ALPHA-1",
        {static_cast<double>(i), 0.5, -static_cast<double>(i)});
    assert(ping.ping_id == static_cast<std::uint32_t>(i + 1));
  }
  assert(ux.radioPings().size() == 8u);
  assert(ux.radioPings().front().ping_id == 3u);
  assert(ux.radioPings().back().ping_id == 10u);
  assert(ux.radioFeed().size() == 10u);

  for (int i = 10; i < 15; ++i) {
    (void)ux.addRadioPing(
        TacticalRadioPingKind::NeedHelp, static_cast<EntityId>(100 + i),
        "ALPHA-1", {1.0, 2.0, 3.0});
  }
  assert(ux.radioFeed().size() == 12u);
  assert(ux.radioFeed().back().find("NEED HELP") != std::string::npos);

  // Step aging and pruning.
  ux.step(5.0);
  assert(ux.radioPings().size() == 8u);
  for (const auto& p : ux.radioPings()) {
    assert(nearlyEqual(p.age_s, 5.0, 1e-6));
  }
  ux.step(9.0);  // age becomes 14.0 >= lifetime 14.0 -> all expire.
  assert(ux.radioPings().empty());
}

}  // namespace

int main() {
  testTacticalBitpackReplication();
  testWorldSyncEventsStep15();
  testOnlineRaidUxSystem();
  std::printf("step15_online_raid_test: ALL PASSED\n");
  return 0;
}
