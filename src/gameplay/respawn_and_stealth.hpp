// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Multi-Beacon Respawn, Downed/Bleedout Revival & Gear Insurance
// ---------------------------------------------------------------------------

enum class RespawnBeaconKind : std::uint8_t {
  SafeCamp = 0,
  SquadRally = 1,
  SectorPoint = 2,
  Clinic = 3,
};

struct RespawnBeacon {
  std::uint32_t beacon_id = 0;
  RespawnBeaconKind kind = RespawnBeaconKind::SafeCamp;
  std::string label;
  Vec3 position{};
  std::uint8_t team_id = 0;
  EntityId owner_id = kInvalidEntityId;
  double cooldown_s = 0.0;
  double remaining_cooldown_s = 0.0;
  bool active = true;
  std::uint32_t fee_credits = 0;
};

enum class PlayerLifePhase : std::uint8_t {
  Alive = 0,
  Downed = 1,
  DeadAwaitingRespawn = 2,
};

struct PlayerLifeState {
  EntityId entity_id = kInvalidEntityId;
  std::string callsign = "PLAYER";
  PlayerLifePhase phase = PlayerLifePhase::Alive;
  double bleedout_remaining_s = 0.0;
  double bleedout_duration_s = 15.0;
  double revive_progress = 0.0;  // [0, 1]
  double spawn_grace_remaining_s = 0.0;
  double respawn_lockout_s = 0.0;
  bool gear_insured = false;
  std::uint32_t insurance_policy_cost = 0;
};

class RespawnSystem {
 public:
  void clear();

  std::uint32_t registerBeacon(RespawnBeaconKind kind,
                               std::string label,
                               const Vec3& position,
                               std::uint8_t team_id = 0,
                               EntityId owner_id = kInvalidEntityId,
                               double cooldown_s = 0.0,
                               std::uint32_t fee_credits = 0);

  /** Deploys or relocates a player's Squad Rally Beacon (`V` key). */
  std::uint32_t deploySquadRallyBeacon(EntityId owner_id,
                                       std::uint8_t team_id,
                                       const Vec3& position,
                                       double cooldown_s = 10.0);

  void registerPlayer(EntityId entity_id, std::string callsign = "PLAYER");
  PlayerLifeState& playerState(EntityId entity_id);
  [[nodiscard]] const PlayerLifeState* findPlayerState(EntityId entity_id) const noexcept;

  /** Insures current raid backpack items so death ships them back via `ParcelMailBox`. */
  bool purchaseGearInsurance(EntityId entity_id,
                             std::uint32_t backpack_value,
                             std::uint32_t& wallet,
                             std::uint32_t* out_cost = nullptr);

  /** Places a critically injured player into Downed/Bleedout phase awaiting ally revive. */
  void enterDowned(EntityId entity_id, double bleedout_s = 15.0);

  /**
   * Advances ally revival for a downed player when `ally_pos` is within 2.8 m
   * and `revive_held` is true. Restores player at 45 HP on completion.
   */
  bool stepAllyRevive(EntityId downed_id,
                      const Vec3& downed_pos,
                      const Vec3& ally_pos,
                      bool revive_held,
                      double dt_s,
                      net::AuthoritativeCellWorld& world);

  /**
   * Confirms player death, transitioning to `DeadAwaitingRespawn`. If gear is
   * insured and `inv` + `mail_box` are provided, enqueues an `InsuranceReturn` parcel.
   */
  void confirmDeath(EntityId entity_id,
                    PlayerInventory* inv,
                    ParcelMailBox* mail_box,
                    double now_s,
                    double respawn_lockout_s = 2.0);

  /** Advances beacon cooldowns, bleedout timers, respawn lockouts, and spawn grace. */
  void step(double dt_s,
            net::AuthoritativeCellWorld& world,
            PlayerInventory* local_inv = nullptr,
            ParcelMailBox* mail_box = nullptr,
            double now_s = 0.0);

  [[nodiscard]] std::vector<RespawnBeacon> availableBeaconsForTeam(std::uint8_t team_id) const;

  /** Respawns `entity_id` at `beacon_id` with full vitals and `spawn_grace_s` invulnerability. */
  bool respawnAtBeacon(EntityId entity_id,
                       std::uint32_t beacon_id,
                       net::AuthoritativeCellWorld& world,
                       std::uint32_t* wallet = nullptr,
                       double spawn_grace_s = 3.0,
                       std::string* out_msg = nullptr);

  [[nodiscard]] bool isInSpawnGrace(EntityId entity_id) const noexcept;
  [[nodiscard]] const std::vector<RespawnBeacon>& beacons() const noexcept { return beacons_; }

 private:
  std::uint32_t next_beacon_id_ = 1;
  std::vector<RespawnBeacon> beacons_;
  std::unordered_map<EntityId, PlayerLifeState> players_;
};

// ---------------------------------------------------------------------------
// Day/Night, Flashlight, Crouch & Suppressor Stealth Sensor Model
// ---------------------------------------------------------------------------

struct StealthEnvironmentParams {
  double ambient_darkness = 0.0;  // [0 bright day .. 1 deep night]
  bool target_flashlight_on = false;
  bool target_crouching = false;
  bool target_suppressed = false;
  bool target_firing_recently = false;
  double base_vision_range_m = 48.0;
  double base_hearing_range_m = 42.0;
};

struct StealthDetectionResult {
  double effective_vision_range_m = 48.0;
  double effective_hearing_range_m = 42.0;
  bool visually_detected = false;
  bool acoustically_detected = false;
};

class StealthSensorModel {
 public:
  [[nodiscard]] static StealthDetectionResult evaluate(
      const Vec3& observer_eye,
      const Vec3& target_eye,
      const spatial::Bvh3D& bvh,
      const TacticalUtilitySystem* tactical_util,
      const StealthEnvironmentParams& params) noexcept;
};

}  // namespace shooter::gameplay
