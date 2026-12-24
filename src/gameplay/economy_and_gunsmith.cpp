// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/economy_and_gunsmith.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {
namespace {

constexpr std::uint32_t kSellAppraisalMinCredits = 15u;
constexpr std::uint64_t kSellAppraisalPercent = 65u;
constexpr double kZeroingDragScale = 0.00055;
constexpr double kZeroingStepDt = 0.004;
constexpr int kZeroingMaxSteps = 8000;
constexpr int kZeroingBinarySearchIters = 16;
constexpr double kZeroingMaxPitchRad = 0.12;

constexpr double kFieldCleanMaxCondition = 0.92;
constexpr double kFieldCleanGain = 0.30;
constexpr double kFullRepairMaxCost = 400.0;
constexpr std::uint32_t kFullRepairMinCost = 15u;

constexpr std::uint32_t kMailBinaryMagic = 0x504D4149u;  // "PMAI"
constexpr std::uint32_t kMailBinaryVersion = 1u;
constexpr std::size_t kMinParcelBytes = 47u;
constexpr std::size_t kMinLootItemBytes = 17u;

std::uint32_t addCreditsClamped(std::uint32_t current, std::uint32_t delta) noexcept {
  const std::uint64_t sum = static_cast<std::uint64_t>(current) +
                            static_cast<std::uint64_t>(delta);
  const std::uint64_t max_val = std::numeric_limits<std::uint32_t>::max();
  return static_cast<std::uint32_t>(std::min(sum, max_val));
}

LootItem makeAmmoItem(std::uint32_t item_id,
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

LootItem makeConsumableItem(std::uint32_t item_id,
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

LootItem makeAttachmentItem(std::uint32_t item_id,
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

bool isValidParcelKind(std::uint8_t raw) noexcept {
  return raw <= static_cast<std::uint8_t>(ParcelKind::TraderDelivery);
}

bool isValidLootKind(std::uint8_t raw) noexcept {
  return raw <= static_cast<std::uint8_t>(LootItemKind::ValuableIntel);
}

class ByteWriter {
 public:
  void writeU8(std::uint8_t v) { out_.push_back(v); }
  void writeBool(bool v) { writeU8(v ? 1u : 0u); }

  void writeU16(std::uint16_t v) {
    out_.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out_.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
  }

  void writeU32(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
      out_.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu));
    }
  }

  void writeF64(double v) {
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v), "double must be 64-bit");
    std::memcpy(&bits, &v, sizeof(bits));
    for (int i = 0; i < 8; ++i) {
      out_.push_back(static_cast<std::uint8_t>((bits >> (i * 8)) & 0xFFu));
    }
  }

  void writeString(const std::string& s) {
    const std::size_t max_len = std::numeric_limits<std::uint32_t>::max();
    const std::uint32_t len =
        static_cast<std::uint32_t>(std::min(s.size(), max_len));
    writeU32(len);
    if (len > 0u) {
      out_.insert(out_.end(), s.begin(),
                  s.begin() + static_cast<std::ptrdiff_t>(len));
    }
  }

  [[nodiscard]] std::vector<std::uint8_t> take() { return std::move(out_); }

 private:
  std::vector<std::uint8_t> out_;
};

class ByteReader {
 public:
  explicit ByteReader(const std::vector<std::uint8_t>& buf) noexcept
      : data_(buf.data()), size_(buf.size()) {}

  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] std::size_t remaining() const noexcept {
    return (ok_ && pos_ <= size_) ? (size_ - pos_) : 0u;
  }
  [[nodiscard]] bool atEnd() const noexcept { return pos_ == size_; }

  bool readU8(std::uint8_t& out) noexcept {
    if (!ok_ || pos_ + 1u > size_) {
      ok_ = false;
      return false;
    }
    out = data_[pos_++];
    return true;
  }

  bool readBool(bool& out) noexcept {
    std::uint8_t raw = 0;
    if (!readU8(raw) || raw > 1u) {
      ok_ = false;
      return false;
    }
    out = (raw != 0u);
    return true;
  }

  bool readU16(std::uint16_t& out) noexcept {
    if (!ok_ || pos_ + 2u > size_) {
      ok_ = false;
      return false;
    }
    out = static_cast<std::uint16_t>(data_[pos_]) |
          static_cast<std::uint16_t>(
              static_cast<std::uint16_t>(data_[pos_ + 1u]) << 8u);
    pos_ += 2u;
    return true;
  }

  bool readU32(std::uint32_t& out) noexcept {
    if (!ok_ || pos_ + 4u > size_) {
      ok_ = false;
      return false;
    }
    out = static_cast<std::uint32_t>(data_[pos_]) |
          (static_cast<std::uint32_t>(data_[pos_ + 1u]) << 8u) |
          (static_cast<std::uint32_t>(data_[pos_ + 2u]) << 16u) |
          (static_cast<std::uint32_t>(data_[pos_ + 3u]) << 24u);
    pos_ += 4u;
    return true;
  }

  bool readF64(double& out) noexcept {
    if (!ok_ || pos_ + 8u > size_) {
      ok_ = false;
      return false;
    }
    std::uint64_t bits = 0;
    for (int i = 0; i < 8; ++i) {
      bits |= static_cast<std::uint64_t>(data_[pos_ + static_cast<std::size_t>(i)])
              << (i * 8);
    }
    pos_ += 8u;
    std::memcpy(&out, &bits, sizeof(bits));
    return true;
  }

  bool readString(std::string& out) {
    std::uint32_t len = 0;
    if (!readU32(len)) {
      return false;
    }
    if (static_cast<std::size_t>(len) > remaining()) {
      ok_ = false;
      return false;
    }
    if (len > 0u) {
      out.assign(reinterpret_cast<const char*>(data_ + pos_), len);
    } else {
      out.clear();
    }
    pos_ += len;
    return true;
  }

 private:
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t pos_ = 0;
  bool ok_ = true;
};

}  // namespace

// ---------------------------------------------------------------------------
// Ammunition Types & Optic Zeroing Ballistics
// ---------------------------------------------------------------------------

AmmoBallisticModifiers ammoModifiers(AmmoType type) noexcept {
  AmmoBallisticModifiers mods{};
  switch (type) {
    case AmmoType::AP:
      mods.code = "AP";
      mods.damage_scale = 0.92;
      mods.armor_pen_scale = 1.45;
      mods.velocity_scale = 1.06;
      mods.drag_scale = 0.96;
      mods.wear_scale = 1.35;
      mods.tracer_glow = false;
      break;
    case AmmoType::HP:
      mods.code = "HP";
      mods.damage_scale = 1.22;
      mods.armor_pen_scale = 0.55;
      mods.velocity_scale = 0.94;
      mods.drag_scale = 1.10;
      mods.wear_scale = 0.95;
      mods.tracer_glow = false;
      break;
    case AmmoType::Tracer:
      mods.code = "TRC";
      mods.damage_scale = 0.98;
      mods.armor_pen_scale = 0.95;
      mods.velocity_scale = 1.02;
      mods.drag_scale = 1.02;
      mods.wear_scale = 1.15;
      mods.tracer_glow = true;
      break;
    case AmmoType::Subsonic:
      mods.code = "SUB";
      mods.damage_scale = 0.88;
      mods.armor_pen_scale = 0.78;
      mods.velocity_scale = 0.42;
      mods.drag_scale = 1.15;
      mods.wear_scale = 0.90;
      mods.tracer_glow = false;
      mods.is_subsonic = true;
      break;
    case AmmoType::FMJ:
    default:
      mods.code = "FMJ";
      mods.damage_scale = 1.00;
      mods.armor_pen_scale = 1.00;
      mods.velocity_scale = 1.00;
      mods.drag_scale = 1.00;
      mods.wear_scale = 1.00;
      mods.tracer_glow = false;
      break;
  }
  return mods;
}

const char* ammoTypeLabel(AmmoType type) noexcept {
  if (type == AmmoType::Subsonic) {
    return "SUBSONIC";
  }
  return ammoModifiers(type).code;
}

weapons::WeaponSpec applyAmmoModifiers(const weapons::WeaponSpec& base,
                                       AmmoType type) noexcept {
  const AmmoBallisticModifiers mods = ammoModifiers(type);
  weapons::WeaponSpec spec = base;
  spec.base_damage *= mods.damage_scale;
  spec.muzzle_velocity_mps *= mods.velocity_scale;
  spec.drag_coeff *= mods.drag_scale;
  spec.wear_per_shot *= mods.wear_scale;
  return spec;
}

double computeZeroingPitchRad(const weapons::WeaponSpec& spec,
                              AmmoType ammo,
                              double zero_distance_m,
                              double gravity_mps2) noexcept {
  if (zero_distance_m <= 0.0 || gravity_mps2 <= 0.0) {
    return 0.0;
  }

  const AmmoBallisticModifiers mods = ammoModifiers(ammo);
  const double v0 = std::max(1.0, spec.muzzle_velocity_mps * mods.velocity_scale);
  const double k = std::max(0.0, spec.drag_coeff * mods.drag_scale * kZeroingDragScale);

  auto heightAtZero = [&](double pitch_rad) noexcept -> double {
    const double cp = std::cos(pitch_rad);
    const double sp = std::sin(pitch_rad);
    double vx = v0 * cp;
    double vy = v0 * sp;
    double x = 0.0;
    double y = 0.0;

    for (int step = 0; step < kZeroingMaxSteps; ++step) {
      const double speed = std::sqrt(vx * vx + vy * vy);
      const double ax = -k * speed * vx;
      const double ay = -gravity_mps2 - k * speed * vy;
      vx += ax * kZeroingStepDt;
      vy += ay * kZeroingStepDt;

      const double next_x = x + vx * kZeroingStepDt;
      const double next_y = y + vy * kZeroingStepDt;

      if (next_x >= zero_distance_m) {
        const double dx = next_x - x;
        if (dx > 1e-12) {
          const double frac = (zero_distance_m - x) / dx;
          return y + (next_y - y) * frac;
        }
        return next_y;
      }
      if (next_y < -50.0 && vy < 0.0) {
        return next_y;
      }

      x = next_x;
      y = next_y;
    }
    return y - 1000.0;
  };

  double lo = 0.0;
  double hi = kZeroingMaxPitchRad;
  for (int iter = 0; iter < kZeroingBinarySearchIters; ++iter) {
    const double mid = 0.5 * (lo + hi);
    const double y_at_zero = heightAtZero(mid);
    if (y_at_zero < 0.0) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return 0.5 * (lo + hi);
}

// ---------------------------------------------------------------------------
// Safe Zone Trader Catalog (Buy / Sell Economy)
// ---------------------------------------------------------------------------

void TraderService::loadDefaultCatalog() {
  catalog_.clear();
  catalog_.reserve(10u);

  {
    TraderOffer offer{};
    offer.offer_id = 1;
    offer.item = makeAmmoItem(1001, 1, 60, 120, "5.56x45 Ammo Pack");
    offer.buy_price_credits = 120;
    offer.icon_key = "ammo_box";
    offer.description = "60 rounds of 5.56x45mm standard ball ammunition.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 2;
    offer.item = makeAmmoItem(1002, 3, 30, 160, "7.62x54R Rifle Pack");
    offer.buy_price_credits = 160;
    offer.icon_key = "ammo_box";
    offer.description = "30 rounds of 7.62x54R heavy rifle ammunition.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 3;
    offer.item = makeAmmoItem(1003, 2, 45, 80, "9x19 Sidearm Pack");
    offer.buy_price_credits = 80;
    offer.icon_key = "ammo_box";
    offer.description = "45 rounds of 9x19mm sidearm ammunition.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 4;
    offer.item = makeConsumableItem(1004, LootItemKind::ArmorPlate, 1, 180,
                                    "Ceramic Armor Plate");
    offer.buy_price_credits = 180;
    offer.icon_key = "armor_plate";
    offer.description = "Ceramic ballistic insert plate for armor restoral.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 5;
    offer.item = makeConsumableItem(1005, LootItemKind::Medkit, 1, 150,
                                    "Field Medkit");
    offer.buy_price_credits = 150;
    offer.icon_key = "medkit";
    offer.description = "Compact trauma kit for field medical stabilization.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 6;
    offer.item = makeAttachmentItem(1006, AttachmentKind::Scope4x, 420,
                                    "4x MIL-DOT Scope");
    offer.buy_price_credits = 420;
    offer.icon_key = "scope_4x";
    offer.description = "Variable 4x precision optic for medium-range engagements.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 7;
    offer.item = makeAttachmentItem(1007, AttachmentKind::Suppressor, 380,
                                    "Tactical Suppressor");
    offer.buy_price_credits = 380;
    offer.icon_key = "suppressor";
    offer.description = "Muzzle suppressor reducing report and recoil.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 8;
    offer.item = makeAttachmentItem(1008, AttachmentKind::RedDotOptic, 260,
                                    "Red Dot Optic");
    offer.buy_price_credits = 260;
    offer.icon_key = "red_dot";
    offer.description = "Reflex red dot sight for rapid target acquisition.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 9;
    offer.item = makeAttachmentItem(1009, AttachmentKind::ExtendedMag, 240,
                                    "Extended Magazine");
    offer.buy_price_credits = 240;
    offer.icon_key = "ext_mag";
    offer.description = "Extended magazine adding 15 rounds of capacity.";
    catalog_.push_back(std::move(offer));
  }
  {
    TraderOffer offer{};
    offer.offer_id = 10;
    offer.item = makeAttachmentItem(1010, AttachmentKind::VerticalGrip, 210,
                                    "Vertical Foregrip");
    offer.buy_price_credits = 210;
    offer.icon_key = "vert_grip";
    offer.description = "Underbarrel foregrip reducing recoil and spread.";
    catalog_.push_back(std::move(offer));
  }
}

const TraderOffer* TraderService::findOffer(std::uint32_t offer_id) const noexcept {
  for (const TraderOffer& offer : catalog_) {
    if (offer.offer_id == offer_id) {
      return &offer;
    }
  }
  return nullptr;
}

std::uint32_t TraderService::appraiseSellPrice(const LootItem& item) const noexcept {
  const std::uint64_t raw =
      (static_cast<std::uint64_t>(item.value_credits) * kSellAppraisalPercent) / 100u;
  if (raw < kSellAppraisalMinCredits) {
    return static_cast<std::uint32_t>(kSellAppraisalMinCredits);
  }
  const std::uint64_t max_val = std::numeric_limits<std::uint32_t>::max();
  return static_cast<std::uint32_t>(std::min(raw, max_val));
}

bool TraderService::buyOffer(std::uint32_t offer_id,
                             PlayerInventory& inv,
                             std::uint32_t& credits_wallet,
                             std::string* out_msg) const {
  const TraderOffer* offer = findOffer(offer_id);
  if (offer == nullptr) {
    if (out_msg != nullptr) {
      *out_msg = "Offer not found";
    }
    return false;
  }
  if (credits_wallet < offer->buy_price_credits) {
    if (out_msg != nullptr) {
      *out_msg = "Insufficient credits";
    }
    return false;
  }
  if (!inv.pickupItem(offer->item)) {
    if (out_msg != nullptr) {
      *out_msg = "Unable to acquire item";
    }
    return false;
  }
  credits_wallet -= offer->buy_price_credits;
  if (out_msg != nullptr) {
    *out_msg = "Purchased " + offer->item.label;
  }
  return true;
}

bool TraderService::sellBackpackItem(std::size_t backpack_idx,
                                     PlayerInventory& inv,
                                     std::uint32_t& credits_wallet,
                                     std::uint32_t* out_earned) const {
  if (backpack_idx >= inv.backpack.size()) {
    return false;
  }
  const LootItem item = inv.backpack[backpack_idx];
  const std::uint32_t earned = appraiseSellPrice(item);
  credits_wallet = addCreditsClamped(credits_wallet, earned);
  inv.backpack.erase(inv.backpack.begin() + static_cast<std::ptrdiff_t>(backpack_idx));
  if (out_earned != nullptr) {
    *out_earned = earned;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Named Safe Zone Warehouses / Lockers
// ---------------------------------------------------------------------------

WarehouseLocker& WarehouseRegistry::getOrCreate(const std::string& warehouse_id,
                                                const std::string& display_name,
                                                std::size_t capacity_slots) {
  const auto it = lockers_.find(warehouse_id);
  if (it != lockers_.end()) {
    return it->second;
  }
  WarehouseLocker locker{};
  locker.warehouse_id = warehouse_id;
  locker.display_name = display_name;
  locker.capacity_slots = capacity_slots;
  auto [inserted_it, inserted] = lockers_.emplace(warehouse_id, std::move(locker));
  (void)inserted;
  return inserted_it->second;
}

const WarehouseLocker* WarehouseRegistry::find(const std::string& warehouse_id) const noexcept {
  const auto it = lockers_.find(warehouse_id);
  return it == lockers_.end() ? nullptr : &it->second;
}

WarehouseLocker* WarehouseRegistry::findMut(const std::string& warehouse_id) noexcept {
  const auto it = lockers_.find(warehouse_id);
  return it == lockers_.end() ? nullptr : &it->second;
}

bool WarehouseRegistry::depositFromBackpack(const std::string& warehouse_id,
                                            std::size_t backpack_idx,
                                            PlayerInventory& inv) {
  WarehouseLocker* locker = findMut(warehouse_id);
  if (locker == nullptr) {
    return false;
  }
  if (backpack_idx >= inv.backpack.size()) {
    return false;
  }
  if (locker->items.size() >= locker->capacity_slots) {
    return false;
  }
  locker->items.push_back(std::move(inv.backpack[backpack_idx]));
  inv.backpack.erase(inv.backpack.begin() + static_cast<std::ptrdiff_t>(backpack_idx));
  return true;
}

bool WarehouseRegistry::withdrawToBackpack(const std::string& warehouse_id,
                                           std::size_t locker_idx,
                                           PlayerInventory& inv) {
  WarehouseLocker* locker = findMut(warehouse_id);
  if (locker == nullptr) {
    return false;
  }
  if (locker_idx >= locker->items.size()) {
    return false;
  }
  inv.backpack.push_back(std::move(locker->items[locker_idx]));
  locker->items.erase(locker->items.begin() + static_cast<std::ptrdiff_t>(locker_idx));
  return true;
}

bool WarehouseRegistry::depositCredits(const std::string& warehouse_id,
                                       std::uint32_t amount,
                                       std::uint32_t& wallet) {
  WarehouseLocker* locker = findMut(warehouse_id);
  if (locker == nullptr) {
    return false;
  }
  if (wallet < amount) {
    return false;
  }
  const std::uint64_t max_val = std::numeric_limits<std::uint32_t>::max();
  if (static_cast<std::uint64_t>(locker->stored_credits) +
          static_cast<std::uint64_t>(amount) >
      max_val) {
    return false;
  }
  wallet -= amount;
  locker->stored_credits += amount;
  return true;
}

bool WarehouseRegistry::withdrawCredits(const std::string& warehouse_id,
                                        std::uint32_t amount,
                                        std::uint32_t& wallet) {
  WarehouseLocker* locker = findMut(warehouse_id);
  if (locker == nullptr) {
    return false;
  }
  if (locker->stored_credits < amount) {
    return false;
  }
  if (static_cast<std::uint64_t>(wallet) + static_cast<std::uint64_t>(amount) >
      static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
    return false;
  }
  locker->stored_credits -= amount;
  wallet += amount;
  return true;
}

// ---------------------------------------------------------------------------
// Searchable Multi-Item World Supply Crates
// ---------------------------------------------------------------------------

void WorldCrateRegistry::clear() {
  crates_.clear();
  next_crate_id_ = 1;
}

std::uint32_t WorldCrateRegistry::addCrate(std::string label,
                                           const Vec3& position,
                                           std::vector<LootItem> contents,
                                           double interact_radius_m) {
  WorldCrate crate{};
  crate.crate_id = next_crate_id_++;
  crate.label = std::move(label);
  crate.position = position;
  crate.interact_radius_m = interact_radius_m;
  crate.searched = false;
  crate.contents = std::move(contents);
  const std::uint32_t id = crate.crate_id;
  crates_.push_back(std::move(crate));
  return id;
}

std::uint32_t WorldCrateRegistry::findNearestUnsearched(const Vec3& pos,
                                                        double max_dist_m) const noexcept {
  if (max_dist_m < 0.0) {
    return 0;
  }
  std::uint32_t best_id = 0;
  double best_dist = std::numeric_limits<double>::infinity();
  for (const WorldCrate& crate : crates_) {
    if (crate.searched) {
      continue;
    }
    const double radius = std::min(max_dist_m, crate.interact_radius_m);
    if (radius < 0.0) {
      continue;
    }
    const double dist = distance(pos, crate.position);
    if (dist <= radius && dist < best_dist) {
      best_dist = dist;
      best_id = crate.crate_id;
    }
  }
  return best_id;
}

bool WorldCrateRegistry::searchAndLootNearest(const Vec3& player_pos,
                                              double max_dist_m,
                                              PlayerInventory& inv,
                                              std::vector<LootItem>* out_looted,
                                              std::string* out_crate_label) {
  if (max_dist_m < 0.0) {
    return false;
  }
  WorldCrate* best = nullptr;
  double best_dist = std::numeric_limits<double>::infinity();
  for (WorldCrate& crate : crates_) {
    if (crate.searched) {
      continue;
    }
    const double radius = std::min(max_dist_m, crate.interact_radius_m);
    if (radius < 0.0) {
      continue;
    }
    const double dist = distance(player_pos, crate.position);
    if (dist <= radius && dist < best_dist) {
      best_dist = dist;
      best = &crate;
    }
  }

  if (best == nullptr) {
    return false;
  }

  best->searched = true;
  for (const LootItem& item : best->contents) {
    if (inv.pickupItem(item)) {
      if (out_looted != nullptr) {
        out_looted->push_back(item);
      }
    }
  }
  best->contents.clear();

  if (out_crate_label != nullptr) {
    *out_crate_label = best->label;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Parcel Mail & Gear Insurance Delivery System
// ---------------------------------------------------------------------------

void ParcelMailBox::clear() {
  next_parcel_id_ = 1;
  parcels_.clear();
}

std::uint32_t ParcelMailBox::computePostage(std::size_t item_count) const noexcept {
  const std::uint64_t total =
      static_cast<std::uint64_t>(kBasePostageCredits) +
      static_cast<std::uint64_t>(kPerItemPostageCredits) *
          static_cast<std::uint64_t>(item_count);
  const std::uint64_t max_val = std::numeric_limits<std::uint32_t>::max();
  return static_cast<std::uint32_t>(std::min(total, max_val));
}

std::uint32_t ParcelMailBox::sendParcel(const std::string& sender,
                                        const std::string& recipient,
                                        std::string subject,
                                        std::vector<LootItem> items,
                                        std::uint32_t attached_credits,
                                        std::uint32_t cod_price_credits,
                                        std::uint32_t& sender_wallet,
                                        double now_s,
                                        double ttl_s,
                                        std::string* out_err) {
  if (sender.empty() || recipient.empty()) {
    if (out_err != nullptr) {
      *out_err = "Sender and recipient are required";
    }
    return 0;
  }

  const std::uint32_t postage = computePostage(items.size());
  const std::uint64_t upfront =
      static_cast<std::uint64_t>(postage) + static_cast<std::uint64_t>(attached_credits);
  if (upfront > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()) ||
      static_cast<std::uint64_t>(sender_wallet) < upfront) {
    if (out_err != nullptr) {
      *out_err = "Insufficient credits for postage and attached credits";
    }
    return 0;
  }

  sender_wallet -= static_cast<std::uint32_t>(upfront);

  MailParcel parcel{};
  parcel.parcel_id = next_parcel_id_++;
  parcel.kind = ParcelKind::PlayerMail;
  parcel.sender = sender;
  parcel.recipient = recipient;
  parcel.subject = std::move(subject);
  parcel.items = std::move(items);
  parcel.attached_credits = attached_credits;
  parcel.cod_price_credits = cod_price_credits;
  parcel.sent_time_s = now_s;
  parcel.expires_at_s = now_s + ttl_s;
  parcel.claimed = false;
  parcel.returned_to_sender = false;

  const std::uint32_t id = parcel.parcel_id;
  parcels_.push_back(std::move(parcel));
  return id;
}

std::uint32_t ParcelMailBox::enqueueSystemParcel(ParcelKind kind,
                                                 std::string sender,
                                                 std::string recipient,
                                                 std::string subject,
                                                 std::vector<LootItem> items,
                                                 std::uint32_t attached_credits,
                                                 double now_s,
                                                 double ttl_s) {
  MailParcel parcel{};
  parcel.parcel_id = next_parcel_id_++;
  parcel.kind = kind;
  parcel.sender = std::move(sender);
  parcel.recipient = std::move(recipient);
  parcel.subject = std::move(subject);
  parcel.items = std::move(items);
  parcel.attached_credits = attached_credits;
  parcel.cod_price_credits = 0;
  parcel.sent_time_s = now_s;
  parcel.expires_at_s = now_s + ttl_s;
  parcel.claimed = false;
  parcel.returned_to_sender = false;

  const std::uint32_t id = parcel.parcel_id;
  parcels_.push_back(std::move(parcel));
  return id;
}

bool ParcelMailBox::claimParcel(std::uint32_t parcel_id,
                                const std::string& recipient,
                                PlayerInventory& inv,
                                std::uint32_t& recipient_wallet,
                                std::string* out_err) {
  std::size_t target_idx = parcels_.size();
  for (std::size_t i = 0; i < parcels_.size(); ++i) {
    if (parcels_[i].parcel_id == parcel_id) {
      target_idx = i;
      break;
    }
  }

  if (target_idx == parcels_.size()) {
    if (out_err != nullptr) {
      *out_err = "Parcel not found";
    }
    return false;
  }

  {
    const MailParcel& parcel = parcels_[target_idx];
    if (parcel.claimed) {
      if (out_err != nullptr) {
        *out_err = "Parcel already claimed";
      }
      return false;
    }
    if (parcel.recipient != recipient) {
      if (out_err != nullptr) {
        *out_err = "Recipient mismatch";
      }
      return false;
    }
    if (parcel.cod_price_credits > 0 && recipient_wallet < parcel.cod_price_credits) {
      if (out_err != nullptr) {
        *out_err = "Insufficient credits for COD payment";
      }
      return false;
    }
  }

  MailParcel& parcel = parcels_[target_idx];
  const std::uint32_t cod_amount = parcel.cod_price_credits;
  const std::string original_sender = parcel.sender;
  const double ref_time_s = parcel.expires_at_s;

  if (cod_amount > 0) {
    recipient_wallet -= cod_amount;
    parcel.cod_price_credits = 0;
    enqueueSystemParcel(ParcelKind::TraderDelivery,
                        "COD ESCROW",
                        original_sender,
                        "COD Payout",
                        {},
                        cod_amount,
                        ref_time_s,
                        7200.0);
  }

  // Re-fetch after possible vector reallocation inside enqueueSystemParcel.
  MailParcel& claimed_parcel = parcels_[target_idx];
  for (const LootItem& item : claimed_parcel.items) {
    inv.pickupItem(item);
  }
  recipient_wallet = addCreditsClamped(recipient_wallet, claimed_parcel.attached_credits);
  claimed_parcel.claimed = true;
  return true;
}

std::size_t ParcelMailBox::processExpirations(double now_s) {
  std::size_t returned_count = 0;
  for (MailParcel& parcel : parcels_) {
    if (parcel.kind != ParcelKind::PlayerMail) {
      continue;
    }
    if (parcel.claimed || parcel.returned_to_sender) {
      continue;
    }
    if (now_s < parcel.expires_at_s) {
      continue;
    }
    parcel.returned_to_sender = true;
    parcel.cod_price_credits = 0;
    parcel.recipient = parcel.sender;
    parcel.sender = "POSTAL RETURN";
    parcel.expires_at_s = now_s + 7200.0;
    ++returned_count;
  }
  return returned_count;
}

std::vector<MailParcel> ParcelMailBox::inboxFor(const std::string& recipient) const {
  std::vector<MailParcel> out;
  for (const MailParcel& parcel : parcels_) {
    if (parcel.recipient == recipient) {
      out.push_back(parcel);
    }
  }
  return out;
}

std::size_t ParcelMailBox::unclaimedCountFor(const std::string& recipient) const noexcept {
  std::size_t count = 0;
  for (const MailParcel& parcel : parcels_) {
    if (parcel.recipient == recipient && !parcel.claimed) {
      ++count;
    }
  }
  return count;
}

std::vector<std::uint8_t> ParcelMailBox::serializeBinary() const {
  ByteWriter writer;
  writer.writeU32(kMailBinaryMagic);
  writer.writeU32(kMailBinaryVersion);
  writer.writeU32(next_parcel_id_);
  writer.writeU32(static_cast<std::uint32_t>(parcels_.size()));

  for (const MailParcel& parcel : parcels_) {
    writer.writeU32(parcel.parcel_id);
    writer.writeU8(static_cast<std::uint8_t>(parcel.kind));
    writer.writeString(parcel.sender);
    writer.writeString(parcel.recipient);
    writer.writeString(parcel.subject);
    writer.writeU32(static_cast<std::uint32_t>(parcel.items.size()));
    for (const LootItem& item : parcel.items) {
      writer.writeU32(item.item_id);
      writer.writeU8(static_cast<std::uint8_t>(item.kind));
      writer.writeU16(item.subtype);
      writer.writeU16(item.quantity);
      writer.writeU32(item.value_credits);
      writer.writeString(item.label);
    }
    writer.writeU32(parcel.attached_credits);
    writer.writeU32(parcel.cod_price_credits);
    writer.writeF64(parcel.sent_time_s);
    writer.writeF64(parcel.expires_at_s);
    writer.writeBool(parcel.claimed);
    writer.writeBool(parcel.returned_to_sender);
  }

  return writer.take();
}

bool ParcelMailBox::deserializeBinary(const std::vector<std::uint8_t>& bytes) {
  ByteReader reader(bytes);

  std::uint32_t magic = 0;
  std::uint32_t version = 0;
  std::uint32_t next_id = 0;
  std::uint32_t parcel_count = 0;

  if (!reader.readU32(magic) || magic != kMailBinaryMagic) {
    return false;
  }
  if (!reader.readU32(version) || version != kMailBinaryVersion) {
    return false;
  }
  if (!reader.readU32(next_id) || next_id == 0u) {
    return false;
  }
  if (!reader.readU32(parcel_count)) {
    return false;
  }
  if (static_cast<std::size_t>(parcel_count) > reader.remaining() / kMinParcelBytes) {
    return false;
  }

  std::vector<MailParcel> parsed;
  parsed.reserve(parcel_count);

  for (std::uint32_t p = 0; p < parcel_count; ++p) {
    MailParcel parcel{};
    if (!reader.readU32(parcel.parcel_id)) {
      return false;
    }
    std::uint8_t kind_raw = 0;
    if (!reader.readU8(kind_raw) || !isValidParcelKind(kind_raw)) {
      return false;
    }
    parcel.kind = static_cast<ParcelKind>(kind_raw);

    if (!reader.readString(parcel.sender) ||
        !reader.readString(parcel.recipient) ||
        !reader.readString(parcel.subject)) {
      return false;
    }

    std::uint32_t item_count = 0;
    if (!reader.readU32(item_count)) {
      return false;
    }
    if (static_cast<std::size_t>(item_count) > reader.remaining() / kMinLootItemBytes) {
      return false;
    }
    parcel.items.reserve(item_count);

    for (std::uint32_t i = 0; i < item_count; ++i) {
      LootItem item{};
      if (!reader.readU32(item.item_id)) {
        return false;
      }
      std::uint8_t loot_kind_raw = 0;
      if (!reader.readU8(loot_kind_raw) || !isValidLootKind(loot_kind_raw)) {
        return false;
      }
      item.kind = static_cast<LootItemKind>(loot_kind_raw);
      if (!reader.readU16(item.subtype) ||
          !reader.readU16(item.quantity) ||
          !reader.readU32(item.value_credits) ||
          !reader.readString(item.label)) {
        return false;
      }
      parcel.items.push_back(std::move(item));
    }

    if (!reader.readU32(parcel.attached_credits) ||
        !reader.readU32(parcel.cod_price_credits) ||
        !reader.readF64(parcel.sent_time_s) ||
        !reader.readF64(parcel.expires_at_s) ||
        !reader.readBool(parcel.claimed) ||
        !reader.readBool(parcel.returned_to_sender)) {
      return false;
    }

    parsed.push_back(std::move(parcel));
  }

  if (!reader.ok() || !reader.atEnd()) {
    return false;
  }

  next_parcel_id_ = next_id;
  parcels_ = std::move(parsed);
  return true;
}

// ---------------------------------------------------------------------------
// Weapon Cleaning, Bench Repair & Gunsmith Modification
// ---------------------------------------------------------------------------

std::uint32_t GunsmithService::estimateFullRepairCost(double condition) const noexcept {
  if (condition >= 0.999) {
    return 0u;
  }
  const double missing = std::clamp(1.0 - condition, 0.0, 1.0);
  const long long rounded = std::llround(missing * kFullRepairMaxCost);
  const long long clamped =
      std::max<long long>(static_cast<long long>(kFullRepairMinCost),
                          std::min<long long>(static_cast<long long>(kFullRepairMaxCost),
                                              rounded));
  return static_cast<std::uint32_t>(clamped);
}

MaintenanceResult GunsmithService::fieldCleanWeapon(weapons::WeaponState& weapon,
                                                    std::uint32_t& wallet) const {
  MaintenanceResult res{};
  res.condition_before = weapon.condition;

  if (weapon.condition >= kFieldCleanMaxCondition &&
      weapon.phase != weapons::WeaponPhase::Jammed) {
    res.ok = false;
    res.cost_credits = 0;
    res.condition_after = weapon.condition;
    res.message = "Weapon already clean for field kit";
    return res;
  }

  const std::uint32_t cost = fieldCleanCost();
  if (wallet < cost) {
    res.ok = false;
    res.cost_credits = 0;
    res.condition_after = weapon.condition;
    res.message = "Insufficient credits for field cleaning";
    return res;
  }

  wallet -= cost;
  const double raised = std::min(kFieldCleanMaxCondition, weapon.condition + kFieldCleanGain);
  weapon.condition = std::max(weapon.condition, raised);
  if (weapon.phase == weapons::WeaponPhase::Jammed) {
    weapon.phase = weapons::WeaponPhase::Ready;
    weapon.phase_timer_s = 0.0;
  }

  res.ok = true;
  res.cost_credits = cost;
  res.condition_after = weapon.condition;
  res.message = "Field cleaned weapon";
  return res;
}

MaintenanceResult GunsmithService::fullRepairAtBench(weapons::WeaponState& weapon,
                                                     bool in_safe_zone,
                                                     std::uint32_t& wallet) const {
  MaintenanceResult res{};
  res.condition_before = weapon.condition;

  if (!in_safe_zone) {
    res.ok = false;
    res.cost_credits = 0;
    res.condition_after = weapon.condition;
    res.message = "Bench repair requires Safe Zone";
    return res;
  }

  const std::uint32_t cost = estimateFullRepairCost(weapon.condition);
  if (wallet < cost) {
    res.ok = false;
    res.cost_credits = 0;
    res.condition_after = weapon.condition;
    res.message = "Insufficient credits for bench repair";
    return res;
  }

  wallet -= cost;
  const bool was_jammed = (weapon.phase == weapons::WeaponPhase::Jammed);
  weapon.condition = 1.0;
  if (was_jammed) {
    weapon.phase = weapons::WeaponPhase::Ready;
    weapon.phase_timer_s = 0.0;
  }

  res.ok = true;
  res.cost_credits = cost;
  res.condition_after = weapon.condition;
  res.message = "Weapon fully repaired at bench";
  return res;
}

bool GunsmithService::setAttachmentInstalled(PlayerInventory& inv,
                                             AttachmentKind kind,
                                             bool installed) const {
  if (kind == AttachmentKind::None) {
    return false;
  }
  if (installed) {
    const bool present =
        std::find(inv.primary_attachments.begin(), inv.primary_attachments.end(), kind) !=
        inv.primary_attachments.end();
    if (!present) {
      inv.primary_attachments.push_back(kind);
    }
    return true;
  }
  inv.primary_attachments.erase(
      std::remove(inv.primary_attachments.begin(), inv.primary_attachments.end(), kind),
      inv.primary_attachments.end());
  return true;
}

bool GunsmithService::selectOptic(PlayerInventory& inv, AttachmentKind optic) const {
  if (optic != AttachmentKind::None &&
      optic != AttachmentKind::RedDotOptic &&
      optic != AttachmentKind::Scope4x) {
    return false;
  }
  inv.primary_attachments.erase(
      std::remove_if(inv.primary_attachments.begin(),
                     inv.primary_attachments.end(),
                     [](AttachmentKind k) {
                       return k == AttachmentKind::RedDotOptic ||
                              k == AttachmentKind::Scope4x;
                     }),
      inv.primary_attachments.end());
  if (optic != AttachmentKind::None) {
    inv.primary_attachments.push_back(optic);
  }
  return true;
}

}  // namespace shooter::gameplay
