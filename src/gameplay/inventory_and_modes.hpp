// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::gameplay {

enum class AttachmentKind : std::uint8_t {
  None = 0,
  Suppressor = 1,
  RedDotOptic = 2,
  Scope4x = 3,
  ExtendedMag = 4,
  VerticalGrip = 5,
  LaserSight = 6,
};

struct WeaponLoadoutModifiers {
  bool suppressed = false;
  bool has_laser_sight = false;
  double sound_range_scale = 1.0;
  double recoil_scale = 1.0;
  double spread_scale = 1.0;
  double ads_fov_scale = 0.65;
  std::uint16_t bonus_mag_capacity = 0;
};

/** Applies installed attachments cleanly onto a base `WeaponSpec` copy. */
[[nodiscard]] weapons::WeaponSpec applyAttachments(const weapons::WeaponSpec& base,
                                                   const std::vector<AttachmentKind>& attachments,
                                                   WeaponLoadoutModifiers* out_mods = nullptr) noexcept;

enum class LootItemKind : std::uint8_t {
  AmmoBox = 0,
  ArmorPlate = 1,
  Medkit = 2,
  Attachment = 3,
  ValuableIntel = 4,
};

struct LootItem {
  std::uint32_t item_id = 0;
  LootItemKind kind = LootItemKind::AmmoBox;
  std::uint16_t subtype = 0;  // caliber_id for AmmoBox, AttachmentKind for Attachment
  std::uint16_t quantity = 1;
  std::uint32_t value_credits = 100;
  std::string label;
};

struct WorldLootDrop {
  std::uint32_t drop_id = 0;
  Vec3 position{};
  LootItem item{};
  bool picked_up = false;
};

struct PlayerInventory {
  std::unordered_map<std::uint16_t, std::uint16_t> ammo_by_caliber;
  std::vector<AttachmentKind> primary_attachments;
  std::uint8_t armor_plates = 2;
  std::uint8_t medkits = 1;
  std::uint32_t extracted_credits = 0;
  std::vector<LootItem> backpack;

  // Active timed consumables.
  bool using_plate = false;
  double plate_timer_s = 0.0;
  bool using_medkit = false;
  double medkit_timer_s = 0.0;

  void grantDefaultKit();
  bool startInsertArmorPlate(const CharacterProxyState& ch);
  bool startUseMedkit(const CharacterProxyState& ch);
  void stepConsumables(CharacterProxyState& ch, double dt_s);
  bool pickupItem(const LootItem& item);
  [[nodiscard]] std::uint32_t backpackValue() const noexcept;
};

class WorldLootRegistry {
 public:
  std::uint32_t spawnDrop(const Vec3& pos, LootItem item);
  bool tryPickupNearest(const Vec3& player_pos,
                        double pickup_radius_m,
                        PlayerInventory& inv,
                        LootItem* out_picked = nullptr);
  [[nodiscard]] const std::vector<WorldLootDrop>& drops() const noexcept { return drops_; }

 private:
  std::uint32_t next_drop_id_ = 1;
  std::vector<WorldLootDrop> drops_;
};

// ---------------------------------------------------------------------------
// Game Modes: Domination (Capture Points) & Extraction Raid
// ---------------------------------------------------------------------------

enum class GameModeKind : std::uint8_t {
  Domination = 0,
  Extraction = 1,
};

struct CaptureZone {
  std::uint32_t id = 0;
  std::string label;
  Vec3 position{};
  double radius_m = 6.0;
  /** Progress in [-1.0 (Team 1 owned), +1.0 (Team 0 owned)]. */
  double progress = 0.0;
  std::int8_t owner_team = -1;  // -1 neutral, 0 team 0, 1 team 1
  bool contested = false;
};

struct ExtractionZone {
  std::uint32_t id = 0;
  std::string label;
  Vec3 position{};
  double radius_m = 5.0;
  double hold_required_s = 5.0;
  std::unordered_map<EntityId, double> player_progress_s;
};

struct ExtractionReceipt {
  EntityId player_id = kInvalidEntityId;
  std::uint32_t credits_extracted = 0;
  std::size_t items_extracted = 0;
};

class GameModeController {
 public:
  void initDomination(double score_limit = 100.0);
  void initExtraction();

  void addCaptureZone(std::string label, const Vec3& pos, double radius_m = 6.0);
  void addExtractionZone(std::string label, const Vec3& pos, double radius_m = 5.0, double hold_s = 5.0);

  void stepDomination(const std::vector<CharacterProxyState>& characters, double dt_s);
  void stepExtraction(const std::vector<CharacterProxyState>& characters,
                      std::unordered_map<EntityId, PlayerInventory>& inventories,
                      double dt_s,
                      std::vector<ExtractionReceipt>& out_receipts);

  [[nodiscard]] GameModeKind mode() const noexcept { return mode_; }
  [[nodiscard]] double teamScore(int team) const noexcept { return team == 0 ? team0_score_ : team1_score_; }
  [[nodiscard]] std::int8_t winnerTeam() const noexcept { return winner_team_; }
  [[nodiscard]] const std::vector<CaptureZone>& captureZones() const noexcept { return capture_zones_; }
  [[nodiscard]] const std::vector<ExtractionZone>& extractionZones() const noexcept { return extraction_zones_; }

 private:
  GameModeKind mode_ = GameModeKind::Domination;
  double score_limit_ = 100.0;
  double team0_score_ = 0.0;
  double team1_score_ = 0.0;
  std::int8_t winner_team_ = -1;
  std::uint32_t next_zone_id_ = 1;
  std::vector<CaptureZone> capture_zones_;
  std::vector<ExtractionZone> extraction_zones_;
};

}  // namespace shooter::gameplay
