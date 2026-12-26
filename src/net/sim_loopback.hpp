// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "core/shooter_types.hpp"
#include "net/bitstream.hpp"
#include "net/hitbox_history.hpp"
#include "spatial/bvh3d.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::net {

namespace TacticalNetFlag {
inline constexpr std::uint16_t kNone = 0u;
inline constexpr std::uint16_t kAds = 1u << 0;
inline constexpr std::uint16_t kFlashlight = 1u << 1;
inline constexpr std::uint16_t kLaser = 1u << 2;
inline constexpr std::uint16_t kBlindFire = 1u << 3;
inline constexpr std::uint16_t kAutoPeek = 1u << 4;
inline constexpr std::uint16_t kCantedSight = 1u << 5;
inline constexpr std::uint16_t kOnLadder = 1u << 6;
inline constexpr std::uint16_t kOnZipline = 1u << 7;
inline constexpr std::uint16_t kScopingGlint = 1u << 8;
inline constexpr std::uint16_t kSliding = 1u << 9;
inline constexpr std::uint16_t kMounted = 1u << 10;
inline constexpr std::uint16_t kDroneActive = 1u << 11;
}  // namespace TacticalNetFlag

struct ReplicatedEntityState {
  EntityId entity_id = kInvalidEntityId;
  Vec3 position{};
  Vec3 velocity{};
  float yaw_rad = 0.0f;
  float pitch_rad = 0.0f;
  Stance stance = Stance::Standing;
  float health = 100.0f;
  float armor = 50.0f;
  bool alive = true;
  std::uint8_t team_id = 0;
  std::uint16_t ammo_in_mag = 0;
  bool round_in_chamber = false;
  weapons::WeaponPhase weapon_phase = weapons::WeaponPhase::Ready;
  // Step 15: compact replicated tactical pose & gear state (0 extra delta bytes when unchanged).
  std::uint16_t tactical_flags = TacticalNetFlag::kNone;
  std::int8_t lean_q = 0;             // [-100 .. +100] -> [-1.0 .. +1.0]
  std::uint8_t peek_y_q = 0;          // [0 .. 255] -> [0.0 .. 0.60 m]
  std::uint8_t active_weapon_id = 4;  // 1..7
};

struct WorldSnapshotPacket {
  Tick server_tick = 0;
  double server_time_s = 0.0;
  std::uint32_t last_processed_input_seq = 0;
  std::vector<ReplicatedEntityState> entities;
};

void encodeInputCmd(const InputCmd& cmd, BitWriter& out);
[[nodiscard]] bool decodeInputCmd(BitReader& in, InputCmd& out) noexcept;

void encodeSnapshot(const WorldSnapshotPacket& snap, BitWriter& out);
[[nodiscard]] bool decodeSnapshot(BitReader& in, WorldSnapshotPacket& out);

/**
 * Simple replaceable kinematic locomotion step shared identically by
 * PredictedClient and AuthoritativeCellWorld until body-simulator's
 * DirectEmbodimentController plugs into this tick contract.
 */
void stepCharacterKinematics(CharacterProxyState& state,
                             const InputCmd& cmd,
                             const spatial::Bvh3D& world,
                             double dt_s,
                             double gravity_scale = 1.0) noexcept;

/**
 * In-process network emulator introducing configurable one-way latency, jitter,
 * and packet loss on serialized binary packets.
 */
struct NetEmulationConfig {
  double one_way_latency_ms = 0.0;
  double jitter_ms = 0.0;
  double packet_loss_ratio = 0.0;  // [0, 1]
  std::uint64_t seed = 0xC0FFEE123456789ULL;
};

class LoopbackNetChannel {
 public:
  void configure(const NetEmulationConfig& cfg) noexcept;
  void clear() noexcept;

  void send(std::vector<std::uint8_t> payload, double now_s);
  void receiveReady(double now_s, std::vector<std::vector<std::uint8_t>>& out_packets);

  [[nodiscard]] std::uint64_t bytesSent() const noexcept { return bytes_sent_; }
  [[nodiscard]] std::uint64_t packetsDropped() const noexcept { return packets_dropped_; }

 private:
  struct InFlight {
    double deliver_at_s = 0.0;
    std::vector<std::uint8_t> payload;
  };
  NetEmulationConfig cfg_{};
  std::uint64_t rng_state_ = 1;
  std::deque<InFlight> queue_;
  std::uint64_t bytes_sent_ = 0;
  std::uint64_t packets_dropped_ = 0;

  double nextUniform01() noexcept;
};

/**
 * Headless authoritative simulation cell (BigWorld CellApp concept in miniature).
 * Runs purely in C++ without any graphics context at fixed 60 Hz, featuring:
 * - SoA character + weapon state
 * - Lag-compensated hitbox rewind on weapon fire
 * - Area-of-Interest (AOI) spatial filtering for MMO-scale snapshot budgets
 */
class AuthoritativeCellWorld {
 public:
  struct PlayerSlot {
    CharacterProxyState character{};
    weapons::WeaponState primary_weapon{};
    weapons::WeaponState secondary_weapon{};
    std::uint8_t active_slot = 0;
    std::uint32_t last_input_seq = 0;
    bool is_bot = false;
    Vec3 bot_patrol_a{};
    Vec3 bot_patrol_b{};
    double bot_speed_mps = 4.5;
    bool bot_heading_to_b = true;
    bool throw_held_prev = false;
    std::uint16_t tactical_flags = TacticalNetFlag::kNone;
    std::int8_t lean_q = 0;
    std::uint8_t peek_y_q = 0;
  };

  struct ShotFiredRecord {
    EntityId shooter_id = kInvalidEntityId;
    std::uint16_t weapon_id = 1;
    Vec3 muzzle_pos{};
    Vec3 dir{0.0, 0.0, -1.0};
  };

  AuthoritativeCellWorld();

  void setWorldBvh(const spatial::Bvh3D* bvh) noexcept { world_bvh_ = bvh; }
  void setImpactBallistics(const IImpactBallistics* ballistics) noexcept { ballistics_ = ballistics; }
  void setCharacterProxy(const ICharacterProxy* proxy) noexcept { proxy_ = proxy; }
  void setLagCompensationEnabled(bool enabled) noexcept { lag_comp_enabled_ = enabled; }
  void setAoiRadiusMeters(double radius_m) noexcept { aoi_radius_m_ = radius_m; }

  EntityId spawnPlayer(const Vec3& pos, std::uint8_t team_id = 0);
  EntityId spawnPlayerWithId(EntityId explicit_id, const Vec3& pos, std::uint8_t team_id = 0);
  void insertPlayerSlot(const PlayerSlot& slot);
  bool extractPlayerSlot(EntityId player_id, PlayerSlot& out_slot);
  bool removePlayer(EntityId player_id);
  EntityId spawnPatrolBot(const Vec3& patrol_a,
                          const Vec3& patrol_b,
                          double speed_mps = 4.5,
                          std::uint8_t team_id = 1);
  EntityId spawnPatrolBotWithId(EntityId explicit_id,
                                const Vec3& patrol_a,
                                const Vec3& patrol_b,
                                double speed_mps = 4.5,
                                std::uint8_t team_id = 1);

  void submitInput(EntityId player_id, const InputCmd& cmd);
  void setPlayerTacticalState(EntityId player_id,
                              std::uint16_t tactical_flags,
                              std::int8_t lean_q = 0,
                              std::uint8_t peek_y_q = 0) noexcept;
  void setGravityScale(double scale) noexcept {
    gravity_scale_ = (scale >= 0.25 && scale <= 2.5) ? scale : 1.0;
  }
  [[nodiscard]] double gravityScale() const noexcept { return gravity_scale_; }
  void stepTick();

  [[nodiscard]] WorldSnapshotPacket buildSnapshotFor(EntityId viewer_id) const;

  [[nodiscard]] Tick currentTick() const noexcept { return tick_; }
  [[nodiscard]] double serverTimeSec() const noexcept { return static_cast<double>(tick_) * kFixedDt; }
  [[nodiscard]] const std::vector<PlayerSlot>& players() const noexcept { return players_; }
  [[nodiscard]] const PlayerSlot* findPlayer(EntityId id) const noexcept;
  [[nodiscard]] const HitboxHistory& hitboxHistory() const noexcept { return hitbox_history_; }
  [[nodiscard]] const combat::ProjectilePool& projectiles() const noexcept { return projectiles_; }
  [[nodiscard]] combat::ProjectilePool& projectilesMut() noexcept { return projectiles_; }
  [[nodiscard]] std::vector<PlayerSlot>& playersMut() noexcept { return players_; }
  [[nodiscard]] const combat::GrenadeSim& grenades() const noexcept { return grenades_; }
  [[nodiscard]] const std::vector<ShotFiredRecord>& lastTickShots() const noexcept {
    return last_shots_;
  }
  [[nodiscard]] const std::vector<combat::ProjectileImpactEvent>& lastTickImpacts() const noexcept {
    return last_impacts_;
  }
  [[nodiscard]] const std::vector<combat::TracerSegment>& lastTickTracers() const noexcept {
    return last_tracers_;
  }
  [[nodiscard]] const std::vector<combat::GrenadeDetonationEvent>& lastTickDetonations() const noexcept {
    return last_detonations_;
  }

 private:
  const spatial::Bvh3D* world_bvh_ = nullptr;
  DefaultCharacterProxy default_proxy_{};
  const ICharacterProxy* proxy_ = &default_proxy_;
  combat::StubImpactBallistics default_ballistics_{};
  const IImpactBallistics* ballistics_ = &default_ballistics_;

  Tick tick_ = 0;
  EntityId next_entity_id_ = 1;
  bool lag_comp_enabled_ = true;
  double aoi_radius_m_ = 120.0;
  double gravity_scale_ = 1.0;

  std::vector<PlayerSlot> players_;
  std::unordered_map<EntityId, InputCmd> pending_inputs_;
  HitboxHistory hitbox_history_;
  combat::ProjectilePool projectiles_;
  combat::GrenadeSim grenades_;
  std::vector<ShotFiredRecord> last_shots_;
  std::vector<combat::ProjectileImpactEvent> last_impacts_;
  std::vector<combat::TracerSegment> last_tracers_;
  std::vector<combat::GrenadeDetonationEvent> last_detonations_;

  PlayerSlot* findPlayerMut(EntityId id) noexcept;
};

/**
 * Client-side prediction, server reconciliation, and remote entity interpolation.
 */
class PredictedClient {
 public:
  void init(EntityId local_player_id, const Vec3& start_pos);
  void setGravityScale(double scale) noexcept {
    gravity_scale_ = (scale >= 0.25 && scale <= 2.5) ? scale : 1.0;
  }
  [[nodiscard]] double gravityScale() const noexcept { return gravity_scale_; }

  InputCmd sampleAndPredict(const InputCmd& raw_input,
                            const spatial::Bvh3D& world,
                            double dt_s);

  void applyServerSnapshot(const WorldSnapshotPacket& snap, const spatial::Bvh3D& world);

  [[nodiscard]] const CharacterProxyState& localPredictedState() const noexcept { return local_state_; }
  [[nodiscard]] const weapons::WeaponState& localWeaponState() const noexcept { return local_weapon_; }
  [[nodiscard]] const std::vector<ReplicatedEntityState>& remoteEntities() const noexcept {
    return remote_entities_;
  }
  [[nodiscard]] double lastReconciliationErrorMeters() const noexcept { return last_reconcile_err_m_; }
  [[nodiscard]] std::size_t unackedInputCount() const noexcept { return unacked_inputs_.size(); }

 private:
  EntityId local_id_ = kInvalidEntityId;
  std::uint32_t next_seq_ = 1;
  CharacterProxyState local_state_{};
  weapons::WeaponState local_weapon_{};
  std::deque<InputCmd> unacked_inputs_;
  std::vector<ReplicatedEntityState> remote_entities_;
  double last_reconcile_err_m_ = 0.0;
  double gravity_scale_ = 1.0;
};

}  // namespace shooter::net
