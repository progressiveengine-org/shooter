// SPDX-License-Identifier: AGPL-3.0-only
#include "net/sim_loopback.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace shooter::net {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;
constexpr double kStandingSpeedMps = 4.5;
constexpr double kSprintSpeedMps = 7.0;
constexpr double kCrouchSpeedMps = 2.4;
constexpr double kProneSpeedMps = 1.65;
constexpr double kProneChestOffsetYM = 0.60;
constexpr double kJumpSpeedMps = 5.2;
constexpr double kBodyRadiusM = 0.34;
constexpr double kChestOffsetYM = 1.30;
constexpr std::uint32_t kWalkableLayerMask =
    CollisionLayer::kWorldStatic | CollisionLayer::kPenetrableCover |
    CollisionLayer::kDrivable;

[[nodiscard]] float yawFromDirectionXZ(const Vec3& dir) noexcept {
  const Vec3 d = normalized({dir.x, 0.0, dir.z});
  return static_cast<float>(std::atan2(-d.x, -d.z));
}

void applyArmorDamage(CharacterProxyState& target, double raw_damage) noexcept {
  if (raw_damage <= 0.0 || !target.alive) {
    return;
  }
  double remaining = raw_damage;
  if (target.armor > 0.0f) {
    constexpr double kArmorAbsorption = 0.40;
    double absorbed = remaining * kArmorAbsorption;
    if (absorbed > static_cast<double>(target.armor)) {
      absorbed = static_cast<double>(target.armor);
    }
    target.armor = static_cast<float>(
        std::max(0.0, static_cast<double>(target.armor) - absorbed));
    remaining -= absorbed;
  }
  target.health -= static_cast<float>(remaining);
  if (target.health <= 0.0f) {
    target.health = 0.0f;
    target.alive = false;
    target.velocity = {};
  }
}

[[nodiscard]] weapons::WeaponStepInput makeWeaponStepInput(
    const InputCmd& cmd,
    const CharacterProxyState& ch,
    std::uint64_t seed_base) noexcept {
  weapons::WeaponStepInput win{};
  win.fire_held = (cmd.buttons & InputButton::kFire) != 0;
  win.ads_held = (cmd.buttons & InputButton::kAds) != 0;
  win.reload_pressed = (cmd.buttons & InputButton::kReload) != 0;
  win.toggle_fire_mode_pressed = (cmd.buttons & InputButton::kToggleFireMode) != 0;
  win.grounded = ch.grounded;
  win.stance = ch.stance;
  win.horiz_speed_mps = std::hypot(ch.velocity.x, ch.velocity.z);
  win.rng_seed = seed_base;
  return win;
}

}  // namespace

void encodeInputCmd(const InputCmd& cmd, BitWriter& out) {
  out.writeU32(cmd.tick);
  out.writeU32(cmd.sequence);
  out.writeQuantizedFloat(static_cast<double>(cmd.move_forward), -1.0, 1.0, 8);
  out.writeQuantizedFloat(static_cast<double>(cmd.move_right), -1.0, 1.0, 8);
  out.writeQuantizedFloat(static_cast<double>(cmd.yaw_rad), -kPi, kPi, 16);
  out.writeQuantizedFloat(static_cast<double>(cmd.pitch_rad), -kHalfPi, kHalfPi, 16);
  out.writeU16(cmd.buttons);
  out.writeU16(cmd.client_rtt_ms);
}

bool decodeInputCmd(BitReader& in, InputCmd& out) noexcept {
  out = InputCmd{};
  out.tick = in.readU32();
  out.sequence = in.readU32();
  out.move_forward = static_cast<float>(in.readQuantizedFloat(-1.0, 1.0, 8));
  out.move_right = static_cast<float>(in.readQuantizedFloat(-1.0, 1.0, 8));
  out.yaw_rad = static_cast<float>(in.readQuantizedFloat(-kPi, kPi, 16));
  out.pitch_rad = static_cast<float>(in.readQuantizedFloat(-kHalfPi, kHalfPi, 16));
  out.buttons = in.readU16();
  out.client_rtt_ms = in.readU16();
  return !in.overflow();
}

void encodeSnapshot(const WorldSnapshotPacket& snap, BitWriter& out) {
  out.writeU32(snap.server_tick);
  out.writeQuantizedFloat(snap.server_time_s, 0.0, 65535.0, 32);
  out.writeU32(snap.last_processed_input_seq);
  const std::size_t count = std::min<std::size_t>(snap.entities.size(), 65535u);
  out.writeU16(static_cast<std::uint16_t>(count));

  for (std::size_t i = 0; i < count; ++i) {
    const ReplicatedEntityState& e = snap.entities[i];

    if (e.entity_id <= 0xFFFFFFFFULL) {
      out.writeBool(true);
      out.writeU32(static_cast<std::uint32_t>(e.entity_id));
    } else {
      out.writeBool(false);
      out.writeU64(e.entity_id);
    }

    out.writeQuantizedFloat(e.position.x, -1024.0, 1024.0, 22);
    out.writeQuantizedFloat(e.position.y, -1024.0, 1024.0, 22);
    out.writeQuantizedFloat(e.position.z, -1024.0, 1024.0, 22);

    out.writeQuantizedFloat(e.velocity.x, -64.0, 64.0, 14);
    out.writeQuantizedFloat(e.velocity.y, -64.0, 64.0, 14);
    out.writeQuantizedFloat(e.velocity.z, -64.0, 64.0, 14);

    out.writeQuantizedFloat(static_cast<double>(e.yaw_rad), -kPi, kPi, 16);
    out.writeQuantizedFloat(static_cast<double>(e.pitch_rad), -kHalfPi, kHalfPi, 16);

    const std::uint64_t stance_val = static_cast<std::uint64_t>(
        std::min<std::uint8_t>(static_cast<std::uint8_t>(e.stance), 2u));
    out.writeBits(stance_val, 2);

    out.writeQuantizedFloat(static_cast<double>(e.health), 0.0, 200.0, 12);
    out.writeQuantizedFloat(static_cast<double>(e.armor), 0.0, 200.0, 12);
    out.writeBool(e.alive);
    out.writeU8(e.team_id);
    out.writeBits(std::min<std::uint64_t>(e.ammo_in_mag, 1023u), 10);
    out.writeBool(e.round_in_chamber);
    out.writeBits(
        std::min<std::uint64_t>(static_cast<std::uint8_t>(e.weapon_phase), 7u),
        3);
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
}

bool decodeSnapshot(BitReader& in, WorldSnapshotPacket& out) {
  out = WorldSnapshotPacket{};
  out.server_tick = in.readU32();
  out.server_time_s = in.readQuantizedFloat(0.0, 65535.0, 32);
  out.last_processed_input_seq = in.readU32();
  const std::uint16_t count = in.readU16();
  if (in.overflow()) {
    return false;
  }
  out.entities.reserve(count);
  for (std::uint16_t i = 0; i < count; ++i) {
    ReplicatedEntityState e{};
    const bool small_id = in.readBool();
    e.entity_id = small_id ? static_cast<EntityId>(in.readU32()) : in.readU64();

    e.position.x = in.readQuantizedFloat(-1024.0, 1024.0, 22);
    e.position.y = in.readQuantizedFloat(-1024.0, 1024.0, 22);
    e.position.z = in.readQuantizedFloat(-1024.0, 1024.0, 22);

    e.velocity.x = in.readQuantizedFloat(-64.0, 64.0, 14);
    e.velocity.y = in.readQuantizedFloat(-64.0, 64.0, 14);
    e.velocity.z = in.readQuantizedFloat(-64.0, 64.0, 14);

    e.yaw_rad = static_cast<float>(in.readQuantizedFloat(-kPi, kPi, 16));
    e.pitch_rad = static_cast<float>(in.readQuantizedFloat(-kHalfPi, kHalfPi, 16));

    e.stance = static_cast<Stance>(
        std::min<std::uint64_t>(in.readBits(2), 2u));
    e.health = static_cast<float>(in.readQuantizedFloat(0.0, 200.0, 12));
    e.armor = static_cast<float>(in.readQuantizedFloat(0.0, 200.0, 12));
    e.alive = in.readBool();
    e.team_id = in.readU8();
    e.ammo_in_mag = static_cast<std::uint16_t>(in.readBits(10));
    e.round_in_chamber = in.readBool();
    e.weapon_phase = static_cast<weapons::WeaponPhase>(
        std::min<std::uint64_t>(in.readBits(3), 4u));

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

    if (in.overflow()) {
      return false;
    }
    out.entities.push_back(e);
  }
  return !in.overflow();
}

void stepCharacterKinematics(CharacterProxyState& state,
                             const InputCmd& cmd,
                             const spatial::Bvh3D& world,
                             double dt_s,
                             double gravity_scale) noexcept {
  state.yaw_rad = cmd.yaw_rad;
  state.pitch_rad = cmd.pitch_rad;

  if (!state.alive || dt_s <= 0.0) {
    state.velocity = {};
    return;
  }

  const bool crouching = (cmd.buttons & InputButton::kCrouch) != 0;
  const bool jumping = (cmd.buttons & InputButton::kJump) != 0;
  // Prone is sticky: it is only cancelled by an explicit crouch or jump input.
  const bool staying_prone =
      (state.stance == Stance::Prone) && !crouching && !jumping;
  const bool sprinting =
      !crouching && !staying_prone && ((cmd.buttons & InputButton::kSprint) != 0);
  if (!staying_prone) {
    state.stance = crouching ? Stance::Crouching : Stance::Standing;
  }

  double max_speed = kStandingSpeedMps;
  if (staying_prone) {
    max_speed = kProneSpeedMps;
  } else if (crouching) {
    max_speed = kCrouchSpeedMps;
  } else if (sprinting) {
    max_speed = kSprintSpeedMps;
  }
  const double chest_offset_y = staying_prone ? kProneChestOffsetYM : kChestOffsetYM;

  const double yaw = static_cast<double>(cmd.yaw_rad);
  const double sy = std::sin(yaw);
  const double cy = std::cos(yaw);
  const Vec3 forward{-sy, 0.0, -cy};
  const Vec3 right{cy, 0.0, -sy};

  const double mf = std::clamp(static_cast<double>(cmd.move_forward), -1.0, 1.0);
  const double mr = std::clamp(static_cast<double>(cmd.move_right), -1.0, 1.0);
  Vec3 wish = forward * mf + right * mr;
  const double wish_len = length(wish);
  if (wish_len > 1.0) {
    wish = wish * (1.0 / wish_len);
  }

  state.velocity.x = wish.x * max_speed;
  state.velocity.z = wish.z * max_speed;

  if ((cmd.buttons & InputButton::kJump) != 0 && state.grounded) {
    state.velocity.y = kJumpSpeedMps;
    state.grounded = false;
  } else if (!state.grounded) {
    const double eff_g = kGravityMps2 * std::clamp(gravity_scale, 0.25, 2.5);
    state.velocity.y -= eff_g * dt_s;
  }

  if (world.empty()) {
    state.position += state.velocity * dt_s;
    if (state.position.y <= 0.0) {
      state.position.y = 0.0;
      state.velocity.y = 0.0;
      state.grounded = true;
    } else {
      state.grounded = false;
    }
    return;
  }

  // Horizontal movement with wall sliding and walkable slope/step-up handling.
  constexpr double kMaxStepHeightM = 0.42;
  constexpr double kMinWalkableNormalY = 0.65;
  constexpr double kGroundSnapDownM = 0.35;

  Vec3 remaining_h{state.velocity.x * dt_s, 0.0, state.velocity.z * dt_s};
  Vec3 horiz_vel{state.velocity.x, 0.0, state.velocity.z};
  const double foot_sweep_y =
      state.grounded ? (kBodyRadiusM + kMaxStepHeightM) : kBodyRadiusM;
  const double probe_y[2] = {foot_sweep_y, chest_offset_y};

  for (int iter = 0; iter < 2; ++iter) {
    if (lengthSq(remaining_h) <= 1e-18) {
      break;
    }
    bool any_hit = false;
    for (double py : probe_y) {
      const Vec3 probe_origin{state.position.x, state.position.y + py, state.position.z};
      const spatial::SphereSweepHit hit =
          world.sweepSphere(probe_origin, remaining_h, kBodyRadiusM, kWalkableLayerMask);
      if (!hit.hit) {
        continue;
      }
      const double into_wall = dot(remaining_h, hit.normal);
      // Ignore tangential contact with floor or walkable ramps during horizontal sweep.
      if (into_wall >= -1e-9 || (state.grounded && hit.normal.y >= kMinWalkableNormalY)) {
        continue;
      }
      any_hit = true;
      const double safe_t = std::clamp(hit.t, 0.0, 1.0);
      state.position.x += remaining_h.x * safe_t;
      state.position.z += remaining_h.z * safe_t;

      const double v_into = dot(horiz_vel, hit.normal);
      if (v_into < 0.0) {
        horiz_vel -= hit.normal * v_into;
      }
      remaining_h = remaining_h * std::max(0.0, 1.0 - safe_t);
      const double rem_into = dot(remaining_h, hit.normal);
      if (rem_into < 0.0) {
        remaining_h -= hit.normal * rem_into;
      }
      remaining_h.y = 0.0;
      horiz_vel.y = 0.0;
      break;
    }
    if (!any_hit) {
      state.position.x += remaining_h.x;
      state.position.z += remaining_h.z;
      remaining_h = {};
      break;
    }
  }

  state.velocity.x = horiz_vel.x;
  state.velocity.z = horiz_vel.z;

  // Vertical movement with walkable ramp/step-up snapping while grounded.
  const double dy = state.velocity.y * dt_s;
  if (state.grounded && dy <= 0.0) {
    // Clamp step-up lift by available ceiling clearance above chest sphere.
    double allowed_lift = kMaxStepHeightM;
    const Vec3 headroom_origin{state.position.x, state.position.y + chest_offset_y, state.position.z};
    const spatial::SphereSweepHit head_hit =
        world.sweepSphere(headroom_origin, {0.0, kMaxStepHeightM, 0.0}, kBodyRadiusM, kWalkableLayerMask);
    if (head_hit.hit) {
      allowed_lift = std::clamp(kMaxStepHeightM * head_hit.t - 0.01, 0.0, kMaxStepHeightM);
    }

    const double down_dist = allowed_lift + std::max(kGroundSnapDownM, -dy);
    const Vec3 lifted_origin{
        state.position.x, state.position.y + kBodyRadiusM + allowed_lift, state.position.z};
    spatial::SphereSweepHit v_hit =
        world.sweepSphere(lifted_origin, {0.0, -down_dist, 0.0}, kBodyRadiusM, kWalkableLayerMask);

    // If the lifted origin started embedded in overhead geometry, fall back to unlifted probe.
    if (v_hit.hit && v_hit.t <= 1e-6 && allowed_lift > 0.0) {
      allowed_lift = 0.0;
      const double fallback_down = std::max(kGroundSnapDownM, -dy);
      const Vec3 foot_origin{state.position.x, state.position.y + kBodyRadiusM, state.position.z};
      v_hit = world.sweepSphere(foot_origin, {0.0, -fallback_down, 0.0}, kBodyRadiusM, kWalkableLayerMask);
      if (v_hit.hit && v_hit.normal.y >= kMinWalkableNormalY) {
        state.position.y -= fallback_down * std::clamp(v_hit.t, 0.0, 1.0);
        state.grounded = true;
        state.velocity.y = 0.0;
      } else {
        state.grounded = false;
      }
    } else if (v_hit.hit && v_hit.normal.y >= kMinWalkableNormalY) {
      const double safe_t = std::clamp(v_hit.t, 0.0, 1.0);
      state.position.y += allowed_lift - down_dist * safe_t;
      state.grounded = true;
      state.velocity.y = 0.0;
    } else {
      // Grounded but stepped off a ledge or onto an unwalkable steep drop.
      state.grounded = false;
    }
  } else {
    const double probe_offset_y = (dy > 0.0) ? chest_offset_y : kBodyRadiusM;
    const Vec3 v_origin{state.position.x, state.position.y + probe_offset_y, state.position.z};
    const spatial::SphereSweepHit v_hit =
        world.sweepSphere(v_origin, {0.0, dy, 0.0}, kBodyRadiusM, kWalkableLayerMask);
    if (v_hit.hit) {
      const double safe_t = std::clamp(v_hit.t, 0.0, 1.0);
      state.position.y += dy * safe_t;
      if (v_hit.normal.y >= kMinWalkableNormalY && dy <= 0.0) {
        state.grounded = true;
        state.velocity.y = 0.0;
      } else {
        if (dy > 0.0 || v_hit.normal.y < -0.55) {
          state.velocity.y = 0.0;
        }
        state.grounded = false;
      }
    } else {
      state.position.y += dy;
      state.grounded = false;
    }
  }

  // Fallback floor safety when world has no floor below the character.
  // Keep deep below multi-floor subterranean raid dungeons (Floor 5 sits at Y=-96 m).
  if (state.position.y < -320.0) {
    state.position.y = 0.0;
    state.velocity.y = 0.0;
    state.grounded = true;
  }
}

void LoopbackNetChannel::configure(const NetEmulationConfig& cfg) noexcept {
  cfg_ = cfg;
  cfg_.packet_loss_ratio = std::clamp(cfg_.packet_loss_ratio, 0.0, 1.0);
  rng_state_ = (cfg_.seed != 0u) ? cfg_.seed : 1u;
}

void LoopbackNetChannel::clear() noexcept {
  queue_.clear();
  bytes_sent_ = 0;
  packets_dropped_ = 0;
  rng_state_ = (cfg_.seed != 0u) ? cfg_.seed : 1u;
}

void LoopbackNetChannel::send(std::vector<std::uint8_t> payload, double now_s) {
  bytes_sent_ += static_cast<std::uint64_t>(payload.size());
  if (cfg_.packet_loss_ratio > 0.0 &&
      nextUniform01() < cfg_.packet_loss_ratio) {
    ++packets_dropped_;
    return;
  }
  double delay_ms = cfg_.one_way_latency_ms;
  if (cfg_.jitter_ms > 0.0) {
    delay_ms += (nextUniform01() * 2.0 - 1.0) * cfg_.jitter_ms;
  }
  if (delay_ms < 0.0) {
    delay_ms = 0.0;
  }
  InFlight pkt{};
  pkt.deliver_at_s = now_s + delay_ms * 0.001;
  pkt.payload = std::move(payload);
  queue_.push_back(std::move(pkt));
}

void LoopbackNetChannel::receiveReady(
    double now_s, std::vector<std::vector<std::uint8_t>>& out_packets) {
  if (queue_.empty()) {
    return;
  }
  std::vector<std::pair<double, std::size_t>> ready_indices;
  for (std::size_t i = 0; i < queue_.size(); ++i) {
    if (queue_[i].deliver_at_s <= now_s + 1e-12) {
      ready_indices.emplace_back(queue_[i].deliver_at_s, i);
    }
  }
  if (ready_indices.empty()) {
    return;
  }
  std::stable_sort(ready_indices.begin(), ready_indices.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });

  std::vector<bool> consumed(queue_.size(), false);
  for (const auto& item : ready_indices) {
    out_packets.push_back(std::move(queue_[item.second].payload));
    consumed[item.second] = true;
  }
  std::deque<InFlight> remaining;
  for (std::size_t i = 0; i < queue_.size(); ++i) {
    if (!consumed[i]) {
      remaining.push_back(std::move(queue_[i]));
    }
  }
  queue_ = std::move(remaining);
}

double LoopbackNetChannel::nextUniform01() noexcept {
  std::uint64_t z = (rng_state_ += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  z ^= (z >> 31);
  return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
}

AuthoritativeCellWorld::AuthoritativeCellWorld() = default;

EntityId AuthoritativeCellWorld::spawnPlayer(const Vec3& pos, std::uint8_t team_id) {
  const EntityId id = next_entity_id_++;
  PlayerSlot slot{};
  slot.character.entity_id = id;
  slot.character.position = pos;
  slot.character.velocity = {};
  slot.character.yaw_rad = 0.0f;
  slot.character.pitch_rad = 0.0f;
  slot.character.stance = Stance::Standing;
  slot.character.grounded = true;
  slot.character.health = 100.0f;
  slot.character.armor = 50.0f;
  slot.character.alive = true;
  slot.character.team_id = team_id;
  slot.primary_weapon =
      weapons::makeInitialWeaponState(weapons::presetCarbine556(), 120);
  slot.secondary_weapon =
      weapons::makeInitialWeaponState(weapons::presetPistol9mm(), 60);
  slot.active_slot = 0;
  slot.last_input_seq = 0;
  slot.is_bot = false;
  players_.push_back(slot);
  return id;
}

EntityId AuthoritativeCellWorld::spawnPatrolBot(const Vec3& patrol_a,
                                                const Vec3& patrol_b,
                                                double speed_mps,
                                                std::uint8_t team_id) {
  const EntityId id = next_entity_id_++;
  PlayerSlot slot{};
  slot.character.entity_id = id;
  slot.character.position = patrol_a;
  slot.character.velocity = {};
  slot.character.yaw_rad = yawFromDirectionXZ(patrol_b - patrol_a);
  slot.character.pitch_rad = 0.0f;
  slot.character.stance = Stance::Standing;
  slot.character.grounded = true;
  slot.character.health = 100.0f;
  slot.character.armor = 50.0f;
  slot.character.alive = true;
  slot.character.team_id = team_id;
  slot.primary_weapon =
      weapons::makeInitialWeaponState(weapons::presetCarbine556(), 120);
  slot.secondary_weapon =
      weapons::makeInitialWeaponState(weapons::presetPistol9mm(), 60);
  slot.active_slot = 0;
  slot.last_input_seq = 0;
  slot.is_bot = true;
  slot.bot_patrol_a = patrol_a;
  slot.bot_patrol_b = patrol_b;
  slot.bot_speed_mps = std::max(0.0, speed_mps);
  slot.bot_heading_to_b = true;
  players_.push_back(slot);
  return id;
}

EntityId AuthoritativeCellWorld::spawnPlayerWithId(EntityId explicit_id,
                                                   const Vec3& pos,
                                                   std::uint8_t team_id) {
  if (explicit_id >= next_entity_id_) {
    next_entity_id_ = explicit_id + 1;
  }
  PlayerSlot slot{};
  slot.character.entity_id = explicit_id;
  slot.character.position = pos;
  slot.character.velocity = {};
  slot.character.yaw_rad = 0.0f;
  slot.character.pitch_rad = 0.0f;
  slot.character.stance = Stance::Standing;
  slot.character.grounded = true;
  slot.character.health = 100.0f;
  slot.character.armor = 50.0f;
  slot.character.alive = true;
  slot.character.team_id = team_id;
  slot.primary_weapon =
      weapons::makeInitialWeaponState(weapons::presetCarbine556(), 120);
  slot.secondary_weapon =
      weapons::makeInitialWeaponState(weapons::presetPistol9mm(), 60);
  slot.active_slot = 0;
  slot.last_input_seq = 0;
  slot.is_bot = false;
  players_.push_back(slot);
  return explicit_id;
}

EntityId AuthoritativeCellWorld::spawnPatrolBotWithId(EntityId explicit_id,
                                                      const Vec3& patrol_a,
                                                      const Vec3& patrol_b,
                                                      double speed_mps,
                                                      std::uint8_t team_id) {
  if (explicit_id >= next_entity_id_) {
    next_entity_id_ = explicit_id + 1;
  }
  PlayerSlot slot{};
  slot.character.entity_id = explicit_id;
  slot.character.position = patrol_a;
  slot.character.velocity = {};
  slot.character.yaw_rad = yawFromDirectionXZ(patrol_b - patrol_a);
  slot.character.pitch_rad = 0.0f;
  slot.character.stance = Stance::Standing;
  slot.character.grounded = true;
  slot.character.health = 100.0f;
  slot.character.armor = 50.0f;
  slot.character.alive = true;
  slot.character.team_id = team_id;
  slot.primary_weapon =
      weapons::makeInitialWeaponState(weapons::presetCarbine556(), 120);
  slot.secondary_weapon =
      weapons::makeInitialWeaponState(weapons::presetPistol9mm(), 60);
  slot.active_slot = 0;
  slot.last_input_seq = 0;
  slot.is_bot = true;
  slot.bot_patrol_a = patrol_a;
  slot.bot_patrol_b = patrol_b;
  slot.bot_speed_mps = std::max(0.0, speed_mps);
  slot.bot_heading_to_b = true;
  players_.push_back(slot);
  return explicit_id;
}

void AuthoritativeCellWorld::insertPlayerSlot(const PlayerSlot& slot) {
  if (slot.character.entity_id >= next_entity_id_) {
    next_entity_id_ = slot.character.entity_id + 1;
  }
  players_.push_back(slot);
}

bool AuthoritativeCellWorld::extractPlayerSlot(EntityId player_id, PlayerSlot& out_slot) {
  pending_inputs_.erase(player_id);
  for (std::size_t i = 0; i < players_.size(); ++i) {
    if (players_[i].character.entity_id == player_id) {
      out_slot = players_[i];
      players_.erase(players_.begin() + static_cast<std::ptrdiff_t>(i));
      return true;
    }
  }
  return false;
}

bool AuthoritativeCellWorld::removePlayer(EntityId player_id) {
  pending_inputs_.erase(player_id);
  for (std::size_t i = 0; i < players_.size(); ++i) {
    if (players_[i].character.entity_id == player_id) {
      players_.erase(players_.begin() + static_cast<std::ptrdiff_t>(i));
      return true;
    }
  }
  return false;
}

void AuthoritativeCellWorld::submitInput(EntityId player_id, const InputCmd& cmd) {
  pending_inputs_[player_id] = cmd;
  if (PlayerSlot* slot = findPlayerMut(player_id)) {
    if ((cmd.buttons & InputButton::kAds) != 0u) {
      slot->tactical_flags |= TacticalNetFlag::kAds;
    } else {
      slot->tactical_flags &=
          static_cast<std::uint16_t>(~TacticalNetFlag::kAds);
    }
  }
}

void AuthoritativeCellWorld::setPlayerTacticalState(
    EntityId player_id,
    std::uint16_t tactical_flags,
    std::int8_t lean_q,
    std::uint8_t peek_y_q) noexcept {
  if (PlayerSlot* slot = findPlayerMut(player_id)) {
    slot->tactical_flags = tactical_flags;
    slot->lean_q = lean_q;
    slot->peek_y_q = peek_y_q;
  }
}

const AuthoritativeCellWorld::PlayerSlot* AuthoritativeCellWorld::findPlayer(
    EntityId id) const noexcept {
  for (const auto& slot : players_) {
    if (slot.character.entity_id == id) {
      return &slot;
    }
  }
  return nullptr;
}

AuthoritativeCellWorld::PlayerSlot* AuthoritativeCellWorld::findPlayerMut(
    EntityId id) noexcept {
  for (auto& slot : players_) {
    if (slot.character.entity_id == id) {
      return &slot;
    }
  }
  return nullptr;
}

void AuthoritativeCellWorld::stepTick() {
  ++tick_;
  last_shots_.clear();
  last_impacts_.clear();
  last_tracers_.clear();
  last_detonations_.clear();

  const spatial::Bvh3D empty_world{};
  const spatial::Bvh3D& world = (world_bvh_ != nullptr) ? *world_bvh_ : empty_world;
  const ICharacterProxy* active_proxy = (proxy_ != nullptr) ? proxy_ : &default_proxy_;
  const IImpactBallistics* active_ballistics =
      (ballistics_ != nullptr) ? ballistics_ : &default_ballistics_;

  // 1) Update kinematics and weapons for all entities.
  for (auto& slot : players_) {
    CharacterProxyState& ch = slot.character;
    if (!ch.alive) {
      ch.velocity = {};
      continue;
    }

    if (slot.is_bot) {
      const Vec3 target =
          slot.bot_heading_to_b ? slot.bot_patrol_b : slot.bot_patrol_a;
      const Vec3 leg = slot.bot_heading_to_b ? (slot.bot_patrol_b - slot.bot_patrol_a)
                                             : (slot.bot_patrol_a - slot.bot_patrol_b);
      const Vec3 leg_dir = normalized(leg, {1.0, 0.0, 0.0});
      const double step = slot.bot_speed_mps * kFixedDt;
      const Vec3 to_target = target - ch.position;
      const double dist = length(to_target);
      ch.yaw_rad = yawFromDirectionXZ(leg_dir);
      ch.pitch_rad = 0.0f;
      if (dist <= step + 1e-12) {
        ch.position = target;
        slot.bot_heading_to_b = !slot.bot_heading_to_b;
      } else {
        ch.position += leg_dir * step;
      }
      ch.velocity = leg_dir * slot.bot_speed_mps;
      ch.velocity.y = 0.0;
      ch.grounded = true;
      continue;
    }

    InputCmd cmd{};
    auto it = pending_inputs_.find(ch.entity_id);
    if (it != pending_inputs_.end()) {
      cmd = it->second;
      pending_inputs_.erase(it);
      if (cmd.sequence > slot.last_input_seq) {
        slot.last_input_seq = cmd.sequence;
      }
    } else {
      cmd.tick = tick_;
      cmd.yaw_rad = ch.yaw_rad;
      cmd.pitch_rad = ch.pitch_rad;
    }

    if ((cmd.buttons & InputButton::kSwitchPrimary) != 0) {
      slot.active_slot = 0;
    } else if ((cmd.buttons & InputButton::kSwitchSecondary) != 0) {
      slot.active_slot = 1;
    }

    stepCharacterKinematics(ch, cmd, world, kFixedDt, gravity_scale_);

    weapons::WeaponState& wstate =
        (slot.active_slot == 0) ? slot.primary_weapon : slot.secondary_weapon;
    const weapons::WeaponSpec& wspec = weapons::findWeaponPreset(wstate.weapon_id);
    const std::uint64_t seed =
        0x51A7000000000000ULL ^
        (static_cast<std::uint64_t>(ch.entity_id) * 0x9E3779B97F4A7C15ULL) ^
        static_cast<std::uint64_t>(tick_);
    const weapons::WeaponStepInput win = makeWeaponStepInput(cmd, ch, seed);
    const weapons::WeaponStepEvent wev = weapons::stepWeapon(
        wstate, wspec, win, static_cast<double>(ch.yaw_rad),
        static_cast<double>(ch.pitch_rad), kFixedDt);

    if (wev.fired) {
      const Vec3 eye = active_proxy->eyePosition(ch);
      const Vec3 launch_dir = normalized(wev.shot_dir, {0.0, 0.0, -1.0});

      if (wspec.fires_impact_grenade) {
        const Vec3 grenade_origin = eye + launch_dir * 0.25;
        grenades_.spawn(ch.entity_id,
                        combat::GrenadeKind::Frag,
                        grenade_origin,
                        launch_dir * wspec.muzzle_velocity_mps,
                        4.5,
                        true,
                        wspec.grenade_blast_radius_m,
                        wspec.grenade_max_damage);
      } else if (wspec.pellet_count > 1u) {
        // Deterministic golden-angle buckshot cone around the shot direction.
        const std::uint8_t pellets = wspec.pellet_count;
        const double spread_cone_rad = std::max(0.0, wspec.pellet_spread_rad);
        const Vec3 ref_up =
            (std::abs(launch_dir.y) < 0.95) ? Vec3{0.0, 1.0, 0.0} : Vec3{1.0, 0.0, 0.0};
        const Vec3 right = normalized(cross(launch_dir, ref_up), {1.0, 0.0, 0.0});
        const Vec3 up = normalized(cross(right, launch_dir), {0.0, 1.0, 0.0});
        const double golden_angle = kPi * (3.0 - 2.2360679774997896964);
        const double shot_phase =
            static_cast<double>(wstate.shot_counter) * 0.7731263;
        const std::uint64_t pellet_seed =
            seed ^ (static_cast<std::uint64_t>(wstate.shot_counter) * 0x9E3779B97F4A7C15ULL);

        for (std::uint32_t pi = 0; pi < static_cast<std::uint32_t>(pellets); ++pi) {
          const double radial_frac =
              std::sqrt((static_cast<double>(pi) + 0.5) / static_cast<double>(pellets));
          std::uint64_t s = pellet_seed +
                            static_cast<std::uint64_t>(pi) * 0xBF58476D1CE4E5B9ULL;
          s = (s ^ (s >> 30)) * 0xBF58476D1CE4E5B9ULL;
          s = (s ^ (s >> 27)) * 0x94D049BB133111EBULL;
          s ^= (s >> 31);
          const double r_jitter = 0.85 + 0.15 * (static_cast<double>(s >> 11) * (1.0 / 9007199254740992.0));
          const double theta = spread_cone_rad * radial_frac * r_jitter;
          const double phi = static_cast<double>(pi) * golden_angle + shot_phase;
          const Vec3 radial_dir = right * std::cos(phi) + up * std::sin(phi);
          const Vec3 pellet_dir = normalized(
              launch_dir * std::cos(theta) + radial_dir * std::sin(theta),
              launch_dir);

          combat::ProjectileSpawnParams psp{};
          psp.owner_id = ch.entity_id;
          psp.weapon_id = wspec.weapon_id;
          psp.caliber_id = wspec.caliber_id;
          psp.origin = eye;
          psp.velocity = pellet_dir * wspec.muzzle_velocity_mps;
          psp.mass_kg = wspec.projectile_mass_kg;
          psp.drag_coeff = wspec.drag_coeff;
          psp.base_damage = wspec.base_damage;
          psp.spawn_tick = tick_;
          psp.shooter_rtt_ms = cmd.client_rtt_ms;
          projectiles_.spawn(psp);
        }
      } else {
        combat::ProjectileSpawnParams psp{};
        psp.owner_id = ch.entity_id;
        psp.weapon_id = wspec.weapon_id;
        psp.caliber_id = wspec.caliber_id;
        psp.origin = eye;
        psp.velocity = launch_dir * wspec.muzzle_velocity_mps;
        psp.mass_kg = wspec.projectile_mass_kg;
        psp.drag_coeff = wspec.drag_coeff;
        psp.base_damage = wspec.base_damage;
        psp.spawn_tick = tick_;
        psp.shooter_rtt_ms = cmd.client_rtt_ms;
        projectiles_.spawn(psp);
      }

      last_shots_.push_back(ShotFiredRecord{
          .shooter_id = ch.entity_id,
          .weapon_id = wspec.weapon_id,
          .muzzle_pos = eye,
          .dir = launch_dir,
      });
    }

    const bool throw_held = (cmd.buttons & InputButton::kThrowGrenade) != 0;
    if (throw_held && !slot.throw_held_prev) {
      const Vec3 eye = active_proxy->eyePosition(ch);
      const Vec3 look =
          lookDirection(static_cast<double>(ch.yaw_rad), static_cast<double>(ch.pitch_rad));
      const Vec3 origin = eye + look * 0.45;
      const Vec3 lob_velocity = look * 16.5 + Vec3{0.0, 6.5, 0.0};
      grenades_.spawn(ch.entity_id, combat::GrenadeKind::Frag, origin, lob_velocity, 3.5);
    }
    slot.throw_held_prev = throw_held;
  }

  // 2) Record hitbox history for this tick.
  std::vector<CharacterProxyState> char_states;
  char_states.reserve(players_.size());
  for (const auto& slot : players_) {
    char_states.push_back(slot.character);
  }
  hitbox_history_.recordTick(tick_, serverTimeSec(), char_states, *active_proxy);

  // 3) Step ballistic projectiles with lag-compensated or live hitbox queries.
  std::unordered_map<std::uint32_t, double> impact_multipliers;
  const double now_s = serverTimeSec();
  auto check_character = [&](const combat::ProjectilePool::ActiveProjectile& p,
                             const Vec3& seg_a,
                             const Vec3& seg_b) -> RayHit {
    double target_time_s = now_s;
    if (lag_comp_enabled_) {
      const double rewind_s =
          std::clamp(static_cast<double>(p.shooter_rtt_ms) * 0.001, 0.0, 0.45);
      target_time_s = now_s - rewind_s;
    }
    double dmg_mult = 1.0;
    RayHit hit = hitbox_history_.queryRewoundSegment(
        target_time_s, seg_a, seg_b, p.owner_id, &dmg_mult);
    if (hit.hit) {
      impact_multipliers[p.id] = dmg_mult;
    }
    return hit;
  };

  projectiles_.step(world, *active_ballistics, kFixedDt, last_impacts_,
                    last_tracers_, check_character);

  for (auto& ev : last_impacts_) {
    if (!ev.hit_character) {
      continue;
    }
    PlayerSlot* target = findPlayerMut(ev.hit_entity_id);
    if (target == nullptr || !target->character.alive) {
      continue;
    }
    auto mit = impact_multipliers.find(ev.projectile_id);
    if (mit != impact_multipliers.end()) {
      ev.damage *= mit->second;
    }
    applyArmorDamage(target->character, ev.damage);
  }

  // 4) Step grenades and apply cover-occluded blast damage.
  grenades_.step(world, kFixedDt, last_detonations_);
  for (const auto& det : last_detonations_) {
    for (auto& slot : players_) {
      if (!slot.character.alive) {
        continue;
      }
      const Vec3 target_pt = slot.character.position + Vec3{0.0, 1.0, 0.0};
      const combat::GrenadeDamageResult res =
          combat::GrenadeSim::evaluateBlastDamage(det, target_pt, world);
      if (!res.occluded && res.damage > 0.0) {
        applyArmorDamage(slot.character, res.damage);
      }
    }
  }
}

WorldSnapshotPacket AuthoritativeCellWorld::buildSnapshotFor(EntityId viewer_id) const {
  WorldSnapshotPacket snap{};
  snap.server_tick = tick_;
  snap.server_time_s = serverTimeSec();

  const PlayerSlot* viewer = findPlayer(viewer_id);
  const bool filter_aoi = (viewer != nullptr && aoi_radius_m_ > 0.0);
  const Vec3 viewer_pos = viewer != nullptr ? viewer->character.position : Vec3{};
  if (viewer != nullptr) {
    snap.last_processed_input_seq = viewer->last_input_seq;
  }

  snap.entities.reserve(players_.size());
  const double aoi_sq = aoi_radius_m_ * aoi_radius_m_;
  for (const auto& slot : players_) {
    const bool is_self = (slot.character.entity_id == viewer_id);
    if (filter_aoi && !is_self) {
      if (lengthSq(slot.character.position - viewer_pos) > aoi_sq) {
        continue;
      }
    }
    ReplicatedEntityState rs{};
    rs.entity_id = slot.character.entity_id;
    rs.position = slot.character.position;
    rs.velocity = slot.character.velocity;
    rs.yaw_rad = slot.character.yaw_rad;
    rs.pitch_rad = slot.character.pitch_rad;
    rs.stance = slot.character.stance;
    rs.health = slot.character.health;
    rs.armor = slot.character.armor;
    rs.alive = slot.character.alive;
    rs.team_id = slot.character.team_id;
    const weapons::WeaponState& ws =
        (slot.active_slot == 0) ? slot.primary_weapon : slot.secondary_weapon;
    const weapons::WeaponSpec& active_spec =
        weapons::findWeaponPreset(ws.weapon_id);
    rs.ammo_in_mag = ws.ammo_in_mag;
    rs.round_in_chamber = ws.round_in_chamber;
    rs.weapon_phase = ws.phase;
    rs.tactical_flags = slot.tactical_flags;
    rs.lean_q = slot.lean_q;
    rs.peek_y_q = slot.peek_y_q;
    rs.active_weapon_id = static_cast<std::uint8_t>(
        std::min<std::uint16_t>(active_spec.weapon_id, 255u));
    snap.entities.push_back(rs);
  }
  return snap;
}

void PredictedClient::init(EntityId local_player_id, const Vec3& start_pos) {
  local_id_ = local_player_id;
  next_seq_ = 1;
  local_state_ = CharacterProxyState{};
  local_state_.entity_id = local_player_id;
  local_state_.position = start_pos;
  local_state_.stance = Stance::Standing;
  local_state_.grounded = true;
  local_state_.health = 100.0f;
  local_state_.armor = 50.0f;
  local_state_.alive = true;
  local_weapon_ =
      weapons::makeInitialWeaponState(weapons::presetCarbine556(), 120);
  unacked_inputs_.clear();
  remote_entities_.clear();
  last_reconcile_err_m_ = 0.0;
}

InputCmd PredictedClient::sampleAndPredict(const InputCmd& raw_input,
                                           const spatial::Bvh3D& world,
                                           double dt_s) {
  InputCmd cmd = raw_input;
  cmd.sequence = next_seq_++;
  unacked_inputs_.push_back(cmd);

  stepCharacterKinematics(local_state_, cmd, world, dt_s, gravity_scale_);

  const weapons::WeaponSpec& spec = weapons::presetCarbine556();
  const std::uint64_t seed =
      0xC11E000000000000ULL ^
      (static_cast<std::uint64_t>(cmd.sequence) * 0x9E3779B97F4A7C15ULL) ^
      static_cast<std::uint64_t>(cmd.tick);
  const weapons::WeaponStepInput win =
      makeWeaponStepInput(cmd, local_state_, seed);
  (void)weapons::stepWeapon(local_weapon_, spec, win,
                            static_cast<double>(local_state_.yaw_rad),
                            static_cast<double>(local_state_.pitch_rad), dt_s);

  return cmd;
}

void PredictedClient::applyServerSnapshot(const WorldSnapshotPacket& snap,
                                          const spatial::Bvh3D& world) {
  const ReplicatedEntityState* local_ent = nullptr;
  remote_entities_.clear();
  remote_entities_.reserve(snap.entities.size());

  for (const auto& e : snap.entities) {
    if (e.entity_id == local_id_) {
      local_ent = &e;
    } else {
      remote_entities_.push_back(e);
    }
  }

  while (!unacked_inputs_.empty() &&
         unacked_inputs_.front().sequence <= snap.last_processed_input_seq) {
    unacked_inputs_.pop_front();
  }

  if (local_ent == nullptr) {
    return;
  }

  last_reconcile_err_m_ = distance(local_state_.position, local_ent->position);

  local_state_.position = local_ent->position;
  local_state_.velocity = local_ent->velocity;
  local_state_.yaw_rad = local_ent->yaw_rad;
  local_state_.pitch_rad = local_ent->pitch_rad;
  local_state_.stance = local_ent->stance;
  local_state_.grounded = std::abs(local_ent->velocity.y) < 1e-3;
  local_state_.health = local_ent->health;
  local_state_.armor = local_ent->armor;
  local_state_.alive = local_ent->alive;
  local_state_.team_id = local_ent->team_id;

  local_weapon_.ammo_in_mag = local_ent->ammo_in_mag;
  local_weapon_.round_in_chamber = local_ent->round_in_chamber;
  local_weapon_.phase = local_ent->weapon_phase;

  for (const auto& cmd : unacked_inputs_) {
    stepCharacterKinematics(local_state_, cmd, world, kFixedDt, gravity_scale_);
  }
}

}  // namespace shooter::net
