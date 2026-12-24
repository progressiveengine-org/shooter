// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/shooter_types.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "spatial/bvh3d.hpp"

namespace shooter::gameplay {

enum class CoverApertureType : std::uint8_t {
  None = 0,
  LowCover = 1,
  WindowSill = 2,
  CornerLeft = 3,
  CornerRight = 4,
  NarrowSlit = 5,
};

[[nodiscard]] const char* coverApertureTypeName(CoverApertureType type) noexcept;

/**
 * Physical weapon barrel/chassis length in meters governing close-wall weapon
 * collision tuck in tight doorways and window frames (compact CQB guns shine!).
 */
[[nodiscard]] double weaponBarrelLengthMeters(std::uint16_t weapon_id) noexcept;

/**
 * Fortified tactical concrete window frame prop with solid lower sill, left/right
 * doorway-style jamb pillars, top lintel header, and an optional breakable glass pane.
 */
struct TacticalWindowProp {
  std::uint32_t prop_id = 0;
  Vec3 center{};           // Base floor center of the window wall
  double yaw_rad = 0.0;    // Orientation around +Y (0 = normal faces +Z / -Z)
  double width_m = 2.6;    // Total wall width
  double aperture_width_m = 1.25;
  double sill_height_m = 1.05;
  double aperture_height_m = 1.05;
  double wall_height_m = 2.65;
  double thickness_m = 0.24;
  bool has_glass = true;
  bool glass_broken = false;
  std::uint32_t linked_glass_id = 0;
};

/**
 * Appends solid concrete sill, side jambs, and top lintel triangles of `win` into
 * `out` while leaving the central window opening physically open for bullets & sightlines.
 */
void appendTacticalWindowTriangles(std::vector<spatial::Triangle>& out,
                                   const TacticalWindowProp& win,
                                   EntityId object_id = 9400);

struct CoverApertureCombatState {
  CoverApertureType cover_type = CoverApertureType::None;
  bool in_cover = false;
  bool auto_peeking = false;       // true when ADS triggers automatic sill/corner peek
  double peek_alpha = 0.0;         // smoothed [0..1]
  Vec3 peek_eye_offset{};          // world-space camera/hitbox offset during auto-peek
  double peek_lean_roll_rad = 0.0;
  bool cover_braced = false;       // auto-stabilized on window sill or corner jamb
  double recoil_mult = 1.0;        // 0.40 when cover-braced (-60% recoil)
  double sway_mult = 1.0;          // 0.35 when cover-braced (-65% sway)
  bool blind_fire_active = false;  // extends weapon over cover/corner with head sheltered
  double blind_fire_side = 0.0;    // -1 left, 0 over sill, +1 right
  Vec3 blind_fire_muzzle_offset{};
  double blind_fire_spread_mult = 1.0;  // 2.6x spread while blind-firing
  bool bore_blocked = false;       // sight clear but barrel hits sill/jamb
  Vec3 bore_block_point{};
  double weapon_tuck_alpha = 0.0;  // [0..1] close-wall barrel pullback
  double cover_stealth_bonus = 0.0;  // [0..0.72] reduced AI detection behind cover
  Vec3 cover_hit_point{};
  Vec3 brace_point{};
  double sill_height_m = 0.0;
  double aperture_top_m = 0.0;
  double recommended_lean = 0.0;   // -1 left, 0 over, +1 right
  std::string cover_badge;
  std::string cover_prompt;
};

/**
 * Tactical Cover & Window Aperture Combat Controller layered over `Bvh3D`.
 *
 * Implements:
 * - Automatic cover & window-sill detection (`LowCover`, `WindowSill`, `CornerLeft`,
 *   `CornerRight`, `NarrowSlit`) compatible with any `.glb` or procedural arena
 * - Context Auto-Peek on ADS (smoothly raises over sill or shifts around corner
 *   and auto-stabilizes recoil/sway; drops cleanly back into cover on release)
 * - Height-over-Bore clearance check (`bore_blocked` marker + `weapon_tuck_alpha`)
 * - Head-sheltered Blind-Fire over sills and around corners (`Alt + LMB`)
 */
class CoverApertureController {
 public:
  void reset();

  /**
   * Spawns fortified tactical window frames with sills, jambs, lintels, and
   * breakable glass panes across the arena and appends their geometry to `out_tris`.
   */
  void spawnDefaultTacticalWindows(const Vec3& spawn_pos,
                                   const std::vector<double>& floor_ys,
                                   std::vector<spatial::Triangle>& out_tris,
                                   WorldCombatDirector* director = nullptr);

  std::uint32_t addTacticalWindow(const TacticalWindowProp& win,
                                  std::vector<spatial::Triangle>* out_tris = nullptr,
                                  WorldCombatDirector* director = nullptr);

  /** Synchronizes window `glass_broken` flags from `WorldCombatDirector::glassPanels()`. */
  void syncWindowGlassState(const WorldCombatDirector& director) noexcept;

  /**
   * Advances cover detection, ADS context auto-peek, automatic cover bracing,
   * blind-fire offsets, Height-over-Bore clearance, and close-wall weapon tuck.
   */
  void step(double dt_s,
            const CharacterProxyState& ch,
            const Vec3& base_eye_pos,
            const Vec3& aim_dir,
            std::uint16_t weapon_id,
            bool ads_held,
            bool blind_fire_held,
            const spatial::Bvh3D& bvh) noexcept;

  /** Computes the physical muzzle world origin (shifted over cover / around corner when blind-firing). */
  [[nodiscard]] Vec3 effectiveMuzzleOrigin(const Vec3& active_eye_pos,
                                           const Vec3& aim_dir,
                                           const Vec3& right_dir) const noexcept;

  [[nodiscard]] const CoverApertureCombatState& state() const noexcept { return state_; }
  [[nodiscard]] const std::vector<TacticalWindowProp>& windows() const noexcept {
    return windows_;
  }

 private:
  CoverApertureCombatState state_{};
  std::uint32_t next_window_id_ = 1;
  std::vector<TacticalWindowProp> windows_;
};

/**
 * Lightweight standalone cover-peek query used by `TacticalCombatBrain` and `ALPHA-2`
 * so AI combatants detect corners/window sills and physically lean out to fire.
 */
struct AiCoverPeekSuggestion {
  bool has_cover = false;
  CoverApertureType type = CoverApertureType::None;
  double lean_direction = 0.0;  // -1 left, 0 over, +1 right
  Vec3 peek_offset{};
};

[[nodiscard]] AiCoverPeekSuggestion evaluateAiCoverPeek(
    const Vec3& agent_pos,
    double yaw_rad,
    Stance stance,
    const spatial::Bvh3D& bvh) noexcept;

}  // namespace shooter::gameplay
