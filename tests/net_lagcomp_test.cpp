// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

#include "core/shooter_types.hpp"
#include "net/bitstream.hpp"
#include "net/hitbox_history.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace {

using namespace shooter;
using namespace shooter::net;

bool nearlyEqual(double a, double b, double eps) {
  return std::abs(a - b) <= eps;
}

void testBitstreamAndSnapshotCompactness() {
  // 1) BitWriter / BitReader exact LSB-first round-trip.
  BitWriter writer;
  writer.clear();
  writer.writeBits(0x5u, 3);
  writer.writeBits(0x15ABCu, 17);
  writer.writeU8(0x42u);
  writer.writeU16(0xBEEFu);
  writer.writeU32(0x12345678u);
  writer.writeU64(0xDEADBEEFCAFEBABEULL);
  writer.writeBool(true);
  writer.writeBool(false);
  writer.writeQuantizedFloat(12.345, -50.0, 100.0, 16);
  writer.writeQuantizedFloat(200.0, -10.0, 10.0, 12);  // Clamped to max.
  writer.writeQuantizedFloat(-500.0, -10.0, 10.0, 12); // Clamped to min.

  BitReader reader(writer.bytes());
  assert(reader.readBits(3) == 0x5u);
  assert(reader.readBits(17) == 0x15ABCu);
  assert(reader.readU8() == 0x42u);
  assert(reader.readU16() == 0xBEEFu);
  assert(reader.readU32() == 0x12345678u);
  assert(reader.readU64() == 0xDEADBEEFCAFEBABEULL);
  assert(reader.readBool() == true);
  assert(reader.readBool() == false);
  const double q1 = reader.readQuantizedFloat(-50.0, 100.0, 16);
  const double q2 = reader.readQuantizedFloat(-10.0, 10.0, 12);
  const double q3 = reader.readQuantizedFloat(-10.0, 10.0, 12);
  assert(!reader.overflow());
  assert(nearlyEqual(q1, 12.345, 0.01));
  assert(nearlyEqual(q2, 10.0, 0.01));
  assert(nearlyEqual(q3, -10.0, 0.01));

  // Overread sets overflow flag and returns 0.
  assert(reader.readBits(16) == 0u);
  assert(reader.overflow());

  // 2) Snapshot encoding compactness (< 40 bytes per entity).
  WorldSnapshotPacket snap{};
  snap.server_tick = 1200;
  snap.server_time_s = 20.0;
  snap.last_processed_input_seq = 777;

  for (EntityId id = 1; id <= 8; ++id) {
    ReplicatedEntityState e{};
    e.entity_id = id;
    e.position = {static_cast<double>(id) * 3.5 - 10.0, 0.25 * static_cast<double>(id), -5.5};
    e.velocity = {1.5, -0.2, 2.25};
    e.yaw_rad = 0.75f;
    e.pitch_rad = -0.15f;
    e.stance = Stance::Crouching;
    e.health = 87.5f;
    e.armor = 32.0f;
    e.alive = true;
    e.team_id = static_cast<std::uint8_t>(id % 2);
    e.ammo_in_mag = 24;
    e.round_in_chamber = true;
    e.weapon_phase = weapons::WeaponPhase::Ready;
    snap.entities.push_back(e);
  }

  BitWriter snap_writer;
  encodeSnapshot(snap, snap_writer);
  const double bytes_per_entity =
      static_cast<double>(snap_writer.byteLength()) /
      static_cast<double>(snap.entities.size());
  std::printf("[bitstream] snapshot size = %zu bytes for %zu entities (%.2f B/entity)\n",
              snap_writer.byteLength(), snap.entities.size(), bytes_per_entity);
  assert(bytes_per_entity < 40.0);

  WorldSnapshotPacket decoded{};
  BitReader snap_reader(snap_writer.bytes());
  assert(decodeSnapshot(snap_reader, decoded));
  assert(!snap_reader.overflow());
  assert(decoded.server_tick == snap.server_tick);
  assert(decoded.last_processed_input_seq == snap.last_processed_input_seq);
  assert(decoded.entities.size() == snap.entities.size());
  for (std::size_t i = 0; i < snap.entities.size(); ++i) {
    assert(decoded.entities[i].entity_id == snap.entities[i].entity_id);
    assert(nearlyEqual(decoded.entities[i].position.x, snap.entities[i].position.x, 0.01));
    assert(nearlyEqual(decoded.entities[i].position.y, snap.entities[i].position.y, 0.01));
    assert(nearlyEqual(decoded.entities[i].position.z, snap.entities[i].position.z, 0.01));
    assert(nearlyEqual(decoded.entities[i].yaw_rad, snap.entities[i].yaw_rad, 0.001));
    assert(decoded.entities[i].stance == snap.entities[i].stance);
    assert(nearlyEqual(decoded.entities[i].health, snap.entities[i].health, 0.5));
    assert(decoded.entities[i].ammo_in_mag == snap.entities[i].ammo_in_mag);
    assert(decoded.entities[i].round_in_chamber == snap.entities[i].round_in_chamber);
  }

  // InputCmd round-trip.
  InputCmd icmd{};
  icmd.tick = 99;
  icmd.sequence = 42;
  icmd.move_forward = 0.75f;
  icmd.move_right = -0.5f;
  icmd.yaw_rad = 1.234f;
  icmd.pitch_rad = -0.321f;
  icmd.buttons = InputButton::kFire | InputButton::kSprint;
  icmd.client_rtt_ms = 150;

  BitWriter cmd_writer;
  encodeInputCmd(icmd, cmd_writer);
  InputCmd decoded_cmd{};
  BitReader cmd_reader(cmd_writer.bytes());
  assert(decodeInputCmd(cmd_reader, decoded_cmd));
  assert(!cmd_reader.overflow());
  assert(decoded_cmd.tick == icmd.tick);
  assert(decoded_cmd.sequence == icmd.sequence);
  assert(decoded_cmd.buttons == icmd.buttons);
  assert(decoded_cmd.client_rtt_ms == icmd.client_rtt_ms);
  assert(nearlyEqual(decoded_cmd.move_forward, icmd.move_forward, 0.02));
  assert(nearlyEqual(decoded_cmd.move_right, icmd.move_right, 0.02));
  assert(nearlyEqual(decoded_cmd.yaw_rad, icmd.yaw_rad, 0.001));
  assert(nearlyEqual(decoded_cmd.pitch_rad, icmd.pitch_rad, 0.001));
}

void testSegmentCapsuleIntersection() {
  Capsule3 cap{};
  cap.a = {0.0, 0.0, 0.0};
  cap.b = {0.0, 2.0, 0.0};
  cap.radius = 0.2;

  // 1) Direct perpendicular hit at capsule midpoint.
  {
    SegmentCapsuleHit h =
        intersectSegmentCapsule({-2.0, 1.0, 0.0}, {2.0, 1.0, 0.0}, cap);
    assert(h.hit);
    assert(nearlyEqual(h.t, (2.0 - 0.2) / 4.0, 1e-6));
    assert(nearlyEqual(h.point.x, -0.2, 1e-6));
    assert(nearlyEqual(h.point.y, 1.0, 1e-6));
    assert(nearlyEqual(h.normal.x, -1.0, 1e-6));
    assert(nearlyEqual(h.normal.y, 0.0, 1e-6));
    assert(nearlyEqual(h.normal.z, 0.0, 1e-6));
  }

  // 2) Glancing chord hit.
  {
    SegmentCapsuleHit h =
        intersectSegmentCapsule({-2.0, 1.0, 0.15}, {2.0, 1.0, 0.15}, cap);
    assert(h.hit);
    assert(h.point.x < 0.0);
    assert(nearlyEqual(h.point.z, 0.15, 1e-6));
    assert(nearlyEqual(length(h.normal), 1.0, 1e-6));
    assert(nearlyEqual(dot(h.normal, {h.point.x, 0.0, h.point.z}), 0.2, 1e-6));
  }

  // 3) Clean miss.
  {
    SegmentCapsuleHit h =
        intersectSegmentCapsule({-2.0, 1.0, 0.5}, {2.0, 1.0, 0.5}, cap);
    assert(!h.hit);
  }

  // 4) Capsule endcap sphere hit.
  {
    SegmentCapsuleHit h =
        intersectSegmentCapsule({0.0, 3.0, 0.0}, {0.0, -1.0, 0.0}, cap);
    assert(h.hit);
    assert(nearlyEqual(h.point.y, 2.2, 1e-6));
    assert(nearlyEqual(h.normal.y, 1.0, 1e-6));
  }

  // 5) Segment starting inside capsule.
  {
    SegmentCapsuleHit h =
        intersectSegmentCapsule({0.05, 1.0, 0.0}, {2.0, 1.0, 0.0}, cap);
    assert(h.hit);
    assert(nearlyEqual(h.t, 0.0, 1e-9));
  }
}

struct LagCompResult {
  bool hit = false;
  float health_after = 100.0f;
  double damage_dealt = 0.0;
};

LagCompResult runLagCompShotScenario(bool lag_comp_enabled) {
  spatial::Bvh3D empty_world{};
  AuthoritativeCellWorld server;
  server.setWorldBvh(&empty_world);
  server.setLagCompensationEnabled(lag_comp_enabled);

  const Vec3 player_spawn{0.0, 0.0, 10.0};
  const Vec3 patrol_a{-18.0, 0.0, 0.0};
  const Vec3 patrol_b{18.0, 0.0, 0.0};
  const EntityId player_id = server.spawnPlayer(player_spawn, 0);
  const EntityId bot_id = server.spawnPatrolBot(patrol_a, patrol_b, 6.0, 1);

  constexpr double kRttMs = 150.0;
  constexpr double kOneWayMs = 75.0;

  NetEmulationConfig net_cfg{};
  net_cfg.one_way_latency_ms = kOneWayMs;
  net_cfg.jitter_ms = 0.0;
  net_cfg.packet_loss_ratio = 0.0;
  net_cfg.seed = 0x515151ULL;

  LoopbackNetChannel c2s;
  LoopbackNetChannel s2c;
  c2s.configure(net_cfg);
  s2c.configure(net_cfg);

  const DefaultCharacterProxy proxy{};
  bool fired_already = false;
  int tick_count = 0;

  // Run for 2.0 seconds (120 ticks). At t=1.85s (tick 111) snapshot is taken
  // and delivered to client at t=1.925s; client shoots; shot arrives at server
  // at t=2.0s (tick 120).
  for (int step = 1; step <= 125; ++step) {
    ++tick_count;
    const double now_s = static_cast<double>(tick_count) * kFixedDt;

    // Hold ADS before firing so view settles (reduces hip-fire dispersion).
    if (!fired_already && tick_count <= 15) {
      InputCmd ads_cmd{};
      ads_cmd.tick = server.currentTick();
      ads_cmd.sequence = static_cast<std::uint32_t>(tick_count);
      ads_cmd.buttons = InputButton::kAds;
      BitWriter aw;
      encodeInputCmd(ads_cmd, aw);
      c2s.send(aw.bytes(), now_s);
    }

    // Deliver client inputs that arrived at server.
    std::vector<std::vector<std::uint8_t>> in_pkts;
    c2s.receiveReady(now_s, in_pkts);
    for (const auto& bytes : in_pkts) {
      BitReader in_reader(bytes);
      InputCmd decoded{};
      if (decodeInputCmd(in_reader, decoded)) {
        server.submitInput(player_id, decoded);
      }
    }

    server.stepTick();

    // Build and send snapshot to client.
    const WorldSnapshotPacket snap = server.buildSnapshotFor(player_id);
    BitWriter snap_writer;
    encodeSnapshot(snap, snap_writer);
    s2c.send(snap_writer.bytes(), now_s);

    // Client receives delayed snapshots.
    std::vector<std::vector<std::uint8_t>> out_pkts;
    s2c.receiveReady(now_s, out_pkts);
    for (const auto& bytes : out_pkts) {
      BitReader snap_reader(bytes);
      WorldSnapshotPacket decoded_snap{};
      if (!decodeSnapshot(snap_reader, decoded_snap)) {
        continue;
      }
      if (fired_already) {
        continue;
      }

      // Wait until client receives snapshot for server tick 111 (t = 1.85s),
      // arriving at client at t = 1.925s.
      if (decoded_snap.server_tick != 111) {
        continue;
      }

      const ReplicatedEntityState* bot_in_snap = nullptr;
      for (const auto& e : decoded_snap.entities) {
        if (e.entity_id == bot_id) {
          bot_in_snap = &e;
          break;
        }
      }
      assert(bot_in_snap != nullptr);

      // Check the bot in the snapshot is at x ~ -6.9, z ~ 0
      // (-18.0 + 111 ticks * 0.1 m/tick = -6.9).
      assert(nearlyEqual(bot_in_snap->position.x, -6.9, 0.02));
      assert(nearlyEqual(bot_in_snap->position.z, 0.0, 0.02));

      // Aim from local player eye position to the bot's torso center as observed
      // in the delayed client snapshot.
      CharacterProxyState local_for_eye{};
      local_for_eye.position = player_spawn;
      local_for_eye.stance = Stance::Standing;
      const Vec3 eye = proxy.eyePosition(local_for_eye);
      const Vec3 bot_chest{bot_in_snap->position.x,
                           bot_in_snap->position.y + 1.32,
                           bot_in_snap->position.z};
      const Vec3 aim_vec = bot_chest - eye;
      const double horiz = std::hypot(aim_vec.x, aim_vec.z);

      InputCmd fire_cmd{};
      fire_cmd.tick = server.currentTick();
      fire_cmd.sequence = 1;
      fire_cmd.move_forward = 0.0f;
      fire_cmd.move_right = 0.0f;
      fire_cmd.yaw_rad = static_cast<float>(std::atan2(-aim_vec.x, -aim_vec.z));
      fire_cmd.pitch_rad = static_cast<float>(std::atan2(aim_vec.y, horiz));
      fire_cmd.buttons = InputButton::kFire | InputButton::kAds;
      fire_cmd.client_rtt_ms = static_cast<std::uint16_t>(kRttMs);

      BitWriter cmd_writer;
      encodeInputCmd(fire_cmd, cmd_writer);
      c2s.send(cmd_writer.bytes(), now_s);
      fired_already = true;
    }
  }

  assert(fired_already);
  const AuthoritativeCellWorld::PlayerSlot* bot_slot = server.findPlayer(bot_id);
  assert(bot_slot != nullptr);
  LagCompResult res{};
  res.hit = (bot_slot->character.health < 99.9f);
  res.health_after = bot_slot->character.health;
  res.damage_dealt = 100.0 - static_cast<double>(bot_slot->character.health);
  return res;
}

void testLagCompensation() {
  const LagCompResult with_lag_comp = runLagCompShotScenario(true);
  std::printf("[lagcomp] enabled=true  hit=%d health=%.2f damage=%.2f\n",
              with_lag_comp.hit ? 1 : 0,
              with_lag_comp.health_after,
              with_lag_comp.damage_dealt);
  assert(with_lag_comp.hit);
  assert(with_lag_comp.damage_dealt > 10.0);

  const LagCompResult without_lag_comp = runLagCompShotScenario(false);
  std::printf("[lagcomp] enabled=false hit=%d health=%.2f damage=%.2f\n",
              without_lag_comp.hit ? 1 : 0,
              without_lag_comp.health_after,
              without_lag_comp.damage_dealt);
  assert(!without_lag_comp.hit);
  assert(nearlyEqual(without_lag_comp.health_after, 100.0, 1e-3));
}

void testPredictionAndReconciliation() {
  spatial::Bvh3D empty_world{};
  AuthoritativeCellWorld server;
  server.setWorldBvh(&empty_world);

  const Vec3 start_pos{0.0, 0.0, 0.0};
  const EntityId player_id = server.spawnPlayer(start_pos, 0);

  NetEmulationConfig net_cfg{};
  net_cfg.one_way_latency_ms = 40.0;  // 80 ms RTT.
  net_cfg.jitter_ms = 0.0;
  net_cfg.packet_loss_ratio = 0.0;
  net_cfg.seed = 0x8899AABBCCDDEEFFULL;

  LoopbackNetChannel c2s;
  LoopbackNetChannel s2c;
  c2s.configure(net_cfg);
  s2c.configure(net_cfg);

  PredictedClient client;
  client.init(player_id, start_pos);

  double sim_time_s = 0.0;

  auto pump_nets = [&](bool server_roundtrip) {
    std::vector<std::vector<std::uint8_t>> in_pkts;
    c2s.receiveReady(sim_time_s, in_pkts);
    for (const auto& bytes : in_pkts) {
      BitReader in_reader(bytes);
      InputCmd decoded{};
      if (decodeInputCmd(in_reader, decoded)) {
        server.submitInput(player_id, decoded);
      }
    }
    if (server_roundtrip) {
      server.stepTick();
      const WorldSnapshotPacket snap = server.buildSnapshotFor(player_id);
      BitWriter snap_writer;
      encodeSnapshot(snap, snap_writer);
      s2c.send(snap_writer.bytes(), sim_time_s);
    }
    std::vector<std::vector<std::uint8_t>> out_pkts;
    s2c.receiveReady(sim_time_s, out_pkts);
    for (const auto& bytes : out_pkts) {
      BitReader snap_reader(bytes);
      WorldSnapshotPacket decoded_snap{};
      if (decodeSnapshot(snap_reader, decoded_snap)) {
        client.applyServerSnapshot(decoded_snap, empty_world);
      }
    }
  };

  // Phase 1: run 45 ticks moving forward, with a forced server position nudge
  // at tick 20 to ensure reconciliation corrects divergence.
  for (int i = 0; i < 45; ++i) {
    InputCmd raw{};
    raw.tick = server.currentTick();
    raw.move_forward = 1.0f;
    raw.buttons = InputButton::kSprint;
    const InputCmd encoded_cmd = client.sampleAndPredict(raw, empty_world, kFixedDt);
    BitWriter cmd_writer;
    encodeInputCmd(encoded_cmd, cmd_writer);
    c2s.send(cmd_writer.bytes(), sim_time_s);

    pump_nets(true);

    if (i == 20) {
      // Inject a forced authoritative position nudge via a modified snapshot
      // to verify reconciliation detects and corrects divergence.
      const WorldSnapshotPacket nudged_base = server.buildSnapshotFor(player_id);
      WorldSnapshotPacket nudged = nudged_base;
      for (auto& e : nudged.entities) {
        if (e.entity_id == player_id) {
          e.position.x += 1.5;
          e.position.z -= 0.75;
          break;
        }
      }
      BitWriter nw;
      encodeSnapshot(nudged, nw);
      s2c.send(nw.bytes(), sim_time_s);
    }

    sim_time_s += kFixedDt;
  }

  // Phase 2: stop generating new inputs and let server drain queue + client
  // reconcile final authoritative state.
  for (int i = 0; i < 20; ++i) {
    pump_nets(true);
    sim_time_s += kFixedDt;
  }

  std::printf("[prediction] unacked=%zu err=%.6f m\n",
              client.unackedInputCount(),
              client.lastReconciliationErrorMeters());

  assert(client.unackedInputCount() == 0);
  assert(client.lastReconciliationErrorMeters() < 1e-3);
  assert(client.localPredictedState().position.z < -1.0);
}

void testAoiFiltering() {
  spatial::Bvh3D empty_world{};
  AuthoritativeCellWorld server;
  server.setWorldBvh(&empty_world);
  server.setAoiRadiusMeters(50.0);

  const EntityId viewer_id = server.spawnPlayer({0.0, 0.0, 0.0}, 0);
  std::vector<EntityId> inside_ids;
  std::vector<EntityId> outside_ids;

  // 5 patrol bots strictly inside AOI radius (50 m).
  const Vec3 inside_positions[5] = {
      {10.0, 0.0, 0.0},
      {0.0, 0.0, 20.0},
      {-30.0, 0.0, 0.0},
      {0.0, 0.0, -40.0},
      {25.0, 0.0, 25.0},
  };
  for (const Vec3& pos : inside_positions) {
    inside_ids.push_back(server.spawnPatrolBot(pos, pos, 0.0, 1));
  }

  // 5 patrol bots strictly outside AOI radius (50 m).
  const Vec3 outside_positions[5] = {
      {60.0, 0.0, 0.0},
      {0.0, 0.0, 70.0},
      {-80.0, 0.0, 0.0},
      {0.0, 0.0, -90.0},
      {80.0, 0.0, 80.0},
  };
  for (const Vec3& pos : outside_positions) {
    outside_ids.push_back(server.spawnPatrolBot(pos, pos, 0.0, 1));
  }

  server.stepTick();
  const WorldSnapshotPacket snap = server.buildSnapshotFor(viewer_id);

  assert(snap.entities.size() == 6);  // Viewer + 5 in-range bots.

  auto contains_id = [&](const std::vector<ReplicatedEntityState>& ents, EntityId id) {
    for (const auto& e : ents) {
      if (e.entity_id == id) {
        return true;
      }
    }
    return false;
  };

  assert(contains_id(snap.entities, viewer_id));
  for (EntityId id : inside_ids) {
    assert(contains_id(snap.entities, id));
  }
  for (EntityId id : outside_ids) {
    assert(!contains_id(snap.entities, id));
  }

  std::printf("[aoi] snapshot entity count = %zu (expected 6)\n",
              snap.entities.size());
}

}  // namespace

int main() {
  testBitstreamAndSnapshotCompactness();
  testSegmentCapsuleIntersection();
  testLagCompensation();
  testPredictionAndReconciliation();
  testAoiFiltering();
  std::printf("net_lagcomp_test: ALL PASSED\n");
  return 0;
}
