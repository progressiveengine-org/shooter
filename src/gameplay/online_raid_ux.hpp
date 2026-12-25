// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"

namespace shooter::gameplay {

enum class OnlineMatchMode : std::uint8_t {
  CoopRaid = 0,
  PvPvEExtraction = 1,
  Domination4v4 = 2,
  SniperDuel = 3,
  LairPurge = 4,
};

[[nodiscard]] const char* onlineMatchModeName(OnlineMatchMode mode) noexcept;
[[nodiscard]] const char* onlineMatchModeSummary(OnlineMatchMode mode) noexcept;

enum class TacticalRadioPingKind : std::uint8_t {
  Enemy = 0,
  Sniper = 1,
  Breach = 2,
  Extract = 3,
  NeedHelp = 4,
};

[[nodiscard]] const char* tacticalRadioPingLabel(TacticalRadioPingKind kind) noexcept;

struct TacticalRadioPing {
  std::uint32_t ping_id = 0;
  TacticalRadioPingKind kind = TacticalRadioPingKind::Enemy;
  EntityId sender_id = kInvalidEntityId;
  std::string sender_callsign;
  Vec3 position{};
  double age_s = 0.0;
  double lifetime_s = 14.0;
};

struct ScoreboardRow {
  EntityId entity_id = kInvalidEntityId;
  std::string callsign;
  std::uint8_t team_id = 0;
  std::string role_tag;  // e.g. "LEADER", "ALLY", "SUPPRESSOR", "SNIPER", "REMOTE"
  std::uint32_t kills = 0;
  std::uint32_t deaths = 0;
  std::uint32_t headshots = 0;
  std::uint32_t assists = 0;
  int ping_ms = 0;
  bool alive = true;
  bool is_local = false;

  [[nodiscard]] std::uint32_t score() const noexcept {
    return kills * 100u + headshots * 25u + assists * 40u;
  }
};

struct SquadLobbyState {
  bool overlay_open = false;
  OnlineMatchMode selected_mode = OnlineMatchMode::PvPvEExtraction;
  std::string room_code = "PE-4812";
  std::string map_name = "BAUNATAL ZOB";
  bool local_ready = true;
  bool connected_online = false;
  int max_players = 16;
};

/**
 * Manages Step-15 Live Online Raid UX:
 * - Squad Lobby & Mode Switcher (`CO-OP RAID`, `PvPvE EXTRACTION`, `4v4 DOMINATION`, `SNIPER DUEL`)
 * - Live sorted Scoreboard (`F12`) tracking players, squadmate, and hostile roles
 * - 3D Tactical Radio Pings (`ENEMY`, `SNIPER`, `BREACH`, `EXTRACT`, `NEED HELP`)
 */
class OnlineRaidUxSystem {
 public:
  void reset(std::string map_name = "BAUNATAL ZOB");

  void toggleOverlay() noexcept { lobby_.overlay_open = !lobby_.overlay_open; }
  void setOverlayOpen(bool open) noexcept { lobby_.overlay_open = open; }
  void setConnectedOnline(bool online) noexcept { lobby_.connected_online = online; }

  std::string selectMatchMode(OnlineMatchMode mode);
  std::string cycleMatchMode();
  void setRoomCode(std::string code);
  std::string regenerateRoomCode(std::uint64_t seed);

  void upsertScoreboardRow(const ScoreboardRow& row);
  void recordKill(EntityId killer_id,
                  EntityId victim_id,
                  bool headshot,
                  const std::string& killer_name = "",
                  const std::string& victim_name = "");
  void sortScoreboard();

  TacticalRadioPing addRadioPing(TacticalRadioPingKind kind,
                                 EntityId sender_id,
                                 std::string sender_callsign,
                                 const Vec3& world_pos);

  void step(double dt_s);

  [[nodiscard]] const SquadLobbyState& lobby() const noexcept { return lobby_; }
  [[nodiscard]] const std::vector<ScoreboardRow>& scoreboard() const noexcept {
    return scoreboard_;
  }
  [[nodiscard]] const std::vector<TacticalRadioPing>& radioPings() const noexcept {
    return radio_pings_;
  }
  [[nodiscard]] const std::vector<std::string>& radioFeed() const noexcept {
    return radio_feed_;
  }

 private:
  SquadLobbyState lobby_{};
  std::vector<ScoreboardRow> scoreboard_;
  std::vector<TacticalRadioPing> radio_pings_;
  std::vector<std::string> radio_feed_;
  std::uint32_t next_ping_id_ = 1;
};

}  // namespace shooter::gameplay
