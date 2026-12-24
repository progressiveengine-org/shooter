// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// Ammunition Types & Optic Zeroing Ballistics
// ---------------------------------------------------------------------------

enum class AmmoType : std::uint8_t {
  FMJ = 0,
  AP = 1,
  HP = 2,
  Tracer = 3,
  Subsonic = 4,
};

struct AmmoBallisticModifiers {
  const char* code = "FMJ";
  double damage_scale = 1.0;
  double armor_pen_scale = 1.0;
  double velocity_scale = 1.0;
  double drag_scale = 1.0;
  double wear_scale = 1.0;
  bool tracer_glow = false;
  bool is_subsonic = false;
};

inline constexpr double kZeroingDistancesM[4] = {50.0, 100.0, 200.0, 300.0};

[[nodiscard]] AmmoBallisticModifiers ammoModifiers(AmmoType type) noexcept;
[[nodiscard]] const char* ammoTypeLabel(AmmoType type) noexcept;

/** Applies ammo-type ballistics & wear modifiers onto a weapon specification copy. */
[[nodiscard]] weapons::WeaponSpec applyAmmoModifiers(const weapons::WeaponSpec& base,
                                                     AmmoType type) noexcept;

/**
 * Computes the upward sight-elevation angle (in radians) required so a bullet
 * launched with `spec` + `ammo` crosses the line of sight at `zero_distance_m`
 * under quadratic drag and gravity.
 */
[[nodiscard]] double computeZeroingPitchRad(const weapons::WeaponSpec& spec,
                                            AmmoType ammo,
                                            double zero_distance_m,
                                            double gravity_mps2 = 9.81) noexcept;

// ---------------------------------------------------------------------------
// Safe Zone Trader Catalog (Buy / Sell Economy)
// ---------------------------------------------------------------------------

struct TraderOffer {
  std::uint32_t offer_id = 0;
  LootItem item{};
  std::uint32_t buy_price_credits = 100;
  std::string icon_key;
  std::string description;
};

class TraderService {
 public:
  void loadDefaultCatalog();

  [[nodiscard]] const std::vector<TraderOffer>& catalog() const noexcept { return catalog_; }
  [[nodiscard]] const TraderOffer* findOffer(std::uint32_t offer_id) const noexcept;
  [[nodiscard]] std::uint32_t appraiseSellPrice(const LootItem& item) const noexcept;

  bool buyOffer(std::uint32_t offer_id,
                PlayerInventory& inv,
                std::uint32_t& credits_wallet,
                std::string* out_msg = nullptr) const;

  bool sellBackpackItem(std::size_t backpack_idx,
                        PlayerInventory& inv,
                        std::uint32_t& credits_wallet,
                        std::uint32_t* out_earned = nullptr) const;

 private:
  std::vector<TraderOffer> catalog_;
};

// ---------------------------------------------------------------------------
// Named Safe Zone Warehouses / Lockers
// ---------------------------------------------------------------------------

struct WarehouseLocker {
  std::string warehouse_id;
  std::string display_name;
  std::size_t capacity_slots = 40;
  std::vector<LootItem> items;
  std::uint32_t stored_credits = 0;
};

class WarehouseRegistry {
 public:
  void clear() { lockers_.clear(); }

  WarehouseLocker& getOrCreate(const std::string& warehouse_id,
                               const std::string& display_name = "SAFE CAMP WAREHOUSE",
                               std::size_t capacity_slots = 40);

  [[nodiscard]] const WarehouseLocker* find(const std::string& warehouse_id) const noexcept;
  [[nodiscard]] WarehouseLocker* findMut(const std::string& warehouse_id) noexcept;

  bool depositFromBackpack(const std::string& warehouse_id,
                           std::size_t backpack_idx,
                           PlayerInventory& inv);

  bool withdrawToBackpack(const std::string& warehouse_id,
                          std::size_t locker_idx,
                          PlayerInventory& inv);

  bool depositCredits(const std::string& warehouse_id,
                      std::uint32_t amount,
                      std::uint32_t& wallet);

  bool withdrawCredits(const std::string& warehouse_id,
                       std::uint32_t amount,
                       std::uint32_t& wallet);

 private:
  std::unordered_map<std::string, WarehouseLocker> lockers_;
};

// ---------------------------------------------------------------------------
// Searchable Multi-Item World Supply Crates
// ---------------------------------------------------------------------------

struct WorldCrate {
  std::uint32_t crate_id = 0;
  std::string label;
  Vec3 position{};
  double interact_radius_m = 2.6;
  bool searched = false;
  std::vector<LootItem> contents;
};

class WorldCrateRegistry {
 public:
  void clear();

  std::uint32_t addCrate(std::string label,
                         const Vec3& position,
                         std::vector<LootItem> contents,
                         double interact_radius_m = 2.6);

  [[nodiscard]] std::uint32_t findNearestUnsearched(const Vec3& pos,
                                                    double max_dist_m = 2.8) const noexcept;

  bool searchAndLootNearest(const Vec3& player_pos,
                            double max_dist_m,
                            PlayerInventory& inv,
                            std::vector<LootItem>* out_looted = nullptr,
                            std::string* out_crate_label = nullptr);

  [[nodiscard]] const std::vector<WorldCrate>& crates() const noexcept { return crates_; }

 private:
  std::uint32_t next_crate_id_ = 1;
  std::vector<WorldCrate> crates_;
};

// ---------------------------------------------------------------------------
// Parcel Mail & Gear Insurance Delivery System
// ---------------------------------------------------------------------------

enum class ParcelKind : std::uint8_t {
  PlayerMail = 0,
  InsuranceReturn = 1,
  TraderDelivery = 2,
};

struct MailParcel {
  std::uint32_t parcel_id = 0;
  ParcelKind kind = ParcelKind::PlayerMail;
  std::string sender;
  std::string recipient;
  std::string subject;
  std::vector<LootItem> items;
  std::uint32_t attached_credits = 0;
  std::uint32_t cod_price_credits = 0;
  double sent_time_s = 0.0;
  double expires_at_s = 3600.0;
  bool claimed = false;
  bool returned_to_sender = false;
};

class ParcelMailBox {
 public:
  static constexpr std::uint32_t kBasePostageCredits = 25;
  static constexpr std::uint32_t kPerItemPostageCredits = 10;

  void clear();

  [[nodiscard]] std::uint32_t computePostage(std::size_t item_count) const noexcept;

  /** Sends a player-to-player parcel (charging postage + attached credits upfront). Returns parcel_id or 0. */
  std::uint32_t sendParcel(const std::string& sender,
                           const std::string& recipient,
                           std::string subject,
                           std::vector<LootItem> items,
                           std::uint32_t attached_credits,
                           std::uint32_t cod_price_credits,
                           std::uint32_t& sender_wallet,
                           double now_s,
                           double ttl_s = 3600.0,
                           std::string* out_err = nullptr);

  /** Enqueues a system delivery (e.g., Gear Insurance return or trader reward) with zero postage. */
  std::uint32_t enqueueSystemParcel(ParcelKind kind,
                                    std::string sender,
                                    std::string recipient,
                                    std::string subject,
                                    std::vector<LootItem> items,
                                    std::uint32_t attached_credits,
                                    double now_s,
                                    double ttl_s = 7200.0);

  /** Claims a parcel into `inv` and updates recipient wallet (paying COD if set). */
  bool claimParcel(std::uint32_t parcel_id,
                   const std::string& recipient,
                   PlayerInventory& inv,
                   std::uint32_t& recipient_wallet,
                   std::string* out_err = nullptr);

  /** Expires overdue unclaimed player parcels, returning them to their original sender. */
  std::size_t processExpirations(double now_s);

  [[nodiscard]] std::vector<MailParcel> inboxFor(const std::string& recipient) const;
  [[nodiscard]] std::size_t unclaimedCountFor(const std::string& recipient) const noexcept;
  [[nodiscard]] const std::vector<MailParcel>& allParcels() const noexcept { return parcels_; }

  [[nodiscard]] std::vector<std::uint8_t> serializeBinary() const;
  bool deserializeBinary(const std::vector<std::uint8_t>& bytes);

 private:
  std::uint32_t next_parcel_id_ = 1;
  std::vector<MailParcel> parcels_;
};

// ---------------------------------------------------------------------------
// Weapon Cleaning, Bench Repair & Gunsmith Modification
// ---------------------------------------------------------------------------

struct MaintenanceResult {
  bool ok = false;
  std::uint32_t cost_credits = 0;
  double condition_before = 0.0;
  double condition_after = 0.0;
  std::string message;
};

class GunsmithService {
 public:
  [[nodiscard]] std::uint32_t fieldCleanCost() const noexcept { return 40; }
  [[nodiscard]] std::uint32_t estimateFullRepairCost(double condition) const noexcept;

  /** Field cleaning restores up to +0.30 condition (capped at 0.92) and clears weapon jams anywhere. */
  MaintenanceResult fieldCleanWeapon(weapons::WeaponState& weapon,
                                     std::uint32_t& wallet) const;

  /** Workbench repair requires Safe Zone access and restores condition to 1.00 while clearing jams. */
  MaintenanceResult fullRepairAtBench(weapons::WeaponState& weapon,
                                      bool in_safe_zone,
                                      std::uint32_t& wallet) const;

  /** Installs or removes an attachment cleanly without duplicates. */
  bool setAttachmentInstalled(PlayerInventory& inv,
                              AttachmentKind kind,
                              bool installed) const;

  /** Swaps mutually exclusive optic slot (`RedDotOptic` <-> `Scope4x`, or `None` for irons). */
  bool selectOptic(PlayerInventory& inv, AttachmentKind optic) const;
};

}  // namespace shooter::gameplay
