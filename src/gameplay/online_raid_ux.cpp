// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/online_raid_ux.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

namespace shooter::gameplay {

namespace {

[[nodiscard]] std::string sanitizeAscii(std::string_view raw, std::size_t max_len) {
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

[[nodiscard]] std::string makeDefaultCallsign(EntityId id) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "PLAYER-%llu",
                static_cast<unsigned long long>(id));
  return std::string(buf);
}

}  // namespace

const char* onlineMatchModeName(OnlineMatchMode mode) noexcept {
  switch (mode) {
    case OnlineMatchMode::CoopRaid:
      return "CO-OP RAID";
    case OnlineMatchMode::PvPvEExtraction:
      return "PvPvE EXTRACTION";
    case OnlineMatchMode::Domination4v4:
      return "4v4 DOMINATION";
    case OnlineMatchMode::SniperDuel:
      return "SNIPER DUEL";
    case OnlineMatchMode::LairPurge:
      return "LAIR PURGE";
    default:
      return "PvPvE EXTRACTION";
  }
}

const char* onlineMatchModeSummary(OnlineMatchMode mode) noexcept {
  switch (mode) {
    case OnlineMatchMode::CoopRaid:
      return "4-player tactical raid vs hostile AI garrison. Shared extraction at rally LZ.";
    case OnlineMatchMode::PvPvEExtraction:
      return "Open-world raid sandbox with rival squads, loot crates, and contested extraction.";
    case OnlineMatchMode::Domination4v4:
      return "Objective capture 4v4 skirmish with tactical cover, breach kits, and respawns.";
    case OnlineMatchMode::SniperDuel:
      return "Long-range bolt-action duel with scope glint, wind telemetry, and hold-breath sway.";
    case OnlineMatchMode::LairPurge:
      return "Destroy all anomalous mob lairs and eliminate the Grav-Behemoth";
    default:
      return "Open-world raid sandbox with rival squads, loot crates, and contested extraction.";
  }
}

const char* tacticalRadioPingLabel(TacticalRadioPingKind kind) noexcept {
  switch (kind) {
    case TacticalRadioPingKind::Enemy:
      return "ENEMY";
    case TacticalRadioPingKind::Sniper:
      return "SNIPER";
    case TacticalRadioPingKind::Breach:
      return "BREACH";
    case TacticalRadioPingKind::Extract:
      return "EXTRACT";
    case TacticalRadioPingKind::NeedHelp:
      return "NEED HELP";
    default:
      return "ENEMY";
  }
}

void OnlineRaidUxSystem::reset(std::string map_name) {
  lobby_ = SquadLobbyState{};
  lobby_.map_name =
      map_name.empty() ? std::string("BAUNATAL ZOB") : std::move(map_name);
  scoreboard_.clear();
  radio_pings_.clear();
  radio_feed_.clear();
  next_ping_id_ = 1;
}

std::string OnlineRaidUxSystem::selectMatchMode(OnlineMatchMode mode) {
  lobby_.selected_mode = mode;
  switch (mode) {
    case OnlineMatchMode::CoopRaid:
      lobby_.max_players = 4;
      break;
    case OnlineMatchMode::PvPvEExtraction:
      lobby_.max_players = 16;
      break;
    case OnlineMatchMode::Domination4v4:
      lobby_.max_players = 8;
      break;
    case OnlineMatchMode::SniperDuel:
      lobby_.max_players = 2;
      break;
    case OnlineMatchMode::LairPurge:
      lobby_.max_players = 4;
      break;
    default:
      lobby_.max_players = 16;
      break;
  }
  return std::string(onlineMatchModeName(lobby_.selected_mode));
}

std::string OnlineRaidUxSystem::cycleMatchMode() {
  const auto raw = static_cast<std::uint8_t>(lobby_.selected_mode);
  const auto next = static_cast<OnlineMatchMode>((raw + 1u) % 5u);
  return selectMatchMode(next);
}

void OnlineRaidUxSystem::setRoomCode(std::string code) {
  std::string clean = sanitizeAscii(code, 16u);
  const auto is_space = [](char ch) { return ch == ' ' || ch == '\t'; };
  while (!clean.empty() && is_space(clean.front())) {
    clean.erase(clean.begin());
  }
  while (!clean.empty() && is_space(clean.back())) {
    clean.pop_back();
  }
  for (char& ch : clean) {
    if (ch >= 'a' && ch <= 'z') {
      ch = static_cast<char>(ch - 'a' + 'A');
    }
  }
  lobby_.room_code = clean.empty() ? std::string("PE-4812") : std::move(clean);
}

std::string OnlineRaidUxSystem::regenerateRoomCode(std::uint64_t seed) {
  std::uint64_t z = seed + 0x9E3779B97F4A7C15ULL;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  z ^= (z >> 31);
  const unsigned num = static_cast<unsigned>(z % 10000ULL);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "PE-%04u", num);
  lobby_.room_code = buf;
  return lobby_.room_code;
}

void OnlineRaidUxSystem::upsertScoreboardRow(const ScoreboardRow& row) {
  for (auto& existing : scoreboard_) {
    if (existing.entity_id == row.entity_id) {
      existing = row;
      return;
    }
  }
  scoreboard_.push_back(row);
}

void OnlineRaidUxSystem::recordKill(EntityId killer_id,
                                    EntityId victim_id,
                                    bool headshot,
                                    const std::string& killer_name,
                                    const std::string& victim_name) {
  if (killer_id != kInvalidEntityId) {
    ScoreboardRow* killer_row = nullptr;
    for (auto& row : scoreboard_) {
      if (row.entity_id == killer_id) {
        killer_row = &row;
        break;
      }
    }
    if (killer_row == nullptr) {
      ScoreboardRow fresh{};
      fresh.entity_id = killer_id;
      fresh.callsign = killer_name.empty() ? makeDefaultCallsign(killer_id)
                                           : sanitizeAscii(killer_name, 24u);
      scoreboard_.push_back(std::move(fresh));
      killer_row = &scoreboard_.back();
    } else if (killer_row->callsign.empty() && !killer_name.empty()) {
      killer_row->callsign = sanitizeAscii(killer_name, 24u);
    }
    killer_row->kills += 1u;
    if (headshot) {
      killer_row->headshots += 1u;
    }
  }

  if (victim_id != kInvalidEntityId) {
    ScoreboardRow* victim_row = nullptr;
    for (auto& row : scoreboard_) {
      if (row.entity_id == victim_id) {
        victim_row = &row;
        break;
      }
    }
    if (victim_row == nullptr) {
      ScoreboardRow fresh{};
      fresh.entity_id = victim_id;
      fresh.callsign = victim_name.empty() ? makeDefaultCallsign(victim_id)
                                           : sanitizeAscii(victim_name, 24u);
      scoreboard_.push_back(std::move(fresh));
      victim_row = &scoreboard_.back();
    } else if (victim_row->callsign.empty() && !victim_name.empty()) {
      victim_row->callsign = sanitizeAscii(victim_name, 24u);
    }
    victim_row->deaths += 1u;
    victim_row->alive = false;
  }
}

void OnlineRaidUxSystem::sortScoreboard() {
  std::sort(scoreboard_.begin(), scoreboard_.end(),
            [](const ScoreboardRow& a, const ScoreboardRow& b) {
              const bool a_team0 = (a.team_id == 0u);
              const bool b_team0 = (b.team_id == 0u);
              if (a_team0 != b_team0) {
                return a_team0;
              }
              if (a.score() != b.score()) {
                return a.score() > b.score();
              }
              if (a.kills != b.kills) {
                return a.kills > b.kills;
              }
              if (a.deaths != b.deaths) {
                return a.deaths < b.deaths;
              }
              return a.entity_id < b.entity_id;
            });
}

TacticalRadioPing OnlineRaidUxSystem::addRadioPing(
    TacticalRadioPingKind kind,
    EntityId sender_id,
    std::string sender_callsign,
    const Vec3& world_pos) {
  TacticalRadioPing ping{};
  ping.ping_id = next_ping_id_++;
  ping.kind = kind;
  ping.sender_id = sender_id;
  ping.sender_callsign = sanitizeAscii(sender_callsign, 24u);
  ping.position = world_pos;
  ping.age_s = 0.0;
  ping.lifetime_s = 14.0;

  if (radio_pings_.size() >= 8u) {
    radio_pings_.erase(radio_pings_.begin());
  }
  radio_pings_.push_back(ping);

  char coord_buf[96];
  std::snprintf(coord_buf, sizeof(coord_buf), "%.1f, %.1f, %.1f",
                world_pos.x, world_pos.y, world_pos.z);
  const std::string caller =
      ping.sender_callsign.empty() ? std::string("ALLY") : ping.sender_callsign;
  std::string callout = "[RADIO] " + caller + " " +
                        tacticalRadioPingLabel(ping.kind) + " (" + coord_buf +
                        ")";
  radio_feed_.push_back(std::move(callout));
  if (radio_feed_.size() > 12u) {
    const std::size_t excess = radio_feed_.size() - 12u;
    radio_feed_.erase(
        radio_feed_.begin(),
        radio_feed_.begin() + static_cast<std::ptrdiff_t>(excess));
  }

  return ping;
}

void OnlineRaidUxSystem::step(double dt_s) {
  if (!(dt_s > 0.0)) {
    return;
  }
  for (auto& ping : radio_pings_) {
    ping.age_s += dt_s;
  }
  radio_pings_.erase(
      std::remove_if(radio_pings_.begin(), radio_pings_.end(),
                     [](const TacticalRadioPing& ping) {
                       return ping.age_s >= ping.lifetime_s;
                     }),
      radio_pings_.end());
}

}  // namespace shooter::gameplay
