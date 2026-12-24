// SPDX-License-Identifier: AGPL-3.0-only
#include "net/net_protocol.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace shooter::net {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;

constexpr double kPosMin = -2048.0;
constexpr double kPosMax = 2048.0;
constexpr int kPosBits = 20;

constexpr double kVelMin = -64.0;
constexpr double kVelMax = 64.0;
constexpr int kVelBits = 12;

constexpr int kYawBits = 12;
constexpr int kPitchBits = 11;

constexpr double kHealthArmorMin = 0.0;
constexpr double kHealthArmorMax = 200.0;
constexpr int kHealthArmorBits = 12;

constexpr double kDirMin = -1.0;
constexpr double kDirMax = 1.0;
constexpr int kDirBits = 12;

constexpr double kSpeedMin = 0.0;
constexpr double kSpeedMax = 2048.0;
constexpr int kSpeedBits = 14;

constexpr double kDamageMin = 0.0;
constexpr double kDamageMax = 512.0;
constexpr int kDamageBits = 12;

constexpr double kBlastRadiusMin = 0.0;
constexpr double kBlastRadiusMax = 64.0;
constexpr int kBlastRadiusBits = 12;

constexpr std::uint8_t kDeltaPos = 1u << 0;
constexpr std::uint8_t kDeltaVel = 1u << 1;
constexpr std::uint8_t kDeltaAngles = 1u << 2;
constexpr std::uint8_t kDeltaStanceAliveTeam = 1u << 3;
constexpr std::uint8_t kDeltaHealthArmor = 1u << 4;
constexpr std::uint8_t kDeltaWeaponState = 1u << 5;
constexpr std::uint8_t kDeltaTactical = 1u << 6;

constexpr double kPosDeltaEps = 1e-3;
constexpr double kVelDeltaEps = 1e-2;
constexpr double kAngleDeltaEps = 1e-3;
constexpr double kStatDeltaEps = 1e-3;

constexpr std::size_t kMaxCombatShots = 64u;
constexpr std::size_t kMaxCombatTracers = 128u;
constexpr std::size_t kMaxCombatImpacts = 128u;
constexpr std::size_t kMaxCombatDetonations = 32u;

constexpr std::size_t kMinShotBits = 145u;
constexpr std::size_t kMinTracerBits = 166u;
constexpr std::size_t kMinImpactBits = 239u;
constexpr std::size_t kMinDetonationBits = 151u;

constexpr std::size_t kMaxWorldEvents = 64u;
constexpr std::size_t kMinWorldEventBits = 208u;

constexpr std::size_t kMaxChatCallsignBytes = 24u;
constexpr std::size_t kMaxChatTextBytes = 160u;

[[nodiscard]] std::string sanitizePrintableAscii(std::string_view raw,
                                                 std::size_t max_len) {
  std::string clean;
  clean.reserve(std::min<std::size_t>(raw.size(), max_len));
  for (char ch : raw) {
    if (clean.size() >= max_len) {
      break;
    }
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (uc >= 0x20u && uc <= 0x7Eu) {
      clean.push_back(ch);
    }
  }
  return clean;
}

[[nodiscard]] bool exceedsThreshold(double a, double b, double eps) noexcept {
  return !(std::abs(a - b) <= eps);
}

void writeEntityId(EntityId id, BitWriter& out) {
  if (id <= 0xFFFFFFFFULL) {
    out.writeBool(true);
    out.writeU32(static_cast<std::uint32_t>(id));
  } else {
    out.writeBool(false);
    out.writeU64(id);
  }
}

[[nodiscard]] EntityId readEntityId(BitReader& in) noexcept {
  const bool small = in.readBool();
  return small ? static_cast<EntityId>(in.readU32()) : in.readU64();
}

void writeVec3Position(const Vec3& v, BitWriter& out) {
  out.writeQuantizedFloat(v.x, kPosMin, kPosMax, kPosBits);
  out.writeQuantizedFloat(v.y, kPosMin, kPosMax, kPosBits);
  out.writeQuantizedFloat(v.z, kPosMin, kPosMax, kPosBits);
}

[[nodiscard]] Vec3 readVec3Position(BitReader& in) noexcept {
  Vec3 v{};
  v.x = in.readQuantizedFloat(kPosMin, kPosMax, kPosBits);
  v.y = in.readQuantizedFloat(kPosMin, kPosMax, kPosBits);
  v.z = in.readQuantizedFloat(kPosMin, kPosMax, kPosBits);
  return v;
}

void writeVec3Velocity(const Vec3& v, BitWriter& out) {
  out.writeQuantizedFloat(v.x, kVelMin, kVelMax, kVelBits);
  out.writeQuantizedFloat(v.y, kVelMin, kVelMax, kVelBits);
  out.writeQuantizedFloat(v.z, kVelMin, kVelMax, kVelBits);
}

[[nodiscard]] Vec3 readVec3Velocity(BitReader& in) noexcept {
  Vec3 v{};
  v.x = in.readQuantizedFloat(kVelMin, kVelMax, kVelBits);
  v.y = in.readQuantizedFloat(kVelMin, kVelMax, kVelBits);
  v.z = in.readQuantizedFloat(kVelMin, kVelMax, kVelBits);
  return v;
}

void writeUnitDir(const Vec3& v, const Vec3& fallback, BitWriter& out) {
  const Vec3 n = normalized(v, fallback);
  out.writeQuantizedFloat(n.x, kDirMin, kDirMax, kDirBits);
  out.writeQuantizedFloat(n.y, kDirMin, kDirMax, kDirBits);
  out.writeQuantizedFloat(n.z, kDirMin, kDirMax, kDirBits);
}

[[nodiscard]] Vec3 readUnitDir(const Vec3& fallback, BitReader& in) noexcept {
  Vec3 d{};
  d.x = in.readQuantizedFloat(kDirMin, kDirMax, kDirBits);
  d.y = in.readQuantizedFloat(kDirMin, kDirMax, kDirBits);
  d.z = in.readQuantizedFloat(kDirMin, kDirMax, kDirBits);
  return normalized(d, fallback);
}

void writeAngles(float yaw_rad, float pitch_rad, BitWriter& out) {
  out.writeQuantizedFloat(static_cast<double>(yaw_rad), -kPi, kPi, kYawBits);
  out.writeQuantizedFloat(static_cast<double>(pitch_rad), -kHalfPi, kHalfPi,
                          kPitchBits);
}

void readAngles(float& yaw_rad, float& pitch_rad, BitReader& in) noexcept {
  yaw_rad = static_cast<float>(in.readQuantizedFloat(-kPi, kPi, kYawBits));
  pitch_rad = static_cast<float>(in.readQuantizedFloat(-kHalfPi, kHalfPi, kPitchBits));
}

void writeStanceAliveTeam(const ReplicatedEntityState& e, BitWriter& out) {
  const std::uint64_t stance_val = static_cast<std::uint64_t>(
      std::min<std::uint8_t>(static_cast<std::uint8_t>(e.stance), 2u));
  out.writeBits(stance_val, 2);
  out.writeBool(e.alive);
  out.writeU8(e.team_id);
}

void readStanceAliveTeam(ReplicatedEntityState& e, BitReader& in) noexcept {
  e.stance = static_cast<Stance>(std::min<std::uint64_t>(in.readBits(2), 2u));
  e.alive = in.readBool();
  e.team_id = in.readU8();
}

void writeHealthArmor(float health, float armor, BitWriter& out) {
  out.writeQuantizedFloat(static_cast<double>(health), kHealthArmorMin,
                          kHealthArmorMax, kHealthArmorBits);
  out.writeQuantizedFloat(static_cast<double>(armor), kHealthArmorMin,
                          kHealthArmorMax, kHealthArmorBits);
}

void readHealthArmor(float& health, float& armor, BitReader& in) noexcept {
  health = static_cast<float>(
      in.readQuantizedFloat(kHealthArmorMin, kHealthArmorMax, kHealthArmorBits));
  armor = static_cast<float>(
      in.readQuantizedFloat(kHealthArmorMin, kHealthArmorMax, kHealthArmorBits));
}

void writeWeaponState(const ReplicatedEntityState& e, BitWriter& out) {
  out.writeBits(std::min<std::uint64_t>(e.ammo_in_mag, 1023u), 10);
  out.writeBool(e.round_in_chamber);
  out.writeBits(
      std::min<std::uint64_t>(static_cast<std::uint8_t>(e.weapon_phase), 7u),
      3);
}

void readWeaponState(ReplicatedEntityState& e, BitReader& in) noexcept {
  e.ammo_in_mag = static_cast<std::uint16_t>(in.readBits(10));
  e.round_in_chamber = in.readBool();
  e.weapon_phase = static_cast<weapons::WeaponPhase>(
      std::min<std::uint64_t>(in.readBits(3), 4u));
}

void writeTacticalState(const ReplicatedEntityState& e, BitWriter& out) {
  const bool has_tactical =
      (e.tactical_flags != 0u || e.lean_q != 0 || e.peek_y_q != 0u ||
       e.active_weapon_id != 4u);
  out.writeBool(has_tactical);
  if (has_tactical) {
    out.writeU16(e.tactical_flags);
    out.writeU8(static_cast<std::uint8_t>(e.lean_q));
    out.writeU8(e.peek_y_q);
    out.writeU8(e.active_weapon_id);
  }
}

void readTacticalState(BitReader& in, ReplicatedEntityState& e) noexcept {
  const bool has_tactical = in.readBool();
  if (has_tactical) {
    e.tactical_flags = in.readU16();
    e.lean_q = static_cast<std::int8_t>(in.readU8());
    e.peek_y_q = in.readU8();
    e.active_weapon_id = in.readU8();
  } else {
    e.tactical_flags = TacticalNetFlag::kNone;
    e.lean_q = 0;
    e.peek_y_q = 0;
    e.active_weapon_id = 4u;
  }
}

}  // namespace

void writePacketHeader(const PacketHeader& hdr, BitWriter& out) {
  out.writeU16(hdr.magic);
  out.writeU8(hdr.version);
  out.writeU8(static_cast<std::uint8_t>(hdr.type));
  out.writeU16(hdr.client_id);
}

bool readPacketHeader(BitReader& in, PacketHeader& out) noexcept {
  const std::uint16_t magic = in.readU16();
  const std::uint8_t version = in.readU8();
  const std::uint8_t raw_type = in.readU8();
  const std::uint16_t client_id = in.readU16();
  if (in.overflow()) {
    return false;
  }
  if (magic != kPacketMagic || version != kProtocolVersion) {
    return false;
  }
  if (raw_type < static_cast<std::uint8_t>(PacketType::ClientHello) ||
      raw_type > static_cast<std::uint8_t>(PacketType::ChatMessage)) {
    return false;
  }
  out.magic = magic;
  out.version = version;
  out.type = static_cast<PacketType>(raw_type);
  out.client_id = client_id;
  return true;
}

void encodeClientHello(const ClientHelloPacket& p, BitWriter& out) {
  out.writeU32(p.client_nonce);
  out.writeU8(p.requested_team);
}

bool decodeClientHello(BitReader& in, ClientHelloPacket& out) noexcept {
  out = ClientHelloPacket{};
  out.client_nonce = in.readU32();
  out.requested_team = in.readU8();
  return !in.overflow();
}

void encodeServerWelcome(const ServerWelcomePacket& p, BitWriter& out) {
  out.writeU16(p.assigned_client_id);
  writeEntityId(p.assigned_entity_id, out);
  out.writeU32(p.tick_hz);
  writeVec3Position(p.spawn_position, out);
}

bool decodeServerWelcome(BitReader& in, ServerWelcomePacket& out) noexcept {
  out = ServerWelcomePacket{};
  out.assigned_client_id = in.readU16();
  out.assigned_entity_id = readEntityId(in);
  out.tick_hz = in.readU32();
  out.spawn_position = readVec3Position(in);
  return !in.overflow();
}

void encodeClientInputPacket(const ClientInputPacket& p, BitWriter& out) {
  encodeInputCmd(p.cmd, out);
  out.writeU32(p.acked_snapshot_tick);
}

bool decodeClientInputPacket(BitReader& in, ClientInputPacket& out) noexcept {
  out = ClientInputPacket{};
  if (!decodeInputCmd(in, out.cmd)) {
    return false;
  }
  out.acked_snapshot_tick = in.readU32();
  return !in.overflow();
}

void encodeDeltaSnapshot(const WorldSnapshotPacket& current,
                         const WorldSnapshotPacket* baseline,
                         BitWriter& out) {
  static_assert(sizeof(double) == sizeof(std::uint64_t));
  const bool use_baseline = (baseline != nullptr && baseline->server_tick != 0u);

  out.writeU32(current.server_tick);
  out.writeU64(std::bit_cast<std::uint64_t>(current.server_time_s));
  out.writeU32(current.last_processed_input_seq);
  out.writeBool(use_baseline);
  if (use_baseline) {
    out.writeU32(baseline->server_tick);
  }
  const std::size_t count =
      std::min<std::size_t>(current.entities.size(), 65535u);
  out.writeU16(static_cast<std::uint16_t>(count));

  std::unordered_map<EntityId, const ReplicatedEntityState*> base_map;
  if (use_baseline) {
    base_map.reserve(std::min<std::size_t>(baseline->entities.size(), 65535u));
    for (const auto& b : baseline->entities) {
      base_map.emplace(b.entity_id, &b);
    }
  }

  for (std::size_t i = 0; i < count; ++i) {
    const ReplicatedEntityState& e = current.entities[i];
    out.writeU64(e.entity_id);

    const ReplicatedEntityState* base_ent = nullptr;
    if (use_baseline) {
      const auto it = base_map.find(e.entity_id);
      if (it != base_map.end()) {
        base_ent = it->second;
      }
    }

    if (base_ent == nullptr) {
      out.writeBool(false);
      writeVec3Position(e.position, out);
      writeVec3Velocity(e.velocity, out);
      writeAngles(e.yaw_rad, e.pitch_rad, out);
      writeStanceAliveTeam(e, out);
      writeHealthArmor(e.health, e.armor, out);
      writeWeaponState(e, out);
      writeTacticalState(e, out);
      continue;
    }

    out.writeBool(true);
    std::uint8_t mask = 0u;
    if (exceedsThreshold(e.position.x, base_ent->position.x, kPosDeltaEps) ||
        exceedsThreshold(e.position.y, base_ent->position.y, kPosDeltaEps) ||
        exceedsThreshold(e.position.z, base_ent->position.z, kPosDeltaEps)) {
      mask |= kDeltaPos;
    }
    if (exceedsThreshold(e.velocity.x, base_ent->velocity.x, kVelDeltaEps) ||
        exceedsThreshold(e.velocity.y, base_ent->velocity.y, kVelDeltaEps) ||
        exceedsThreshold(e.velocity.z, base_ent->velocity.z, kVelDeltaEps)) {
      mask |= kDeltaVel;
    }
    if (exceedsThreshold(static_cast<double>(e.yaw_rad),
                         static_cast<double>(base_ent->yaw_rad), kAngleDeltaEps) ||
        exceedsThreshold(static_cast<double>(e.pitch_rad),
                         static_cast<double>(base_ent->pitch_rad), kAngleDeltaEps)) {
      mask |= kDeltaAngles;
    }
    if (e.stance != base_ent->stance || e.alive != base_ent->alive ||
        e.team_id != base_ent->team_id) {
      mask |= kDeltaStanceAliveTeam;
    }
    if (exceedsThreshold(static_cast<double>(e.health),
                         static_cast<double>(base_ent->health), kStatDeltaEps) ||
        exceedsThreshold(static_cast<double>(e.armor),
                         static_cast<double>(base_ent->armor), kStatDeltaEps)) {
      mask |= kDeltaHealthArmor;
    }
    if (e.ammo_in_mag != base_ent->ammo_in_mag ||
        e.round_in_chamber != base_ent->round_in_chamber ||
        e.weapon_phase != base_ent->weapon_phase) {
      mask |= kDeltaWeaponState;
    }
    if (e.tactical_flags != base_ent->tactical_flags ||
        e.lean_q != base_ent->lean_q ||
        e.peek_y_q != base_ent->peek_y_q ||
        e.active_weapon_id != base_ent->active_weapon_id) {
      mask |= kDeltaTactical;
    }

    out.writeU8(mask);
    if ((mask & kDeltaPos) != 0u) {
      writeVec3Position(e.position, out);
    }
    if ((mask & kDeltaVel) != 0u) {
      writeVec3Velocity(e.velocity, out);
    }
    if ((mask & kDeltaAngles) != 0u) {
      writeAngles(e.yaw_rad, e.pitch_rad, out);
    }
    if ((mask & kDeltaStanceAliveTeam) != 0u) {
      writeStanceAliveTeam(e, out);
    }
    if ((mask & kDeltaHealthArmor) != 0u) {
      writeHealthArmor(e.health, e.armor, out);
    }
    if ((mask & kDeltaWeaponState) != 0u) {
      writeWeaponState(e, out);
    }
    if ((mask & kDeltaTactical) != 0u) {
      writeTacticalState(e, out);
    }
  }
}

bool decodeDeltaSnapshot(BitReader& in,
                         const WorldSnapshotPacket* baseline,
                         WorldSnapshotPacket& out,
                         Tick* out_baseline_tick) {
  static_assert(sizeof(double) == sizeof(std::uint64_t));
  out = WorldSnapshotPacket{};
  if (out_baseline_tick != nullptr) {
    *out_baseline_tick = 0u;
  }

  out.server_tick = in.readU32();
  out.server_time_s = std::bit_cast<double>(in.readU64());
  out.last_processed_input_seq = in.readU32();
  const bool has_baseline = in.readBool();
  Tick encoded_baseline_tick = 0u;
  if (has_baseline) {
    encoded_baseline_tick = in.readU32();
  }
  if (in.overflow()) {
    return false;
  }

  if (out_baseline_tick != nullptr) {
    *out_baseline_tick = encoded_baseline_tick;
  }

  const WorldSnapshotPacket* active_baseline = nullptr;
  if (has_baseline) {
    if (baseline == nullptr || baseline->server_tick != encoded_baseline_tick) {
      return false;
    }
    active_baseline = baseline;
  }

  const std::uint16_t count = in.readU16();
  if (in.overflow()) {
    return false;
  }
  // Every entity consumes at least 64b entity_id + 1b is_delta = 65 bits.
  if (static_cast<std::size_t>(count) > in.bitsRemaining() / 65u) {
    return false;
  }

  std::unordered_map<EntityId, const ReplicatedEntityState*> base_map;
  if (active_baseline != nullptr) {
    base_map.reserve(
        std::min<std::size_t>(active_baseline->entities.size(), 65535u));
    for (const auto& b : active_baseline->entities) {
      base_map.emplace(b.entity_id, &b);
    }
  }

  out.entities.reserve(count);
  for (std::uint16_t i = 0; i < count; ++i) {
    ReplicatedEntityState e{};
    e.entity_id = in.readU64();
    const bool is_delta = in.readBool();
    if (in.overflow()) {
      return false;
    }

    if (is_delta) {
      if (active_baseline == nullptr) {
        return false;
      }
      const auto it = base_map.find(e.entity_id);
      if (it == base_map.end()) {
        return false;
      }
      e = *it->second;
      const std::uint8_t mask = in.readU8();
      if (in.overflow() || (mask & 0x80u) != 0u) {
        return false;
      }
      if ((mask & kDeltaPos) != 0u) {
        e.position = readVec3Position(in);
      }
      if ((mask & kDeltaVel) != 0u) {
        e.velocity = readVec3Velocity(in);
      }
      if ((mask & kDeltaAngles) != 0u) {
        readAngles(e.yaw_rad, e.pitch_rad, in);
      }
      if ((mask & kDeltaStanceAliveTeam) != 0u) {
        readStanceAliveTeam(e, in);
      }
      if ((mask & kDeltaHealthArmor) != 0u) {
        readHealthArmor(e.health, e.armor, in);
      }
      if ((mask & kDeltaWeaponState) != 0u) {
        readWeaponState(e, in);
      }
      if ((mask & kDeltaTactical) != 0u) {
        readTacticalState(in, e);
      }
    } else {
      e.position = readVec3Position(in);
      e.velocity = readVec3Velocity(in);
      readAngles(e.yaw_rad, e.pitch_rad, in);
      readStanceAliveTeam(e, in);
      readHealthArmor(e.health, e.armor, in);
      readWeaponState(e, in);
      readTacticalState(in, e);
    }

    if (in.overflow()) {
      return false;
    }
    out.entities.push_back(e);
  }

  return !in.overflow();
}

void encodeCombatEvents(const ServerCombatEventsPacket& p, BitWriter& out) {
  out.writeU32(p.server_tick);

  const std::size_t shot_count =
      std::min<std::size_t>(p.shots.size(), kMaxCombatShots);
  out.writeU8(static_cast<std::uint8_t>(shot_count));
  for (std::size_t i = 0; i < shot_count; ++i) {
    const ShotFiredNetEvent& s = p.shots[i];
    writeEntityId(s.shooter_id, out);
    out.writeU16(s.weapon_id);
    writeVec3Position(s.muzzle_pos, out);
    writeUnitDir(s.dir, Vec3{0.0, 0.0, -1.0}, out);
  }

  const std::size_t tracer_count =
      std::min<std::size_t>(p.tracers.size(), kMaxCombatTracers);
  out.writeU8(static_cast<std::uint8_t>(tracer_count));
  for (std::size_t i = 0; i < tracer_count; ++i) {
    const combat::TracerSegment& t = p.tracers[i];
    writeVec3Position(t.start, out);
    writeVec3Position(t.end, out);
    out.writeU32(t.projectile_id);
    out.writeQuantizedFloat(t.speed_mps, kSpeedMin, kSpeedMax, kSpeedBits);
  }

  const std::size_t impact_count =
      std::min<std::size_t>(p.impacts.size(), kMaxCombatImpacts);
  out.writeU8(static_cast<std::uint8_t>(impact_count));
  for (std::size_t i = 0; i < impact_count; ++i) {
    const combat::ProjectileImpactEvent& imp = p.impacts[i];
    out.writeU32(imp.projectile_id);
    writeEntityId(imp.owner_id, out);
    writeEntityId(imp.hit_entity_id, out);
    writeVec3Position(imp.point, out);
    writeUnitDir(imp.normal, Vec3{0.0, 1.0, 0.0}, out);
    out.writeU8(static_cast<std::uint8_t>(
        std::min<std::uint8_t>(static_cast<std::uint8_t>(imp.material), 8u)));
    out.writeU8(static_cast<std::uint8_t>(
        std::min<std::uint8_t>(static_cast<std::uint8_t>(imp.hit_zone), 12u)));
    out.writeQuantizedFloat(imp.impact_speed_mps, kSpeedMin, kSpeedMax,
                            kSpeedBits);
    out.writeQuantizedFloat(imp.damage, kDamageMin, kDamageMax, kDamageBits);
    out.writeBool(imp.penetrated);
    out.writeBool(imp.ricocheted);
    out.writeBool(imp.hit_character);
  }

  const std::size_t detonation_count =
      std::min<std::size_t>(p.detonations.size(), kMaxCombatDetonations);
  out.writeU8(static_cast<std::uint8_t>(detonation_count));
  for (std::size_t i = 0; i < detonation_count; ++i) {
    const combat::GrenadeDetonationEvent& d = p.detonations[i];
    out.writeU32(d.grenade_id);
    writeEntityId(d.owner_id, out);
    out.writeBits(
        std::min<std::uint64_t>(static_cast<std::uint8_t>(d.kind), 2u), 2);
    writeVec3Position(d.position, out);
    out.writeQuantizedFloat(d.blast_radius_m, kBlastRadiusMin, kBlastRadiusMax,
                            kBlastRadiusBits);
    out.writeQuantizedFloat(d.max_damage, kDamageMin, kDamageMax, kDamageBits);
  }
}

bool decodeCombatEvents(BitReader& in, ServerCombatEventsPacket& out) {
  out = ServerCombatEventsPacket{};
  out.server_tick = in.readU32();
  const std::uint8_t shot_count = in.readU8();
  if (in.overflow() || static_cast<std::size_t>(shot_count) > kMaxCombatShots ||
      static_cast<std::size_t>(shot_count) > in.bitsRemaining() / kMinShotBits) {
    return false;
  }

  out.shots.reserve(shot_count);
  for (std::uint8_t i = 0; i < shot_count; ++i) {
    ShotFiredNetEvent s{};
    s.shooter_id = readEntityId(in);
    s.weapon_id = in.readU16();
    s.muzzle_pos = readVec3Position(in);
    s.dir = readUnitDir(Vec3{0.0, 0.0, -1.0}, in);
    if (in.overflow()) {
      return false;
    }
    out.shots.push_back(s);
  }

  const std::uint8_t tracer_count = in.readU8();
  if (in.overflow() ||
      static_cast<std::size_t>(tracer_count) > kMaxCombatTracers ||
      static_cast<std::size_t>(tracer_count) >
          in.bitsRemaining() / kMinTracerBits) {
    return false;
  }

  out.tracers.reserve(tracer_count);
  for (std::uint8_t i = 0; i < tracer_count; ++i) {
    combat::TracerSegment t{};
    t.start = readVec3Position(in);
    t.end = readVec3Position(in);
    t.projectile_id = in.readU32();
    t.speed_mps = in.readQuantizedFloat(kSpeedMin, kSpeedMax, kSpeedBits);
    if (in.overflow()) {
      return false;
    }
    out.tracers.push_back(t);
  }

  const std::uint8_t impact_count = in.readU8();
  if (in.overflow() ||
      static_cast<std::size_t>(impact_count) > kMaxCombatImpacts ||
      static_cast<std::size_t>(impact_count) >
          in.bitsRemaining() / kMinImpactBits) {
    return false;
  }

  out.impacts.reserve(impact_count);
  for (std::uint8_t i = 0; i < impact_count; ++i) {
    combat::ProjectileImpactEvent imp{};
    imp.projectile_id = in.readU32();
    imp.owner_id = readEntityId(in);
    imp.hit_entity_id = readEntityId(in);
    imp.point = readVec3Position(in);
    imp.normal = readUnitDir(Vec3{0.0, 1.0, 0.0}, in);
    imp.material = static_cast<MaterialSurfaceId>(
        std::min<std::uint8_t>(in.readU8(), 8u));
    imp.hit_zone =
        static_cast<HitZone>(std::min<std::uint8_t>(in.readU8(), 12u));
    imp.impact_speed_mps =
        in.readQuantizedFloat(kSpeedMin, kSpeedMax, kSpeedBits);
    imp.damage = in.readQuantizedFloat(kDamageMin, kDamageMax, kDamageBits);
    imp.penetrated = in.readBool();
    imp.ricocheted = in.readBool();
    imp.hit_character = in.readBool();
    if (in.overflow()) {
      return false;
    }
    out.impacts.push_back(imp);
  }

  const std::uint8_t detonation_count = in.readU8();
  if (in.overflow() ||
      static_cast<std::size_t>(detonation_count) > kMaxCombatDetonations ||
      static_cast<std::size_t>(detonation_count) >
          in.bitsRemaining() / kMinDetonationBits) {
    return false;
  }

  out.detonations.reserve(detonation_count);
  for (std::uint8_t i = 0; i < detonation_count; ++i) {
    combat::GrenadeDetonationEvent d{};
    d.grenade_id = in.readU32();
    d.owner_id = readEntityId(in);
    d.kind = static_cast<combat::GrenadeKind>(
        std::min<std::uint64_t>(in.readBits(2), 2u));
    d.position = readVec3Position(in);
    d.blast_radius_m =
        in.readQuantizedFloat(kBlastRadiusMin, kBlastRadiusMax, kBlastRadiusBits);
    d.max_damage = in.readQuantizedFloat(kDamageMin, kDamageMax, kDamageBits);
    if (in.overflow()) {
      return false;
    }
    out.detonations.push_back(d);
  }

  return !in.overflow();
}

void encodePingPong(const PingPongPacket& p, BitWriter& out) {
  out.writeU32(p.token);
  out.writeU64(p.timestamp_us);
}

bool decodePingPong(BitReader& in, PingPongPacket& out) noexcept {
  out = PingPongPacket{};
  out.token = in.readU32();
  out.timestamp_us = in.readU64();
  return !in.overflow();
}

void encodeWorldEvents(const ServerWorldEventsPacket& p, BitWriter& out) {
  out.writeU32(p.server_tick);
  const std::size_t count =
      std::min<std::size_t>(p.events.size(), kMaxWorldEvents);
  out.writeU16(static_cast<std::uint16_t>(count));
  for (std::size_t i = 0; i < count; ++i) {
    const WorldSyncEvent& ev = p.events[i];
    out.writeU8(static_cast<std::uint8_t>(ev.kind));
    out.writeU32(ev.target_id);
    out.writeU64(ev.actor_id);
    out.writeU32(std::bit_cast<std::uint32_t>(static_cast<float>(ev.position.x)));
    out.writeU32(std::bit_cast<std::uint32_t>(static_cast<float>(ev.position.y)));
    out.writeU32(std::bit_cast<std::uint32_t>(static_cast<float>(ev.position.z)));
    out.writeU8(ev.team_id);
  }
}

bool decodeWorldEvents(BitReader& in, ServerWorldEventsPacket& out) {
  out = ServerWorldEventsPacket{};
  out.server_tick = in.readU32();
  const std::uint16_t count = in.readU16();
  if (in.overflow()) {
    return false;
  }
  if (static_cast<std::size_t>(count) > kMaxWorldEvents ||
      static_cast<std::size_t>(count) >
          in.bitsRemaining() / kMinWorldEventBits) {
    return false;
  }

  out.events.reserve(count);
  for (std::uint16_t i = 0; i < count; ++i) {
    const std::uint8_t raw_kind = in.readU8();
    if (in.overflow()) {
      return false;
    }
    if (raw_kind < static_cast<std::uint8_t>(WorldSyncEventKind::CrateSearched) ||
        raw_kind > static_cast<std::uint8_t>(WorldSyncEventKind::DroneTelemetry)) {
      return false;
    }
    WorldSyncEvent ev{};
    ev.kind = static_cast<WorldSyncEventKind>(raw_kind);
    ev.target_id = in.readU32();
    ev.actor_id = in.readU64();
    ev.position.x =
        static_cast<double>(std::bit_cast<float>(in.readU32()));
    ev.position.y =
        static_cast<double>(std::bit_cast<float>(in.readU32()));
    ev.position.z =
        static_cast<double>(std::bit_cast<float>(in.readU32()));
    ev.team_id = in.readU8();
    if (in.overflow()) {
      return false;
    }
    out.events.push_back(ev);
  }
  return !in.overflow();
}

void encodeChatMessage(const ChatMessagePacket& p, BitWriter& out) {
  const std::uint8_t raw_channel = static_cast<std::uint8_t>(p.channel);
  const std::uint8_t channel = std::min<std::uint8_t>(raw_channel, 2u);
  out.writeU8(channel);
  out.writeU64(p.sender_entity_id);
  out.writeU8(p.sender_team_id);

  const std::string callsign =
      sanitizePrintableAscii(p.sender_callsign, kMaxChatCallsignBytes);
  out.writeU8(static_cast<std::uint8_t>(callsign.size()));
  for (char ch : callsign) {
    out.writeU8(static_cast<std::uint8_t>(static_cast<unsigned char>(ch)));
  }

  const std::string text = sanitizePrintableAscii(p.text, kMaxChatTextBytes);
  out.writeU8(static_cast<std::uint8_t>(text.size()));
  for (char ch : text) {
    out.writeU8(static_cast<std::uint8_t>(static_cast<unsigned char>(ch)));
  }
}

bool decodeChatMessage(BitReader& in, ChatMessagePacket& out) {
  out = ChatMessagePacket{};
  if (in.bitsRemaining() < 8u) {
    return false;
  }
  const std::uint8_t raw_channel = in.readU8();
  if (in.overflow() || raw_channel > 2u) {
    return false;
  }
  out.channel = static_cast<ChatChannel>(raw_channel);
  out.sender_entity_id = in.readU64();
  out.sender_team_id = in.readU8();
  if (in.overflow()) {
    return false;
  }

  const std::uint8_t callsign_len = in.readU8();
  if (in.overflow() ||
      static_cast<std::size_t>(callsign_len) > kMaxChatCallsignBytes ||
      in.bitsRemaining() / 8u < static_cast<std::size_t>(callsign_len)) {
    return false;
  }
  std::string raw_callsign(callsign_len, '\0');
  for (std::uint8_t i = 0; i < callsign_len; ++i) {
    raw_callsign[i] = static_cast<char>(in.readU8());
  }
  if (in.overflow()) {
    return false;
  }
  out.sender_callsign =
      sanitizePrintableAscii(raw_callsign, kMaxChatCallsignBytes);

  const std::uint8_t text_len = in.readU8();
  if (in.overflow() || static_cast<std::size_t>(text_len) > kMaxChatTextBytes ||
      in.bitsRemaining() / 8u < static_cast<std::size_t>(text_len)) {
    return false;
  }
  std::string raw_text(text_len, '\0');
  for (std::uint8_t i = 0; i < text_len; ++i) {
    raw_text[i] = static_cast<char>(in.readU8());
  }
  if (in.overflow()) {
    return false;
  }
  out.text = sanitizePrintableAscii(raw_text, kMaxChatTextBytes);
  return !in.overflow();
}

}  // namespace shooter::net
