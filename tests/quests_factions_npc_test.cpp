// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/quests_and_factions.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;

bool nearlyEqual(double a, double b, double eps = 1e-9) {
  return std::abs(a - b) <= eps;
}

const QuestContract* findContract(const QuestJournal& journal, std::uint32_t quest_id) {
  for (const QuestContract& c : journal.contracts()) {
    if (c.quest_id == quest_id) {
      return &c;
    }
  }
  return nullptr;
}

void testFactionReputationTracker() {
  FactionReputationTracker rep;

  // Initial zero state.
  for (TradeFaction f : {TradeFaction::Vanguard, TradeFaction::FreeTraders,
                         TradeFaction::SectorWatch}) {
    assert(rep.reputation(f) == 0);
    assert(rep.tier(f) == ReputationTier::Neutral);
    assert(nearlyEqual(rep.traderPriceScale(f), 1.00));
  }
  assert(rep.formatSummary() == "VGD:0(NEU) | TRD:0(NEU) | WTC:0(NEU)");

  // Faction and tier name labels.
  assert(std::string(FactionReputationTracker::factionName(TradeFaction::Vanguard)) == "VANGUARD");
  assert(std::string(FactionReputationTracker::factionName(TradeFaction::FreeTraders)) ==
         "FREE TRADERS");
  assert(std::string(FactionReputationTracker::factionName(TradeFaction::SectorWatch)) ==
         "SECTOR WATCH");
  assert(std::string(FactionReputationTracker::tierName(ReputationTier::Hostile)) == "HOSTILE");
  assert(std::string(FactionReputationTracker::tierName(ReputationTier::Neutral)) == "NEUTRAL");
  assert(std::string(FactionReputationTracker::tierName(ReputationTier::Friendly)) == "FRIENDLY");
  assert(std::string(FactionReputationTracker::tierName(ReputationTier::Allied)) == "ALLIED");
  assert(std::string(FactionReputationTracker::tierName(ReputationTier::Trusted)) == "TRUSTED");

  // Tier boundaries: Hostile (<-20), Neutral [-20, 19], Friendly [20, 49],
  // Allied [50, 79], Trusted (>=80).
  struct BoundaryCase {
    int value;
    ReputationTier expected_tier;
    double expected_scale;
  };
  const BoundaryCase cases[] = {
      {-20, ReputationTier::Neutral, 1.00},
      {-21, ReputationTier::Hostile, 1.15},
      {0, ReputationTier::Neutral, 1.00},
      {19, ReputationTier::Neutral, 1.00},
      {20, ReputationTier::Friendly, 0.94},
      {49, ReputationTier::Friendly, 0.94},
      {50, ReputationTier::Allied, 0.88},
      {79, ReputationTier::Allied, 0.88},
      {80, ReputationTier::Trusted, 0.80},
      {100, ReputationTier::Trusted, 0.80},
  };

  for (const BoundaryCase& bc : cases) {
    rep.reset();
    rep.addReputation(TradeFaction::Vanguard, bc.value);
    assert(rep.reputation(TradeFaction::Vanguard) == bc.value);
    assert(rep.tier(TradeFaction::Vanguard) == bc.expected_tier);
    assert(nearlyEqual(rep.traderPriceScale(TradeFaction::Vanguard), bc.expected_scale));
  }

  // Clamping to [-100, +100].
  rep.reset();
  rep.addReputation(TradeFaction::Vanguard, 250);
  assert(rep.reputation(TradeFaction::Vanguard) == 100);
  rep.addReputation(TradeFaction::Vanguard, -500);
  assert(rep.reputation(TradeFaction::Vanguard) == -100);
  rep.addReputation(TradeFaction::SectorWatch, -250);
  assert(rep.reputation(TradeFaction::SectorWatch) == -100);
  assert(rep.tier(TradeFaction::SectorWatch) == ReputationTier::Hostile);
  assert(nearlyEqual(rep.traderPriceScale(TradeFaction::SectorWatch), 1.15));

  // Format summary with mixed standings.
  rep.reset();
  rep.addReputation(TradeFaction::FreeTraders, 25);
  assert(rep.formatSummary() == "VGD:0(NEU) | TRD:+25(FRD) | WTC:0(NEU)");

  rep.addReputation(TradeFaction::Vanguard, -45);
  rep.addReputation(TradeFaction::SectorWatch, 85);
  assert(rep.formatSummary() == "VGD:-45(HOS) | TRD:+25(FRD) | WTC:+85(TRU)");

  // Reset clears all factions.
  rep.reset();
  assert(rep.reputation(TradeFaction::Vanguard) == 0);
  assert(rep.reputation(TradeFaction::FreeTraders) == 0);
  assert(rep.reputation(TradeFaction::SectorWatch) == 0);
  assert(rep.formatSummary() == "VGD:0(NEU) | TRD:0(NEU) | WTC:0(NEU)");

  std::printf("[PASS] FactionReputationTracker clamping, tiers, scales, and summary\n");
}

void testQuestJournalAndMailRewards() {
  QuestJournal journal;
  journal.loadDefaultContracts();

  assert(journal.contracts().size() == 5);
  assert(journal.activeCount() == 2);
  assert(journal.readyToClaimCount() == 0);

  // Verify all 5 default contracts metadata and initial statuses.
  const QuestContract* q1 = findContract(journal, 1);
  const QuestContract* q2 = findContract(journal, 2);
  const QuestContract* q3 = findContract(journal, 3);
  const QuestContract* q4 = findContract(journal, 4);
  const QuestContract* q5 = findContract(journal, 5);
  assert(q1 != nullptr && q2 != nullptr && q3 != nullptr && q4 != nullptr && q5 != nullptr);

  assert(q1->title == "SECTOR SWEEP");
  assert(q1->issuer == TradeFaction::Vanguard);
  assert(q1->objective == QuestObjectiveKind::EliminateHostiles);
  assert(q1->target_count == 3);
  assert(q1->reward_credits == 350);
  assert(q1->reward_rep == 25);
  assert(q1->has_reward_item);
  assert(q1->reward_item.kind == LootItemKind::Attachment);
  assert(q1->reward_item.subtype == static_cast<std::uint16_t>(AttachmentKind::LaserSight));
  assert(q1->status == QuestStatus::Active);

  assert(q2->title == "SUPPLY SALVAGE");
  assert(q2->issuer == TradeFaction::FreeTraders);
  assert(q2->objective == QuestObjectiveKind::SearchCrates);
  assert(q2->target_count == 2);
  assert(q2->reward_credits == 260);
  assert(q2->reward_rep == 20);
  assert(q2->has_reward_item);
  assert(q2->reward_item.kind == LootItemKind::Medkit);
  assert(q2->reward_item.quantity == 2);
  assert(q2->status == QuestStatus::Active);

  assert(q3->title == "DEMOLITION ORDER");
  assert(q3->issuer == TradeFaction::SectorWatch);
  assert(q3->objective == QuestObjectiveKind::DetonateBarrels);
  assert(q3->target_count == 2);
  assert(q3->reward_credits == 300);
  assert(q3->reward_rep == 20);
  assert(q3->has_reward_item);
  assert(q3->reward_item.kind == LootItemKind::AmmoBox);
  assert(q3->reward_item.subtype == 5);
  assert(q3->reward_item.quantity == 24);
  assert(q3->status == QuestStatus::Available);

  assert(q4->title == "HIGH-GROUND RECON");
  assert(q4->issuer == TradeFaction::Vanguard);
  assert(q4->objective == QuestObjectiveKind::VisitUpperDeck);
  assert(q4->target_count == 1);
  assert(q4->reward_credits == 220);
  assert(q4->reward_rep == 15);
  assert(q4->has_reward_item);
  assert(q4->reward_item.kind == LootItemKind::ArmorPlate);
  assert(q4->reward_item.quantity == 2);
  assert(q4->status == QuestStatus::Available);

  assert(q5->title == "EXTRACTION RUN");
  assert(q5->issuer == TradeFaction::FreeTraders);
  assert(q5->objective == QuestObjectiveKind::ExtractCredits);
  assert(q5->target_count == 500);
  assert(q5->reward_credits == 450);
  assert(q5->reward_rep == 30);
  assert(q5->has_reward_item);
  assert(q5->reward_item.kind == LootItemKind::ValuableIntel);
  assert(q5->status == QuestStatus::Available);

  // Cannot accept already Active quest or unknown quest.
  assert(!journal.acceptQuest(1));
  assert(!journal.acceptQuest(99));
  assert(journal.activeCount() == 2);

  // Progress on available (inactive) quest #3 should not advance.
  assert(journal.recordProgress(QuestObjectiveKind::DetonateBarrels, 2) == 0);
  assert(findContract(journal, 3)->current_count == 0);

  // Accept #3 -> Active.
  assert(journal.acceptQuest(3));
  assert(findContract(journal, 3)->status == QuestStatus::Active);
  assert(journal.activeCount() == 3);

  // Claiming an uncompleted contract fails.
  ParcelMailBox mail_box;
  FactionReputationTracker rep;
  std::string msg;
  assert(!journal.claimCompletedReward(1, "OPERATOR", mail_box, rep, 10.0, &msg));
  assert(!msg.empty());
  assert(!journal.claimCompletedReward(4, "OPERATOR", mail_box, rep, 10.0, &msg));

  // Advance #1 EliminateHostiles (target 3) across multiple steps.
  assert(journal.recordProgress(QuestObjectiveKind::EliminateHostiles, 1) == 0);
  assert(findContract(journal, 1)->current_count == 1);
  assert(journal.recordProgress(QuestObjectiveKind::EliminateHostiles, 1) == 0);
  assert(findContract(journal, 1)->current_count == 2);
  assert(journal.recordProgress(QuestObjectiveKind::EliminateHostiles, 2) == 1);
  assert(findContract(journal, 1)->current_count == 3);  // clamped to target
  assert(findContract(journal, 1)->status == QuestStatus::Completed);
  // Further progress on completed contract returns 0.
  assert(journal.recordProgress(QuestObjectiveKind::EliminateHostiles, 5) == 0);
  assert(findContract(journal, 1)->current_count == 3);

  // Advance #2 SearchCrates (target 2).
  assert(journal.recordProgress(QuestObjectiveKind::SearchCrates, 2) == 1);
  assert(findContract(journal, 2)->current_count == 2);
  assert(findContract(journal, 2)->status == QuestStatus::Completed);

  // Advance #3 DetonateBarrels (target 2).
  assert(journal.recordProgress(QuestObjectiveKind::DetonateBarrels, 2) == 1);
  assert(findContract(journal, 3)->current_count == 2);
  assert(findContract(journal, 3)->status == QuestStatus::Completed);
  assert(journal.readyToClaimCount() == 3);

  // Claim #1 reward -> parcel in mail_box + Vanguard rep +25.
  assert(journal.claimCompletedReward(1, "OPERATOR", mail_box, rep, 100.0, &msg));
  assert(findContract(journal, 1)->status == QuestStatus::Rewarded);
  assert(rep.reputation(TradeFaction::Vanguard) == 25);
  assert(rep.tier(TradeFaction::Vanguard) == ReputationTier::Friendly);
  assert(nearlyEqual(rep.traderPriceScale(TradeFaction::Vanguard), 0.94));
  // Double claim fails.
  assert(!journal.claimCompletedReward(1, "OPERATOR", mail_box, rep, 101.0, &msg));
  assert(rep.reputation(TradeFaction::Vanguard) == 25);

  // Verify parcel #1 metadata.
  assert(mail_box.allParcels().size() == 1);
  const MailParcel& p1 = mail_box.allParcels()[0];
  assert(p1.kind == ParcelKind::TraderDelivery);
  assert(p1.sender == "VANGUARD");
  assert(p1.recipient == "OPERATOR");
  assert(p1.subject == "CONTRACT REWARD: SECTOR SWEEP");
  assert(p1.attached_credits == 350);
  assert(p1.items.size() == 1);
  assert(p1.items[0].kind == LootItemKind::Attachment);
  assert(p1.items[0].subtype == static_cast<std::uint16_t>(AttachmentKind::LaserSight));

  // Claim #2 reward -> FreeTraders +20.
  assert(journal.claimCompletedReward(2, "OPERATOR", mail_box, rep, 110.0, &msg));
  assert(rep.reputation(TradeFaction::FreeTraders) == 20);

  // Claim #3 reward -> SectorWatch +20.
  assert(journal.claimCompletedReward(3, "OPERATOR", mail_box, rep, 120.0, &msg));
  assert(rep.reputation(TradeFaction::SectorWatch) == 20);
  assert(mail_box.unclaimedCountFor("OPERATOR") == 3);
  assert(rep.formatSummary() == "VGD:+25(FRD) | TRD:+20(FRD) | WTC:+20(FRD)");

  // Claim all 3 parcels into PlayerInventory.
  PlayerInventory inv;
  inv.grantDefaultKit();
  const std::uint16_t caliber5_before = inv.ammo_by_caliber[5];
  std::uint32_t wallet = 0;
  for (const MailParcel& parcel : mail_box.inboxFor("OPERATOR")) {
    assert(mail_box.claimParcel(parcel.parcel_id, "OPERATOR", inv, wallet));
  }
  assert(wallet == 350u + 260u + 300u);
  assert(mail_box.unclaimedCountFor("OPERATOR") == 0);
  assert(std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(),
                   AttachmentKind::LaserSight) != inv.primary_attachments.end());
  assert(inv.medkits == 3u);  // 1 default + 2 from #2 bonus
  assert(inv.ammo_by_caliber[5] == static_cast<std::uint16_t>(caliber5_before + 24u));  // 12GA +24

  // Repeat a Rewarded contract (#1) and verify clean reset and second payout.
  assert(journal.acceptQuest(1));
  assert(findContract(journal, 1)->status == QuestStatus::Active);
  assert(findContract(journal, 1)->current_count == 0);
  assert(journal.recordProgress(QuestObjectiveKind::EliminateHostiles, 3) == 1);
  assert(findContract(journal, 1)->status == QuestStatus::Completed);
  assert(journal.claimCompletedReward(1, "OPERATOR", mail_box, rep, 200.0, &msg));
  assert(findContract(journal, 1)->status == QuestStatus::Rewarded);
  assert(rep.reputation(TradeFaction::Vanguard) == 50);
  assert(rep.tier(TradeFaction::Vanguard) == ReputationTier::Allied);
  assert(nearlyEqual(rep.traderPriceScale(TradeFaction::Vanguard), 0.88));
  assert(mail_box.unclaimedCountFor("OPERATOR") == 1);
  {
    const std::vector<MailParcel> all = mail_box.inboxFor("OPERATOR");
    std::vector<MailParcel> unclaimed;
    for (const MailParcel& p : all) {
      if (!p.claimed) {
        unclaimed.push_back(p);
      }
    }
    assert(unclaimed.size() == 1);
    assert(unclaimed[0].subject == "CONTRACT REWARD: SECTOR SWEEP");
    assert(unclaimed[0].attached_credits == 350);
    assert(mail_box.claimParcel(unclaimed[0].parcel_id, "OPERATOR", inv, wallet));
    assert(wallet == 350u + 260u + 300u + 350u);
    assert(mail_box.unclaimedCountFor("OPERATOR") == 0);
  }

  // Exercise contracts #4 (VisitUpperDeck) and #5 (ExtractCredits).
  assert(journal.acceptQuest(4));
  assert(journal.acceptQuest(5));
  assert(journal.recordProgress(QuestObjectiveKind::VisitUpperDeck, 1) == 1);
  assert(journal.recordProgress(QuestObjectiveKind::ExtractCredits, 500) == 1);
  assert(journal.claimCompletedReward(4, "OPERATOR", mail_box, rep, 300.0, &msg));
  assert(journal.claimCompletedReward(5, "OPERATOR", mail_box, rep, 310.0, &msg));
  assert(rep.reputation(TradeFaction::Vanguard) == 65);
  assert(rep.reputation(TradeFaction::FreeTraders) == 50);
  {
    const std::vector<MailParcel> all = mail_box.inboxFor("OPERATOR");
    std::vector<MailParcel> unclaimed;
    for (const MailParcel& p : all) {
      if (!p.claimed) {
        unclaimed.push_back(p);
      }
    }
    assert(unclaimed.size() == 2);
    assert(unclaimed[0].subject == "CONTRACT REWARD: HIGH-GROUND RECON");
    assert(unclaimed[0].attached_credits == 220);
    assert(unclaimed[1].subject == "CONTRACT REWARD: EXTRACTION RUN");
    assert(unclaimed[1].attached_credits == 450);
    assert(unclaimed[1].items.size() == 1);
    assert(unclaimed[1].items[0].kind == LootItemKind::ValuableIntel);
    const std::uint8_t plates_before = inv.armor_plates;
    for (const MailParcel& parcel : unclaimed) {
      assert(mail_box.claimParcel(parcel.parcel_id, "OPERATOR", inv, wallet));
    }
    assert(inv.armor_plates == static_cast<std::uint8_t>(plates_before + 2u));
    assert(!inv.backpack.empty());
    assert(inv.backpack.back().kind == LootItemKind::ValuableIntel);
  }

  // Clear empties the journal.
  journal.clear();
  assert(journal.contracts().empty());
  assert(journal.activeCount() == 0);
  assert(journal.readyToClaimCount() == 0);

  std::printf("[PASS] QuestJournal default contracts, progression, mail delivery, repeat loop\n");
}

void testSafeZoneNpcRegistry() {
  SafeZoneNpcRegistry registry;
  const Vec3 camp_center{10.0, 0.0, -5.0};
  registry.spawnDefaultCampNpcs(camp_center);

  assert(registry.npcs().size() == 3);

  const SafeZoneNpc& voss = registry.npcs()[0];
  assert(voss.name == "Quartermaster Voss");
  assert(voss.role == SafeZoneNpcRole::TraderGunsmith);
  assert(voss.faction == TradeFaction::FreeTraders);
  assert(voss.modal_tab_index == 2);
  assert(nearlyEqual(voss.position.x, camp_center.x - 3.4));
  assert(nearlyEqual(voss.position.y, camp_center.y));
  assert(nearlyEqual(voss.position.z, camp_center.z - 2.6));

  const SafeZoneNpc& novak = registry.npcs()[1];
  assert(novak.name == "Courier Novak");
  assert(novak.role == SafeZoneNpcRole::CourierMail);
  assert(novak.faction == TradeFaction::FreeTraders);
  assert(novak.modal_tab_index == 3);
  assert(nearlyEqual(novak.position.x, camp_center.x + 3.4));
  assert(nearlyEqual(novak.position.y, camp_center.y));
  assert(nearlyEqual(novak.position.z, camp_center.z - 2.6));

  const SafeZoneNpc& radek = registry.npcs()[2];
  assert(radek.name == "Commander Radek");
  assert(radek.role == SafeZoneNpcRole::QuestCommander);
  assert(radek.faction == TradeFaction::Vanguard);
  assert(radek.modal_tab_index == 4);
  assert(nearlyEqual(radek.position.x, camp_center.x));
  assert(nearlyEqual(radek.position.y, camp_center.y));
  assert(nearlyEqual(radek.position.z, camp_center.z - 4.2));

  // Nearest lookup selects correct NPC and tab index.
  const SafeZoneNpc* hit_voss = registry.findNearest(voss.position + Vec3{0.4, 0.0, 0.0});
  assert(hit_voss != nullptr);
  assert(hit_voss->name == "Quartermaster Voss");
  assert(hit_voss->modal_tab_index == 2);

  const SafeZoneNpc* hit_novak = registry.findNearest(novak.position + Vec3{0.0, 0.0, -0.3});
  assert(hit_novak != nullptr);
  assert(hit_novak->name == "Courier Novak");
  assert(hit_novak->modal_tab_index == 3);

  const SafeZoneNpc* hit_radek = registry.findNearest(radek.position + Vec3{0.2, 0.0, 0.2});
  assert(hit_radek != nullptr);
  assert(hit_radek->name == "Commander Radek");
  assert(hit_radek->modal_tab_index == 4);

  // Safe zone center is outside all 3 interact radii (4.2m / 4.28m > 3.4m).
  assert(registry.findNearest(camp_center) == nullptr);

  // Outside interact radius returns nullptr even when max_dist_m is larger.
  assert(registry.findNearest(voss.position + Vec3{0.0, 0.0, -3.45}, 10.0) == nullptr);
  assert(registry.findNearest(voss.position + Vec3{0.0, 0.0, -3.35}, 10.0) == &voss);

  // Smaller max_dist_m caps search even when within interact radius.
  assert(registry.findNearest(voss.position + Vec3{1.0, 0.0, 0.0}, 0.5) == nullptr);
  assert(registry.findNearest(voss.position + Vec3{0.4, 0.0, 0.0}, 0.5) == &voss);

  // Negative max_dist_m returns nullptr.
  assert(registry.findNearest(voss.position, -1.0) == nullptr);

  // Clear empties registry.
  registry.clear();
  assert(registry.npcs().empty());
  assert(registry.findNearest(voss.position) == nullptr);

  std::printf("[PASS] SafeZoneNpcRegistry spawning, nearest lookup, tab indices, bounds\n");
}

}  // namespace

int main() {
  testFactionReputationTracker();
  testQuestJournalAndMailRewards();
  testSafeZoneNpcRegistry();
  std::printf("quests_factions_npc_test passed\n");
  return 0;
}
