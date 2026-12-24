// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/interactive_world.hpp"
#include "net/sim_loopback.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Commo-Rose Radial Squad Orders & Allied AI Squadmate (`ALPHA-2`)
// ---------------------------------------------------------------------------

enum class SquadOrderKind : std::uint8_t {
  Follow = 0,
  HoldPosition = 1,
  Assault = 2,
  CoverSector = 3,
  RevivePlayer = 4,
  BreachAndFlash = 5,
};

[[nodiscard]] const char* squadOrderName(SquadOrderKind order) noexcept;

struct AlliedSquadmate {
  bool active = false;
  EntityId entity_id = 8801;
  std::string callsign = "ALPHA-2";
  Vec3 position{};
  Vec3 velocity{};
  double yaw_rad = 0.0;
  double pitch_rad = 0.0;
  float health = 120.0f;
  float max_health = 120.0f;
  bool alive = true;
  SquadOrderKind order = SquadOrderKind::Follow;
  Vec3 order_anchor{};
  double fire_cooldown_s = 0.0;
  double revive_progress = 0.0;
  std::string last_radio_reply;
};

// ---------------------------------------------------------------------------
// Multi-Stage Raid Contract (Keycard -> Hack Terminal Wave Defense -> Extract)
// ---------------------------------------------------------------------------

enum class RaidContractStage : std::uint8_t {
  Inactive = 0,
  FindKeycard = 1,
  HackTerminal = 2,
  ExtractRooftop = 3,
  Completed = 4,
};

struct RaidContractState {
  RaidContractStage stage = RaidContractStage::Inactive;
  Vec3 keycard_pos{};
  Vec3 terminal_pos{};
  Vec3 extract_pos{};
  bool keycard_collected = false;
  double hack_elapsed_s = 0.0;
  double hack_duration_s = 25.0;
  double next_wave_s = 6.0;
  int waves_spawned = 0;
  std::uint32_t reward_credits = 1500;
  std::uint32_t reward_xp = 450;
};

// ---------------------------------------------------------------------------
// Killhouse Time-Trial Shooting Course (Hostile Plates + No-Shoot Penalties)
// ---------------------------------------------------------------------------

struct KillhouseTarget {
  std::uint32_t target_id = 0;
  Vec3 position{};
  double radius_m = 0.42;
  bool is_no_shoot = false;  // blue friendly silhouette -> +3.0s penalty if hit
  bool hit = false;
};

struct KillhouseTrialState {
  bool active = false;
  bool finished = false;
  double elapsed_s = 0.0;
  double penalty_s = 0.0;
  std::uint32_t shots_fired = 0;
  std::uint32_t hostile_hits = 0;
  std::uint32_t no_shoot_hits = 0;
  double angular_spread_accum_deg = 0.0;
  double computed_moa = 0.0;
  std::vector<KillhouseTarget> targets;
};

// ---------------------------------------------------------------------------
// Server / Room Browser Catalog Entry (WebSocket / UDP Lobbies)
// ---------------------------------------------------------------------------

struct ServerBrowserEntry {
  std::string room_code;
  std::string name;
  std::string map_name;
  std::string ws_url;
  int players = 1;
  int max_players = 32;
  int ping_ms = 24;
  bool is_local = false;
};

struct SquadContractTickOutput {
  bool squadmate_fired = false;
  Vec3 squadmate_muzzle{};
  Vec3 squadmate_target{};
  bool squadmate_breached_door = false;
  std::uint32_t breached_door_id = 0;
  bool squadmate_threw_flash = false;
  Vec3 flash_target_pos{};
  bool player_revived_by_ally = false;
  bool contract_stage_advanced = false;
  bool contract_completed_now = false;
  bool spawn_defense_wave_now = false;
  Vec3 defense_wave_pos{};
  bool killhouse_finished_now = false;
  double killhouse_final_time_s = 0.0;
  double killhouse_final_moa = 0.0;
  std::vector<std::string> log_messages;
};

/**
 * Coordinates the Allied AI Squadmate (`ALPHA-2`) with Commo-Rose orders,
 * the 3-stage Raid Contract (Keycard -> Hack Terminal Defense -> Rooftop Extract),
 * the Killhouse Time-Trial course, and the Server/Room Browser entries.
 */
class SquadAiAndContractsSystem {
 public:
  void clear();

  void initForArena(const Vec3& spawn_pos,
                    const Vec3& mid_floor_pos,
                    const Vec3& rooftop_pos);

  // --- Allied Squadmate & Commo-Rose ---
  std::string issueSquadOrder(SquadOrderKind order,
                              const Vec3& player_pos,
                              const Vec3& aim_point);
  void respawnSquadmate(const Vec3& near_pos);

  // --- Multi-Stage Raid Contract ---
  std::string startRaidContract();
  [[nodiscard]] std::string contractObjectiveLabel() const;
  [[nodiscard]] double contractProgressRatio() const noexcept;

  // --- Killhouse Time-Trial ---
  std::string startKillhouseTrial(const Vec3& origin_pos, double yaw_rad);
  bool recordKillhouseShot(const Vec3& ray_origin,
                           const Vec3& ray_dir,
                           double max_t,
                           std::string* out_log = nullptr);

  /** Advances squadmate movement/combat/revive, contract stages, and killhouse timer. */
  SquadContractTickOutput step(double dt_s,
                               const Vec3& player_pos,
                               bool player_alive,
                               bool player_downed,
                               const spatial::Bvh3D& bvh,
                               InteractiveWorldSystem* iw = nullptr,
                               net::AuthoritativeCellWorld* world = nullptr);

  [[nodiscard]] const AlliedSquadmate& squadmate() const noexcept { return ally_; }
  [[nodiscard]] const RaidContractState& contract() const noexcept { return contract_; }
  [[nodiscard]] const KillhouseTrialState& killhouse() const noexcept { return killhouse_; }
  [[nodiscard]] const std::vector<ServerBrowserEntry>& serverBrowser() const noexcept {
    return servers_;
  }
  [[nodiscard]] std::size_t remainingKillhouseHostiles() const noexcept;

 private:
  AlliedSquadmate ally_{};
  RaidContractState contract_{};
  KillhouseTrialState killhouse_{};
  std::vector<ServerBrowserEntry> servers_;
};

}  // namespace shooter::gameplay
