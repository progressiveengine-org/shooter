// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "weapons/weapon_core.hpp"

namespace shooter::gameplay {

// ---------------------------------------------------------------------------
// 3D Gunsmith Inspect Workbench (360-Degree Orbit + Live Hardpoint Swaps)
// ---------------------------------------------------------------------------

struct GunsmithStatBars {
  double damage_norm = 0.5;     // [0..1]
  double rpm_norm = 0.5;        // [0..1]
  double accuracy_norm = 0.5;   // [0..1]
  double control_norm = 0.5;    // [0..1]
  double stealth_norm = 0.2;    // [0..1]
  std::uint16_t mag_capacity = 30;
};

struct GunsmithInspectState {
  bool active = false;
  double orbit_yaw_rad = 0.45;
  double orbit_pitch_rad = 0.12;
  double zoom = 1.0;  // [0.7 .. 1.6]
  int selected_slot = 0;  // 0=MUZZLE, 1=OPTIC, 2=UNDERBARREL, 3=MAG, 4=LASER

  void resetView() noexcept {
    orbit_yaw_rad = 0.45;
    orbit_pitch_rad = 0.12;
    zoom = 1.0;
  }
  void dragRotate(double dx_rad, double dy_rad) noexcept;
};

/** Evaluates normalized [0..1] stat bars for live Gunsmith UI comparison. */
[[nodiscard]] GunsmithStatBars evaluateGunsmithStats(
    const weapons::WeaponSpec& base_spec,
    const std::vector<AttachmentKind>& attachments) noexcept;

/** Toggles or cycles a hardpoint slot cleanly on `attachments` (0=Suppressor, 1=Optic cycle, 2=Grip, 3=ExtMag, 4=Laser). */
std::string cycleGunsmithHardpoint(int hardpoint_slot,
                                   std::vector<AttachmentKind>& attachments);

// ---------------------------------------------------------------------------
// In-Game Scenario Map Editor (Compatible with ModPack / JSON Persistence)
// ---------------------------------------------------------------------------

enum class ScenarioPropKind : std::uint8_t {
  ExplosiveBarrel = 0,
  VaultFence = 1,
  SupplyCrate = 2,
  GroundWeapon = 3,
  HazardPocket = 4,
  BotSpawn = 5,
  SafeZoneAnchor = 6,
  InteractiveDoor = 7,
  SecurityCamera = 8,
  AutoTurret = 9,
  AirdropPad = 10,
  TacticalWindow = 11,
  Ladder = 12,
  Zipline = 13,
  MobLair = 14,
  MobPhantom = 15,
  MobKineticPsy = 16,
  MobHeavyBoss = 17,
  // Step 17: biome & Deep Rift Chasm authoring brushes.
  BiomeAnchor = 18,
  EmpTransformer = 19,
  ArcanePortal = 20,
  RiftBossLair = 21,
  // Step 18: natural forest wildlife authoring brushes.
  WildlifePreyZone = 22,
  WildlifePredatorDen = 23,
};

struct CustomGlbBuildingSummary {
  bool loaded = false;
  std::string filename;
  std::size_t floor_count = 0;
  std::size_t triangle_count = 0;
  Vec3 spawn_pos{};
  Vec3 rooftop_pos{};
};

struct PlacedScenarioObject {
  std::uint32_t object_id = 0;
  ScenarioPropKind kind = ScenarioPropKind::ExplosiveBarrel;
  Vec3 position{};
  double yaw_rad = 0.0;
  std::uint16_t subtype = 0;  // e.g. weapon_id or HazardKind
  std::string label;
};

[[nodiscard]] const char* scenarioPropKindName(ScenarioPropKind kind) noexcept;

class ScenarioMapEditor {
 public:
  void clear();

  void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
  [[nodiscard]] bool isEnabled() const noexcept { return enabled_; }

  void setBrush(ScenarioPropKind kind) noexcept { active_brush_ = kind; }
  void cycleBrush() noexcept;
  [[nodiscard]] ScenarioPropKind activeBrush() const noexcept { return active_brush_; }

  /** Places an object snapped cleanly onto `world_pos` with `yaw_rad`. */
  PlacedScenarioObject placeAt(ScenarioPropKind kind,
                               const Vec3& world_pos,
                               double yaw_rad = 0.0,
                               std::uint16_t subtype = 0,
                               std::string label = "");

  bool undoLast(PlacedScenarioObject* out_removed = nullptr);

  [[nodiscard]] const std::vector<PlacedScenarioObject>& objects() const noexcept {
    return objects_;
  }
  [[nodiscard]] std::size_t objectCount() const noexcept { return objects_.size(); }

  /** Serializes all placed scenario objects to clean deterministic JSON. */
  [[nodiscard]] std::string toJson(const std::string& map_name = "custom_scenario") const;

  /** Parses JSON produced by `toJson`, replacing `objects_` on success. */
  bool fromJson(const std::string& json_text, std::string* why = nullptr);

  /** Exports a compact single-line JSON share payload suitable for clipboard/localStorage. */
  [[nodiscard]] std::string exportCompactJson(const std::string& map_name = "custom_scenario") const;

  /**
   * Imports a scenario JSON string (either pretty or compact) and optionally reports
   * how many objects were loaded.
   */
  bool importScenarioJson(const std::string& json_text,
                          std::size_t* out_loaded_count = nullptr,
                          std::string* why = nullptr);

 private:
  bool enabled_ = false;
  ScenarioPropKind active_brush_ = ScenarioPropKind::ExplosiveBarrel;
  std::uint32_t next_id_ = 1;
  std::vector<PlacedScenarioObject> objects_;
};

}  // namespace shooter::gameplay
