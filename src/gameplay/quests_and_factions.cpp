// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/quests_and_factions.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {
namespace {

int factionIndex(TradeFaction faction) noexcept {
  switch (faction) {
    case TradeFaction::Vanguard:
      return 0;
    case TradeFaction::FreeTraders:
      return 1;
    case TradeFaction::SectorWatch:
      return 2;
    default:
      return -1;
  }
}

const char* factionShortCode(TradeFaction faction) noexcept {
  switch (faction) {
    case TradeFaction::Vanguard:
      return "VGD";
    case TradeFaction::FreeTraders:
      return "TRD";
    case TradeFaction::SectorWatch:
      return "WTC";
    default:
      return "UNK";
  }
}

const char* tierShortCode(ReputationTier tier) noexcept {
  switch (tier) {
    case ReputationTier::Hostile:
      return "HOS";
    case ReputationTier::Neutral:
      return "NEU";
    case ReputationTier::Friendly:
      return "FRD";
    case ReputationTier::Allied:
      return "ALL";
    case ReputationTier::Trusted:
      return "TRU";
    default:
      return "NEU";
  }
}

LootItem makeAttachmentLoot(std::uint32_t item_id,
                            AttachmentKind attachment,
                            std::uint32_t value_credits,
                            std::string label) {
  LootItem item{};
  item.item_id = item_id;
  item.kind = LootItemKind::Attachment;
  item.subtype = static_cast<std::uint16_t>(attachment);
  item.quantity = 1;
  item.value_credits = value_credits;
  item.label = std::move(label);
  return item;
}

LootItem makeConsumableLoot(std::uint32_t item_id,
                            LootItemKind kind,
                            std::uint16_t quantity,
                            std::uint32_t value_credits,
                            std::string label) {
  LootItem item{};
  item.item_id = item_id;
  item.kind = kind;
  item.subtype = 0;
  item.quantity = quantity;
  item.value_credits = value_credits;
  item.label = std::move(label);
  return item;
}

LootItem makeAmmoLoot(std::uint32_t item_id,
                      std::uint16_t caliber_id,
                      std::uint16_t quantity,
                      std::uint32_t value_credits,
                      std::string label) {
  LootItem item{};
  item.item_id = item_id;
  item.kind = LootItemKind::AmmoBox;
  item.subtype = caliber_id;
  item.quantity = quantity;
  item.value_credits = value_credits;
  item.label = std::move(label);
  return item;
}

double yawFacingPoint(const Vec3& from, const Vec3& target) noexcept {
  const double dx = target.x - from.x;
  const double dz = target.z - from.z;
  if (dx * dx + dz * dz <= 1e-12) {
    return 0.0;
  }
  // Right-handed Y-up convention: yaw = 0 looks along -Z, +yaw turns left.
  return std::atan2(-dx, -dz);
}

}  // namespace

// ---------------------------------------------------------------------------
// Faction Reputation & Trader Pricing Tiers
// ---------------------------------------------------------------------------

FactionReputationTracker::FactionReputationTracker() {
  reset();
}

void FactionReputationTracker::reset() {
  rep_[0] = 0;
  rep_[1] = 0;
  rep_[2] = 0;
}

void FactionReputationTracker::addReputation(TradeFaction faction, int delta) {
  const int idx = factionIndex(faction);
  if (idx < 0) {
    return;
  }
  const long long sum = static_cast<long long>(rep_[idx]) + static_cast<long long>(delta);
  const long long clamped = std::clamp(sum, -100LL, 100LL);
  rep_[idx] = static_cast<int>(clamped);
}

int FactionReputationTracker::reputation(TradeFaction faction) const noexcept {
  const int idx = factionIndex(faction);
  if (idx < 0) {
    return 0;
  }
  return rep_[idx];
}

ReputationTier FactionReputationTracker::tier(TradeFaction faction) const noexcept {
  const int value = reputation(faction);
  if (value < -20) {
    return ReputationTier::Hostile;
  }
  if (value < 20) {
    return ReputationTier::Neutral;
  }
  if (value < 50) {
    return ReputationTier::Friendly;
  }
  if (value < 80) {
    return ReputationTier::Allied;
  }
  return ReputationTier::Trusted;
}

double FactionReputationTracker::traderPriceScale(TradeFaction faction) const noexcept {
  switch (tier(faction)) {
    case ReputationTier::Hostile:
      return 1.15;
    case ReputationTier::Neutral:
      return 1.00;
    case ReputationTier::Friendly:
      return 0.94;
    case ReputationTier::Allied:
      return 0.88;
    case ReputationTier::Trusted:
      return 0.80;
  }
  return 1.00;
}

std::string FactionReputationTracker::formatSummary() const {
  static constexpr TradeFaction kOrder[3] = {
      TradeFaction::Vanguard,
      TradeFaction::FreeTraders,
      TradeFaction::SectorWatch,
  };

  std::string out;
  out.reserve(48);
  for (int i = 0; i < 3; ++i) {
    if (i > 0) {
      out += " | ";
    }
    const TradeFaction faction = kOrder[i];
    const int value = reputation(faction);
    out += factionShortCode(faction);
    out += ':';
    if (value > 0) {
      out += '+';
    }
    out += std::to_string(value);
    out += '(';
    out += tierShortCode(tier(faction));
    out += ')';
  }
  return out;
}

const char* FactionReputationTracker::factionName(TradeFaction faction) noexcept {
  switch (faction) {
    case TradeFaction::Vanguard:
      return "VANGUARD";
    case TradeFaction::FreeTraders:
      return "FREE TRADERS";
    case TradeFaction::SectorWatch:
      return "SECTOR WATCH";
    default:
      return "UNKNOWN";
  }
}

const char* FactionReputationTracker::tierName(ReputationTier tier) noexcept {
  switch (tier) {
    case ReputationTier::Hostile:
      return "HOSTILE";
    case ReputationTier::Neutral:
      return "NEUTRAL";
    case ReputationTier::Friendly:
      return "FRIENDLY";
    case ReputationTier::Allied:
      return "ALLIED";
    case ReputationTier::Trusted:
      return "TRUSTED";
    default:
      return "NEUTRAL";
  }
}

// ---------------------------------------------------------------------------
// Repeatable Sector Contracts / Quest Journal
// ---------------------------------------------------------------------------

void QuestJournal::clear() {
  contracts_.clear();
}

void QuestJournal::loadDefaultContracts() {
  contracts_.clear();
  contracts_.reserve(5);

  {
    QuestContract c{};
    c.quest_id = 1;
    c.issuer = TradeFaction::Vanguard;
    c.title = "SECTOR SWEEP";
    c.description = "Eliminate hostile patrol squads across the outer perimeter.";
    c.objective = QuestObjectiveKind::EliminateHostiles;
    c.target_count = 3;
    c.current_count = 0;
    c.reward_credits = 350;
    c.reward_rep = 25;
    c.reward_item = makeAttachmentLoot(2001, AttachmentKind::LaserSight, 280,
                                       "Tactical Laser Sight");
    c.has_reward_item = true;
    c.status = QuestStatus::Active;
    contracts_.push_back(std::move(c));
  }
  {
    QuestContract c{};
    c.quest_id = 2;
    c.issuer = TradeFaction::FreeTraders;
    c.title = "SUPPLY SALVAGE";
    c.description = "Search abandoned supply crates and recover field provisions.";
    c.objective = QuestObjectiveKind::SearchCrates;
    c.target_count = 2;
    c.current_count = 0;
    c.reward_credits = 260;
    c.reward_rep = 20;
    c.reward_item = makeConsumableLoot(2002, LootItemKind::Medkit, 2, 150,
                                       "Field Medkit");
    c.has_reward_item = true;
    c.status = QuestStatus::Active;
    contracts_.push_back(std::move(c));
  }
  {
    QuestContract c{};
    c.quest_id = 3;
    c.issuer = TradeFaction::SectorWatch;
    c.title = "DEMOLITION ORDER";
    c.description = "Detonate volatile fuel barrels to deny hostile cover positions.";
    c.objective = QuestObjectiveKind::DetonateBarrels;
    c.target_count = 2;
    c.current_count = 0;
    c.reward_credits = 300;
    c.reward_rep = 20;
    c.reward_item = makeAmmoLoot(2003, 5, 24, 160, "12GA Shotgun Shells");
    c.has_reward_item = true;
    c.status = QuestStatus::Available;
    contracts_.push_back(std::move(c));
  }
  {
    QuestContract c{};
    c.quest_id = 4;
    c.issuer = TradeFaction::Vanguard;
    c.title = "HIGH-GROUND RECON";
    c.description = "Advance to the upper deck overlook and scout hostile positions.";
    c.objective = QuestObjectiveKind::VisitUpperDeck;
    c.target_count = 1;
    c.current_count = 0;
    c.reward_credits = 220;
    c.reward_rep = 15;
    c.reward_item = makeConsumableLoot(2004, LootItemKind::ArmorPlate, 2, 180,
                                       "Ceramic Armor Plate");
    c.has_reward_item = true;
    c.status = QuestStatus::Available;
    contracts_.push_back(std::move(c));
  }
  {
    QuestContract c{};
    c.quest_id = 5;
    c.issuer = TradeFaction::FreeTraders;
    c.title = "EXTRACTION RUN";
    c.description = "Extract 500 credits worth of loot in a single raid.";
    c.objective = QuestObjectiveKind::ExtractCredits;
    c.target_count = 500;
    c.current_count = 0;
    c.reward_credits = 450;
    c.reward_rep = 30;
    c.reward_item = makeConsumableLoot(2005, LootItemKind::ValuableIntel, 1, 320,
                                       "Encrypted Drive");
    c.has_reward_item = true;
    c.status = QuestStatus::Available;
    contracts_.push_back(std::move(c));
  }
}

bool QuestJournal::acceptQuest(std::uint32_t quest_id) {
  for (QuestContract& c : contracts_) {
    if (c.quest_id != quest_id) {
      continue;
    }
    if (c.status == QuestStatus::Available || c.status == QuestStatus::Rewarded) {
      c.status = QuestStatus::Active;
      c.current_count = 0;
      return true;
    }
    return false;
  }
  return false;
}

std::size_t QuestJournal::recordProgress(QuestObjectiveKind kind, std::uint32_t delta) {
  if (delta == 0) {
    return 0;
  }
  std::size_t completed = 0;
  for (QuestContract& c : contracts_) {
    if (c.status != QuestStatus::Active || c.objective != kind) {
      continue;
    }
    const std::uint64_t next = static_cast<std::uint64_t>(c.current_count) +
                               static_cast<std::uint64_t>(delta);
    c.current_count = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(next, static_cast<std::uint64_t>(c.target_count)));
    if (c.current_count >= c.target_count) {
      c.status = QuestStatus::Completed;
      ++completed;
    }
  }
  return completed;
}

bool QuestJournal::claimCompletedReward(std::uint32_t quest_id,
                                        const std::string& recipient,
                                        ParcelMailBox& mail_box,
                                        FactionReputationTracker& rep,
                                        double now_s,
                                        std::string* out_msg) {
  for (QuestContract& c : contracts_) {
    if (c.quest_id != quest_id) {
      continue;
    }
    if (c.status != QuestStatus::Completed) {
      if (out_msg != nullptr) {
        *out_msg = "Quest reward is not ready to claim";
      }
      return false;
    }
    std::vector<LootItem> items;
    if (c.has_reward_item) {
      items.push_back(c.reward_item);
    }
    const std::string sender = FactionReputationTracker::factionName(c.issuer);
    mail_box.enqueueSystemParcel(ParcelKind::TraderDelivery,
                                 sender,
                                 recipient,
                                 "CONTRACT REWARD: " + c.title,
                                 std::move(items),
                                 c.reward_credits,
                                 now_s);
    rep.addReputation(c.issuer, c.reward_rep);
    c.status = QuestStatus::Rewarded;
    if (out_msg != nullptr) {
      *out_msg = "Contract reward dispatched: " + c.title;
    }
    return true;
  }

  if (out_msg != nullptr) {
    *out_msg = "Quest not found";
  }
  return false;
}

std::size_t QuestJournal::activeCount() const noexcept {
  std::size_t count = 0;
  for (const QuestContract& c : contracts_) {
    if (c.status == QuestStatus::Active) {
      ++count;
    }
  }
  return count;
}

std::size_t QuestJournal::readyToClaimCount() const noexcept {
  std::size_t count = 0;
  for (const QuestContract& c : contracts_) {
    if (c.status == QuestStatus::Completed) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// Interactive Safe-Zone NPCs (Trader, Courier, Quest Commander)
// ---------------------------------------------------------------------------

void SafeZoneNpcRegistry::clear() {
  npcs_.clear();
}

void SafeZoneNpcRegistry::spawnDefaultCampNpcs(const Vec3& safe_zone_center) {
  clear();
  npcs_.reserve(3);

  {
    SafeZoneNpc npc{};
    npc.npc_id = 1;
    npc.role = SafeZoneNpcRole::TraderGunsmith;
    npc.faction = TradeFaction::FreeTraders;
    npc.name = "Quartermaster Voss";
    npc.title = "Safe Zone Armorer & Trader";
    npc.position = safe_zone_center + Vec3{-3.4, 0.0, -2.6};
    npc.yaw_rad = yawFacingPoint(npc.position, safe_zone_center);
    npc.interact_radius_m = 3.4;
    npc.modal_tab_index = 2;
    npcs_.push_back(std::move(npc));
  }
  {
    SafeZoneNpc npc{};
    npc.npc_id = 2;
    npc.role = SafeZoneNpcRole::CourierMail;
    npc.faction = TradeFaction::FreeTraders;
    npc.name = "Courier Novak";
    npc.title = "Safe Zone Parcel Courier";
    npc.position = safe_zone_center + Vec3{3.4, 0.0, -2.6};
    npc.yaw_rad = yawFacingPoint(npc.position, safe_zone_center);
    npc.interact_radius_m = 3.4;
    npc.modal_tab_index = 3;
    npcs_.push_back(std::move(npc));
  }
  {
    SafeZoneNpc npc{};
    npc.npc_id = 3;
    npc.role = SafeZoneNpcRole::QuestCommander;
    npc.faction = TradeFaction::Vanguard;
    npc.name = "Commander Radek";
    npc.title = "Sector Contract Commander";
    npc.position = safe_zone_center + Vec3{0.0, 0.0, -4.2};
    npc.yaw_rad = yawFacingPoint(npc.position, safe_zone_center);
    npc.interact_radius_m = 3.4;
    npc.modal_tab_index = 4;
    npcs_.push_back(std::move(npc));
  }
}

const SafeZoneNpc* SafeZoneNpcRegistry::findNearest(const Vec3& player_pos,
                                                    double max_dist_m) const noexcept {
  if (max_dist_m < 0.0) {
    return nullptr;
  }
  const SafeZoneNpc* best = nullptr;
  double best_dist = static_cast<double>(std::numeric_limits<double>::infinity());
  for (const SafeZoneNpc& npc : npcs_) {
    const double limit = std::min(max_dist_m, npc.interact_radius_m);
    if (limit < 0.0) {
      continue;
    }
    const double dist = distance(player_pos, npc.position);
    if (dist <= limit && dist < best_dist) {
      best_dist = dist;
      best = &npc;
    }
  }
  return best;
}

}  // namespace shooter::gameplay
