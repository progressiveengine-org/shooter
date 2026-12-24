// SPDX-License-Identifier: AGPL-3.0-only
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gameplay/economy_and_gunsmith.hpp"

namespace {

using namespace shooter;
using namespace shooter::gameplay;
using namespace shooter::weapons;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

LootItem makeIntel(std::uint32_t id, std::uint32_t value, std::string label) {
  LootItem item{};
  item.item_id = id;
  item.kind = LootItemKind::ValuableIntel;
  item.subtype = 0;
  item.quantity = 1;
  item.value_credits = value;
  item.label = std::move(label);
  return item;
}

void testAmmoModifiersAndZeroing() {
  const AmmoBallisticModifiers fmj = ammoModifiers(AmmoType::FMJ);
  const AmmoBallisticModifiers ap = ammoModifiers(AmmoType::AP);
  const AmmoBallisticModifiers hp = ammoModifiers(AmmoType::HP);
  const AmmoBallisticModifiers trc = ammoModifiers(AmmoType::Tracer);

  assert(std::string(fmj.code) == "FMJ");
  assert(std::string(ap.code) == "AP");
  assert(std::string(hp.code) == "HP");
  assert(std::string(trc.code) == "TRC");

  assert(nearlyEqual(fmj.damage_scale, 1.00));
  assert(nearlyEqual(ap.damage_scale, 0.92));
  assert(nearlyEqual(hp.damage_scale, 1.22));
  assert(nearlyEqual(trc.damage_scale, 0.98));

  assert(nearlyEqual(fmj.armor_pen_scale, 1.00));
  assert(nearlyEqual(ap.armor_pen_scale, 1.45));
  assert(nearlyEqual(hp.armor_pen_scale, 0.55));
  assert(nearlyEqual(trc.armor_pen_scale, 0.95));

  assert(nearlyEqual(fmj.velocity_scale, 1.00));
  assert(nearlyEqual(ap.velocity_scale, 1.06));
  assert(nearlyEqual(hp.velocity_scale, 0.94));
  assert(nearlyEqual(trc.velocity_scale, 1.02));

  assert(nearlyEqual(fmj.drag_scale, 1.00));
  assert(nearlyEqual(ap.drag_scale, 0.96));
  assert(nearlyEqual(hp.drag_scale, 1.10));
  assert(nearlyEqual(trc.drag_scale, 1.02));

  assert(nearlyEqual(fmj.wear_scale, 1.00));
  assert(nearlyEqual(ap.wear_scale, 1.35));
  assert(nearlyEqual(hp.wear_scale, 0.95));
  assert(nearlyEqual(trc.wear_scale, 1.15));

  assert(!fmj.tracer_glow);
  assert(!ap.tracer_glow);
  assert(!hp.tracer_glow);
  assert(trc.tracer_glow);

  // Relative balance assertions required by spec.
  assert(ap.armor_pen_scale > fmj.armor_pen_scale);
  assert(fmj.armor_pen_scale > hp.armor_pen_scale);
  assert(hp.damage_scale > fmj.damage_scale);
  assert(fmj.damage_scale > ap.damage_scale);
  assert(std::string(ammoTypeLabel(AmmoType::FMJ)) == "FMJ");
  assert(std::string(ammoTypeLabel(AmmoType::AP)) == "AP");
  assert(std::string(ammoTypeLabel(AmmoType::HP)) == "HP");
  assert(std::string(ammoTypeLabel(AmmoType::Tracer)) == "TRC");

  // Apply ammo modifiers to bolt rifle spec.
  const WeaponSpec base = presetBoltRifle762();
  const WeaponSpec ap_spec = applyAmmoModifiers(base, AmmoType::AP);
  const WeaponSpec hp_spec = applyAmmoModifiers(base, AmmoType::HP);
  assert(nearlyEqual(ap_spec.base_damage, base.base_damage * 0.92));
  assert(nearlyEqual(ap_spec.muzzle_velocity_mps, base.muzzle_velocity_mps * 1.06));
  assert(nearlyEqual(ap_spec.drag_coeff, base.drag_coeff * 0.96));
  assert(nearlyEqual(ap_spec.wear_per_shot, base.wear_per_shot * 1.35));
  assert(nearlyEqual(hp_spec.base_damage, base.base_damage * 1.22));
  assert(nearlyEqual(hp_spec.muzzle_velocity_mps, base.muzzle_velocity_mps * 0.94));
  assert(nearlyEqual(hp_spec.drag_coeff, base.drag_coeff * 1.10));
  assert(nearlyEqual(hp_spec.wear_per_shot, base.wear_per_shot * 0.95));

  // Zeroing pitch monotonically increases across 50, 100, 200, 300 m.
  double prev_pitch = 0.0;
  for (double dist : kZeroingDistancesM) {
    const double pitch = computeZeroingPitchRad(base, AmmoType::FMJ, dist, 9.81);
    assert(pitch > 0.0);
    assert(pitch < 0.12);
    assert(pitch > prev_pitch);
    prev_pitch = pitch;
  }

  // Faster AP rounds require less elevation than slower HP rounds at 200 m.
  const double pitch_ap_200 = computeZeroingPitchRad(base, AmmoType::AP, 200.0, 9.81);
  const double pitch_fmj_200 = computeZeroingPitchRad(base, AmmoType::FMJ, 200.0, 9.81);
  const double pitch_hp_200 = computeZeroingPitchRad(base, AmmoType::HP, 200.0, 9.81);
  assert(pitch_ap_200 < pitch_fmj_200);
  assert(pitch_fmj_200 < pitch_hp_200);

  // Verify computed zero pitch actually crosses y = 0 at target distance.
  constexpr double dt = 0.004;
  const double zero_d = 200.0;
  const double pitch = pitch_fmj_200;
  const double v0 = base.muzzle_velocity_mps;
  const double k = base.drag_coeff * 0.00055;
  double vx = v0 * std::cos(pitch);
  double vy = v0 * std::sin(pitch);
  double x = 0.0;
  double y = 0.0;
  double y_at_zero = 0.0;
  for (int step = 0; step < 8000; ++step) {
    const double speed = std::sqrt(vx * vx + vy * vy);
    vx += (-k * speed * vx) * dt;
    vy += (-9.81 - k * speed * vy) * dt;
    const double nx = x + vx * dt;
    const double ny = y + vy * dt;
    if (nx >= zero_d) {
      const double frac = (zero_d - x) / (nx - x);
      y_at_zero = y + (ny - y) * frac;
      break;
    }
    x = nx;
    y = ny;
  }
  assert(std::abs(y_at_zero) < 0.01);

  // Degenerate inputs return 0.
  assert(nearlyEqual(computeZeroingPitchRad(base, AmmoType::FMJ, 0.0, 9.81), 0.0));
  assert(nearlyEqual(computeZeroingPitchRad(base, AmmoType::FMJ, 100.0, 0.0), 0.0));

  std::printf("[PASS] AmmoType modifiers and optic zeroing ballistics\n");
}

void testTraderService() {
  TraderService trader;
  trader.loadDefaultCatalog();
  assert(trader.catalog().size() == 10u);
  assert(trader.findOffer(1) != nullptr);
  assert(trader.findOffer(5) != nullptr);
  assert(trader.findOffer(999) == nullptr);

  PlayerInventory inv;
  inv.grantDefaultKit();
  std::uint32_t wallet = 1000;

  // Buy 5.56 ammo pack (120 credits, caliber 1 qty 60).
  std::string msg;
  assert(trader.buyOffer(1, inv, wallet, &msg));
  assert(wallet == 880);
  assert(inv.ammo_by_caliber[1] == 180);
  assert(!msg.empty());

  // Buy medkit (150 credits).
  const std::uint8_t medkits_before = inv.medkits;
  assert(trader.buyOffer(5, inv, wallet));
  assert(wallet == 730);
  assert(inv.medkits == static_cast<std::uint8_t>(medkits_before + 1));

  // Buy 4x scope attachment (420 credits).
  assert(trader.buyOffer(6, inv, wallet));
  assert(wallet == 310);
  assert(std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(),
                   AttachmentKind::Scope4x) != inv.primary_attachments.end());

  // Unknown offer fails without touching wallet.
  assert(!trader.buyOffer(999, inv, wallet, &msg));
  assert(wallet == 310);

  // Insufficient funds rejects purchase (offer 6 costs 420 > 310).
  assert(!trader.buyOffer(6, inv, wallet, &msg));
  assert(wallet == 310);
  assert(msg == "Insufficient credits");

  // Sell backpack intel at 65% appraisal.
  LootItem intel = makeIntel(501, 400, "encrypted_drive");
  assert(inv.pickupItem(intel));
  assert(inv.backpack.size() == 1u);

  assert(trader.appraiseSellPrice(intel) == 260u);  // 400 * 65 / 100 = 260
  LootItem cheap = makeIntel(502, 10, "scrap_pass");
  assert(trader.appraiseSellPrice(cheap) == 15u);  // minimum floor 15
  LootItem free_item = makeIntel(503, 0, "zero_val");
  assert(trader.appraiseSellPrice(free_item) == 15u);

  std::uint32_t earned = 0;
  assert(trader.sellBackpackItem(0, inv, wallet, &earned));
  assert(earned == 260);
  assert(wallet == 570);
  assert(inv.backpack.empty());

  // Invalid backpack index fails.
  assert(!trader.sellBackpackItem(0, inv, wallet, &earned));

  std::printf("[PASS] TraderService catalog, purchase, rejection, and 65%% sell appraisal\n");
}

void testWarehouseRegistry() {
  WarehouseRegistry reg;
  assert(reg.find("safe_camp") == nullptr);

  WarehouseLocker& camp = reg.getOrCreate("safe_camp", "SAFE CAMP WAREHOUSE", 2);
  assert(camp.capacity_slots == 2);
  assert(reg.find("safe_camp") != nullptr);
  assert(reg.findMut("safe_camp") == &camp);

  // Second getOrCreate returns existing locker without overwriting.
  WarehouseLocker& camp_again = reg.getOrCreate("safe_camp", "IGNORED", 99);
  assert(&camp_again == &camp);
  assert(reg.getOrCreate("clinic_vault", "CLINIC VAULT", 10).warehouse_id == "clinic_vault");
  assert(reg.find("clinic_vault") != nullptr);

  PlayerInventory inv;
  inv.pickupItem(makeIntel(1, 250, "intel_a"));
  inv.pickupItem(makeIntel(2, 350, "intel_b"));
  inv.pickupItem(makeIntel(3, 450, "intel_c"));
  assert(inv.backpack.size() == 3u);

  // Unknown warehouse fails.
  assert(!reg.depositFromBackpack("missing", 0, inv));
  assert(inv.backpack.size() == 3u);

  // Deposit two items up to capacity cap of 2.
  assert(reg.depositFromBackpack("safe_camp", 0, inv));
  assert(reg.depositFromBackpack("safe_camp", 0, inv));
  assert(reg.find("safe_camp")->items.size() == 2u);
  assert(inv.backpack.size() == 1u);
  assert(inv.backpack[0].item_id == 3);

  // Third deposit fails because capacity_slots is 2.
  assert(!reg.depositFromBackpack("safe_camp", 0, inv));
  assert(inv.backpack.size() == 1u);
  assert(reg.find("safe_camp")->items.size() == 2u);

  // Withdraw one item back to backpack.
  assert(reg.withdrawToBackpack("safe_camp", 0, inv));
  assert(reg.find("safe_camp")->items.size() == 1u);
  assert(inv.backpack.size() == 2u);
  assert(!reg.withdrawToBackpack("safe_camp", 5, inv));

  // Credits deposit / withdraw across named warehouses.
  std::uint32_t wallet = 500;
  assert(!reg.depositCredits("missing", 100, wallet));
  assert(!reg.depositCredits("safe_camp", 600, wallet));
  assert(wallet == 500);

  assert(reg.depositCredits("safe_camp", 300, wallet));
  assert(wallet == 200);
  assert(reg.find("safe_camp")->stored_credits == 300);

  assert(reg.depositCredits("clinic_vault", 150, wallet));
  assert(wallet == 50);
  assert(reg.find("clinic_vault")->stored_credits == 150);

  assert(!reg.withdrawCredits("safe_camp", 400, wallet));
  assert(reg.withdrawCredits("clinic_vault", 100, wallet));
  assert(wallet == 150);
  assert(reg.find("clinic_vault")->stored_credits == 50);

  reg.clear();
  assert(reg.find("safe_camp") == nullptr);

  std::printf("[PASS] WarehouseRegistry items, capacity cap, and stored credits\n");
}

void testWorldCrateRegistry() {
  WorldCrateRegistry reg;

  LootItem ammo{};
  ammo.item_id = 10;
  ammo.kind = LootItemKind::AmmoBox;
  ammo.subtype = 1;
  ammo.quantity = 30;
  ammo.label = "556_loose";

  LootItem plate{};
  plate.item_id = 11;
  plate.kind = LootItemKind::ArmorPlate;
  plate.quantity = 1;
  plate.label = "ceramic_plate";

  LootItem medkit{};
  medkit.item_id = 12;
  medkit.kind = LootItemKind::Medkit;
  medkit.quantity = 1;
  medkit.label = "medkit";

  // Farther crate and nearer crate with restricted interact radius.
  const std::uint32_t far_id = reg.addCrate("FAR_CRATE", {2.4, 0.0, 0.0}, {medkit}, 2.6);
  assert(far_id == 1u);
  const std::uint32_t near_id =
      reg.addCrate("MED_CRATE", {0.5, 0.0, 0.0}, {ammo, plate}, 1.8);
  assert(near_id == 2u);
  assert(reg.crates().size() == 2u);

  // Nearest unsearched is MED_CRATE (0.5 m).
  assert(reg.findNearestUnsearched({0.0, 0.0, 0.0}, 3.0) == near_id);

  PlayerInventory inv;
  inv.grantDefaultKit();
  std::vector<LootItem> looted;
  std::string crate_label;
  assert(reg.searchAndLootNearest({0.0, 0.0, 0.0}, 3.0, inv, &looted, &crate_label));
  assert(crate_label == "MED_CRATE");
  assert(looted.size() == 2u);
  assert(inv.ammo_by_caliber[1] == 150);
  assert(inv.armor_plates == 3);
  assert(reg.crates()[0].searched == false);
  assert(reg.crates()[1].searched == true);
  assert(reg.crates()[1].contents.empty());

  // Searching near MED_CRATE again skips already-searched crate.
  // FAR_CRATE has interact_radius_m 2.6, dist 2.4 -> reachable with max_dist 3.0.
  assert(reg.findNearestUnsearched({0.0, 0.0, 0.0}, 3.0) == far_id);
  looted.clear();
  assert(reg.searchAndLootNearest({0.0, 0.0, 0.0}, 3.0, inv, &looted, &crate_label));
  assert(crate_label == "FAR_CRATE");
  assert(looted.size() == 1u);
  assert(inv.medkits == 2);

  // Idempotency: all crates searched -> returns false.
  assert(reg.findNearestUnsearched({0.0, 0.0, 0.0}, 5.0) == 0u);
  assert(!reg.searchAndLootNearest({0.0, 0.0, 0.0}, 5.0, inv));

  // Interact radius cap check: crate with radius 1.2 is not searchable from 2.5 m even with max_dist 3.0.
  LootItem intel = makeIntel(13, 200, "crate_intel");
  const std::uint32_t capped_id = reg.addCrate("CLOSE_CRATE", {2.5, 0.0, 0.0}, {intel}, 1.2);
  assert(capped_id == 3u);
  assert(reg.findNearestUnsearched({0.0, 0.0, 0.0}, 3.0) == 0u);
  assert(reg.findNearestUnsearched({0.0, 0.0, 0.0}, 1.5) == 0u);
  assert(!reg.searchAndLootNearest({0.0, 0.0, 0.0}, 3.0, inv));
  // Stepping within 1.2 m succeeds.
  assert(reg.searchAndLootNearest({1.5, 0.0, 0.0}, 3.0, inv));
  assert(inv.backpack.size() == 1u);

  reg.clear();
  assert(reg.crates().empty());
  assert(reg.addCrate("RESET", {0.0, 0.0, 0.0}, {}, 2.0) == 1u);

  std::printf("[PASS] WorldCrateRegistry nearest search, loot transfer, and idempotency\n");
}

void testParcelMailBox() {
  ParcelMailBox mail;

  // Postage: base 25 + 10 * item_count.
  assert(mail.computePostage(0) == 25u);
  assert(mail.computePostage(1) == 35u);
  assert(mail.computePostage(3) == 55u);

  // Validation: empty sender / recipient rejected.
  std::uint32_t alice_wallet = 1000;
  std::string err;
  assert(mail.sendParcel("", "bob", "empty sender", {}, 0, 0, alice_wallet, 10.0, 3600.0, &err) == 0u);
  assert(alice_wallet == 1000);
  assert(mail.sendParcel("alice", "", "empty recipient", {}, 0, 0, alice_wallet, 10.0, 3600.0, &err) == 0u);
  assert(alice_wallet == 1000);

  // Insufficient balance for postage + attached credits: 2 items -> postage 45, attached 100, total 145 > 100.
  std::uint32_t poor_wallet = 100;
  assert(mail.sendParcel("poor", "bob", "too expensive",
                         {makeIntel(1, 50, "a"), makeIntel(2, 50, "b")},
                         100, 0, poor_wallet, 10.0, 3600.0, &err) == 0u);
  assert(poor_wallet == 100);

  // Send parcel with 2 items, 50 attached credits, 200 COD.
  // Postage = 25 + 10 * 2 = 45. Total upfront = 45 + 50 = 95.
  const std::uint32_t pid = mail.sendParcel(
      "alice", "bob", "Spare scope and gear",
      {makeIntel(10, 300, "intel_alpha"), makeIntel(11, 200, "intel_beta")},
      50, 200, alice_wallet, 100.0, 3600.0, &err);
  assert(pid != 0u);
  assert(alice_wallet == 905u);  // 1000 - 95
  assert(mail.inboxFor("bob").size() == 1u);
  assert(mail.unclaimedCountFor("bob") == 1u);

  // Claiming with insufficient wallet for COD fails cleanly.
  PlayerInventory bob_inv;
  bob_inv.grantDefaultKit();
  std::uint32_t bob_wallet = 150;
  assert(!mail.claimParcel(pid, "bob", bob_inv, bob_wallet, &err));
  assert(bob_wallet == 150);
  assert(bob_inv.backpack.empty());
  assert(mail.unclaimedCountFor("bob") == 1u);

  // Wrong recipient fails.
  std::uint32_t mallory_wallet = 500;
  assert(!mail.claimParcel(pid, "mallory", bob_inv, mallory_wallet, &err));
  assert(mallory_wallet == 500);

  // Valid claim with 500 credits: pays 200 COD, receives 50 attached credits -> net 350.
  bob_wallet = 500;
  assert(mail.claimParcel(pid, "bob", bob_inv, bob_wallet, &err));
  assert(bob_wallet == 350u);  // 500 - 200 + 50
  assert(bob_inv.backpack.size() == 2u);
  assert(bob_inv.backpackValue() == 500);
  assert(mail.unclaimedCountFor("bob") == 0u);

  // Double claim fails.
  assert(!mail.claimParcel(pid, "bob", bob_inv, bob_wallet, &err));

  // Sender alice should have a TraderDelivery COD payout parcel worth 200 credits.
  const std::vector<MailParcel> alice_inbox = mail.inboxFor("alice");
  assert(alice_inbox.size() == 1u);
  assert(alice_inbox[0].kind == ParcelKind::TraderDelivery);
  assert(alice_inbox[0].attached_credits == 200u);
  assert(alice_inbox[0].cod_price_credits == 0u);
  assert(mail.unclaimedCountFor("alice") == 1u);
  assert(mail.claimParcel(alice_inbox[0].parcel_id, "alice", bob_inv, alice_wallet));
  assert(alice_wallet == 1105u);  // 905 + 200 COD payout

  // Expiration return-to-sender for unclaimed player mail.
  std::uint32_t carol_wallet = 500;
  const std::uint32_t exp_pid = mail.sendParcel(
      "carol", "dave", "Unclaimed package",
      {makeIntel(20, 400, "intel_gamma")},
      100, 250, carol_wallet, 200.0, 1000.0);
  assert(exp_pid != 0u);
  assert(carol_wallet == 365u);  // 500 - (35 postage + 100 attached)

  // System parcel (InsuranceReturn) must NOT be expired by player mail logic.
  const std::uint32_t sys_pid = mail.enqueueSystemParcel(
      ParcelKind::InsuranceReturn, "INSURANCE OFFICE", "dave", "Gear returned",
      {makeIntel(21, 500, "intel_delta")}, 0, 200.0, 500.0);
  assert(sys_pid != 0u);

  // Before expiry: nothing returned.
  assert(mail.processExpirations(1199.9) == 0u);

  // At expiry: only carol's PlayerMail returns to sender.
  assert(mail.processExpirations(1200.0) == 1u);
  assert(mail.processExpirations(1250.0) == 0u);  // idempotent

  const std::vector<MailParcel> carol_inbox = mail.inboxFor("carol");
  assert(carol_inbox.size() == 1u);
  assert(carol_inbox[0].parcel_id == exp_pid);
  assert(carol_inbox[0].returned_to_sender == true);
  assert(carol_inbox[0].sender == "POSTAL RETURN");
  assert(carol_inbox[0].recipient == "carol");
  assert(carol_inbox[0].cod_price_credits == 0u);
  assert(nearlyEqual(carol_inbox[0].expires_at_s, 1200.0 + 7200.0));
  // System parcel was untouched.
  assert(mail.inboxFor("dave").size() == 1u);
  assert(mail.inboxFor("dave")[0].parcel_id == sys_pid);

  // Binary serialization lossless roundtrip.
  const std::vector<std::uint8_t> blob = mail.serializeBinary();
  assert(!blob.empty());

  ParcelMailBox restored;
  assert(restored.deserializeBinary(blob));
  assert(restored.allParcels().size() == mail.allParcels().size());
  for (std::size_t i = 0; i < mail.allParcels().size(); ++i) {
    const MailParcel& a = mail.allParcels()[i];
    const MailParcel& b = restored.allParcels()[i];
    assert(a.parcel_id == b.parcel_id);
    assert(a.kind == b.kind);
    assert(a.sender == b.sender);
    assert(a.recipient == b.recipient);
    assert(a.subject == b.subject);
    assert(a.attached_credits == b.attached_credits);
    assert(a.cod_price_credits == b.cod_price_credits);
    assert(nearlyEqual(a.sent_time_s, b.sent_time_s, 0.0));
    assert(nearlyEqual(a.expires_at_s, b.expires_at_s, 0.0));
    assert(a.claimed == b.claimed);
    assert(a.returned_to_sender == b.returned_to_sender);
    assert(a.items.size() == b.items.size());
    for (std::size_t j = 0; j < a.items.size(); ++j) {
      assert(a.items[j].item_id == b.items[j].item_id);
      assert(a.items[j].kind == b.items[j].kind);
      assert(a.items[j].subtype == b.items[j].subtype);
      assert(a.items[j].quantity == b.items[j].quantity);
      assert(a.items[j].value_credits == b.items[j].value_credits);
      assert(a.items[j].label == b.items[j].label);
    }
  }
  // next_parcel_id_ preserved: new parcel gets next sequential id.
  std::uint32_t fresh_wallet = 100;
  const std::uint32_t next_id = restored.sendParcel(
      "x", "y", "hi", {}, 0, 0, fresh_wallet, 1.0);
  assert(next_id == mail.allParcels().back().parcel_id + 1u);

  // Corrupt buffer rejection checks.
  ParcelMailBox guard;
  assert(!guard.deserializeBinary({}));
  assert(!guard.deserializeBinary({0x00, 0x01, 0x02}));

  {
    std::vector<std::uint8_t> bad_magic = blob;
    bad_magic[0] ^= 0xFFu;
    assert(!guard.deserializeBinary(bad_magic));
  }
  {
    std::vector<std::uint8_t> bad_version = blob;
    bad_version[4] ^= 0x01u;
    assert(!guard.deserializeBinary(bad_version));
  }
  {
    std::vector<std::uint8_t> truncated = blob;
    truncated.resize(blob.size() / 2u);
    assert(!guard.deserializeBinary(truncated));
  }
  {
    std::vector<std::uint8_t> trailing = blob;
    trailing.push_back(0xAAu);
    assert(!guard.deserializeBinary(trailing));
  }
  {
    // Crafted header with huge parcel count but tiny payload -> must reject without OOM.
    std::vector<std::uint8_t> huge_count = {
        0x49, 0x41, 0x4D, 0x50,  // magic "PMAI" little-endian
        0x01, 0x00, 0x00, 0x00,  // version 1
        0x01, 0x00, 0x00, 0x00,  // next_parcel_id 1
        0xFF, 0xFF, 0xFF, 0xFF,  // parcel_count 0xFFFFFFFF
    };
    assert(!guard.deserializeBinary(huge_count));
  }

  std::printf("[PASS] ParcelMailBox postage, COD, expiry return, and binary roundtrip\n");
}

void testGunsmithService() {
  GunsmithService gunsmith;

  // Full repair cost estimation.
  assert(gunsmith.estimateFullRepairCost(1.0) == 0u);
  assert(gunsmith.estimateFullRepairCost(0.999) == 0u);
  assert(gunsmith.estimateFullRepairCost(0.998) == 15u);
  assert(gunsmith.estimateFullRepairCost(0.5) == 200u);
  assert(gunsmith.estimateFullRepairCost(0.0) == 400u);
  assert(gunsmith.estimateFullRepairCost(-0.5) == 400u);

  // Field cleaning: already clean returns ok=false.
  {
    WeaponState ws = makeInitialWeaponState(presetBoltRifle762());
    ws.condition = 0.95;
    ws.phase = WeaponPhase::Ready;
    std::uint32_t wallet = 100;
    const MaintenanceResult res = gunsmith.fieldCleanWeapon(ws, wallet);
    assert(!res.ok);
    assert(wallet == 100);
    assert(nearlyEqual(ws.condition, 0.95));
    assert(res.message == "Weapon already clean for field kit");
  }

  // Field cleaning: insufficient wallet fails.
  {
    WeaponState ws = makeInitialWeaponState(presetBoltRifle762());
    ws.condition = 0.40;
    ws.phase = WeaponPhase::Jammed;
    std::uint32_t wallet = 20;
    const MaintenanceResult res = gunsmith.fieldCleanWeapon(ws, wallet);
    assert(!res.ok);
    assert(wallet == 20);
    assert(ws.phase == WeaponPhase::Jammed);
    assert(nearlyEqual(ws.condition, 0.40));
  }

  // Field cleaning: restores +0.30, caps at 0.92, and clears Jammed.
  {
    WeaponState ws = makeInitialWeaponState(presetBoltRifle762());
    ws.condition = 0.40;
    ws.phase = WeaponPhase::Jammed;
    ws.phase_timer_s = 0.5;
    std::uint32_t wallet = 100;
    const MaintenanceResult res = gunsmith.fieldCleanWeapon(ws, wallet);
    assert(res.ok);
    assert(res.cost_credits == gunsmith.fieldCleanCost());
    assert(wallet == 60);
    assert(nearlyEqual(res.condition_before, 0.40));
    assert(nearlyEqual(res.condition_after, 0.70));
    assert(nearlyEqual(ws.condition, 0.70));
    assert(ws.phase == WeaponPhase::Ready);
    assert(nearlyEqual(ws.phase_timer_s, 0.0));

    // Second field clean: 0.70 + 0.30 caps at 0.92.
    const MaintenanceResult res2 = gunsmith.fieldCleanWeapon(ws, wallet);
    assert(res2.ok);
    assert(wallet == 20);
    assert(nearlyEqual(ws.condition, 0.92));

    // Jammed weapon at high condition can still be field cleaned for jam clear only.
    ws.condition = 0.95;
    ws.phase = WeaponPhase::Jammed;
    wallet = 50;
    const MaintenanceResult res3 = gunsmith.fieldCleanWeapon(ws, wallet);
    assert(res3.ok);
    assert(ws.phase == WeaponPhase::Ready);
    assert(wallet == 10);
  }

  // Bench repair fails outside Safe Zone.
  {
    WeaponState ws = makeInitialWeaponState(presetBoltRifle762());
    ws.condition = 0.50;
    ws.phase = WeaponPhase::Jammed;
    std::uint32_t wallet = 500;
    const MaintenanceResult res = gunsmith.fullRepairAtBench(ws, false, wallet);
    assert(!res.ok);
    assert(wallet == 500);
    assert(nearlyEqual(ws.condition, 0.50));
    assert(ws.phase == WeaponPhase::Jammed);
    assert(res.message == "Bench repair requires Safe Zone");
  }

  // Bench repair fails with insufficient credits.
  {
    WeaponState ws = makeInitialWeaponState(presetBoltRifle762());
    ws.condition = 0.50;  // cost 200
    std::uint32_t wallet = 150;
    const MaintenanceResult res = gunsmith.fullRepairAtBench(ws, true, wallet);
    assert(!res.ok);
    assert(wallet == 150);
    assert(nearlyEqual(ws.condition, 0.50));
  }

  // Bench repair succeeds inside Safe Zone to 1.00 and clears jam.
  {
    WeaponState ws = makeInitialWeaponState(presetBoltRifle762());
    ws.condition = 0.50;
    ws.phase = WeaponPhase::Jammed;
    std::uint32_t wallet = 500;
    const MaintenanceResult res = gunsmith.fullRepairAtBench(ws, true, wallet);
    assert(res.ok);
    assert(res.cost_credits == 200u);
    assert(wallet == 300u);
    assert(nearlyEqual(res.condition_after, 1.0));
    assert(nearlyEqual(ws.condition, 1.0));
    assert(ws.phase == WeaponPhase::Ready);
  }

  // Attachment install/remove without duplicates.
  {
    PlayerInventory inv;
    assert(!gunsmith.setAttachmentInstalled(inv, AttachmentKind::None, true));
    assert(gunsmith.setAttachmentInstalled(inv, AttachmentKind::Suppressor, true));
    assert(gunsmith.setAttachmentInstalled(inv, AttachmentKind::Suppressor, true));
    assert(gunsmith.setAttachmentInstalled(inv, AttachmentKind::ExtendedMag, true));
    assert(inv.primary_attachments.size() == 2u);

    assert(gunsmith.setAttachmentInstalled(inv, AttachmentKind::Suppressor, false));
    assert(inv.primary_attachments.size() == 1u);
    assert(inv.primary_attachments[0] == AttachmentKind::ExtendedMag);
  }

  // Optic swap cleanly replaces RedDotOptic <-> Scope4x, and None clears optics.
  {
    PlayerInventory inv;
    assert(gunsmith.setAttachmentInstalled(inv, AttachmentKind::VerticalGrip, true));
    assert(gunsmith.setAttachmentInstalled(inv, AttachmentKind::Suppressor, true));

    assert(gunsmith.selectOptic(inv, AttachmentKind::RedDotOptic));
    assert(std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(),
                     AttachmentKind::RedDotOptic) != inv.primary_attachments.end());
    assert(inv.primary_attachments.size() == 3u);

    assert(gunsmith.selectOptic(inv, AttachmentKind::Scope4x));
    assert(std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(),
                     AttachmentKind::RedDotOptic) == inv.primary_attachments.end());
    assert(std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(),
                     AttachmentKind::Scope4x) != inv.primary_attachments.end());
    assert(inv.primary_attachments.size() == 3u);

    // Non-optic attachment rejected by selectOptic.
    assert(!gunsmith.selectOptic(inv, AttachmentKind::Suppressor));

    assert(gunsmith.selectOptic(inv, AttachmentKind::None));
    assert(std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(),
                     AttachmentKind::Scope4x) == inv.primary_attachments.end());
    assert(inv.primary_attachments.size() == 2u);  // Grip + Suppressor preserved.
  }

  std::printf("[PASS] GunsmithService field clean, bench repair, and optic swaps\n");
}

}  // namespace

int main() {
  testAmmoModifiersAndZeroing();
  testTraderService();
  testWarehouseRegistry();
  testWorldCrateRegistry();
  testParcelMailBox();
  testGunsmithService();
  std::printf("economy_gunsmith_mail_test passed\n");
  return 0;
}
