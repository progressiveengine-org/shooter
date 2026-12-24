// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/economy_and_gunsmith.hpp"
#include "gameplay/inventory_and_modes.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Faction Reputation & Trader Pricing Tiers
// ---------------------------------------------------------------------------

enum class TradeFaction : std::uint8_t {
  Vanguard = 0,
  FreeTraders = 1,
  SectorWatch = 2,
};

enum class ReputationTier : std::uint8_t {
  Hostile = 0,
  Neutral = 1,
  Friendly = 2,
  Allied = 3,
  Trusted = 4,
};

struct FactionStanding {
  TradeFaction faction = TradeFaction::Vanguard;
  int reputation = 0;  // [-100, +100]
};

class FactionReputationTracker {
 public:
  FactionReputationTracker();

  void reset();
  void addReputation(TradeFaction faction, int delta);

  [[nodiscard]] int reputation(TradeFaction faction) const noexcept;
  [[nodiscard]] ReputationTier tier(TradeFaction faction) const noexcept;

  /** Discount multiplier applied to Trader purchases (Hostile 1.15 .. Trusted 0.80). */
  [[nodiscard]] double traderPriceScale(TradeFaction faction) const noexcept;

  [[nodiscard]] std::string formatSummary() const;
  [[nodiscard]] static const char* factionName(TradeFaction faction) noexcept;
  [[nodiscard]] static const char* tierName(ReputationTier tier) noexcept;

 private:
  int rep_[3]{0, 0, 0};
};

// ---------------------------------------------------------------------------
// Repeatable Sector Contracts / Quest Journal
// ---------------------------------------------------------------------------

enum class QuestObjectiveKind : std::uint8_t {
  EliminateHostiles = 0,
  SearchCrates = 1,
  DetonateBarrels = 2,
  ExtractCredits = 3,
  VisitUpperDeck = 4,
};

enum class QuestStatus : std::uint8_t {
  Available = 0,
  Active = 1,
  Completed = 2,
  Rewarded = 3,
};

struct QuestContract {
  std::uint32_t quest_id = 0;
  TradeFaction issuer = TradeFaction::Vanguard;
  std::string title;
  std::string description;
  QuestObjectiveKind objective = QuestObjectiveKind::EliminateHostiles;
  std::uint32_t target_count = 3;
  std::uint32_t current_count = 0;
  std::uint32_t reward_credits = 300;
  int reward_rep = 20;
  LootItem reward_item{};
  bool has_reward_item = false;
  QuestStatus status = QuestStatus::Available;
};

class QuestJournal {
 public:
  void clear();
  void loadDefaultContracts();

  bool acceptQuest(std::uint32_t quest_id);

  /** Advances all Active contracts matching `kind`. Returns count newly completed. */
  std::size_t recordProgress(QuestObjectiveKind kind, std::uint32_t delta = 1);

  /**
   * Claims a Completed contract, shipping credits + bonus item via `ParcelMailBox`
   * (`ParcelKind::TraderDelivery`) and granting issuer faction reputation.
   */
  bool claimCompletedReward(std::uint32_t quest_id,
                            const std::string& recipient,
                            ParcelMailBox& mail_box,
                            FactionReputationTracker& rep,
                            double now_s,
                            std::string* out_msg = nullptr);

  [[nodiscard]] const std::vector<QuestContract>& contracts() const noexcept { return contracts_; }
  [[nodiscard]] std::size_t activeCount() const noexcept;
  [[nodiscard]] std::size_t readyToClaimCount() const noexcept;

 private:
  std::vector<QuestContract> contracts_;
};

// ---------------------------------------------------------------------------
// Interactive Safe-Zone NPCs (Trader, Courier, Quest Commander)
// ---------------------------------------------------------------------------

enum class SafeZoneNpcRole : std::uint8_t {
  TraderGunsmith = 0,
  CourierMail = 1,
  QuestCommander = 2,
};

struct SafeZoneNpc {
  std::uint32_t npc_id = 0;
  SafeZoneNpcRole role = SafeZoneNpcRole::TraderGunsmith;
  TradeFaction faction = TradeFaction::FreeTraders;
  std::string name;
  std::string title;
  Vec3 position{};
  double yaw_rad = 0.0;
  double interact_radius_m = 3.4;
  int modal_tab_index = 2;  // 2=TRADER, 3=MAIL, 4=QUESTS
};

class SafeZoneNpcRegistry {
 public:
  void clear();

  /** Spawns Quartermaster Voss (Trader), Courier Novak (Mail), and Commander Radek (Quests). */
  void spawnDefaultCampNpcs(const Vec3& safe_zone_center);

  [[nodiscard]] const SafeZoneNpc* findNearest(const Vec3& player_pos,
                                               double max_dist_m = 3.4) const noexcept;
  [[nodiscard]] const std::vector<SafeZoneNpc>& npcs() const noexcept { return npcs_; }

 private:
  std::vector<SafeZoneNpc> npcs_;
};

}  // namespace shooter::gameplay
