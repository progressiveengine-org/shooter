// SPDX-License-Identifier: AGPL-3.0-only
#include "render/combat_hud.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/native/canvas_native.h"
#ifndef __EMSCRIPTEN__
#include <chrono>
#include <filesystem>
#include <thread>
#include "platform/native/native.h"
#endif
#endif

namespace shooter::render {

namespace {

constexpr std::size_t kMaxKillFeedEntries = 5u;
constexpr double kDamageIndicatorLifetimeS = 1.1;
constexpr double kKillFeedLifetimeS = 6.0;

// Step 17 biome / season HUD metrics. The pill docks flush under the top-right
// radar, directly below its telemetry footer (`16 + 136 + 8 + 18`), and reports
// its own occupied band through `biomeHudPillReserve()` so the Step-13 objective
// cluster beneath it can slide clear.
constexpr double kBiomePillHeight = 62.0;
constexpr double kBiomeRiftStripHeight = 22.0;
constexpr double kBiomeStackGap = 6.0;

// Step 18 wildlife / hunting HUD metrics. The compact wind & hunting strip docks
// flush under the Step-17 biome pill in the same right-hand column and reports
// its own band through `wildlifeHudPillReserve()`. Every live summary (hunting
// bag, ghillie badge) appends one extra hunter row.
constexpr double kWildlifeStripHeight = 58.0;
constexpr double kWildlifeStripGap = 6.0;
constexpr double kWildlifeBagRowHeight = 14.0;

/**
 * Step 17: true when the compact rift warning strip hangs off the biome pill. A
 * live mob telegraph banner outranks it, exactly like every other contextual
 * alert in the Step-16 combat stack.
 */
bool biomeRiftStripShownImpl(const CombatHudState& s) noexcept {
  if (!s.biome_hud_active) {
    return false;
  }
  if (s.biome_in_rift_chasm) {
    return true;
  }
  return !s.biome_warning_banner.empty() && s.mob_warning_banner.empty();
}

/**
 * Step 18: number of extra hunter rows the strip needs below its main body. The
 * hunting bag summary and the ghillie stealth badge each own a row so neither
 * string is ever squeezed, and `wildlifeHudPillReserve` and the painter share this
 * predicate so the reserved band always matches the pixels actually drawn.
 */
int wildlifeHunterRowCountImpl(const CombatHudState& s) noexcept {
  int rows = 0;
  if (s.hunting_trophies_carried > 0u) {
    ++rows;
  }
  if (s.ghillie_buff_s > 0.0) {
    ++rows;
  }
  return rows;
}

#if SH_HAS_PROGRESSIVE_ENGINE

constexpr double kBiomePillTopY = 184.0;
// Matches the 136 px radar well, so the pill reads as its second row.
constexpr double kBiomePillWidth = 136.0;
// Largest squad the HUD will ever advertise for a biome region.
constexpr int kBiomeMaxSquadSize = 8;
// Top edge of the Step-13 contract / killhouse cluster before Step 17 moved it.
constexpr double kBiomeContractDockY = 186.0;

/**
 * Width of the Step-11/12 right-side workbench and scenario-editor column. Both
 * the Step-13 objective cluster and the Step-17 biome pill slide exactly this far
 * left whenever one of those panels is open, so they always share a free lane.
 */
constexpr double kRightPanelReserve = 318.0;

/** Step 17: resolved pixel rect of the biome pill. */
struct BiomePillDock {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;
};

/**
 * Step 17: the pill docks in the right column immediately under the radar and its
 * telemetry footer, sliding left by `kRightPanelReserve` whenever the 3D workbench
 * or the scenario editor owns that column.
 */
BiomePillDock resolveBiomePillDock(const CombatHudState& s, int view_w) noexcept {
  const double fw = static_cast<double>(std::max(0, view_w));
  const double pw = std::min(kBiomePillWidth, std::max(1.0, fw - 24.0));
  const double right_reserve =
      (s.gunsmith_inspect_open || s.map_editor_open) ? kRightPanelReserve : 0.0;
  return BiomePillDock{std::max(8.0, fw - pw - 16.0 - right_reserve),
                       kBiomePillTopY, pw, kBiomePillHeight};
}

constexpr double kPi = 3.14159265358979323846;
constexpr double kDefaultHitMarkerDurationS = 0.22;

/** Step 18: resolved pixel rect of the compact wind & hunting strip. */
struct WildlifeStripDock {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;
};

// The hunting strip is a little wider than the 136 px radar well so the
// `BAG X.Xkg | N TROPHIES | XXXcr` summary fits on one line, while staying
// right-aligned with the radar and the Step-17 biome pill above it.
constexpr double kWildlifeStripWidth = 168.0;

/**
 * Step 18: the strip docks in the right column immediately beneath the Step-17
 * biome pill (and beneath its rift warning strip when that hangs off the pill),
 * matching the radar / biome width so the column reads as one instrument stack.
 */
WildlifeStripDock resolveWildlifeStripDock(const CombatHudState& s, int view_w) noexcept {
  const double fw = static_cast<double>(std::max(0, view_w));
  const double pw = std::min(kWildlifeStripWidth, std::max(1.0, fw - 24.0));
  const double right_reserve =
      (s.gunsmith_inspect_open || s.map_editor_open) ? kRightPanelReserve : 0.0;
  const double ph =
      kWildlifeStripHeight + kWildlifeBagRowHeight *
                                  static_cast<double>(wildlifeHunterRowCountImpl(s));
  return WildlifeStripDock{std::max(8.0, fw - pw - 16.0 - right_reserve),
                          kBiomePillTopY + biomeHudPillReserve(s), pw, ph};
}

int clampInt(int v, int lo, int hi) noexcept {
  return std::max(lo, std::min(hi, v));
}

std::string rgbaCss(int r, int g, int b, double a) {
  const double clamped_a = std::clamp(a, 0.0, 1.0);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "rgba(%d, %d, %d, %.3f)",
                clampInt(r, 0, 255), clampInt(g, 0, 255), clampInt(b, 0, 255),
                clamped_a);
  return std::string(buf);
}

const char* fireModeLabel(weapons::FireMode mode) noexcept {
  switch (mode) {
    case weapons::FireMode::Semi:
      return "SEMI";
    case weapons::FireMode::Burst:
      return "BURST";
    case weapons::FireMode::Auto:
      return "AUTO";
  }
  return "AUTO";
}

bool isReloadingPhase(weapons::WeaponPhase phase, double reload_progress) noexcept {
  return phase == weapons::WeaponPhase::ReloadingTactical ||
         phase == weapons::WeaponPhase::ReloadingEmpty ||
         reload_progress > 0.0;
}

// Unified Tactical Survival MMO dark gunmetal / muted olive palette.
constexpr const char* kPanelBg = "rgba(15, 20, 18, 0.78)";
constexpr const char* kPanelBgDeep = "rgba(10, 14, 12, 0.88)";
constexpr const char* kPanelInset = "rgba(21, 28, 24, 0.85)";
constexpr const char* kBorderOlive = "rgba(116, 134, 102, 0.55)";
constexpr const char* kBorderOliveSoft = "rgba(116, 134, 102, 0.34)";

constexpr int kAmberR = 216;
constexpr int kAmberG = 169;
constexpr int kAmberB = 72;

constexpr int kTextR = 223;
constexpr int kTextG = 231;
constexpr int kTextB = 220;

constexpr int kMutedR = 152;
constexpr int kMutedG = 166;
constexpr int kMutedB = 148;

constexpr int kCrimsonR = 201;
constexpr int kCrimsonG = 68;
constexpr int kCrimsonB = 62;

constexpr int kBlueR = 79;
constexpr int kBlueG = 142;
constexpr int kBlueB = 201;

constexpr int kStaminaR = 155;
constexpr int kStaminaG = 179;
constexpr int kStaminaB = 82;

// Step 13 accents: cyan recon/telemetry chrome and friendly green status.
constexpr int kCyanR = 84;
constexpr int kCyanG = 206;
constexpr int kCyanB = 218;
constexpr int kGreenR = 86;
constexpr int kGreenG = 212;
constexpr int kGreenB = 146;

/** Step 17: a plain 0xRRGGBB accent split into drawable channels. */
struct HudRgb {
  int r = 0;
  int g = 0;
  int b = 0;
};

HudRgb splitHexRgb(std::uint32_t hex) noexcept {
  return HudRgb{static_cast<int>((hex >> 16u) & 0xFFu),
                static_cast<int>((hex >> 8u) & 0xFFu),
                static_cast<int>(hex & 0xFFu)};
}

void drawTacticalFrame(fs::Ctx2D& g, double x, double y, double w, double h,
                       double radius = 5.0, bool highlighted = false) {
  g.fillStyle(kPanelBg);
  g.beginPath();
  g.roundRect(x, y, w, h, radius);
  g.fill();

  g.strokeStyle(highlighted ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.88) : kBorderOlive);
  g.lineWidth(highlighted ? 1.5 : 1.2);
  g.beginPath();
  g.roundRect(x, y, w, h, radius);
  g.stroke();

  // Subtle corner bracket notches for tactical framing.
  const double tick = std::min(6.0, std::min(w, h) * 0.16);
  g.strokeStyle(highlighted ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.95)
                            : rgbaCss(154, 174, 136, 0.72));
  g.lineWidth(1.1);
  g.beginPath();
  g.moveTo(x, y + tick);
  g.lineTo(x, y);
  g.lineTo(x + tick, y);
  g.moveTo(x + w - tick, y);
  g.lineTo(x + w, y);
  g.lineTo(x + w, y + tick);
  g.moveTo(x, y + h - tick);
  g.lineTo(x, y + h);
  g.lineTo(x + tick, y + h);
  g.moveTo(x + w - tick, y + h);
  g.lineTo(x + w, y + h);
  g.lineTo(x + w, y + h - tick);
  g.stroke();
}

void drawBar(fs::Ctx2D& g, double x, double y, double w, double h,
             double ratio, int r, int gr, int b, double alpha = 0.96) {
  g.fillStyle("rgba(255, 255, 255, 0.10)");
  g.beginPath();
  g.roundRect(x, y, w, h, 2.5);
  g.fill();
  const double frac = std::clamp(ratio, 0.0, 1.0);
  if (frac > 0.0) {
    g.fillStyle(rgbaCss(r, gr, b, alpha));
    g.beginPath();
    g.roundRect(x, y, std::max(2.0, w * frac), h, 2.5);
    g.fill();
  }
  g.strokeStyle("rgba(116, 134, 102, 0.30)");
  g.lineWidth(0.8);
  g.beginPath();
  g.roundRect(x, y, w, h, 2.5);
  g.stroke();
}

// Step 16: the apex boss bar and the telegraph warning banner form one compact
// top-center combat stack docked directly under the compass bearing readout.
constexpr double kMobStackTopY = 70.0;
constexpr double kMobBossBarH = 40.0;
constexpr double kMobWarnBarH = 26.0;
constexpr double kMobTopGap = 6.0;

/** Vertical space the Step-16 top-center combat stack steals from other panels. */
double mobTopStackOffset(const CombatHudState& s) noexcept {
  double off = 0.0;
  if (s.mob_boss_active) {
    off += kMobBossBarH + kMobTopGap;
  }
  if (!s.mob_warning_banner.empty()) {
    off += kMobWarnBarH + kMobTopGap;
  }
  return off;
}

// Step 16: forward declaration - the BESTIARY countermeasure strip inside the
// inventory modal reuses the shared tactical status pill defined further down.
double drawTacticalStatusPill(fs::Ctx2D& g, double x, double y,
                              const std::string& label, int r, int gr, int b,
                              bool bright, double pulse);

void drawNvgOverlay(fs::Ctx2D& g, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  if (fw <= 0.0 || fh <= 0.0) {
    return;
  }

  // Subtle translucent green night-vision phosphor tint.
  g.fillStyle("rgba(38, 175, 72, 0.22)");
  g.fillRect(0.0, 0.0, fw, fh);

  // Dark circular binocular vignette edges around the optical tubes.
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double outer_r = std::hypot(fw * 0.5, fh * 0.5);
  const fs::CanvasGradient vig =
      g.createRadialGradient(cx, cy, std::min(fw, fh) * 0.28, cx, cy, outer_r);
  vig.addColorStop(0.0, "rgba(4, 24, 10, 0.0)");
  vig.addColorStop(0.62, "rgba(3, 20, 8, 0.28)");
  vig.addColorStop(1.0, "rgba(1, 10, 4, 0.78)");
  g.fillStyle(vig);
  g.fillRect(0.0, 0.0, fw, fh);

  // Circular binocular tube rims (subtle darkened side lobes and bridge).
  const double lobe_r = std::min(fw * 0.46, fh * 0.62);
  const double lobe_dx = fw * 0.22;
  for (int side = -1; side <= 1; side += 2) {
    const double lx = cx + static_cast<double>(side) * lobe_dx;
    const fs::CanvasGradient lobe =
        g.createRadialGradient(lx, cy, lobe_r * 0.72, lx, cy, lobe_r * 1.18);
    lobe.addColorStop(0.0, "rgba(2, 14, 6, 0.0)");
    lobe.addColorStop(0.75, "rgba(2, 16, 6, 0.12)");
    lobe.addColorStop(1.0, "rgba(1, 8, 3, 0.52)");
    g.fillStyle(lobe);
    g.fillRect(0.0, 0.0, fw, fh);
  }

  // Subtle horizontal scanlines every 4 px.
  g.fillStyle("rgba(6, 34, 12, 0.14)");
  for (double y = 0.0; y < fh; y += 4.0) {
    g.fillRect(0.0, y, fw, 1.5);
  }
}

void drawTopTacticalTelemetry(fs::Ctx2D& g, const CombatHudState& s, int w) {
  const double fw = static_cast<double>(w);
  std::string time_lbl = s.time_of_day_label.empty() ? "13:30 NOON" : s.time_of_day_label;
  std::string nvg_badge = s.nvg_enabled ? "[NVG]" : "";
  std::string lamp_badge = s.flashlight_on ? "[LAMP]" : "";
  std::string laser_badge = s.laser_enabled ? "[LASER]" : "";
  std::string god_badge = s.dev_god_mode ? "[GOD]" : "";
  std::string esp_badge = s.dev_enemy_esp ? "[ESP]" : "";
  std::string tp_badge = s.dev_third_person ? "[3P]" : "";
  std::string anim_badge;
  if (!s.active_anim_label.empty()) {
    anim_badge = "[ANIM: " + s.active_anim_label + "]";
  }
  std::string slow_badge;
  if (s.dev_time_scale < 0.99) {
    char sb[32];
    if (std::abs(s.dev_time_scale - 0.25) < 0.02) {
      std::snprintf(sb, sizeof(sb), "[SLOW 0.25x]");
    } else {
      std::snprintf(sb, sizeof(sb), "[SLOW %.1fx]", s.dev_time_scale);
    }
    slow_badge = sb;
  }
  std::string grace_badge;
  if (s.spawn_grace_s > 0.0) {
    char gb[48];
    std::snprintf(gb, sizeof(gb), "[GRACE %.1fs]", std::max(0.0, s.spawn_grace_s));
    grace_badge = gb;
  }

  // Step 11: dynamic weather, respirator filter state, and portal-cell telemetry.
  std::string weather_badge;
  if (!s.weather_label.empty() && s.weather_label != "CLEAR") {
    weather_badge = "[" + s.weather_label + "]";
  }
  std::string mask_badge;
  if (s.gas_mask_on) {
    const int filter_pct = static_cast<int>(
        std::lround(std::clamp(s.gas_mask_filter, 0.0, 1.0) * 100.0));
    char mb[40];
    std::snprintf(mb, sizeof(mb), "[MASK %d%%]", filter_pct);
    mask_badge = mb;
  }
  std::string portal_badge;
  if (s.portal_visible_rooms > 0u) {
    portal_badge = "PORTALS " + std::to_string(s.portal_visible_rooms) + "R/" +
                   std::to_string(s.portal_culled_rooms) + "C";
  }

  // Step 13: recon / replay flags folded into the same top status strip.
  std::string step13_badge;
  if (s.drone_active) {
    const int bat = static_cast<int>(
        std::lround(std::clamp(s.drone_battery, 0.0, 1.0) * 100.0));
    step13_badge = "[DRONE " + std::to_string(bat) + "%]";
  }
  if (s.binoculars_active) {
    char bb_buf[40];
    std::snprintf(bb_buf, sizeof(bb_buf), "[BINOS %.0fx] ",
                  std::max(1.0, s.binoculars_zoom));
    step13_badge += bb_buf;
  }
  if (s.thermal_active) {
    step13_badge += "[THERMAL]";
  }
  if (s.replay_active) {
    step13_badge += "[REPLAY]";
  }
  if (s.c4_armed) {
    step13_badge += "[C4 ARMED]";
  }

  // Step 14: compact cover / aperture posture flag alongside the recon flags.
  std::string step14_badge;
  if (s.blind_fire_active) {
    step14_badge = "[BLIND-FIRE]";
  } else if (s.cover_auto_peeking) {
    step14_badge = "[AUTO-PEEK]";
  } else if (s.cover_active) {
    step14_badge = "[COVER]";
  }
  if (s.bore_blocked) {
    if (!step14_badge.empty()) {
      step14_badge += " ";
    }
    step14_badge += "[BORE BLOCKED]";
  }

  // Step 15: optics / verticality / recon posture flags.
  std::string step15_badge;
  if (s.scope_4x_overlay || s.lpvo_zoom > 0.0) {
    char lz[24];
    std::snprintf(lz, sizeof(lz), "[LPVO %.1fx]",
                  std::clamp(s.lpvo_zoom <= 0.0 ? 4.0 : s.lpvo_zoom, 1.0, 6.0));
    step15_badge = lz;
  }
  if (s.canted_sight_active) {
    if (!step15_badge.empty()) {
      step15_badge += " ";
    }
    step15_badge += "[CANTED]";
  }
  if (s.subsonic_ammo) {
    if (!step15_badge.empty()) {
      step15_badge += " ";
    }
    step15_badge += "[SUBSONIC]";
  }
  if (s.optiwand_active) {
    if (!step15_badge.empty()) {
      step15_badge += " ";
    }
    step15_badge += "[OPTIWAND]";
  }
  if (s.vertical_mode != 0) {
    if (!step15_badge.empty()) {
      step15_badge += " ";
    }
    step15_badge += s.vertical_mode == 1 ? "[LADDER]" : "[ZIPLINE]";
  }
  if (s.lobby_scoreboard_open) {
    if (!step15_badge.empty()) {
      step15_badge += " ";
    }
    step15_badge += "[LOBBY]";
  }

  // Step 16: live mob / lair / trophy telemetry plus the active crafted
  // countermeasure badges, folded into the same compact top strip.
  std::string step16_badge;
  if (s.alive_mob_count > 0u || s.active_lair_count > 0u ||
      s.total_mob_trophies > 0u) {
    step16_badge = "[MOBS:" + std::to_string(s.alive_mob_count) + " LAIRS:" +
                   std::to_string(s.active_lair_count) + " TROPHIES:" +
                   std::to_string(s.total_mob_trophies) + "]";
  }
  if (s.psy_blocker_s > 0.0) {
    char psy_buf[32];
    std::snprintf(psy_buf, sizeof(psy_buf), "[PSY-BLK %ds]",
                  static_cast<int>(std::lround(std::max(0.0, s.psy_blocker_s))));
    if (!step16_badge.empty()) {
      step16_badge += " ";
    }
    step16_badge += psy_buf;
  }
  if (s.anti_shock_s > 0.0) {
    char shock_buf[32];
    std::snprintf(shock_buf, sizeof(shock_buf), "[ANTI-SHK %ds]",
                  static_cast<int>(std::lround(std::max(0.0, s.anti_shock_s))));
    if (!step16_badge.empty()) {
      step16_badge += " ";
    }
    step16_badge += shock_buf;
  }

  // Step 12: compact environment badge (post-FX preset, acoustic zone, wetness
  // sheen, and live powered security hardware) folded into the top status strip.
  std::string env_badge;
  if (!s.postfx_label.empty()) {
    env_badge = s.postfx_label;
  }
  if (!s.acoustic_zone_label.empty()) {
    if (!env_badge.empty()) {
      env_badge += " ";
    }
    env_badge += "| " + s.acoustic_zone_label;
  }
  if (s.surface_wetness > 0.08) {
    const int wet_pct = static_cast<int>(
        std::lround(std::clamp(s.surface_wetness, 0.0, 1.0) * 100.0));
    char wb[24];
    std::snprintf(wb, sizeof(wb), " | WET %d%%", wet_pct);
    env_badge += wb;
  }
  if (s.active_cameras > 0u || s.active_turrets > 0u) {
    env_badge += " | CAM x" + std::to_string(s.active_cameras) + " / TUR x" +
                 std::to_string(s.active_turrets);
  }

  std::string line = time_lbl;
  if (!env_badge.empty()) {
    line += " | " + env_badge;
  }
  if (!weather_badge.empty()) {
    line += " | " + weather_badge;
  }
  if (!mask_badge.empty()) {
    line += " | " + mask_badge;
  }
  if (!portal_badge.empty()) {
    line += " | " + portal_badge;
  }
  if (!step13_badge.empty()) {
    line += " | " + step13_badge;
  }
  if (!step14_badge.empty()) {
    line += " | " + step14_badge;
  }
  if (!step15_badge.empty()) {
    line += " | " + step15_badge;
  }
  if (!step16_badge.empty()) {
    line += " | " + step16_badge;
  }
  if (!nvg_badge.empty()) {
    line += " | " + nvg_badge;
  }
  if (!lamp_badge.empty()) {
    line += " | " + lamp_badge;
  }
  if (!laser_badge.empty()) {
    line += " | " + laser_badge;
  }
  if (!god_badge.empty()) {
    line += " | " + god_badge;
  }
  if (!esp_badge.empty()) {
    line += " | " + esp_badge;
  }
  if (!tp_badge.empty()) {
    line += " | " + tp_badge;
  }
  if (!anim_badge.empty()) {
    line += " | " + anim_badge;
  }
  if (!slow_badge.empty()) {
    line += " | " + slow_badge;
  }
  if (!grace_badge.empty()) {
    line += " | " + grace_badge;
  }

  g.font("700 9.5px ui-monospace, monospace");
  const double text_w = g.measureText(line).width;
  const double pill_reserve = s.laser_enabled ? 10.0 : 0.0;
  const double bw = std::min(fw - 20.0, std::max(160.0, text_w + 22.0 + pill_reserve));
  const double bh = 16.0;
  const double bx = (fw - bw) * 0.5;
  const double by = 4.0;

  g.fillStyle("rgba(10, 14, 12, 0.84)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 3.5);
  g.fill();
  g.strokeStyle(
      s.nvg_enabled
          ? "rgba(72, 224, 118, 0.85)"
          : (s.laser_enabled
                 ? "rgba(232, 78, 70, 0.90)"
                 : (s.dev_god_mode
                        ? "rgba(72, 224, 118, 0.86)"
                        : ((s.dev_enemy_esp || s.dev_third_person)
                               ? "rgba(232, 162, 62, 0.86)"
                               : (s.flashlight_on
                                      ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.82)
                                      : kBorderOliveSoft)))));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 3.5);
  g.stroke();

  if (s.laser_enabled) {
    // Crimson/green glowing indicator pill for active laser designator.
    const double px = bx + 7.0;
    const double py = by + 3.0;
    const double pw = 5.0;
    const double ph = bh - 6.0;
    g.fillStyle(s.nvg_enabled ? "rgba(72, 224, 118, 0.98)" : "rgba(236, 74, 68, 0.98)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 2.5);
    g.fill();
  }

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(s.nvg_enabled
                  ? "rgba(168, 250, 192, 0.98)"
                  : (s.laser_enabled
                         ? "rgba(252, 184, 172, 0.98)"
                         : (s.dev_god_mode
                                ? "rgba(176, 248, 204, 0.98)"
                                : ((s.dev_enemy_esp || s.dev_third_person)
                                       ? "rgba(252, 228, 172, 0.98)"
                                       : rgbaCss(kTextR, kTextG, kTextB, 0.96)))));
  g.fillText(line, bx + bw * 0.5 + (s.laser_enabled ? 4.0 : 0.0),
             by + bh * 0.5 + 0.5, bw - 10.0);
  g.textAlign("left");
}

void drawInteractPrompt(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (s.interact_prompt.empty() || s.player_dead) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  g.font("700 10.5px ui-monospace, monospace");
  const double tw = g.measureText(s.interact_prompt).width;
  const double bw = std::min(fw - 24.0, std::max(178.0, tw + 26.0));
  const double bh = 24.0;
  const double bx = (fw - bw) * 0.5;
  const double by = std::max(84.0, fh * 0.5 + 66.0);

  g.fillStyle("rgba(22, 30, 20, 0.90)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.90));
  g.lineWidth(1.3);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.stroke();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(246, 230, 174, 0.98));
  g.fillText(s.interact_prompt, bx + bw * 0.5, by + bh * 0.5 + 0.5, bw - 12.0);
  g.textAlign("left");
}

void drawDownedOverlay(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.player_downed || s.player_dead) {
    return;
  }
  static double downed_pulse = 0.0;
  downed_pulse += 0.20;
  const double pulse = 0.55 + 0.45 * std::sin(downed_pulse);

  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  // Pulsing crimson edge vignette.
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double inner_r = std::min(fw, fh) * 0.26;
  const double outer_r = std::hypot(cx, cy);
  const fs::CanvasGradient vig =
      g.createRadialGradient(cx, cy, inner_r, cx, cy, outer_r);
  vig.addColorStop(0.0, rgbaCss(80, 10, 8, 0.0));
  vig.addColorStop(0.58, rgbaCss(120, 16, 12, 0.22 + 0.16 * pulse));
  vig.addColorStop(1.0, rgbaCss(82, 6, 6, 0.78 + 0.16 * pulse));
  g.fillStyle(vig);
  g.fillRect(0.0, 0.0, fw, fh);

  const double panel_w = std::min(fw - 28.0, 460.0);
  const double panel_h = 154.0;
  const double px = (fw - panel_w) * 0.5;
  const double py = (fh - panel_h) * 0.5;

  g.fillStyle("rgba(18, 10, 10, 0.94)");
  g.beginPath();
  g.roundRect(px, py, panel_w, panel_h, 7.0);
  g.fill();
  g.strokeStyle(rgbaCss(236, 72, 64, 0.72 + 0.26 * pulse));
  g.lineWidth(2.0);
  g.beginPath();
  g.roundRect(px, py, panel_w, panel_h, 7.0);
  g.stroke();

  char title_buf[96];
  std::snprintf(title_buf, sizeof(title_buf),
                "CRITICALLY WOUNDED - BLEEDOUT %.1fs",
                std::max(0.0, s.bleedout_remaining_s));
  g.font("700 13px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(248, 96, 86, 0.98));
  g.fillText(title_buf, px + panel_w * 0.5, py + 30.0, panel_w - 20.0);

  const double bar_x = px + 24.0;
  const double bar_w = panel_w - 48.0;
  const double bar_y = py + 66.0;
  const double bar_h = 10.0;
  const double rev = std::clamp(s.revive_progress, 0.0, 1.0);
  if (rev > 0.0) {
    g.font("700 10px ui-monospace, monospace");
    g.fillStyle("rgba(124, 240, 174, 0.98)");
    g.fillText("ALLY REVIVING...", px + panel_w * 0.5, py + 52.0);
    drawBar(g, bar_x, bar_y, bar_w, bar_h, rev, 86, 214, 140, 0.98);
  } else {
    g.font("600 10px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.94));
    g.fillText("WAITING FOR ALLY REVIVE", px + panel_w * 0.5, py + 52.0);
    const double bleed_frac = std::clamp(s.bleedout_remaining_s / 15.0, 0.0, 1.0);
    drawBar(g, bar_x, bar_y, bar_w, bar_h, bleed_frac, kCrimsonR, kCrimsonG, kCrimsonB, 0.96);
  }

  g.font("600 9.5px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.94));
  g.fillText("[H] CALL MEDIC / WAIT FOR ALLY OR [BACKSPACE] GIVE UP",
             px + panel_w * 0.5, py + 108.0, panel_w - 20.0);

  g.font("600 9px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.90));
  g.fillText("MOVE TO COVER OR STAY NEAR SQUAD FOR REVIVE",
             px + panel_w * 0.5, py + 132.0, panel_w - 20.0);
  g.textAlign("left");
}

void drawScreenEffects(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  // Suppression dark edge vignette scaled by suppression_alpha.
  const double supp = std::clamp(s.suppression_alpha, 0.0, 1.0);
  if (supp > 0.01) {
    const double cx = fw * 0.5;
    const double cy = fh * 0.5;
    const double inner_r = std::min(fw, fh) * 0.24;
    const double outer_r = std::hypot(fw * 0.5, fh * 0.5);
    const fs::CanvasGradient grad = g.createRadialGradient(cx, cy, inner_r, cx, cy, outer_r);
    grad.addColorStop(0.0, rgbaCss(6, 10, 8, 0.0));
    grad.addColorStop(0.55, rgbaCss(6, 10, 8, 0.20 * supp));
    grad.addColorStop(1.0, rgbaCss(4, 6, 5, 0.88 * supp));
    g.fillStyle(grad);
    g.fillRect(0.0, 0.0, fw, fh);
  }

  // Flashbang whiteout fill scaled by flash_blind_alpha.
  const double flash = std::clamp(s.flash_blind_alpha, 0.0, 1.0);
  if (flash > 0.01) {
    g.fillStyle(rgbaCss(246, 248, 242, flash * 0.94));
    g.fillRect(0.0, 0.0, fw, fh);
  }
}

void drawCrosshair(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (s.scope_4x_overlay || s.player_dead || s.gunsmith_inspect_open ||
      s.binoculars_active || s.drone_active || s.replay_active ||
      s.optiwand_active) {
    return;
  }
  const double cx = static_cast<double>(w) * 0.5;
  const double cy = static_cast<double>(h) * 0.5;
  const double ads = std::clamp(s.ads_alpha, 0.0, 1.0);
  const double gap = std::max(3.0, s.effective_spread_rad * 700.0 * (1.0 - 0.55 * ads));
  const double arm = std::max(5.0, std::min(static_cast<double>(w), static_cast<double>(h)) * 0.018);

  const double x0 = cx - gap;
  const double x1 = cx - gap - arm;
  const double x2 = cx + gap;
  const double x3 = cx + gap + arm;
  const double y0 = cy - gap;
  const double y1 = cy - gap - arm;
  const double y2 = cy + gap;
  const double y3 = cy + gap + arm;

  g.lineCap("round");

  // Dark underlay for contrast against high-exposure scenes.
  g.strokeStyle("rgba(8, 12, 10, 0.68)");
  g.lineWidth(3.4);
  g.beginPath();
  g.moveTo(cx, y0);
  g.lineTo(cx, y1);
  g.moveTo(cx, y2);
  g.lineTo(cx, y3);
  g.moveTo(x0, cy);
  g.lineTo(x1, cy);
  g.moveTo(x2, cy);
  g.lineTo(x3, cy);
  g.stroke();

  // Crisp off-white tactical crosshair arms.
  g.strokeStyle(rgbaCss(kTextR, kTextG, kTextB, 0.94));
  g.lineWidth(1.6);
  g.beginPath();
  g.moveTo(cx, y0);
  g.lineTo(cx, y1);
  g.moveTo(cx, y2);
  g.lineTo(cx, y3);
  g.moveTo(x0, cy);
  g.lineTo(x1, cy);
  g.moveTo(x2, cy);
  g.lineTo(x3, cy);
  g.stroke();

  if (ads > 0.5) {
    g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.96));
    g.beginPath();
    g.arc(cx, cy, 1.8, 0.0, kPi * 2.0, false);
    g.fill();
  }
}

void drawScope4xOverlay(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double aperture_r = std::max(90.0, std::min(fw, fh) * 0.43);

  // Full-screen black optical housing mask with a circular aperture cut out (even-odd rule).
  g.fillStyle("rgba(3, 5, 4, 0.97)");
  g.beginPath();
  g.rect(0.0, 0.0, fw, fh);
  constexpr int kCircleSegs = 72;
  g.moveTo(cx + aperture_r, cy);
  for (int i = 1; i < kCircleSegs; ++i) {
    const double ang = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(kCircleSegs);
    g.lineTo(cx + std::cos(ang) * aperture_r, cy + std::sin(ang) * aperture_r);
  }
  g.closePath();
  g.fillEvenOdd();

  // Inner lens edge vignette inside aperture.
  const fs::CanvasGradient lens = g.createRadialGradient(
      cx, cy, aperture_r * 0.72, cx, cy, aperture_r);
  lens.addColorStop(0.0, rgbaCss(0, 0, 0, 0.0));
  lens.addColorStop(0.82, rgbaCss(4, 8, 6, 0.26));
  lens.addColorStop(1.0, rgbaCss(0, 0, 0, 0.82));
  g.fillStyle(lens);
  g.beginPath();
  g.arc(cx, cy, aperture_r, 0.0, kPi * 2.0, false);
  g.fill();

  // Optical housing rim: outer thick black ring + thin gunmetal/amber inner ring.
  g.strokeStyle("rgba(8, 12, 10, 0.98)");
  g.lineWidth(10.0);
  g.beginPath();
  g.arc(cx, cy, aperture_r + 2.0, 0.0, kPi * 2.0, false);
  g.stroke();

  g.strokeStyle(rgbaCss(116, 134, 102, 0.78));
  g.lineWidth(2.2);
  g.beginPath();
  g.arc(cx, cy, aperture_r - 1.0, 0.0, kPi * 2.0, false);
  g.stroke();

  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.42));
  g.lineWidth(1.0);
  g.beginPath();
  g.arc(cx, cy, aperture_r - 5.0, 0.0, kPi * 2.0, false);
  g.stroke();

  // Scratch/scuff subtle ring accent.
  g.strokeStyle("rgba(20, 28, 24, 0.35)");
  g.lineWidth(14.0);
  g.setLineDash({18.0, 42.0});
  g.beginPath();
  g.arc(cx, cy, aperture_r - 10.0, 0.0, kPi * 2.0, false);
  g.stroke();
  g.setLineDash({});

  // Crisp MIL-DOT crosshairs: thin black underlay + amber/black duplex posts and stadia ticks.
  const double inner_gap = 14.0;
  const double duplex_start = aperture_r * 0.52;
  const double edge = aperture_r - 8.0;

  // Dark underlay crosshairs for crisp contrast against bright sky/concrete.
  g.strokeStyle("rgba(4, 6, 5, 0.90)");
  g.lineWidth(2.4);
  g.beginPath();
  g.moveTo(cx - edge, cy);
  g.lineTo(cx - inner_gap, cy);
  g.moveTo(cx + inner_gap, cy);
  g.lineTo(cx + edge, cy);
  g.moveTo(cx, cy - edge);
  g.lineTo(cx, cy - inner_gap);
  g.moveTo(cx, cy + inner_gap);
  g.lineTo(cx, cy + edge);
  g.stroke();

  // Fine amber/black MIL-DOT main stadia.
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.82));
  g.lineWidth(1.0);
  g.beginPath();
  g.moveTo(cx - edge, cy);
  g.lineTo(cx - inner_gap, cy);
  g.moveTo(cx + inner_gap, cy);
  g.lineTo(cx + edge, cy);
  g.moveTo(cx, cy - edge);
  g.lineTo(cx, cy - inner_gap);
  g.moveTo(cx, cy + inner_gap);
  g.lineTo(cx, cy + edge);
  g.stroke();

  // Thick duplex outer posts (classic 4x tactical scope).
  g.strokeStyle("rgba(10, 12, 10, 0.94)");
  g.lineWidth(4.2);
  g.lineCap("butt");
  g.beginPath();
  g.moveTo(cx - edge, cy);
  g.lineTo(cx - duplex_start, cy);
  g.moveTo(cx + duplex_start, cy);
  g.lineTo(cx + edge, cy);
  g.moveTo(cx, cy - edge);
  g.lineTo(cx, cy - duplex_start);
  g.moveTo(cx, cy + duplex_start);
  g.lineTo(cx, cy + edge);
  g.stroke();

  // MIL-DOT tick marks along horizontal & vertical stadia.
  const double mil_step = std::max(10.0, aperture_r * 0.095);
  g.fillStyle("rgba(8, 10, 8, 0.92)");
  g.strokeStyle("rgba(8, 10, 8, 0.92)");
  g.lineWidth(1.2);
  for (int m = -4; m <= 4; ++m) {
    if (m == 0) {
      continue;
    }
    const double off = static_cast<double>(m) * mil_step;
    if (std::abs(off) < inner_gap + 4.0 || std::abs(off) > aperture_r * 0.62) {
      continue;
    }
    // Horizontal axis mil ticks + dots.
    g.beginPath();
    g.moveTo(cx + off, cy - 4.0);
    g.lineTo(cx + off, cy + 4.0);
    g.stroke();
    g.beginPath();
    g.arc(cx + off, cy, 1.8, 0.0, kPi * 2.0, false);
    g.fill();
    // Vertical axis mil ticks + dots.
    g.beginPath();
    g.moveTo(cx - 4.0, cy + off);
    g.lineTo(cx + 4.0, cy + off);
    g.stroke();
    g.beginPath();
    g.arc(cx, cy + off, 1.8, 0.0, kPi * 2.0, false);
    g.fill();
  }

  // Step 15: calibrated MIL-DOT / BDC stadia ladder from the live ballistic solve.
  // Every tick is placed vertically in proportion to its exact `drop_mrad` and the
  // active LPVO magnification, so the hold-over marks read like a real etched glass
  // reticle: the stronger the zoom, the wider the milliradian spacing on screen.
  // The tick carrying `is_zero_mark` burns in emerald so the zeroed range is
  // unmistakable at a glance.
  {
    const double zoom = std::clamp(s.lpvo_zoom <= 0.0 ? 4.0 : s.lpvo_zoom, 1.0, 6.0);

    // The physically solved hold-overs for a supersonic rifle only span a couple of
    // milliradians, so the etched ladder is normalized to the largest hold in the
    // set and then spread by a zoom-dependent span. Every tick therefore keeps its
    // exact proportional distance to the others (`drop_mrad`), while the total
    // ladder width grows with magnification exactly like a first-focal-plane LPVO.
    double max_drop_mrad = 0.0;
    for (const HudBallisticDropTick& tick : s.reticle_drops) {
      max_drop_mrad = std::max(max_drop_mrad, std::max(0.0, tick.drop_mrad));
    }
    const double ladder_span = aperture_r * (0.30 + 0.090 * zoom);
    const double shift = 6.0;
    double ladder_cursor = shift;

    g.textBaseline("middle");
    for (const HudBallisticDropTick& tick : s.reticle_drops) {
      const double ratio =
          max_drop_mrad > 1e-6 ? std::clamp(std::max(0.0, tick.drop_mrad) / max_drop_mrad,
                                            0.0, 1.0)
                               : 0.0;
      double ty = 0.0;
      if (tick.is_zero_mark) {
        // The zeroed range always burns in emerald at the center crosshair.
        ty = cy;
      } else {
        // Non-zero ticks cascade down the lower stadia; each one is nudged past the
        // previous so two near-identical holds never stamp on top of each other.
        ty = cy + std::max(ratio * ladder_span, ladder_cursor);
        ladder_cursor = ty - cy + 7.0;
        if (ty > cy + aperture_r * 0.92) {
          continue;
        }
      }
      const int zero_m = static_cast<int>(std::lround(std::max(0.0, tick.distance_m)));

      // Near ranges get shorter bars, far holds get wider bars (classic BDC look).
      const double half_w = aperture_r * (0.10 + 0.0016 * std::min(400.0, tick.distance_m));
      const int br = tick.is_zero_mark ? kGreenR : kAmberR;
      const int bg = tick.is_zero_mark ? kGreenG : kAmberG;
      const int bb = tick.is_zero_mark ? kGreenB : kAmberB;
      const double ba = tick.is_zero_mark ? 0.98 : 0.78;

      // Dark underlay keeps the stadia legible against sky and concrete.
      g.strokeStyle("rgba(4, 6, 5, 0.86)");
      g.lineWidth(tick.is_zero_mark ? 3.6 : 2.6);
      g.beginPath();
      g.moveTo(cx - half_w, ty);
      g.lineTo(cx + half_w, ty);
      g.moveTo(cx, ty - 3.0);
      g.lineTo(cx, ty + 3.0);
      g.stroke();

      g.strokeStyle(rgbaCss(br, bg, bb, ba));
      g.lineWidth(tick.is_zero_mark ? 1.9 : 1.2);
      g.beginPath();
      g.moveTo(cx - half_w, ty);
      g.lineTo(cx + half_w, ty);
      g.moveTo(cx, ty - 3.0);
      g.lineTo(cx, ty + 3.0);
      g.stroke();

      // Small hold-over pip on each shoulder of the stadia.
      g.fillStyle(rgbaCss(br, bg, bb, ba));
      for (int side = -1; side <= 1; side += 2) {
        g.beginPath();
        g.arc(cx + static_cast<double>(side) * half_w, ty, 1.5, 0.0, kPi * 2.0,
              false);
        g.fill();
      }

      char dist_buf[16];
      std::snprintf(dist_buf, sizeof(dist_buf), "%dM", zero_m);
      g.font(tick.is_zero_mark ? "700 8px ui-monospace, monospace"
                               : "600 7.5px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle("rgba(8, 12, 10, 0.78)");
      g.fillText(dist_buf, cx + half_w + 5.0, ty + 1.0);
      g.fillStyle(tick.is_zero_mark ? rgbaCss(186, 252, 216, 0.99)
                                    : rgbaCss(br, bg, bb, 0.92));
      g.fillText(dist_buf, cx + half_w + 4.0, ty);

      if (tick.is_zero_mark) {
        // Bright emerald ring around the zeroed stadia and a tiny ZERO caption.
        g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.42));
        g.lineWidth(1.0);
        g.beginPath();
        g.arc(cx, ty, half_w + 3.0, 0.0, kPi * 2.0, false);
        g.stroke();
        g.font("700 7px ui-monospace, monospace");
        g.textAlign("right");
        g.fillStyle(rgbaCss(190, 252, 220, 0.96));
        g.fillText("ZERO", cx - half_w - 4.0, ty);
      }
    }
    g.textAlign("center");
  }

  // Center illuminated dot + fine ring.
  g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.96));
  g.beginPath();
  g.arc(cx, cy, 2.0, 0.0, kPi * 2.0, false);
  g.fill();
  g.strokeStyle("rgba(248, 220, 120, 0.45)");
  g.lineWidth(1.0);
  g.beginPath();
  g.arc(cx, cy, 5.0, 0.0, kPi * 2.0, false);
  g.stroke();

  // Rangefinder stadia marks in lower-left quadrant.
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.72));
  g.lineWidth(1.1);
  g.beginPath();
  for (int k = 1; k <= 4; ++k) {
    const double rx = cx - 18.0 - static_cast<double>(k) * 18.0;
    const double ry0 = cy + 24.0 + static_cast<double>(k) * 10.0;
    const double ry1 = cy + 34.0 + static_cast<double>(k) * 10.0 - static_cast<double>(k) * 2.0;
    g.moveTo(rx, cy + 12.0 + static_cast<double>(k) * 5.0);
    g.lineTo(rx, ry1);
    (void)ry0;
  }
  g.stroke();

  // Slanted rangefinder baseline curve.
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.58));
  g.lineWidth(1.0);
  g.beginPath();
  g.moveTo(cx - 30.0, cy + 18.0);
  g.lineTo(cx - 105.0, cy + 72.0);
  g.stroke();

  g.font("600 8px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.82));
  for (int k = 1; k <= 4; ++k) {
    const double lx = cx - 38.0 - static_cast<double>(k) * 18.0;
    const double ly = cy + 32.0 + static_cast<double>(k) * 10.0;
    g.fillText(std::to_string(k * 2), lx, ly);
  }

  const double zoom = std::clamp(s.lpvo_zoom <= 0.0 ? 4.0 : s.lpvo_zoom, 1.0, 6.0);

  // Step 15: live LPVO magnification badge + variable-zoom rail (1.0x .. 6.0x).
  {
    const double lbl_w = 142.0;
    const double lbl_h = 18.0;
    const double lbl_x = cx - lbl_w * 0.5;
    const double lbl_y = std::max(8.0, cy - aperture_r * 0.78);
    g.fillStyle("rgba(10, 14, 12, 0.86)");
    g.beginPath();
    g.roundRect(lbl_x, lbl_y, lbl_w, lbl_h, 3.0);
    g.fill();
    g.strokeStyle(s.holding_breath
                      ? "rgba(84, 204, 138, 0.92)"
                      : rgbaCss(kAmberR, kAmberG, kAmberB, 0.76));
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(lbl_x, lbl_y, lbl_w, lbl_h, 3.0);
    g.stroke();

    char zoom_buf[40];
    std::snprintf(zoom_buf, sizeof(zoom_buf), "LPVO %.1fX", zoom);
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(s.holding_breath ? rgbaCss(168, 240, 198, 0.98)
                                 : rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
    g.fillText(zoom_buf, lbl_x + 7.0, lbl_y + lbl_h * 0.5 + 0.5);

    g.font("700 8px ui-monospace, monospace");
    g.textAlign("right");
    g.fillStyle(s.holding_breath ? rgbaCss(176, 244, 204, 0.96)
                                 : rgbaCss(kGreenR, kGreenG, kGreenB, 0.96));
    g.fillText(s.holding_breath ? "BREATH" : "HOLD", lbl_x + lbl_w - 7.0,
               lbl_y + lbl_h * 0.5 + 0.5);

    // Variable-zoom rail: 1.0x on the left, 6.0x on the right, live fill in amber.
    const double rail_w = 118.0;
    const double rail_x = cx - rail_w * 0.5;
    const double rail_y = lbl_y + lbl_h + 4.0;
    drawBar(g, rail_x, rail_y, rail_w, 3.5, (zoom - 1.0) / 5.0, kAmberR, kAmberG,
            kAmberB, 0.96);
    g.font("600 6.5px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
    g.fillText("1.0x", rail_x, rail_y + 9.0);
    g.textAlign("right");
    g.fillText("6.0x", rail_x + rail_w, rail_y + 9.0);
  }

  // Step 15: ammunition code + zeroing range strip + thermal barrel heat bar,
  // stacked inside the left of the lens so the sight picture stays unobstructed.
  {
    const std::string ammo_lbl =
        s.ammo_type_label.empty() ? (s.subsonic_ammo ? "SUBSONIC" : "FMJ")
                                  : s.ammo_type_label;
    const bool is_subsonic = s.subsonic_ammo || ammo_lbl == "SUBSONIC";
    const int ar = is_subsonic ? kCyanR : kAmberR;
    const int ag = is_subsonic ? kCyanG : kAmberG;
    const int ab = is_subsonic ? kCyanB : kAmberB;

    const double bx = cx - aperture_r * 0.74;
    double by = cy - aperture_r * 0.30;

    g.font("700 8px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle("rgba(8, 12, 10, 0.70)");
    g.fillText(ammo_lbl, bx + 1.0, by + 1.0);
    g.fillStyle(rgbaCss(ar, ag, ab, 0.98));
    g.fillText(ammo_lbl, bx, by);
    by += 12.0;

    // Zeroing range ladder: 50 / 100 / 200 / 300 m with the active step lit.
    static constexpr double kZeroSteps[4] = {50.0, 100.0, 200.0, 300.0};
    double zx = bx;
    for (double step : kZeroSteps) {
      const bool active = std::abs(s.zeroing_m - step) < 1.0;
      char zb[12];
      std::snprintf(zb, sizeof(zb), "%d", static_cast<int>(step));
      g.font(active ? "700 8px ui-monospace, monospace"
                    : "600 7px ui-monospace, monospace");
      g.fillStyle(active ? rgbaCss(190, 252, 220, 0.99)
                         : rgbaCss(kMutedR, kMutedG, kMutedB, 0.86));
      g.fillText(zb, zx, by);
      if (active) {
        g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.86));
        g.lineWidth(1.0);
        g.beginPath();
        g.moveTo(zx, by + 5.0);
        g.lineTo(zx + g.measureText(zb).width, by + 5.0);
        g.stroke();
      }
      zx += 24.0;
    }
    g.font("700 7px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
    g.fillText("M ZERO", zx + 1.0, by);
    by += 12.0;

    // Thermal barrel / suppressor heat bar, hot enough to glow above 25%.
    if (s.barrel_heat > 0.02) {
      const double heat = std::clamp(s.barrel_heat, 0.0, 1.0);
      const int hr = static_cast<int>(std::lround(kAmberR + (kCrimsonR - kAmberR) * heat));
      const int hg = static_cast<int>(std::lround(kAmberG + (kCrimsonG - kAmberG) * heat));
      const int hb = static_cast<int>(std::lround(kAmberB + (kCrimsonB - kAmberB) * heat));
      char heat_buf[24];
      std::snprintf(heat_buf, sizeof(heat_buf), "HEAT %d%%",
                    static_cast<int>(std::lround(heat * 100.0)));
      g.font("700 7px ui-monospace, monospace");
      g.fillStyle(rgbaCss(hr, hg, hb, 0.96));
      g.fillText(heat_buf, bx, by);
      drawBar(g, bx + 40.0, by - 2.5, 52.0, 5.0, heat, hr, hg, hb, 0.96);
    }
  }

  g.textAlign("left");
  g.lineCap("round");
}

void drawSafeZoneBadge(fs::Ctx2D& g, const CombatHudState& s, int w) {
  const double fw = static_cast<double>(w);
  const double bw = std::min(fw - 24.0, 336.0);
  const double bh = 24.0;
  const double bx = (fw - bw) * 0.5;
  // Shift down whenever the Step 12 raid event banner occupies the compass slot.
  const double raid_banner_offset = s.raid_event_banner.empty() ? 0.0 : 28.0;
  const double by =
      (((!s.zones.empty() && s.winner_team >= 0) ? 172.0 : 148.0) +
       raid_banner_offset) +
      mobTopStackOffset(s);

  const int emerald_r = 52;
  const int emerald_g = 188;
  const int emerald_b = 126;

  g.fillStyle("rgba(10, 28, 20, 0.88)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.fill();

  g.strokeStyle(rgbaCss(emerald_r, emerald_g, emerald_b, 0.92));
  g.lineWidth(1.5);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.stroke();

  // Emerald shield diamond mark on left.
  const double sx = bx + 14.0;
  const double sy = by + bh * 0.5;
  g.fillStyle(rgbaCss(emerald_r, emerald_g, emerald_b, 0.98));
  g.beginPath();
  g.moveTo(sx, sy - 5.5);
  g.lineTo(sx + 4.8, sy);
  g.lineTo(sx, sy + 5.5);
  g.lineTo(sx - 4.8, sy);
  g.closePath();
  g.fill();

  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(168, 244, 202, 0.98));
  g.fillText("[SAFE ZONE - INVULNERABLE | STASH READY]", bx + bw * 0.5 + 6.0,
             by + bh * 0.5 + 0.5);
  g.textAlign("left");
}

void drawWeaponJammedBanner(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  static double jam_pulse = 0.0;
  jam_pulse += 0.24;
  const double pulse = 0.55 + 0.45 * std::sin(jam_pulse);

  const double bw = std::min(static_cast<double>(w) - 32.0, 340.0);
  const double bh = 28.0;
  const double bx = (static_cast<double>(w) - bw) * 0.5;
  const double by = std::max(36.0, static_cast<double>(h) * 0.5 + 64.0);

  g.fillStyle(rgbaCss(46, 24, 8, 0.90));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.fill();

  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, pulse));
  g.lineWidth(2.0);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.stroke();

  g.font("700 11px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(252, 216, 112, pulse));
  g.fillText("WEAPON JAMMED - PRESS [R] TO CLEAR", bx + bw * 0.5,
             by + bh * 0.5 + 0.5);
  g.textAlign("left");
  (void)s;
}

void drawEliminatedOverlay(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  // Crimson-black tactical death screen backdrop.
  g.fillStyle("rgba(14, 8, 8, 0.82)");
  g.fillRect(0.0, 0.0, fw, fh);
  const fs::CanvasGradient vig = g.createRadialGradient(
      fw * 0.5, fh * 0.5, std::min(fw, fh) * 0.18,
      fw * 0.5, fh * 0.5, std::hypot(fw * 0.5, fh * 0.5));
  vig.addColorStop(0.0, rgbaCss(72, 14, 12, 0.08));
  vig.addColorStop(0.65, rgbaCss(44, 8, 8, 0.44));
  vig.addColorStop(1.0, rgbaCss(6, 2, 2, 0.92));
  g.fillStyle(vig);
  g.fillRect(0.0, 0.0, fw, fh);

  const std::size_t n_opts =
      s.respawn_options.empty() ? 3u : std::min<std::size_t>(s.respawn_options.size(), 5u);
  const double row_h = 22.0;
  const double row_gap = 4.0;
  const double options_h =
      static_cast<double>(n_opts) * row_h +
      static_cast<double>(n_opts > 0u ? n_opts - 1u : 0u) * row_gap;
  const double panel_w = std::min(fw - 28.0, 468.0);
  const double panel_h = std::min(fh - 24.0, 122.0 + options_h + 58.0);
  const double px = (fw - panel_w) * 0.5;
  const double py = (fh - panel_h) * 0.5;

  g.fillStyle("rgba(16, 12, 12, 0.96)");
  g.beginPath();
  g.roundRect(px, py, panel_w, panel_h, 8.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.94));
  g.lineWidth(2.0);
  g.beginPath();
  g.roundRect(px, py, panel_w, panel_h, 8.0);
  g.stroke();

  g.font("700 15px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(244, 86, 76, 0.98));
  g.fillText("KIA - SELECT DEPLOYMENT BEACON", px + panel_w * 0.5, py + 26.0,
             panel_w - 20.0);

  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.48));
  g.lineWidth(1.0);
  g.beginPath();
  g.moveTo(px + 22.0, py + 44.0);
  g.lineTo(px + panel_w - 22.0, py + 44.0);
  g.stroke();

  const std::string kdhs = "K/D/HS: " + std::to_string(s.kills) + " / " +
                           std::to_string(s.deaths) + " / " +
                           std::to_string(s.headshots);
  g.font("700 11.5px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText(kdhs, px + panel_w * 0.5, py + 60.0);

  if (s.respawn_countdown_s > 0.0) {
    char cd_buf[64];
    std::snprintf(cd_buf, sizeof(cd_buf), "REDEPLOY READY IN %.1fs",
                  std::max(0.0, s.respawn_countdown_s));
    g.font("700 11px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
    g.fillText(cd_buf, px + panel_w * 0.5, py + 81.0);
  } else {
    g.font("600 10.5px ui-monospace, monospace");
    g.fillStyle(rgbaCss(124, 236, 174, 0.96));
    g.fillText("DEPLOYMENT BEACONS ONLINE", px + panel_w * 0.5, py + 81.0);
  }

  double ry = py + 96.0;
  const double row_x = px + 18.0;
  const double row_w = panel_w - 36.0;
  if (!s.respawn_options.empty()) {
    for (std::size_t i = 0; i < n_opts; ++i) {
      const HudRespawnOption& opt = s.respawn_options[i];
      const bool ready = opt.ready && opt.cooldown_s <= 1e-4;
      g.fillStyle(ready ? "rgba(24, 34, 28, 0.92)" : "rgba(30, 22, 20, 0.80)");
      g.beginPath();
      g.roundRect(row_x, ry, row_w, row_h, 4.0);
      g.fill();
      g.strokeStyle(ready ? rgbaCss(92, 212, 146, 0.82)
                          : rgbaCss(kAmberR, kAmberG, kAmberB, 0.56));
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(row_x, ry, row_w, row_h, 4.0);
      g.stroke();

      g.textAlign("left");
      g.textBaseline("middle");
      g.font("700 10.5px ui-monospace, monospace");
      g.fillStyle(ready ? rgbaCss(kTextR, kTextG, kTextB, 0.98)
                        : rgbaCss(kMutedR, kMutedG, kMutedB, 0.88));
      const std::string left_txt =
          "[" + std::to_string(opt.hotkey) + "] " + opt.label;
      g.fillText(left_txt, row_x + 10.0, ry + row_h * 0.5 + 0.5, row_w * 0.56);

      char status_buf[48];
      if (ready) {
        std::snprintf(status_buf, sizeof(status_buf), "(READY)");
      } else {
        std::snprintf(status_buf, sizeof(status_buf), "(CD %.0fs)",
                      std::max(0.0, opt.cooldown_s));
      }
      g.textAlign("right");
      g.font("700 10px ui-monospace, monospace");
      g.fillStyle(ready ? "rgba(126, 242, 178, 0.96)"
                        : rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
      const double fee_space = opt.fee_credits > 0u ? 64.0 : 8.0;
      g.fillText(status_buf, row_x + row_w - fee_space, ry + row_h * 0.5 + 0.5);

      if (opt.fee_credits > 0u) {
        g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
        g.fillText(std::to_string(opt.fee_credits) + " CR", row_x + row_w - 8.0,
                   ry + row_h * 0.5 + 0.5);
      }
      ry += row_h + row_gap;
    }
  } else {
    static const char* const kFallback[3] = {
        "[1] SAFE CAMP (READY)",
        "[2] FIELD CLINIC (READY)",
        "[3] SQUAD RALLY BEACON",
    };
    g.font("600 10px ui-monospace, monospace");
    g.textAlign("center");
    for (std::size_t i = 0; i < 3u; ++i) {
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.92));
      g.fillText(kFallback[i], px + panel_w * 0.5, ry + row_h * 0.5);
      ry += row_h + row_gap;
    }
  }

  const double hint_y = py + panel_h - 34.0;
  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle(rgbaCss(180, 242, 206, 0.98));
  g.fillText("[1-3] DEPLOY AT BEACON  |  [SPACE/R] SAFE CAMP",
             px + panel_w * 0.5, hint_y, panel_w - 20.0);
  g.font("600 9px ui-monospace, monospace");
  g.fillStyle(s.gear_insured ? "rgba(124, 236, 178, 0.94)"
                             : rgbaCss(kMutedR, kMutedG, kMutedB, 0.88));
  g.fillText(s.gear_insured ? "GEAR INSURED: BACKPACK RETURNED VIA MAIL"
                            : "3s SPAWN GRACE ACTIVE AFTER REDEPLOY",
             px + panel_w * 0.5, py + panel_h - 16.0, panel_w - 20.0);
  g.textAlign("left");
}

void drawHitMarker(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (s.hit_marker == HitMarkerKind::None || s.hit_marker_timer_s <= 0.0) {
    return;
  }

  const double cx = static_cast<double>(w) * 0.5;
  const double cy = static_cast<double>(h) * 0.5;
  const double ads = std::clamp(s.ads_alpha, 0.0, 1.0);
  const double gap = std::max(3.0, s.effective_spread_rad * 700.0 * (1.0 - 0.55 * ads));
  const double inner = std::max(10.0, gap + 3.0);
  const double outer = inner + 9.0;
  const double fade = std::clamp(s.hit_marker_timer_s / kDefaultHitMarkerDurationS, 0.35, 1.0);

  int r = 236;
  int gr = 244;
  int b = 234;
  double alpha = fade * 0.95;
  double line_width = 2.6;

  switch (s.hit_marker) {
    case HitMarkerKind::Body:
      break;
    case HitMarkerKind::Armor:
      r = kAmberR;
      gr = kAmberG;
      b = kAmberB;
      break;
    case HitMarkerKind::Headshot:
    case HitMarkerKind::Kill:
      r = 242;
      gr = 52;
      b = 48;
      alpha = fade;
      line_width = 3.0;
      break;
    case HitMarkerKind::None:
      return;
  }

  const double diag = 0.70710678118654752440;
  const double d0 = inner * diag;
  const double d1 = outer * diag;

  g.strokeStyle(rgbaCss(r, gr, b, alpha));
  g.lineWidth(line_width);
  g.lineCap("round");
  g.beginPath();
  g.moveTo(cx - d0, cy - d0);
  g.lineTo(cx - d1, cy - d1);
  g.moveTo(cx + d0, cy - d0);
  g.lineTo(cx + d1, cy - d1);
  g.moveTo(cx - d0, cy + d0);
  g.lineTo(cx - d1, cy + d1);
  g.moveTo(cx + d0, cy + d0);
  g.lineTo(cx + d1, cy + d1);
  g.stroke();
}

void drawDamageIndicators(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double cx = static_cast<double>(w) * 0.5;
  const double cy = static_cast<double>(h) * 0.5;
  const double radius = static_cast<double>(std::min(w, h)) * 0.18;
  const double half_sweep = 0.34;

  for (const DamageIndicator& ind : s.damage_indicators) {
    if (ind.lifetime_s <= 0.0 || ind.age_s >= ind.lifetime_s) {
      continue;
    }
    const double remaining = std::clamp(1.0 - (ind.age_s / ind.lifetime_s), 0.0, 1.0);
    const double intensity = std::clamp(ind.intensity, 0.0, 1.0);
    const double alpha = remaining * intensity;
    if (alpha <= 0.01) {
      continue;
    }

    const double center_angle = ind.relative_angle_rad - kPi * 0.5;
    const double start_angle = center_angle - half_sweep;
    const double end_angle = center_angle + half_sweep;

    g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, alpha * 0.78));
    g.lineWidth(11.0);
    g.lineCap("round");
    g.beginPath();
    g.arc(cx, cy, radius, start_angle, end_angle, false);
    g.stroke();

    g.strokeStyle(rgbaCss(248, 96, 88, alpha * 0.96));
    g.lineWidth(3.2);
    g.beginPath();
    g.arc(cx, cy, radius, start_angle, end_angle, false);
    g.stroke();
  }
}

void drawCompassAndObjective(fs::Ctx2D& g, const CombatHudState& s, int w) {
  const double fw = static_cast<double>(w);
  const double cw = std::max(120.0, std::min(fw - 24.0, 420.0));
  const double ch = 34.0;
  const double cx = (fw - cw) * 0.5;
  const double cy = 20.0;

  drawTacticalFrame(g, cx, cy, cw, ch, 5.0, false);

  const double heading = std::fmod(
      std::fmod(s.heading_deg, 360.0) + 360.0, 360.0);
  const double half_span = 60.0;
  const double usable_half_w = std::max(20.0, cw * 0.5 - 14.0);
  const double center_x = cx + cw * 0.5;

  // 15-degree compass ticks and cardinal/intercardinal bearings.
  const int start_tick = static_cast<int>(std::floor((heading - half_span) / 15.0)) * 15;
  const int end_tick = static_cast<int>(std::ceil((heading + half_span) / 15.0)) * 15;

  g.textAlign("center");
  g.textBaseline("middle");

  for (int tick_deg = start_tick; tick_deg <= end_tick; tick_deg += 15) {
    const int norm_deg = ((tick_deg % 360) + 360) % 360;
    double diff = static_cast<double>(norm_deg) - heading;
    if (diff > 180.0) {
      diff -= 360.0;
    } else if (diff < -180.0) {
      diff += 360.0;
    }
    if (std::abs(diff) > half_span) {
      continue;
    }
    const double tx = center_x + (diff / half_span) * usable_half_w;
    const double fade_edge = 1.0 - std::clamp((std::abs(diff) - (half_span * 0.65)) /
                                                  (half_span * 0.35), 0.0, 1.0);
    const bool is_cardinal = (norm_deg % 45) == 0;

    g.strokeStyle(is_cardinal
                      ? rgbaCss(kTextR, kTextG, kTextB, 0.72 * fade_edge)
                      : rgbaCss(kMutedR, kMutedG, kMutedB, 0.55 * fade_edge));
    g.lineWidth(is_cardinal ? 1.4 : 1.0);
    g.beginPath();
    g.moveTo(tx, cy + ch - 10.0);
    g.lineTo(tx, cy + ch - (is_cardinal ? 4.0 : 7.0));
    g.stroke();

    if (is_cardinal) {
      static const char* const kDirs[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
      const int dir_idx = (norm_deg / 45) % 8;
      const bool is_north = (dir_idx == 0);
      g.font(is_north ? "700 11px ui-monospace, monospace"
                      : "600 9px ui-monospace, monospace");
      g.fillStyle(is_north
                      ? rgbaCss(kAmberR, kAmberG, kAmberB, fade_edge)
                      : rgbaCss(kTextR, kTextG, kTextB, 0.90 * fade_edge));
      g.fillText(kDirs[dir_idx], tx, cy + 10.5);
    }
  }

  // Projected colored blips for Objective / Extraction / Ping entries.
  for (const HudRadarBlip& blip : s.radar_blips) {
    if (blip.kind != RadarBlipKind::Objective &&
        blip.kind != RadarBlipKind::Extraction &&
        blip.kind != RadarBlipKind::Ping) {
      continue;
    }
    const double rel_deg =
        std::atan2(blip.rel_right_m, blip.rel_forward_m) * (180.0 / kPi);
    if (std::abs(rel_deg) > half_span) {
      continue;
    }
    const double bx = center_x + (rel_deg / half_span) * usable_half_w;
    const double by = cy + 5.0;

    int br = kAmberR;
    int bg = kAmberG;
    int bb = kAmberB;
    if (blip.kind == RadarBlipKind::Objective) {
      br = kBlueR;
      bg = kBlueG;
      bb = kBlueB;
    } else if (blip.kind == RadarBlipKind::Extraction) {
      br = 82;
      bg = 194;
      bb = 122;
    }

    g.fillStyle(rgbaCss(br, bg, bb, 0.96));
    g.beginPath();
    g.arc(bx, by, 3.0, 0.0, kPi * 2.0, false);
    g.fill();
    g.strokeStyle("rgba(10, 14, 12, 0.90)");
    g.lineWidth(1.0);
    g.beginPath();
    g.arc(bx, by, 3.8, 0.0, kPi * 2.0, false);
    g.stroke();
  }

  // Center bearing caret & numeric readout box [045].
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.moveTo(center_x - 4.0, cy + ch - 1.0);
  g.lineTo(center_x + 4.0, cy + ch - 1.0);
  g.lineTo(center_x, cy + ch - 6.0);
  g.closePath();
  g.fill();

  int bearing_deg = static_cast<int>(std::lround(heading)) % 360;
  if (bearing_deg < 0) {
    bearing_deg += 360;
  }
  char bearing_buf[16];
  std::snprintf(bearing_buf, sizeof(bearing_buf), "[%03d]", bearing_deg);
  const double box_w = 42.0;
  const double box_h = 15.0;
  const double box_x = center_x - box_w * 0.5;
  const double box_y = cy + ch - 4.0;
  g.fillStyle(kPanelBgDeep);
  g.beginPath();
  g.roundRect(box_x, box_y, box_w, box_h, 3.0);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.78));
  g.lineWidth(1.0);
  g.beginPath();
  g.roundRect(box_x, box_y, box_w, box_h, 3.0);
  g.stroke();
  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
  g.fillText(bearing_buf, center_x, box_y + box_h * 0.5 + 0.5);

  // Compact Objective / Mode Bar directly below compass.
  static double pulse_clock = 0.0;
  pulse_clock += 0.18;
  const double pulse = 0.5 + 0.5 * std::sin(pulse_clock);

  const bool has_zones = !s.zones.empty();
  const bool is_extraction =
      !has_zones && (s.extraction_progress > 0.0 || s.mode_label == "EXTRACTION");

  const double obj_w = std::max(120.0, std::min(fw - 24.0, 380.0));
  const double obj_x = (fw - obj_w) * 0.5;
  // Step 12: a live raid event banner occupies the slot right under the compass,
  // so the objective / mode bar slides down cleanly beneath it.
  const double raid_banner_offset = s.raid_event_banner.empty() ? 0.0 : 28.0;
  const double obj_y = 68.0 + raid_banner_offset + mobTopStackOffset(s);
  const double pad_x = 10.0;
  const double pad_y = 6.0;
  const double header_h = 18.0;
  const double row_gap = 4.0;

  double content_h = header_h;
  double score_h = 0.0;
  double badges_h = 0.0;
  double victory_h = 0.0;
  double credits_h = 0.0;
  double ext_bar_h = 0.0;

  if (has_zones) {
    score_h = 16.0;
    badges_h = 22.0;
    victory_h = (s.winner_team >= 0) ? 20.0 : 0.0;
    content_h += row_gap + score_h + row_gap + badges_h;
    if (victory_h > 0.0) {
      content_h += row_gap + victory_h;
    }
  } else if (is_extraction) {
    credits_h = 16.0;
    ext_bar_h = (s.extraction_progress > 0.0) ? 11.0 : 0.0;
    content_h += row_gap + credits_h;
    if (ext_bar_h > 0.0) {
      content_h += row_gap + ext_bar_h;
    }
  }

  const double panel_h = pad_y * 2.0 + content_h;
  drawTacticalFrame(g, obj_x, obj_y, obj_w, panel_h, 5.0, is_extraction);

  double y = obj_y + pad_y;
  const std::string header = s.map_label + "  |  " + s.mode_label;
  g.font("700 11px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText(header, obj_x + obj_w * 0.5, y + header_h * 0.5 + 0.5);
  y += header_h + row_gap;

  if (has_zones) {
    g.fillStyle(kPanelInset);
    g.beginPath();
    g.roundRect(obj_x + pad_x, y, obj_w - pad_x * 2.0, score_h, 4.0);
    g.fill();

    const std::string score_text =
        "BLU " + std::to_string(static_cast<int>(std::lround(s.team0_score))) +
        "  |  RED " + std::to_string(static_cast<int>(std::lround(s.team1_score)));
    g.font("700 10px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.95));
    g.fillText(score_text, obj_x + obj_w * 0.5, y + score_h * 0.5 + 0.5);
    y += score_h + row_gap;

    const std::size_t n = std::min<std::size_t>(s.zones.size(), 6u);
    const double bs = 20.0;
    const double gap = 7.0;
    const double total_w = static_cast<double>(n) * bs +
                           static_cast<double>(n > 1u ? n - 1u : 0u) * gap;
    double bx = obj_x + (obj_w - total_w) * 0.5;
    const double by = y + (badges_h - bs) * 0.5;

    for (std::size_t i = 0; i < n; ++i) {
      const HudZoneBadge& z = s.zones[i];
      int cr = kMutedR;
      int cg = kMutedG;
      int cb = kMutedB;
      if (z.owner_team == 0) {
        cr = kBlueR;
        cg = kBlueG;
        cb = kBlueB;
      } else if (z.owner_team == 1) {
        cr = kCrimsonR;
        cg = kCrimsonG;
        cb = kCrimsonB;
      }

      g.fillStyle(rgbaCss(cr, cg, cb, 0.24));
      g.beginPath();
      g.roundRect(bx, by, bs, bs, 3.5);
      g.fill();

      const double prog = std::clamp(z.progress, -1.0, 1.0);
      const double mag = std::abs(prog);
      if (mag > 1e-4) {
        const double fill_h = bs * mag;
        const int fr = prog > 0.0 ? kBlueR : kCrimsonR;
        const int fg = prog > 0.0 ? kBlueG : kCrimsonG;
        const int fb = prog > 0.0 ? kBlueB : kCrimsonB;
        g.fillStyle(rgbaCss(fr, fg, fb, 0.62));
        g.beginPath();
        g.roundRect(bx + 1.5, by + bs - fill_h, bs - 3.0, std::max(2.0, fill_h - 1.5), 2.5);
        g.fill();
      }

      if (z.contested) {
        g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.55 + 0.45 * pulse));
        g.lineWidth(1.8);
      } else {
        g.strokeStyle(rgbaCss(cr, cg, cb, 0.92));
        g.lineWidth(1.2);
      }
      g.beginPath();
      g.roundRect(bx, by, bs, bs, 3.5);
      g.stroke();

      const std::string lbl = z.label.empty() ? std::to_string(i + 1u) : z.label;
      g.font("700 10px ui-monospace, monospace");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
      g.fillText(lbl, bx + bs * 0.5, by + bs * 0.5 + 0.5);

      bx += bs + gap;
    }
    y += badges_h;

    if (victory_h > 0.0) {
      y += row_gap;
      const bool victory = (s.winner_team == 0);
      const int vr = victory ? kBlueR : kCrimsonR;
      const int vg = victory ? kBlueG : kCrimsonG;
      const int vb = victory ? kBlueB : kCrimsonB;
      g.fillStyle(rgbaCss(vr, vg, vb, 0.28));
      g.beginPath();
      g.roundRect(obj_x + pad_x, y, obj_w - pad_x * 2.0, victory_h, 4.0);
      g.fill();
      g.strokeStyle(rgbaCss(vr, vg, vb, 0.92));
      g.lineWidth(1.2);
      g.beginPath();
      g.roundRect(obj_x + pad_x, y, obj_w - pad_x * 2.0, victory_h, 4.0);
      g.stroke();

      g.font("700 11px ui-monospace, monospace");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
      g.fillText(victory ? "VICTORY" : "DEFEAT", obj_x + obj_w * 0.5,
                 y + victory_h * 0.5 + 0.5);
    }
  } else if (is_extraction) {
    const std::string cred_text =
        "BACKPACK: " + std::to_string(s.backpack_credits) +
        " CR | BANKED: " + std::to_string(s.extracted_credits) + " CR";
    g.font("700 10px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
    g.fillText(cred_text, obj_x + obj_w * 0.5, y + credits_h * 0.5 + 0.5);
    y += credits_h;

    if (ext_bar_h > 0.0) {
      y += row_gap;
      const double bx = obj_x + pad_x;
      const double bw = obj_w - pad_x * 2.0;
      drawBar(g, bx, y, bw, ext_bar_h, s.extraction_progress, kStaminaR, kStaminaG,
              kStaminaB, 0.96);
    }
  }
  g.textAlign("left");
}

/**
 * Step 17: soft translucent biome / hazard footprints painted inside the
 * circular radar clip.
 *
 * Each `HudBiomeZoneMarker` is scaled by the live radar range so a 60 m sweep and
 * a 240 m sweep describe the same world footprint. The centre is rim-clamped and
 * the radius is clamped to `[2 px, draw_r]`, so a zone that sits far outside the
 * sweep still reads as a direction on the bezel instead of vanishing.
 */
void drawBiomeRadarZones(fs::Ctx2D& g, const CombatHudState& s, double cx,
                         double cy, double draw_r, double range) {
  if (!s.biome_hud_active || !(draw_r > 0.0) || !(range > 0.0)) {
    return;
  }
  for (const HudBiomeZoneMarker& zone : s.biome_radar_zones) {
    if (!std::isfinite(zone.rel_right_m) || !std::isfinite(zone.rel_forward_m) ||
        !std::isfinite(zone.radius_m)) {
      continue;
    }
    const HudRgb rgb = splitHexRgb(zone.color_hex);
    const double scale = draw_r / range;
    double zx = cx + zone.rel_right_m * scale;
    double zy = cy - zone.rel_forward_m * scale;
    const double dx = zx - cx;
    const double dy = zy - cy;
    const double dist = std::hypot(dx, dy);
    if (dist > draw_r && dist > 1e-6) {
      zx = cx + dx * (draw_r / dist);
      zy = cy + dy * (draw_r / dist);
    }
    const double zr = std::clamp(zone.radius_m * scale, 2.0, std::max(2.0, draw_r));

    // Deep Rift Chasm footprints read hotter and are ringed with a broken rim so
    // they never blend into a benign Electric / Acid biome patch.
    g.fillStyle(rgbaCss(rgb.r, rgb.g, rgb.b, zone.is_rift_chasm ? 0.26 : 0.17));
    g.beginPath();
    g.arc(zx, zy, zr, 0.0, kPi * 2.0, false);
    g.fill();

    g.strokeStyle(rgbaCss(rgb.r, rgb.g, rgb.b, zone.is_rift_chasm ? 0.78 : 0.58));
    g.lineWidth(zone.is_rift_chasm ? 1.3 : 1.0);
    if (zone.is_rift_chasm) {
      g.setLineDash({4.0, 3.0});
    }
    g.beginPath();
    g.arc(zx, zy, zr, 0.0, kPi * 2.0, false);
    g.stroke();
    if (zone.is_rift_chasm) {
      g.setLineDash({});
    }

    if (!zone.tag.empty() && zr >= 8.0) {
      g.font("700 7.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(rgb.r + 44, rgb.g + 32, rgb.b + 32, 0.96));
      g.fillText(zone.tag, zx, zy, std::max(10.0, zr * 1.7));
      g.textAlign("left");
    }
  }
}

void drawMinimapRadar(fs::Ctx2D& g, const CombatHudState& s, int w) {
  const double radar_size = 136.0;
  const double rx = std::max(8.0, static_cast<double>(w) - radar_size - 16.0);
  const double ry = 16.0;

  drawTacticalFrame(g, rx - 4.0, ry - 4.0, radar_size + 8.0, radar_size + 8.0, 6.0, false);

  const double cx = rx + radar_size * 0.5;
  const double cy = ry + radar_size * 0.5;
  const double radius = radar_size * 0.5 - 2.0;

  g.save();
  g.beginPath();
  g.arc(cx, cy, radius, 0.0, kPi * 2.0, false);
  g.clip();

  // Dark muted-olive radar background.
  g.fillStyle("rgba(14, 22, 16, 0.90)");
  g.fillRect(rx, ry, radar_size, radar_size);

  // Player forward FOV cone pointing up.
  const double cone_half = kPi * 0.22;
  const double cone_top = -kPi * 0.5;
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.16));
  g.beginPath();
  g.moveTo(cx, cy);
  g.arc(cx, cy, radius, cone_top - cone_half, cone_top + cone_half, false);
  g.closePath();
  g.fill();

  // Crosshairs & range rings.
  g.strokeStyle("rgba(116, 134, 102, 0.32)");
  g.lineWidth(1.0);
  g.beginPath();
  g.moveTo(cx, cy - radius);
  g.lineTo(cx, cy + radius);
  g.moveTo(cx - radius, cy);
  g.lineTo(cx + radius, cy);
  g.stroke();

  g.strokeStyle("rgba(116, 134, 102, 0.28)");
  g.beginPath();
  g.arc(cx, cy, radius * 0.5, 0.0, kPi * 2.0, false);
  g.stroke();
  g.beginPath();
  g.arc(cx, cy, radius * 0.84, 0.0, kPi * 2.0, false);
  g.stroke();

  // Color-coded radar blips.
  const double range = std::max(10.0, s.radar_range_m);
  const double draw_r = radius - 5.0;

  // Step 17: biome / season footprints sit under every objective blip so the
  // live markers always win the contrast fight.
  drawBiomeRadarZones(g, s, cx, cy, draw_r, range);

  for (const HudRadarBlip& blip : s.radar_blips) {
    double bx = cx + (blip.rel_right_m / range) * draw_r;
    double by = cy - (blip.rel_forward_m / range) * draw_r;
    const double dx = bx - cx;
    const double dy = by - cy;
    const double dist = std::hypot(dx, dy);
    if (dist > draw_r && dist > 1e-6) {
      bx = cx + dx * (draw_r / dist);
      by = cy + dy * (draw_r / dist);
    }

    int br = 92;
    int bg = 184;
    int bb = 120;
    double br_size = 2.8;
    if (blip.kind == RadarBlipKind::Friendly) {
      br = 96;
      bg = 184;
      bb = 128;
    } else if (blip.kind == RadarBlipKind::Hostile) {
      br = 224;
      bg = 68;
      bb = 60;
      br_size = 3.2;
    } else if (blip.kind == RadarBlipKind::Objective) {
      br = kAmberR;
      bg = kAmberG;
      bb = kAmberB;
      br_size = 3.4;
    } else if (blip.kind == RadarBlipKind::Extraction) {
      br = 84;
      bg = 198;
      bb = 126;
      br_size = 3.6;
    } else if (blip.kind == RadarBlipKind::Loot) {
      br = 214;
      bg = 196;
      bb = 112;
      br_size = 2.4;
    } else if (blip.kind == RadarBlipKind::Ping) {
      br = 248;
      bg = 178;
      bb = 62;
      br_size = 3.8;
    } else if (blip.kind == RadarBlipKind::Wildlife) {
      // Step 18: warm emerald / tan diamond for binocular-tagged game.
      br = 132;
      bg = 208;
      bb = 128;
      br_size = 3.0;
    } else if (blip.kind == RadarBlipKind::Carcass) {
      // Step 18: amber cross marker for a harvestable carcass.
      br = kAmberR;
      bg = 186;
      bb = 96;
      br_size = 2.8;
    }

    g.fillStyle(rgbaCss(br, bg, bb, 0.96));
    if (blip.kind == RadarBlipKind::Objective || blip.kind == RadarBlipKind::Ping ||
        blip.kind == RadarBlipKind::Wildlife) {
      // Tactical diamond for objectives, pings and spotted wildlife.
      g.beginPath();
      g.moveTo(bx, by - br_size);
      g.lineTo(bx + br_size, by);
      g.lineTo(bx, by + br_size);
      g.lineTo(bx - br_size, by);
      g.closePath();
      g.fill();
    } else if (blip.kind == RadarBlipKind::Carcass) {
      // Cross / plus marker reads as a downed body at radar scale.
      g.beginPath();
      g.roundRect(bx - br_size, by - 1.1, br_size * 2.0, 2.2, 0.8);
      g.fill();
      g.beginPath();
      g.roundRect(bx - 1.1, by - br_size, 2.2, br_size * 2.0, 0.8);
      g.fill();
    } else {
      g.beginPath();
      g.arc(bx, by, br_size, 0.0, kPi * 2.0, false);
      g.fill();
    }

    if (!blip.tag.empty() &&
        (blip.kind == RadarBlipKind::Objective ||
         blip.kind == RadarBlipKind::Extraction)) {
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
      g.fillText(blip.tag, bx, by - 6.5);
    }
  }

  // Center player chevron pointing forward (up).
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.beginPath();
  g.moveTo(cx, cy - 5.5);
  g.lineTo(cx + 4.2, cy + 4.2);
  g.lineTo(cx, cy + 2.0);
  g.lineTo(cx - 4.2, cy + 4.2);
  g.closePath();
  g.fill();

  // Step 19: Deep subterranean radar jamming until a BaunaMesh Relay is built.
  if (s.dungeon_hud_active && !s.dungeon_radar_online) {
    g.fillStyle("rgba(10, 14, 18, 0.78)");
    g.fillRect(rx, ry, radar_size, radar_size);
    g.fillStyle("rgba(248, 113, 113, 0.14)");
    for (double sy = ry; sy < ry + radar_size; sy += 5.0) {
      g.fillRect(rx, sy, radar_size, 1.5);
    }
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(252, 165, 165, 0.96)");
    g.fillText("RADAR JAMMED", cx, cy - 6.0);
    g.font("600 7.5px ui-monospace, monospace");
    g.fillStyle("rgba(186, 230, 253, 0.92)");
    g.fillText("BUILD MESH RELAY", cx, cy + 8.0);
    g.textAlign("left");
  }

  g.restore();

  // Outer radar ring stroke.
  g.strokeStyle("rgba(116, 134, 102, 0.68)");
  g.lineWidth(1.3);
  g.beginPath();
  g.arc(cx, cy, radius, 0.0, kPi * 2.0, false);
  g.stroke();

  // Compact telemetry footer below radar: CELL 0 | 18ms | AOI:6 | A-LIFE:2/4
  const long long rtt = static_cast<long long>(std::lround(s.rtt_ms));
  const std::string footer =
      s.cluster_cell_label + " | " + std::to_string(rtt) + "ms | AOI:" +
      std::to_string(s.aoi_entity_count) + " | A-LIFE:" +
      std::to_string(s.alife_online_squads) + "/" +
      std::to_string(s.alife_offline_squads);

  g.font("600 10px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  const double tw = g.measureText(footer).width;
  const double fw_box = std::min(static_cast<double>(w) - 24.0, tw + 16.0);
  const double fx = std::max(8.0, static_cast<double>(w) - 16.0 - fw_box);
  const double fy = ry + radar_size + 8.0;
  const double fh_box = 18.0;

  g.fillStyle(kPanelBgDeep);
  g.beginPath();
  g.roundRect(fx, fy, fw_box, fh_box, 3.5);
  g.fill();
  g.strokeStyle(s.is_networked_udp ? "rgba(84, 196, 142, 0.62)" : kBorderOliveSoft);
  g.lineWidth(1.0);
  g.beginPath();
  g.roundRect(fx, fy, fw_box, fh_box, 3.5);
  g.stroke();

  g.fillStyle(s.is_networked_udp ? rgbaCss(186, 236, 210, 0.96)
                                 : rgbaCss(kTextR, kTextG, kTextB, 0.94));
  g.fillText(footer, fx + 8.0, fy + fh_box * 0.5 + 0.5);
}

/**
 * Step 17: biome / region / season pill plus the Deep Rift Chasm warning strip.
 *
 * The pill tucks into the right column 6 px under the radar telemetry footer and
 * lines up with the footer's right margin, so it reads as one docked instrument
 * cluster. The header row is `[SEASON] BIOME`, the second row is the authored
 * `REGION LABEL`, and the compact modifier chips (`LOW-G`, `SNOW`, `SQUAD 6-8`,
 * `RIFT 1/3`) fill the remaining band on as many rows as they need without ever
 * spilling outside the pill.
 */
void drawBiomeHudPill(fs::Ctx2D& g, const CombatHudState& s, int w) {
  if (!s.biome_hud_active) {
    return;
  }
  const BiomePillDock dock = resolveBiomePillDock(s, w);
  const double pw = dock.w;
  const double px = dock.x;
  const double py = dock.y;
  const double ph = dock.h;

  const HudRgb accent = splitHexRgb(s.biome_accent_hex);

  g.fillStyle("rgba(10, 14, 12, 0.90)");
  g.beginPath();
  g.roundRect(px, py, pw, ph, 4.5);
  g.fill();
  g.strokeStyle(rgbaCss(accent.r, accent.g, accent.b, 0.72));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(px, py, pw, ph, 4.5);
  g.stroke();

  // Accent stripe marks the active biome palette on the leading edge.
  g.fillStyle(rgbaCss(accent.r, accent.g, accent.b, 0.94));
  g.beginPath();
  g.roundRect(px + 4.0, py + 6.0, 3.5, ph - 12.0, 1.6);
  g.fill();

  const double text_x = px + 11.0;
  const double inner_w = std::max(20.0, pw - 18.0);

  const std::string season =
      s.biome_season_name.empty() ? std::string("AUTUMN") : s.biome_season_name;
  const std::string biome =
      s.biome_name.empty() ? std::string("UNKNOWN BIOME") : s.biome_name;

  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(std::min(255, accent.r + 62), std::min(255, accent.g + 40),
                      std::min(255, accent.b + 40), 0.99));
  g.fillText("[" + season + "] " + biome, text_x, py + 11.0, inner_w);

  const std::string region =
      s.biome_region_label.empty() ? std::string("UNCHARTED REGION")
                                   : s.biome_region_label;
  g.font("600 8px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
  g.fillText(region, text_x, py + 22.0, inner_w);

  // Compact modifier chips, wrapped onto up to two rows.
  struct BiomeChip {
    std::string label;
    bool hot = false;
  };
  std::vector<BiomeChip> chips;
  if (s.biome_gravity_scale < 0.98 || s.biome_gravity_scale > 1.02) {
    chips.push_back(
        BiomeChip{s.biome_gravity_scale < 1.0 ? "LOW-G" : "HIGH-G",
                  s.biome_gravity_scale < 1.0});
  }
  if (s.biome_snow_cover > 0.05) {
    chips.push_back(BiomeChip{"SNOW", false});
  }
  if (static_cast<int>(s.biome_recommended_squad) >= 4) {
    const int lo = static_cast<int>(s.biome_recommended_squad);
    char sbuf[24];
    if (lo >= kBiomeMaxSquadSize) {
      std::snprintf(sbuf, sizeof(sbuf), "SQUAD %d+", kBiomeMaxSquadSize);
    } else {
      std::snprintf(sbuf, sizeof(sbuf), "SQUAD %d-%d", lo,
                    std::min(kBiomeMaxSquadSize, lo + 2));
    }
    chips.push_back(BiomeChip{sbuf, true});
  }
  if (s.biome_rift_lairs_total > 0) {
    const int total = s.biome_rift_lairs_total;
    const int cleared = std::clamp(s.biome_rift_lairs_cleared, 0, total);
    char rbuf[32];
    std::snprintf(rbuf, sizeof(rbuf), "RIFT %d/%d", cleared, total);
    chips.push_back(BiomeChip{rbuf, cleared >= total});
  }

  g.font("700 7.5px ui-monospace, monospace");
  double chip_x = text_x;
  double chip_y = py + 31.0;
  const double chip_h = 12.0;
  const double chip_gap = 3.0;
  for (const BiomeChip& chip : chips) {
    const double chip_w = g.measureText(chip.label).width + 9.0;
    if (chip_x + chip_w > text_x + inner_w) {
      chip_x = text_x;
      chip_y += chip_h + 2.0;
      if (chip_y + chip_h > py + ph - 3.0) {
        break;
      }
    }
    const int cr = chip.hot ? kAmberR : accent.r;
    const int cg = chip.hot ? kAmberG : accent.g;
    const int cb = chip.hot ? kAmberB : accent.b;
    g.fillStyle(rgbaCss(cr, cg, cb, 0.18));
    g.beginPath();
    g.roundRect(chip_x, chip_y, chip_w, chip_h, 2.5);
    g.fill();
    g.strokeStyle(rgbaCss(cr, cg, cb, 0.62));
    g.lineWidth(0.9);
    g.beginPath();
    g.roundRect(chip_x, chip_y, chip_w, chip_h, 2.5);
    g.stroke();
    g.textAlign("center");
    g.fillStyle(rgbaCss(234, 246, 236, 0.96));
    g.fillText(chip.label, chip_x + chip_w * 0.5, chip_y + chip_h * 0.5 + 0.5,
               chip_w - 3.0);
    g.textAlign("left");
    chip_x += chip_w + chip_gap;
  }

  if (!biomeRiftStripShownImpl(s)) {
    return;
  }

  // Deep Rift Chasm / biome hazard strip, pulsing crimson-to-amber beneath the
  // pill. It never competes with the Step-16 mob telegraph banner, which owns
  // the top-center slot and outranks every biome environmental warning.
  static double rift_clock = 0.0;
  rift_clock += 0.2;
  const double pulse = 0.5 + 0.5 * std::sin(rift_clock);
  const double sy = py + ph + kBiomeStackGap;
  const double sh = kBiomeRiftStripHeight;
  const int wr = static_cast<int>(std::lround(214.0 + 26.0 * pulse));
  const int wg = static_cast<int>(std::lround(84.0 + 78.0 * pulse));
  const int wb = static_cast<int>(std::lround(58.0 - 26.0 * pulse));
  const std::string strip_text = s.biome_warning_banner.empty()
                                     ? std::string("DEEP RIFT CHASM - LOW GRAVITY")
                                     : s.biome_warning_banner;

  g.fillStyle(rgbaCss(30, 10, 8, 0.90 + 0.06 * pulse));
  g.beginPath();
  g.roundRect(px, sy, pw, sh, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(wr, wg, wb, 0.76 + 0.22 * pulse));
  g.lineWidth(1.3 + 0.6 * pulse);
  g.beginPath();
  g.roundRect(px, sy, pw, sh, 4.0);
  g.stroke();

  // Paired pulsing hazard chevrons keep the strip legible without a banner.
  g.fillStyle(rgbaCss(wr, wg, wb, 0.90));
  for (int side = 0; side < 2; ++side) {
    const double cxc = (side == 0) ? (px + 9.0) : (px + pw - 9.0);
    const double dir = (side == 0) ? 1.0 : -1.0;
    g.beginPath();
    g.moveTo(cxc - dir * 3.0, sy + sh * 0.5 - 4.0);
    g.lineTo(cxc + dir * 1.6, sy + sh * 0.5);
    g.lineTo(cxc - dir * 3.0, sy + sh * 0.5 + 4.0);
    g.closePath();
    g.fill();
  }

  g.font("700 8px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(255, 232, 206, 0.94 + 0.05 * pulse));
  g.fillText(strip_text, px + pw * 0.5, sy + sh * 0.5 + 0.5, std::max(16.0, pw - 26.0));
  g.textAlign("left");
}

/**
 * Step 18: compact wind & hunting strip.
 *
 * Docked in the right column immediately beneath the Step-17 biome pill so the
 * radar -> biome -> wildlife stack reads as one instrument cluster. The header
 * row carries a tiny vector wind arrow rotated by `wind_relative_angle_rad`
 * (0 = wind blows with the player, pi = straight into the player's face), the
 * authored compass label, and an `UPWIND` / `DOWNWIND` scent tag. The second row
 * counts live wildlife and harvestable carcasses, the third row repeats the live
 * hunting prompt, and each live summary (hunting bag, ghillie badge) appends one
 * extra hunter row.
 */
void drawWildlifeHuntingStrip(fs::Ctx2D& g, const CombatHudState& s, int w) {
  if (!s.wildlife_hud_active) {
    return;
  }
  const WildlifeStripDock dock = resolveWildlifeStripDock(s, w);
  const double px = dock.x;
  const double py = dock.y;
  const double pw = dock.w;
  const double ph = dock.h;

  // Favorable upwind hunting is the whole point of the scent compass, so the tag
  // reads green when the wind carries the player's scent away from the game.
  const bool upwind = s.wind_favorable_upwind;
  const int ar = upwind ? kGreenR : kAmberR;
  const int ag = upwind ? kGreenG : kAmberG;
  const int ab = upwind ? kGreenB : kAmberB;

  g.fillStyle("rgba(10, 16, 12, 0.90)");
  g.beginPath();
  g.roundRect(px, py, pw, ph, 4.5);
  g.fill();
  g.strokeStyle(rgbaCss(ar, ag, ab, 0.70));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(px, py, pw, ph, 4.5);
  g.stroke();

  // Leading accent stripe repeats the biome pill's instrument language.
  g.fillStyle(rgbaCss(ar, ag, ab, 0.94));
  g.beginPath();
  g.roundRect(px + 4.0, py + 6.0, 3.5, ph - 12.0, 1.6);
  g.fill();

  // Wind arrow dial: a fixed ring with a rotating diamond-tipped vector.
  const double dial_cx = px + 16.0;
  const double dial_cy = py + 14.0;
  const double dial_r = 8.0;
  g.strokeStyle("rgba(116, 134, 102, 0.52)");
  g.lineWidth(1.0);
  g.beginPath();
  g.arc(dial_cx, dial_cy, dial_r, 0.0, kPi * 2.0, false);
  g.stroke();

  // `wind_relative_angle_rad` is the direction the wind blows toward, relative to
  // the player's forward look. Screen-up is forward, so the arrow is rotated by
  // `angle + pi/2` to map 0 rad (tailwind) onto straight down the screen.
  double wind_angle = s.wind_relative_angle_rad;
  if (!std::isfinite(wind_angle)) {
    wind_angle = 0.0;
  }
  g.save();
  g.translate(dial_cx, dial_cy);
  g.rotate(wind_angle - kPi * 0.5);
  g.fillStyle(rgbaCss(ar, ag, ab, 0.96));
  g.beginPath();
  g.moveTo(0.0, -dial_r + 1.5);
  g.lineTo(3.4, 1.6);
  g.lineTo(0.0, -0.4);
  g.lineTo(-3.4, 1.6);
  g.closePath();
  g.fill();
  g.fillStyle(rgbaCss(ar, ag, ab, 0.52));
  g.beginPath();
  g.moveTo(0.0, 0.6);
  g.lineTo(2.0, dial_r - 1.5);
  g.lineTo(-2.0, dial_r - 1.5);
  g.closePath();
  g.fill();
  g.restore();

  // Compass label plus the scent tag on the header row. The tag is measured first
  // so the label always stops short of it and never underlaps the chip.
  const double text_x = px + 29.0;
  const double inner_w = std::max(20.0, pw - 35.0);
  const char* tag = upwind ? "UPWIND" : "DOWNWIND";
  g.font("700 7px ui-monospace, monospace");
  const double tag_w = g.measureText(tag).width + 7.0;
  const double tag_h = 10.0;
  const double tag_x = px + pw - tag_w - 5.0;
  const double tag_y = py + 6.0;
  const bool show_tag = (tag_x > text_x + 34.0);
  const double label_w =
      show_tag ? std::max(20.0, tag_x - text_x - 4.0) : inner_w;

  g.font("700 8.5px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(232, 244, 230, 0.98));

  char wind_buf[64];
  if (!s.wind_compass_label.empty()) {
    std::snprintf(wind_buf, sizeof(wind_buf), "%s", s.wind_compass_label.c_str());
  } else {
    std::snprintf(wind_buf, sizeof(wind_buf), "WIND %.1fm/s",
                  std::max(0.0, s.wind_speed_mps));
  }
  g.fillText(wind_buf, text_x, py + 11.0, label_w);

  if (show_tag) {
    g.font("700 7px ui-monospace, monospace");
    g.fillStyle(rgbaCss(ar, ag, ab, 0.20));
    g.beginPath();
    g.roundRect(tag_x, tag_y, tag_w, tag_h, 2.0);
    g.fill();
    g.strokeStyle(rgbaCss(ar, ag, ab, 0.72));
    g.lineWidth(0.9);
    g.beginPath();
    g.roundRect(tag_x, tag_y, tag_w, tag_h, 2.0);
    g.stroke();
    g.textAlign("center");
    g.fillStyle(rgbaCss(238, 252, 238, 0.98));
    g.fillText(tag, tag_x + tag_w * 0.5, tag_y + tag_h * 0.5 + 0.5, tag_w - 2.0);
    g.textAlign("left");
  }

  // Wildlife / carcass counters.
  char count_buf[72];
  std::snprintf(count_buf, sizeof(count_buf), "WILDLIFE %zu  CARCASS %zu",
                s.alive_wildlife_count, s.harvestable_carcass_count);
  g.font("600 7.5px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.96));
  g.fillText(count_buf, text_x, py + 23.0, inner_w);

  // Hunting prompt line squeezed into the strip when the lower-center chip is
  // suppressed by a modal overlay or a dead player.
  if (!s.hunting_prompt.empty()) {
    g.font("700 7.5px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.94));
    g.fillText(s.hunting_prompt, px + 11.0, py + 34.0, std::max(20.0, pw - 18.0));
  }

  if (wildlifeHunterRowCountImpl(s) > 0) {
    // Hunter rows: one line for the hunting bag summary, one for the ghillie
    // badge, so neither string is ever truncated on the 168 px strip.
    const double chip_room = std::max(24.0, pw - 16.0);
    double row_y = py + kWildlifeStripHeight + 1.0;
    if (s.hunting_trophies_carried > 0u) {
      char bag_buf[96];
      std::snprintf(bag_buf, sizeof(bag_buf), "BAG %.1fkg | %u TROPHIES | %ucr",
                    std::max(0.0, s.hunting_bag_weight_kg),
                    static_cast<unsigned>(s.hunting_trophies_carried),
                    static_cast<unsigned>(s.hunting_bag_value_credits));
      g.font("700 7.5px ui-monospace, monospace");
      const double bw = std::min(chip_room, g.measureText(bag_buf).width + 10.0);
      g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.18));
      g.beginPath();
      g.roundRect(px + 8.0, row_y, bw, 11.5, 2.0);
      g.fill();
      g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.62));
      g.lineWidth(0.9);
      g.beginPath();
      g.roundRect(px + 8.0, row_y, bw, 11.5, 2.0);
      g.stroke();
      g.textAlign("center");
      g.fillStyle(rgbaCss(250, 236, 196, 0.98));
      g.fillText(bag_buf, px + 8.0 + bw * 0.5, row_y + 6.0, bw - 4.0);
      g.textAlign("left");
      row_y += kWildlifeBagRowHeight;
    }
    if (s.ghillie_buff_s > 0.0) {
      char gh_buf[40];
      std::snprintf(gh_buf, sizeof(gh_buf), "GHILLIE %.0fs",
                    std::max(0.0, s.ghillie_buff_s));
      g.font("700 7.5px ui-monospace, monospace");
      const double gw = std::min(chip_room, g.measureText(gh_buf).width + 10.0);
      g.fillStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.22));
      g.beginPath();
      g.roundRect(px + 8.0, row_y, gw, 11.5, 2.0);
      g.fill();
      g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.74));
      g.lineWidth(0.9);
      g.beginPath();
      g.roundRect(px + 8.0, row_y, gw, 11.5, 2.0);
      g.stroke();
      g.textAlign("center");
      g.fillStyle(rgbaCss(230, 252, 236, 0.98));
      g.fillText(gh_buf, px + 8.0 + gw * 0.5, row_y + 6.0, gw - 4.0);
      g.textAlign("left");
    }
  }
  g.textAlign("left");
}

/**
 * Step 18: toxic-green spider-venom edge vignette plus a compact `VENOM!` chip.
 *
 * Only arms above `venom_intensity > 0.02`, so a clean hunt paints exactly zero
 * extra pixels over the Step-17 HUD.
 */
void drawVenomVignette(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double venom = std::clamp(s.venom_intensity, 0.0, 1.0);
  if (venom <= 0.02) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  if (fw <= 0.0 || fh <= 0.0) {
    return;
  }

  static double venom_clock = 0.0;
  venom_clock += 0.19;
  const double pulse = 0.5 + 0.5 * std::sin(venom_clock);

  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double inner_r = std::min(fw, fh) * (0.46 - 0.10 * venom);
  const double outer_r = std::hypot(fw * 0.5, fh * 0.5);

  // Sickly green rim that creeps inward as the venom load climbs.
  const fs::CanvasGradient vig =
      g.createRadialGradient(cx, cy, inner_r, cx, cy, outer_r);
  vig.addColorStop(0.0, rgbaCss(96, 206, 64, 0.0));
  vig.addColorStop(0.55, rgbaCss(104, 208, 68, 0.16 * venom * (0.7 + 0.3 * pulse)));
  vig.addColorStop(1.0, rgbaCss(46, 132, 32, 0.62 * venom * (0.78 + 0.22 * pulse)));
  g.fillStyle(vig);
  g.fillRect(0.0, 0.0, fw, fh);

  // Sparse rising spore flecks keep the vignette organic without noise.
  for (int i = 0; i < 12; ++i) {
    const double seed = static_cast<double>((i * 2654435761u) % 991u) / 991.0;
    const double spore_x = seed * fw;
    const double spore_y =
        fh - std::fmod(venom_clock * (18.0 + seed * 26.0) + seed * fh, fh);
    g.fillStyle(rgbaCss(158, 246, 108, (0.10 + 0.14 * pulse) * venom));
    g.beginPath();
    g.arc(spore_x, spore_y, 1.2 + seed * 1.8, 0.0, kPi * 2.0, false);
    g.fill();
  }

  const std::string text = "VENOM! [H] MEDKIT / ANTIDOTE";
  g.font("700 10px ui-monospace, monospace");
  const double tw = g.measureText(text).width;
  // Wide enough for the whole readout, but never wider than the viewport allows
  // beside the left-edge gutter.
  const double bw =
      std::clamp(tw + 36.0, 150.0, std::max(150.0, std::min(280.0, fw - 32.0)));
  const double bh = 22.0;
  // Left column, docked in the free strip directly above the vitals panel so it
  // never collides with the squad frame above or the stance pills to the right.
  const double bx = 16.0;
  const double by = std::max(24.0, fh - 130.0);
  const double text_w_budget = std::max(60.0, bw - 34.0);

  g.fillStyle(rgbaCss(14, 34, 10, 0.90 + 0.06 * pulse));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.fill();
  g.strokeStyle(rgbaCss(138, 226, 74, 0.70 + 0.26 * pulse));
  g.lineWidth(1.2 + 0.8 * pulse);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.stroke();

  // Paired venom drip pips flank the readout.
  g.fillStyle(rgbaCss(158, 246, 108, 0.86 + 0.12 * pulse));
  for (int side = 0; side < 2; ++side) {
    const double dx = (side == 0) ? (bx + 10.0) : (bx + bw - 10.0);
    g.beginPath();
    g.arc(dx, by + bh * 0.5 - 2.5, 2.0, 0.0, kPi * 2.0, false);
    g.fill();
    g.beginPath();
    g.moveTo(dx - 1.6, by + bh * 0.5 + 1.0);
    g.lineTo(dx + 1.6, by + bh * 0.5 + 1.0);
    g.lineTo(dx, by + bh * 0.5 + 5.5);
    g.closePath();
    g.fill();
  }

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(206, 252, 158, 0.94 + 0.05 * pulse));
  g.fillText(text, bx + bw * 0.5, by + bh * 0.5 + 0.5, text_w_budget);
  g.textAlign("left");
}

/**
 * Step 18: top-center amber/red wildlife threat banner (bear rear-up, wolf pack
 * howl, boar charge). It never competes with the Step-16 mob telegraph banner,
 * which owns the same slot and outranks a natural hazard.
 */
void drawWildlifeWarningBanner(fs::Ctx2D& g, const CombatHudState& s, int w) {
  if (s.wildlife_warning_banner.empty() || !s.mob_warning_banner.empty()) {
    return;
  }
  const double fw = static_cast<double>(w);

  static double warn_clock = 0.0;
  warn_clock += 0.17;
  const double pulse = 0.5 + 0.5 * std::sin(warn_clock);

  // Stacks under the Step-16 combat stack so the apex boss bar keeps its slot.
  const double raid_offset = s.raid_event_banner.empty() ? 0.0 : 28.0;
  const double by = kMobStackTopY + raid_offset + mobTopStackOffset(s);

  const double bh = kMobWarnBarH;
  g.font("700 11px ui-monospace, monospace");
  const double text_w = g.measureText(s.wildlife_warning_banner).width;
  const double bw = std::min(fw - 24.0, std::max(240.0, text_w + 54.0));
  const double bx = (fw - bw) * 0.5;

  const int wr = static_cast<int>(std::lround(226.0 + 24.0 * pulse));
  const int wg = static_cast<int>(std::lround(150.0 + 62.0 * pulse));
  const int wb = static_cast<int>(std::lround(58.0 - 24.0 * pulse));

  g.fillStyle(rgbaCss(34, 22, 8, 0.90 + 0.08 * pulse));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.fill();
  g.strokeStyle(rgbaCss(wr, wg, wb, 0.74 + 0.24 * pulse));
  g.lineWidth(1.4 + 0.9 * pulse);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.stroke();

  g.fillStyle(rgbaCss(wr, wg, wb, 0.88 + 0.10 * pulse));
  for (int side = 0; side < 2; ++side) {
    const double cx = (side == 0) ? (bx + 13.0) : (bx + bw - 13.0);
    const double dir = (side == 0) ? 1.0 : -1.0;
    g.beginPath();
    g.moveTo(cx - dir * 4.0, by + bh * 0.5 - 5.5);
    g.lineTo(cx + dir * 2.0, by + bh * 0.5);
    g.lineTo(cx - dir * 4.0, by + bh * 0.5 + 5.5);
    g.closePath();
    g.fill();
  }

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(255, 238, 200, 0.94 + 0.05 * pulse));
  g.fillText(s.wildlife_warning_banner, bx + bw * 0.5, by + bh * 0.5 + 0.5,
             bw - 44.0);
  g.textAlign("left");
}

/**
 * Step 18: lower-center hunting interaction chip (`[E] FIELD DRESS ROE DEER`).
 *
 * It sits on the same baseline as the Step-8 `interact_prompt` chip and slides
 * one row up when both are live, so the two prompts never overlap.
 */
void drawHuntingPrompt(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (s.hunting_prompt.empty() || s.player_dead) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  if (fw <= 0.0 || fh <= 0.0) {
    return;
  }

  g.font("700 10.5px ui-monospace, monospace");
  const double tw = g.measureText(s.hunting_prompt).width;
  const double bw = std::min(fw - 24.0, std::max(178.0, tw + 26.0));
  const double bh = 24.0;
  const double bx = (fw - bw) * 0.5;
  // The Step-8 interaction chip owns `fh * 0.5 + 66`; the hunting chip keeps that
  // baseline alone and slides one row up whenever both prompts are live, so the
  // two chips are always readable at the same time.
  double by = std::max(84.0, fh * 0.5 + 66.0);
  if (!s.interact_prompt.empty() && !s.player_dead) {
    by = std::max(76.0, by - (bh + 6.0));
  }

  g.fillStyle("rgba(16, 28, 16, 0.92)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.fill();
  g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.92));
  g.lineWidth(1.3);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.stroke();

  // Small field-knife tick on the leading edge marks the hunting lane.
  g.fillStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.92));
  g.beginPath();
  g.roundRect(bx + 6.0, by + 5.0, 3.0, bh - 10.0, 1.4);
  g.fill();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(224, 252, 226, 0.98));
  g.fillText(s.hunting_prompt, bx + bw * 0.5 + 2.0, by + bh * 0.5 + 0.5, bw - 18.0);
  g.textAlign("left");
}

void drawSquadFrame(fs::Ctx2D& g, const CombatHudState& s) {
  const double px = 16.0;
  const double py = 16.0;
  const double pw = 210.0;
  const double header_h = 22.0;
  const double row_h = 32.0;
  const double gap = 4.0;

  const std::size_t count = std::min<std::size_t>(s.squad_members.size(), 4u);
  const double panel_h = header_h + 4.0 + (count > 0u ? (static_cast<double>(count) * row_h +
                                                         static_cast<double>(count - 1u) * gap + 6.0)
                                                      : 12.0);

  drawTacticalFrame(g, px, py, pw, panel_h, 5.0, false);

  g.font("700 10px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText("SQUAD // MMO", px + 10.0, py + header_h * 0.5 + 4.0);

  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(0.9);
  g.beginPath();
  g.moveTo(px + 8.0, py + header_h + 3.0);
  g.lineTo(px + pw - 8.0, py + header_h + 3.0);
  g.stroke();

  double y = py + header_h + 7.0;
  for (std::size_t i = 0; i < count; ++i) {
    const HudSquadMember& m = s.squad_members[i];
    g.fillStyle(kPanelInset);
    g.beginPath();
    g.roundRect(px + 6.0, y, pw - 12.0, row_h, 3.5);
    g.fill();

    g.strokeStyle(m.alive ? kBorderOliveSoft : rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.80));
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(px + 6.0, y, pw - 12.0, row_h, 3.5);
    g.stroke();

    // Callsign + leader marker.
    std::string title = m.callsign;
    if (m.is_leader) {
      title = "[L] " + title;
    }
    g.font("700 11px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(m.alive ? rgbaCss(kTextR, kTextG, kTextB, 0.96)
                        : rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.92));
    g.fillText(title, px + 12.0, y + 10.0);

    // Distance readout on right.
    const std::string dist_text =
        std::to_string(static_cast<int>(std::lround(m.distance_m))) + "m";
    g.font("600 10px ui-monospace, monospace");
    g.textAlign("right");
    if (!m.alive) {
      g.fillStyle(rgbaCss(232, 82, 74, 0.96));
      g.fillText("[DOWN]", px + pw - 12.0, y + 10.0);
    } else {
      g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
      g.fillText(dist_text, px + pw - 12.0, y + 10.0);
    }

    // Micro HP & armor bars along bottom of squad row.
    if (m.alive) {
      const double bar_w = (pw - 28.0) * 0.5 - 2.0;
      const double bar_y = y + 21.0;
      drawBar(g, px + 12.0, bar_y, bar_w, 5.0, static_cast<double>(m.health_ratio),
              kCrimsonR, kCrimsonG, kCrimsonB, 0.94);
      drawBar(g, px + 12.0 + bar_w + 4.0, bar_y, bar_w, 5.0,
              static_cast<double>(m.armor_ratio), kBlueR, kBlueG, kBlueB, 0.94);
    }
    y += row_h + gap;
  }
  g.textAlign("left");
}

void drawVitalsAndLog(fs::Ctx2D& g, const CombatHudState& s, int h) {
  const double fh = static_cast<double>(h);
  const double px = 16.0;
  const double vw = 244.0;
  const double vh = 86.0;
  const double vy = std::max(16.0, fh - vh - 16.0);

  drawTacticalFrame(g, px, vy, vw, vh, 5.0, false);

  const double hp = std::max(0.0, static_cast<double>(s.health));
  const double max_hp = std::max(0.0, static_cast<double>(s.max_health));
  const double hp_frac = max_hp > 0.0 ? std::clamp(hp / max_hp, 0.0, 1.0) : 0.0;

  const double ar = std::max(0.0, static_cast<double>(s.armor));
  const double max_ar = std::max(0.0, static_cast<double>(s.max_armor));
  const double ar_frac = max_ar > 0.0 ? std::clamp(ar / max_ar, 0.0, 1.0) : 0.0;

  const double st = std::max(0.0, static_cast<double>(s.stamina));
  const double max_st = std::max(0.0, static_cast<double>(s.max_stamina));
  const double st_frac = max_st > 0.0 ? std::clamp(st / max_st, 0.0, 1.0) : 1.0;

  // Vitals header with quick consumable counts.
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
  g.fillText("VITALS", px + 10.0, vy + 11.0);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
  g.fillText("PLT:" + std::to_string(s.armor_plates) + " MED:" +
                 std::to_string(s.medkits),
             px + vw - 10.0, vy + 11.0);

  const double bar_x = px + 56.0;
  const double bar_w = vw - 100.0;
  const double bar_h = 9.0;

  // HP row (crimson).
  const double hp_y = vy + 28.0;
  g.font("700 10px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.92));
  g.fillText("HP", px + 10.0, hp_y);
  drawBar(g, bar_x, hp_y - bar_h * 0.5, bar_w, bar_h, hp_frac, kCrimsonR, kCrimsonG, kCrimsonB);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.98));
  g.fillText(std::to_string(static_cast<int>(std::lround(hp))), px + vw - 10.0, hp_y);

  // Armor row (steel-blue).
  const double ar_y = vy + 48.0;
  g.textAlign("left");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.92));
  g.fillText("ARMOR", px + 10.0, ar_y);
  drawBar(g, bar_x, ar_y - bar_h * 0.5, bar_w, bar_h, ar_frac, kBlueR, kBlueG, kBlueB);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kBlueR, kBlueG, kBlueB, 0.98));
  g.fillText(std::to_string(static_cast<int>(std::lround(ar))), px + vw - 10.0, ar_y);

  // Stamina row (olive-gold).
  const double st_y = vy + 68.0;
  g.textAlign("left");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.92));
  g.fillText("STAM", px + 10.0, st_y);
  drawBar(g, bar_x, st_y - bar_h * 0.5, bar_w, bar_h, st_frac, kStaminaR, kStaminaG, kStaminaB);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kStaminaR, kStaminaG, kStaminaB, 0.96));
  g.fillText(std::to_string(static_cast<int>(std::lround(st))), px + vw - 10.0, st_y);

  // MMO System / Combat Log panel directly above vitals stack.
  const double lw = 292.0;
  const std::size_t max_chat_lines = 3u;
  const std::size_t chat_count =
      std::min(max_chat_lines, s.chat_lines.size());
  const double chat_block_h =
      (chat_count > 0u)
          ? (8.0 + static_cast<double>(chat_count) * 15.0)
          : 0.0;
  const double lh = 104.0 + chat_block_h;
  const double ly = std::max(24.0, vy - lh - 10.0);

  drawTacticalFrame(g, px, ly, lw, lh, 5.0, false);

  // Header channel tabs.
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
  g.fillText("[ALL]", px + 8.0, ly + 11.0);
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.82));
  g.fillText("[SQUAD]", px + 44.0, ly + 11.0);
  g.fillText("[COMBAT]", px + 92.0, ly + 11.0);
  g.fillText("[LOOT]", px + 148.0, ly + 11.0);

  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(0.9);
  g.beginPath();
  g.moveTo(px + 6.0, ly + 20.0);
  g.lineTo(px + lw - 6.0, ly + 20.0);
  g.stroke();

  // Console log lines from kill_feed (newest at bottom).
  const double line_h = 17.0;
  const double log_top = ly + 24.0;
  const std::size_t max_lines = 4u;
  const std::size_t n = std::min(max_lines, s.kill_feed.size());
  if (n == 0u) {
    g.font("500 10px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.56));
    g.fillText("NO SYSTEM / COMBAT LOG ENTRIES", px + 10.0, log_top + 8.0);
  } else {
    const std::size_t start = s.kill_feed.size() - n;
    for (std::size_t i = 0; i < n; ++i) {
      const KillFeedEntry& entry = s.kill_feed[start + i];
      if (entry.lifetime_s <= 0.0 || entry.age_s >= entry.lifetime_s) {
        continue;
      }
      const double rem = std::clamp(1.0 - (entry.age_s / entry.lifetime_s), 0.0, 1.0);
      const double alpha = std::clamp(0.28 + 0.72 * rem, 0.28, 1.0);
      const double row_y = log_top + static_cast<double>(i) * line_h;

      g.fillStyle(entry.is_headshot ? rgbaCss(246, 74, 68, alpha)
                                    : rgbaCss(kTextR, kTextG, kTextB, 0.90 * alpha));
      g.font(entry.is_headshot ? "700 10px ui-monospace, monospace"
                               : "500 10px ui-monospace, monospace");
      g.textAlign("left");
      g.fillText(entry.text, px + 10.0, row_y + 7.0, lw - 20.0);
    }
  }

  // Step 11: live chat lines rendered cleanly under the system log.
  if (chat_count > 0u) {
    const double divider_y = log_top + 4.0 * line_h + 2.0;
    g.strokeStyle(kBorderOliveSoft);
    g.lineWidth(0.9);
    g.beginPath();
    g.moveTo(px + 6.0, divider_y);
    g.lineTo(px + lw - 6.0, divider_y);
    g.stroke();

    const std::size_t chat_start = s.chat_lines.size() - chat_count;
    for (std::size_t i = 0; i < chat_count; ++i) {
      const std::string& chat = s.chat_lines[chat_start + i];
      const double row_y = divider_y + 7.0 + static_cast<double>(i) * 15.0;
      g.font("600 9.5px ui-monospace, monospace");
      g.textAlign("left");
      g.fillStyle(rgbaCss(186, 222, 246, 0.94));
      g.fillText(chat, px + 10.0, row_y + 5.0, lw - 20.0);
    }
  }
  g.textAlign("left");
}

void drawQuickHotbar(fs::Ctx2D& g,
                     const CombatHudState& s,
                     const std::unordered_map<std::string, fs::Image>& icons,
                     int w,
                     int h) {
  std::array<HudQuickSlot, 6> slots{};
  for (int i = 0; i < 6; ++i) {
    slots[static_cast<std::size_t>(i)].slot_number = i + 1;
  }

  if (s.quick_slots.empty()) {
    slots[0].label = "BOLT";
    slots[0].icon_key = "bolt_action_rifle_7_62";
    slots[0].count = -1;
    slots[0].active = true;
    slots[1].label = "CARB";
    slots[1].icon_key = "carbine_556";
    slots[1].count = -1;
    slots[2].label = "PISTOL";
    slots[2].icon_key = "pistol_9mm";
    slots[2].count = -1;
    slots[3].label = "PLATE";
    slots[3].icon_key = "armor_plate";
    slots[3].count = static_cast<int>(s.armor_plates);
    slots[4].label = "MEDKIT";
    slots[4].icon_key = "medical_box";
    slots[4].count = static_cast<int>(s.medkits);
    slots[5].label = "SMOKE";
    slots[5].icon_key = "smoke_can";
    slots[5].count = -1;
  } else {
    bool any_active = false;
    for (const HudQuickSlot& q : s.quick_slots) {
      if (q.slot_number >= 1 && q.slot_number <= 6) {
        slots[static_cast<std::size_t>(q.slot_number - 1)] = q;
        if (q.active) {
          any_active = true;
        }
      }
    }
    if (!any_active) {
      slots[0].active = true;
    }
  }

  const double slot_size = 48.0;
  const double gap = 6.0;
  const double total_w = 6.0 * slot_size + 5.0 * gap;
  const double hx = (static_cast<double>(w) - total_w) * 0.5;
  const double hy = std::max(16.0, static_cast<double>(h) - slot_size - 16.0);

  for (std::size_t i = 0; i < slots.size(); ++i) {
    const HudQuickSlot& q = slots[i];
    const double x = hx + static_cast<double>(i) * (slot_size + gap);

    drawTacticalFrame(g, x, hy, slot_size, slot_size, 4.0, q.active);

    // Cooldown / activation fill overlay.
    const double cd = std::clamp(q.cooldown_ratio, 0.0, 1.0);
    if (cd > 0.01) {
      const double fill_h = (slot_size - 4.0) * cd;
      g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.34));
      g.beginPath();
      g.roundRect(x + 2.0, hy + slot_size - 2.0 - fill_h, slot_size - 4.0,
                  fill_h, 2.5);
      g.fill();
    }

    // Draw baked 3D studio PNG icon when loaded, else fallback to concise label.
    bool drew_icon = false;
    if (!q.icon_key.empty()) {
      const auto it = icons.find(q.icon_key);
      if (it != icons.end() && it->second) {
        const double icon_pad = 7.0;
        const double icon_size = slot_size - icon_pad * 2.0;
        g.drawImage(it->second, x + icon_pad, hy + icon_pad + 1.0,
                    icon_size, icon_size);
        drew_icon = true;
      }
    }

    // Slot key number badge top-left [1]..[6].
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(q.active ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.98)
                         : rgbaCss(kMutedR, kMutedG, kMutedB, 0.88));
    g.fillText("[" + std::to_string(q.slot_number) + "]", x + 3.5, hy + 8.5);

    if (!drew_icon) {
      std::string lbl = q.label.empty() ? "SLOT" : q.label;
      if (lbl.size() > 6u) {
        lbl.resize(6u);
      }
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
      g.fillText(lbl, x + slot_size * 0.5, hy + slot_size * 0.54);
    }

    // Stack count bottom-right.
    if (q.count >= 0) {
      g.font("700 10px ui-monospace, monospace");
      g.textAlign("right");
      g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
      g.fillText(std::to_string(q.count), x + slot_size - 4.0, hy + slot_size - 8.0);
    }
  }
  g.textAlign("left");
}

void drawWeaponPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double pw = 264.0;
  const double ph = 92.0;
  const double px = std::max(8.0, static_cast<double>(w) - pw - 16.0);
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

  drawTacticalFrame(g, px, py, pw, ph, 5.0, false);

  // Weapon name.
  g.font("700 12px ui-monospace, monospace");
  g.textBaseline("middle");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText(s.weapon_name, px + 10.0, py + 14.0);

  // Fire mode badge.
  const std::string mode_text = fireModeLabel(s.fire_mode);
  const double badge_w = 46.0;
  const double badge_h = 16.0;
  const double badge_x = px + pw - badge_w - 10.0;
  const double badge_y = py + 6.0;
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.20));
  g.beginPath();
  g.roundRect(badge_x, badge_y, badge_w, badge_h, 3.0);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.82));
  g.lineWidth(1.0);
  g.beginPath();
  g.roundRect(badge_x, badge_y, badge_w, badge_h, 3.0);
  g.stroke();
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
  g.fillText(mode_text, badge_x + badge_w * 0.5, badge_y + badge_h * 0.5 + 0.5);

  // Caliber label underneath weapon name.
  const std::string cal = s.caliber_label.empty() ? "5.56x45" : s.caliber_label;
  const std::string ammo_lbl = s.ammo_type_label.empty() ? "FMJ" : s.ammo_type_label;
  const int zero_m = static_cast<int>(std::lround(std::max(0.0, s.zeroing_m)));
  g.font("600 9px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
  g.fillText("CAL " + cal + " | " + ammo_lbl, px + 10.0, py + 27.0);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.95));
  g.fillText("ZERO " + std::to_string(zero_m) + "M", px + pw - 10.0, py + 27.0);
  g.textAlign("left");

  // Large magazine + 1 / reserve readout.
  const bool low_ammo = (s.ammo_in_mag <= 5);
  const bool empty_ammo = (s.ammo_in_mag == 0 && !s.round_in_chamber);
  const int ammo_r = empty_ammo ? kCrimsonR : (low_ammo ? kAmberR : kTextR);
  const int ammo_g = empty_ammo ? kCrimsonG : (low_ammo ? kAmberG : kTextG);
  const int ammo_b = empty_ammo ? kCrimsonB : (low_ammo ? kAmberB : kTextB);

  std::string mag_text = std::to_string(s.ammo_in_mag);
  if (s.round_in_chamber) {
    mag_text += "+1";
  }

  g.font("700 23px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(ammo_r, ammo_g, ammo_b, 0.98));
  g.fillText(mag_text, px + 10.0, py + 45.0);

  const double mag_w = g.measureText(mag_text).width;
  const std::string reserve_text = "/ " + std::to_string(s.reserve_ammo);
  g.font("600 13px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.95));
  g.fillText(reserve_text, px + 10.0 + mag_w + 8.0, py + 48.0);

  // Weapon Condition micro-bar (COND 96%).
  const double cond = std::clamp(s.weapon_condition, 0.0, 1.0);
  const int cond_pct = static_cast<int>(std::lround(cond * 100.0));
  int cr = 78;
  int cg = 194;
  int cb = 128;
  if (s.weapon_jammed || cond < 0.35) {
    cr = kCrimsonR;
    cg = kCrimsonG;
    cb = kCrimsonB;
  } else if (cond < 0.75) {
    cr = kAmberR;
    cg = kAmberG;
    cb = kAmberB;
  }
  char cond_buf[32];
  std::snprintf(cond_buf, sizeof(cond_buf), "COND %d%%", cond_pct);
  g.font("700 8px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(cr, cg, cb, 0.96));
  g.fillText(cond_buf, px + 10.0, py + 65.0);
  drawBar(g, px + 58.0, py + 62.5, 82.0, 5.0, cond, cr, cg, cb, 0.96);

  // Equipped attachment strip at bottom-right above reload bar.
  std::string summary = s.attachment_summary.empty() ? "STOCK" : s.attachment_summary;
  std::string att_text;
  if (!summary.empty() && summary.front() == '[') {
    att_text = summary;
  } else {
    att_text = "[" + summary + "]";
  }
  if (att_text.size() > 16u) {
    att_text.resize(15u);
    att_text.back() = ']';
  }
  g.font("600 8px ui-monospace, monospace");
  g.textAlign("right");
  g.fillStyle(rgbaCss(kBlueR, kBlueG, kBlueB, 0.96));
  g.fillText(att_text, px + pw - 10.0, py + 65.0);

  // Reload progress bar.
  if (isReloadingPhase(s.weapon_phase, s.reload_progress)) {
    const double progress = std::clamp(s.reload_progress, 0.0, 1.0);
    const double rx = px + 10.0;
    const double rw = pw - 20.0;
    const double ry = py + ph - 5.0;
    drawBar(g, rx, ry, rw, 4.0, progress, kAmberR, kAmberG, kAmberB, 0.96);
  }
  g.textAlign("left");
}

void drawConsumableProgressBar(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!(s.consumable_progress > 0.0)) {
    return;
  }
  const double prog = std::clamp(s.consumable_progress, 0.0, 1.0);
  const double bw = std::min(220.0, static_cast<double>(w) - 32.0);
  const double bh = 14.0;
  const double bx = (static_cast<double>(w) - bw) * 0.5;
  const double by = std::max(100.0, static_cast<double>(h) * 0.5 + 56.0);
  const std::string label =
      s.consumable_label.empty() ? "USING ITEM" : s.consumable_label;

  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText(label, bx + bw * 0.5, std::max(14.0, by - 9.0));

  drawTacticalFrame(g, bx - 3.0, by - 3.0, bw + 6.0, bh + 6.0, 4.0, true);
  drawBar(g, bx, by, bw, bh, prog, kAmberR, kAmberG, kAmberB, 0.96);
  g.textAlign("left");
}

void drawInventoryModal(fs::Ctx2D& g,
                        const CombatHudState& s,
                        const std::unordered_map<std::string, fs::Image>& icons,
                        int w,
                        int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const InventoryModalLayout layout = computeInventoryModalLayout(w, h);

  // Dim gameplay backdrop behind modal.
  g.fillStyle("rgba(6, 9, 8, 0.72)");
  g.fillRect(0.0, 0.0, fw, fh);

  const double mx = layout.modal.x;
  const double my = layout.modal.y;
  const double mw = layout.modal.w;
  const double mh = layout.modal.h;

  // Modal base window.
  g.fillStyle("rgba(14, 19, 17, 0.96)");
  g.beginPath();
  g.roundRect(mx, my, mw, mh, 7.0);
  g.fill();
  g.strokeStyle(kBorderOlive);
  g.lineWidth(1.6);
  g.beginPath();
  g.roundRect(mx, my, mw, mh, 7.0);
  g.stroke();

  // Top header strip.
  const double header_h = std::max(26.0, std::min(38.0, mh * 0.075));
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.16));
  g.beginPath();
  g.roundRect(mx + 2.0, my + 2.0, mw - 4.0, header_h, 5.0);
  g.fill();
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.roundRect(mx + 10.0, my + header_h * 0.5 - 5.0, 4.0, 10.0, 1.5);
  g.fill();

  g.font(mw < 520.0 ? "700 10.5px ui-monospace, monospace"
                     : "700 12px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  const std::string modal_title = (mw < 520.0)
                                      ? "TACTICAL OPS"
                                      : "TACTICAL INVENTORY / MARKET / MAIL / QUESTS / HIDEOUT";
  const double close_x = layout.close_button.x;
  const double title_max_w = std::max(60.0, (close_x - mx) - 24.0);
  g.fillText(modal_title, mx + 20.0, my + header_h * 0.5 + 0.5, title_max_w);

  // Show faction reputation summary right in the modal header when non-empty.
  // On the CRAFT/MKT tab the career + parts line replaces it so the player can
  // always read LVL / clan / SCRAP / ELEC next to the recipes and live prices.
  // The Step-16 BESTIARY tab swaps in the codex / trophy / countermeasure readout.
  std::size_t scanned_count = 0u;
  for (const HudBestiaryRow& row : s.bestiary_rows) {
    if (row.scanned) {
      ++scanned_count;
    }
  }
  // Step 18: natural wildlife entries extend the same codex counter.
  std::size_t wildlife_tracked = 0u;
  for (const HudBestiaryRow& row : s.wildlife_codex_rows) {
    if (row.scanned || row.discovered) {
      ++wildlife_tracked;
    }
  }
  const int active_tab = std::clamp(s.inventory_tab, 0, 7);
  std::string header_right = s.faction_summary;
  if (active_tab == 6) {
    const std::string clan_lbl = "[" + (s.clan_tag.empty() ? "PE-LAB" : s.clan_tag) + "]";
    char econ_buf[96];
    std::snprintf(econ_buf, sizeof(econ_buf), "LVL %u | %s SCRAP %u ELEC %u",
                  static_cast<unsigned>(s.fighter_level), clan_lbl.c_str(),
                  static_cast<unsigned>(s.scrap_parts),
                  static_cast<unsigned>(s.electronics_parts));
    header_right = econ_buf;
  } else if (active_tab == 7) {
    char codex_buf[128];
    if (s.wildlife_codex_rows.empty()) {
      std::snprintf(codex_buf, sizeof(codex_buf),
                    "TROPHIES %u | PSY-BLK %.0fs | ANTI-SHK %.0fs",
                    static_cast<unsigned>(s.total_mob_trophies),
                    std::max(0.0, s.psy_blocker_s),
                    std::max(0.0, s.anti_shock_s));
    } else {
      std::snprintf(codex_buf, sizeof(codex_buf),
                    "MOBS %zu | WILDLIFE %zu | TROPHIES %u",
                    std::min<std::size_t>(s.bestiary_rows.size(), 7u),
                    std::min<std::size_t>(s.wildlife_codex_rows.size(), 8u),
                    static_cast<unsigned>(s.total_mob_trophies));
    }
    header_right = codex_buf;
  }
  if (!header_right.empty()) {
    g.font(mw < 520.0 ? "600 8px ui-monospace, monospace"
                      : "700 9px ui-monospace, monospace");
    g.textAlign("right");
    g.fillStyle(active_tab == 6 ? rgbaCss(kCyanR, kCyanG, kCyanB, 0.98)
                                : (active_tab == 7
                                       ? rgbaCss(206, 150, 246, 0.98)
                                       : rgbaCss(228, 198, 114, 0.96)));
    const double fx = close_x - 8.0;
    g.fillText(header_right, fx, my + header_h * 0.5 + 0.5,
               std::max(80.0, fx - (mx + 20.0)));
    g.textAlign("left");
  }

  // Clickable [CLOSE] button in top-right of header.
  const HudRect& close = layout.close_button;
  g.fillStyle("rgba(40, 22, 20, 0.88)");
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.88));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.5);
  g.stroke();
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle(rgbaCss(246, 214, 208, 0.98));
  g.fillText("[CLOSE]", close.x + close.w * 0.5, close.y + close.h * 0.5 + 0.5);

  // Eight clickable header tabs side-by-side (Step 13 adds HIDEOUT and
  // CRAFT/MKT, Step 16 adds BESTIARY): BACKPACK / STASH / TRADER / MAIL /
  // QUESTS / HIDEOUT / CRAFT-MKT / BESTIARY.
  auto drawHeaderTab = [&](const HudRect& r,
                           const std::string& label,
                           bool active,
                           int accent_r,
                           int accent_g,
                           int accent_b) {
    g.fillStyle(active ? rgbaCss(accent_r, accent_g, accent_b, 0.28)
                       : "rgba(20, 27, 23, 0.88)");
    g.beginPath();
    g.roundRect(r.x, r.y, r.w, r.h, 4.0);
    g.fill();
    g.strokeStyle(active ? rgbaCss(accent_r, accent_g, accent_b, 0.98)
                         : kBorderOliveSoft);
    g.lineWidth(active ? 1.6 : 1.0);
    g.beginPath();
    g.roundRect(r.x, r.y, r.w, r.h, 4.0);
    g.stroke();

    g.font(active ? "700 9.5px ui-monospace, monospace"
                  : "600 9.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(active ? rgbaCss(248, 228, 164, 0.99)
                       : rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
    g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 8.0);
  };
  std::size_t ready_quests = 0u;
  for (const HudQuestEntry& q : s.quests) {
    if (q.status == 2) {
      ++ready_quests;
    }
  }
  const std::string mail_tab_label =
      (s.unread_mail_count > 0u)
          ? ("[MAIL " + std::to_string(s.unread_mail_count) + "]")
          : "[MAIL]";
  const std::string quests_tab_label =
      (ready_quests > 0u)
          ? ("[QUESTS " + std::to_string(ready_quests) + "]")
          : "[QUESTS]";
  drawHeaderTab(layout.tab_backpack, "[BACKPACK]", active_tab == 0,
                kAmberR, kAmberG, kAmberB);
  drawHeaderTab(layout.tab_stash, "[STASH]", active_tab == 1, 86, 212, 146);
  drawHeaderTab(layout.tab_trader, "[TRADER]", active_tab == 2,
                kAmberR, kAmberG, kAmberB);
  drawHeaderTab(layout.tab_mail, mail_tab_label, active_tab == 3,
                kBlueR, kBlueG, kBlueB);
  drawHeaderTab(layout.tab_quests, quests_tab_label, active_tab == 4,
                86, 212, 146);
  drawHeaderTab(layout.tab_hideout, "[HIDEOUT]", active_tab == 5,
                kAmberR, kAmberG, kAmberB);
  drawHeaderTab(layout.tab_market, "[CRAFT/MKT]", active_tab == 6,
                kBlueR, kBlueG, kBlueB);
  // Step 18: an empty wildlife lane leaves this label byte-identical to Step 16/17;
  // once species are logged the badge reports the combined codex coverage.
  std::string bestiary_tab_label;
  if (!s.wildlife_codex_rows.empty()) {
    const std::size_t mob_total = std::max<std::size_t>(7u, s.bestiary_rows.size());
    const std::size_t wild_total =
        std::max<std::size_t>(8u, s.wildlife_codex_rows.size());
    bestiary_tab_label = "[CODEX " + std::to_string(scanned_count) + "/" +
                         std::to_string(mob_total) + "+" +
                         std::to_string(wildlife_tracked) + "/" +
                         std::to_string(wild_total) + "]";
  } else if (scanned_count > 0u) {
    bestiary_tab_label =
        "[CODEX " + std::to_string(scanned_count) + "/" +
        std::to_string(std::max<std::size_t>(7u, s.bestiary_rows.size())) + "]";
  } else {
    bestiary_tab_label = "[BESTIARY]";
  }
  drawHeaderTab(layout.tab_bestiary, bestiary_tab_label, active_tab == 7, 186, 110,
                232);

  if (s.unread_mail_count > 0u) {
    const double bw = 18.0;
    const double bh = 14.0;
    const double bx = layout.tab_mail.x + layout.tab_mail.w - bw - 4.0;
    const double by = layout.tab_mail.y - 4.0;
    g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.96));
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 4.0);
    g.fill();
    g.font("700 8px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(255, 244, 240, 0.99)");
    g.fillText(std::to_string(std::min<std::uint32_t>(s.unread_mail_count, 99u)),
               bx + bw * 0.5, by + bh * 0.5 + 0.5);
  }
  if (ready_quests > 0u) {
    const double bw = 18.0;
    const double bh = 14.0;
    const double bx = layout.tab_quests.x + layout.tab_quests.w - bw - 4.0;
    const double by = layout.tab_quests.y - 4.0;
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 4.0);
    g.fill();
    g.font("700 8px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("rgba(20, 16, 6, 0.99)");
    g.fillText(std::to_string(std::min<std::size_t>(ready_quests, 99u)),
               bx + bw * 0.5, by + bh * 0.5 + 0.5);
  }

  constexpr int kCols = 5;
  constexpr int kRows = 4;
  const double cell_font_size = std::clamp(mw * 0.011, 7.5, 9.5);
  int hovered_idx = -1;
  std::string hovered_tooltip;

  // Step 16: the BESTIARY CODEX owns a full-width row list instead of the 5x4 item
  // grid, so each archetype gets a readable name / kills / trophy / weakpoint /
  // counterplay line without being squeezed into a 60 px cell.
  //
  // Step 18: an empty `wildlife_codex_rows` keeps this exact single-section code
  // path bit-for-bit, so every pre-Step-18 codex layout is untouched.
  if (active_tab == 7 && s.wildlife_codex_rows.empty()) {
    const double list_x = mx + 12.0;
    const double list_w = std::max(60.0, mw - 24.0);
    const double list_top = layout.grid_cells[0].y;
    const double list_bottom = layout.btn_sell_trophies.y - 10.0;
    const double list_h = std::max(40.0, list_bottom - list_top);
    const std::size_t row_count = s.bestiary_rows.size();
    const std::size_t slots =
        row_count > 0u ? std::min<std::size_t>(row_count, 7u) : 0u;
    const double row_gap = 3.0;
    const double row_h = slots > 0u
                             ? std::max(18.0, (list_h - row_gap * static_cast<double>(
                                                     slots > 0u ? slots - 1u : 0u)) /
                                                  static_cast<double>(slots))
                             : list_h;

    if (row_count == 0u) {
      g.font("700 10px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(206, 150, 246, 0.92));
      g.fillText("NO SPECIMENS LOGGED - HUNT A MOB LAIR", list_x + list_w * 0.5,
                 list_top + list_h * 0.5);
      g.textAlign("left");
    }

    for (std::size_t i = 0; i < slots; ++i) {
      const HudBestiaryRow& row = s.bestiary_rows[i];
      const bool known = row.discovered || row.scanned;
      const double ry = list_top + static_cast<double>(i) * (row_h + row_gap);

      int cr = 186;
      int cg = 110;
      int cb = 232;
      if (!known) {
        cr = kMutedR;
        cg = kMutedG;
        cb = kMutedB;
      } else if (row.scanned) {
        cr = kGreenR;
        cg = kGreenG;
        cb = kGreenB;
      }

      const bool hovered_row = (s.hovered_grid_slot == static_cast<int>(i));
      g.fillStyle(hovered_row ? rgbaCss(cr, cg, cb, 0.20)
                              : "rgba(20, 27, 23, 0.92)");
      g.beginPath();
      g.roundRect(list_x, ry, list_w, row_h, 3.5);
      g.fill();
      g.strokeStyle(hovered_row ? rgbaCss(cr, cg, cb, 0.98)
                                : "rgba(116, 134, 102, 0.40)");
      g.lineWidth(hovered_row ? 1.8 : 1.0);
      g.beginPath();
      g.roundRect(list_x, ry, list_w, row_h, 3.5);
      g.stroke();

      // Accent tick on the left edge carries the discovered / scanned state.
      g.fillStyle(rgbaCss(cr, cg, cb, 0.94));
      g.beginPath();
      g.roundRect(list_x + 2.0, ry + 3.0, 3.2, row_h - 6.0, 1.4);
      g.fill();

      // Name + state badge on the first line.
      const std::string name_lbl =
          row.name.empty() ? ("MOB #" + std::to_string(i + 1u)) : row.name;
      g.font("700 9px ui-monospace, monospace");
      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.99));
      g.fillText(known ? name_lbl : "UNKNOWN SPECIMEN", list_x + 10.0, ry + 11.0,
                 list_w - 106.0);

      const char* badge =
          row.scanned ? "SCANNED" : (row.discovered ? "DISCOVERED" : "UNKNOWN");
      char stat_buf[96];
      std::snprintf(stat_buf, sizeof(stat_buf), "%s  K%u  x%u  %uCR", badge,
                    static_cast<unsigned>(row.kills),
                    static_cast<unsigned>(row.trophy_count),
                    static_cast<unsigned>(row.trophy_credits));
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("right");
      g.fillStyle(rgbaCss(cr, cg, cb, 0.96));
      g.fillText(stat_buf, list_x + list_w - 8.0, ry + 11.0, list_w * 0.52);
      g.textAlign("left");

      // Ability / weakpoint / counterplay lines, only in the tall-enough layout.
      if (row_h >= 42.0) {
        g.font("600 7.5px ui-monospace, monospace");
        g.fillStyle(rgbaCss(cr, cg, cb, 0.90));
        g.fillText(known && !row.ability_summary.empty()
                       ? ("ABILITY: " + row.ability_summary)
                       : std::string("ABILITY: UNSCANNED - USE 9 / 0 / U"),
                   list_x + 10.0, ry + 23.5, list_w - 18.0);
        g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.94));
        g.fillText(row.scanned && !row.weakpoint_hint.empty()
                       ? ("WEAKPOINT: " + row.weakpoint_hint)
                       : std::string("WEAKPOINT: SCAN TO REVEAL"),
                   list_x + 10.0, ry + 34.0, list_w - 18.0);
      }
      if (row_h >= 54.0) {
        g.fillStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.92));
        g.fillText(row.scanned && !row.counterplay_hint.empty()
                       ? ("COUNTER: " + row.counterplay_hint)
                       : std::string("COUNTER: HOLD FIRE - SCAN FIRST"),
                   list_x + 10.0, ry + row_h - 9.0, list_w - 18.0);
      }

      if (hovered_row) {
        hovered_idx = static_cast<int>(i);
        std::string tip = name_lbl + " | " + badge + " | KILLS " +
                          std::to_string(row.kills) + " | " +
                          (row.trophy_name.empty() ? std::string("TROPHY")
                                                   : row.trophy_name) +
                          " x" + std::to_string(row.trophy_count) + " (" +
                          std::to_string(row.trophy_credits) + " CR)";
        if (!row.ability_summary.empty()) {
          tip += " | " + row.ability_summary;
        }
        if (!row.weakpoint_hint.empty()) {
          tip += " | WEAK: " + row.weakpoint_hint;
        }
        if (!row.counterplay_hint.empty()) {
          tip += " | " + row.counterplay_hint;
        }
        hovered_tooltip = tip;
      }
    }
  }

  // Step 18: once the wildlife codex carries entries, the BESTIARY tab switches to
  // a clean two-section layout so the 7 anomalous mobs and the 8 natural forest
  // species both fit without clipping: two side-by-side columns on a wide canvas,
  // and two stacked sections on a narrow one.
  if (active_tab == 7 && !s.wildlife_codex_rows.empty()) {
    const double area_x = mx + 12.0;
    const double area_w = std::max(60.0, mw - 24.0);
    const double area_top = layout.grid_cells[0].y;
    const double area_bottom = layout.btn_sell_trophies.y - 10.0;
    const double header_h = 13.0;
    const double header_gap = 4.0;
    const double row_gap = 2.5;
    const double col_gap = 10.0;
    const double min_row_h = 13.0;

    // Columns only pay off once each lane is wide enough for a name plus a stat
    // tail; below that the two sections stack so nothing is ever truncated.
    const bool two_columns = area_w >= 430.0;
    const double lane_w =
        two_columns ? (area_w - col_gap) * 0.5 : area_w;
    const double lane_h = std::max(0.0, area_bottom - area_top);

    // Row height shrinks until the whole lane fits, but never below 13 px so the
    // 8.5 px name line and the 7.5 px stat tail stay legible.
    auto fitRowHeight = [](std::size_t count, double avail) -> double {
      if (count == 0u || avail <= 0.0) {
        return 0.0;
      }
      const double usable = avail - 3.0 * static_cast<double>(count - 1u);
      return std::max(13.0, std::min(22.0, usable / static_cast<double>(count)));
    };

    auto drawSection = [&](const std::vector<HudBestiaryRow>& rows,
                           std::size_t max_slots, const std::string& header,
                           double lane_x, double lane_top, double max_lane_h,
                           int hr, int hg, int hb, bool wildlife_lane) {
      const std::size_t slots = std::min<std::size_t>(rows.size(), max_slots);
      if (slots == 0u) {
        return;
      }
      // Section header chip.
      g.fillStyle(rgbaCss(hr, hg, hb, 0.16));
      g.beginPath();
      g.roundRect(lane_x, lane_top, lane_w, header_h, 2.5);
      g.fill();
      g.strokeStyle(rgbaCss(hr, hg, hb, 0.66));
      g.lineWidth(0.9);
      g.beginPath();
      g.roundRect(lane_x, lane_top, lane_w, header_h, 2.5);
      g.stroke();
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(hr, hg, hb, 0.99));
      g.fillText(header, lane_x + lane_w * 0.5, lane_top + header_h * 0.5 + 0.5,
                 lane_w - 8.0);
      g.textAlign("left");

      const double rows_top = lane_top + header_h + header_gap;
      const double rows_avail = std::max(0.0, lane_top + max_lane_h - rows_top);
      const double row_h = fitRowHeight(slots, rows_avail);
      if (row_h <= 0.0) {
        return;
      }

      for (std::size_t i = 0; i < slots; ++i) {
        const HudBestiaryRow& row = rows[i];
        const double ry = rows_top + static_cast<double>(i) * (row_h + row_gap);
        if (ry + min_row_h > lane_top + max_lane_h + 0.5) {
          break;
        }

        const bool known = row.discovered || row.scanned;
        int cr = wildlife_lane ? 132 : 186;
        int cg = wildlife_lane ? 204 : 110;
        int cb = wildlife_lane ? 128 : 232;
        if (!known) {
          cr = kMutedR;
          cg = kMutedG;
          cb = kMutedB;
        } else if (row.scanned) {
          cr = kGreenR;
          cg = kGreenG;
          cb = kGreenB;
        }

        // Hover indices stay flat: mobs first, then the wildlife lane offset past
        // the seven mob slots so both sections own distinct tooltip ids.
        const int base_idx =
            wildlife_lane ? static_cast<int>(std::min<std::size_t>(max_slots, 7u)) + 1 : 0;
        const bool hovered_row =
            (s.hovered_grid_slot >= 0 &&
             s.hovered_grid_slot == base_idx + static_cast<int>(i));

        g.fillStyle(hovered_row ? rgbaCss(cr, cg, cb, 0.20)
                                : "rgba(20, 27, 23, 0.92)");
        g.beginPath();
        g.roundRect(lane_x, ry, lane_w, row_h, 3.0);
        g.fill();
        g.strokeStyle(hovered_row ? rgbaCss(cr, cg, cb, 0.98)
                                  : "rgba(116, 134, 102, 0.38)");
        g.lineWidth(hovered_row ? 1.6 : 0.9);
        g.beginPath();
        g.roundRect(lane_x, ry, lane_w, row_h, 3.0);
        g.stroke();

        g.fillStyle(rgbaCss(cr, cg, cb, 0.94));
        g.beginPath();
        g.roundRect(lane_x + 2.0, ry + 2.5, 3.0, std::max(4.0, row_h - 5.0), 1.3);
        g.fill();

        const std::string name_lbl =
            row.name.empty()
                ? ((wildlife_lane ? "SPECIES #" : "MOB #") + std::to_string(i + 1u))
                : row.name;
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.99));
        g.fillText(known ? name_lbl
                         : (wildlife_lane ? "UNTRACKED SPECIES" : "UNKNOWN SPECIMEN"),
                   lane_x + 9.0, ry + row_h * 0.5 + 0.5, lane_w * 0.60);

        char stat_buf[80];
        std::snprintf(stat_buf, sizeof(stat_buf), "K%u x%u %ucr",
                      static_cast<unsigned>(row.kills),
                      static_cast<unsigned>(row.trophy_count),
                      static_cast<unsigned>(row.trophy_credits));
        g.font("700 7.5px ui-monospace, monospace");
        g.textAlign("right");
        g.fillStyle(rgbaCss(cr, cg, cb, 0.96));
        g.fillText(stat_buf, lane_x + lane_w - 7.0, ry + row_h * 0.5 + 0.5,
                   lane_w * 0.38);
        g.textAlign("left");

        if (hovered_row) {
          hovered_idx = base_idx + static_cast<int>(i);
          const char* badge =
              row.scanned ? "SCANNED" : (row.discovered ? "SEEN" : "NEW");
          std::string tip = name_lbl + " | " + badge + " | KILLS " +
                            std::to_string(row.kills) + " | " +
                            (row.trophy_name.empty() ? std::string("TROPHY")
                                                     : row.trophy_name) +
                            " x" + std::to_string(row.trophy_count) + " (" +
                            std::to_string(row.trophy_credits) + " CR)";
          if (!row.ability_summary.empty()) {
            tip += " | " + row.ability_summary;
          }
          if (!row.weakpoint_hint.empty()) {
            tip += " | WEAK: " + row.weakpoint_hint;
          }
          if (!row.counterplay_hint.empty()) {
            tip += " | " + row.counterplay_hint;
          }
          hovered_tooltip = tip;
        }
      }
    };

    const std::size_t mob_slots = std::min<std::size_t>(s.bestiary_rows.size(), 7u);
    const std::size_t wild_slots =
        std::min<std::size_t>(s.wildlife_codex_rows.size(), 8u);

    char mob_header[64];
    std::snprintf(mob_header, sizeof(mob_header), "ANOMALOUS MOBS (%zu)", mob_slots);
    char wild_header[64];
    std::snprintf(wild_header, sizeof(wild_header), "NATURAL WILDLIFE (%zu)",
                  wild_slots);

    if (two_columns) {
      drawSection(s.bestiary_rows, 7u, mob_header, area_x, area_top, lane_h, 186,
                  110, 232, false);
      drawSection(s.wildlife_codex_rows, 8u, wild_header, area_x + lane_w + col_gap,
                  area_top, lane_h, 132, 204, 128, true);
    } else if (lane_h >= 88.0) {
      // Narrow canvas: split the vertical band so both sections keep their slots.
      const double half_h = (lane_h - 8.0) * 0.5;
      drawSection(s.bestiary_rows, 7u, mob_header, area_x, area_top, half_h, 186,
                  110, 232, false);
      drawSection(s.wildlife_codex_rows, 8u, wild_header, area_x,
                  area_top + half_h + 8.0, half_h, 132, 204, 128, true);
    } else {
      // Extremely short canvas: a single wildlife lane plus a compact mob counter
      // chip on the header row, so neither list is silently dropped.
      char mob_chip[64];
      std::snprintf(mob_chip, sizeof(mob_chip), "MOBS %zu", mob_slots);
      const double chip_w = std::min(lane_w, 74.0);
      g.fillStyle(rgbaCss(186, 110, 232, 0.18));
      g.beginPath();
      g.roundRect(area_x, area_top, chip_w, 10.0, 2.0);
      g.fill();
      g.font("700 7.5px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(214, 176, 246, 0.96));
      g.fillText(mob_chip, area_x + chip_w * 0.5, area_top + 5.5, chip_w - 4.0);
      g.textAlign("left");
      drawSection(s.wildlife_codex_rows, 8u, wild_header, area_x,
                  area_top + 13.0, std::max(0.0, lane_h - 13.0), 132, 204, 128, true);
    }
  }

  // The 5x4 item grid is suppressed on the BESTIARY tab; every other tab keeps it.
  for (int idx = 0; active_tab != 7 && idx < kCols * kRows; ++idx) {
    const HudRect& r = layout.grid_cells[idx];
    const double cx = r.x;
    const double cy = r.y;
    const double cell_w = r.w;
    const double cell_h = r.h;
    const bool hovered = (idx == s.hovered_grid_slot);

    g.fillStyle(hovered ? "rgba(34, 44, 36, 0.96)" : "rgba(20, 27, 23, 0.90)");
    g.beginPath();
    g.roundRect(cx, cy, cell_w, cell_h, 3.5);
    g.fill();

    if (hovered) {
      g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
      g.lineWidth(2.0);
    } else {
      g.strokeStyle("rgba(116, 134, 102, 0.42)");
      g.lineWidth(1.0);
    }
    g.beginPath();
    g.roundRect(cx, cy, cell_w, cell_h, 3.5);
    g.stroke();

    if (active_tab == 2) {
      // TRADER tab: up to 20 trader offers with PNG icon, label, and yellow price tag.
      if (static_cast<std::size_t>(idx) < s.trader_offers.size()) {
        const HudTraderOffer& offer = s.trader_offers[static_cast<std::size_t>(idx)];
        g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
        g.beginPath();
        g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
        g.fill();

        bool drew_icon = false;
        if (!offer.icon_key.empty() && cell_w >= 44.0) {
          const auto it = icons.find(offer.icon_key);
          if (it != icons.end() && it->second) {
            const double avail_h = std::max(16.0, cell_h - 30.0);
            const double icon_sz =
                std::clamp(std::min(cell_w * 0.50, avail_h), 18.0, 38.0);
            const double ix = cx + (cell_w - icon_sz) * 0.5;
            const double iy = cy + 13.0 + std::max(0.0, (avail_h - icon_sz) * 0.35);
            g.drawImage(it->second, ix, iy, icon_sz, icon_sz);
            drew_icon = true;
          }
        }

        char font_buf[64];
        std::snprintf(font_buf, sizeof(font_buf),
                      "700 %.1fpx ui-monospace, monospace", cell_font_size);
        g.font(std::string(font_buf));
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
        g.fillText(offer.label, cx + 8.0, cy + 10.5, cell_w - 12.0);

        if (!drew_icon) {
          g.font("600 8px ui-monospace, monospace");
          g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.90));
          g.fillText("TRADER", cx + 8.0, cy + cell_h * 0.52);
        }

        g.textAlign("right");
        g.font("700 8.5px ui-monospace, monospace");
        g.fillStyle(rgbaCss(245, 212, 96, 0.98));
        g.fillText(std::to_string(offer.price_credits) + " CR", cx + cell_w - 5.0,
                   cy + cell_h - 9.0);
        g.textAlign("left");

        if (hovered) {
          hovered_idx = idx;
          hovered_tooltip = offer.label +
                            (offer.description.empty() ? "" : (" - " + offer.description)) +
                            " | LMB: BUY";
        }
      }
    } else if (active_tab == 3) {
      // MAIL tab: up to 20 parcels with icon, subject, sender, count, credits, insured tag.
      if (static_cast<std::size_t>(idx) < s.mail_parcels.size()) {
        const HudMailParcel& parcel = s.mail_parcels[static_cast<std::size_t>(idx)];
        g.fillStyle(parcel.is_insurance ? rgbaCss(kBlueR, kBlueG, kBlueB, 0.95)
                                        : rgbaCss(200, 206, 184, 0.85));
        g.beginPath();
        g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
        g.fill();

        std::string icon_key = "ammo_box";
        if (parcel.is_insurance) {
          icon_key = "medical_box";
        } else if ((idx % 3) == 1) {
          icon_key = "medical_box";
        } else if ((idx % 3) == 2) {
          icon_key = "old_gas_mask";
        }

        bool drew_icon = false;
        if (cell_w >= 44.0) {
          const auto it = icons.find(icon_key);
          if (it != icons.end() && it->second) {
            const double avail_h = std::max(16.0, cell_h - 32.0);
            const double icon_sz =
                std::clamp(std::min(cell_w * 0.48, avail_h), 18.0, 36.0);
            const double ix = cx + (cell_w - icon_sz) * 0.5;
            const double iy = cy + 14.0 + std::max(0.0, (avail_h - icon_sz) * 0.30);
            g.drawImage(it->second, ix, iy, icon_sz, icon_sz);
            drew_icon = true;
          }
        }

        char font_buf[64];
        std::snprintf(font_buf, sizeof(font_buf),
                      "700 %.1fpx ui-monospace, monospace", cell_font_size);
        g.font(std::string(font_buf));
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
        g.fillText(parcel.subject, cx + 8.0, cy + 10.5, cell_w - 12.0);

        g.font("600 8px ui-monospace, monospace");
        g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.90));
        g.fillText(parcel.sender, cx + 8.0, cy + cell_h - 20.0, cell_w - 12.0);

        if (!drew_icon) {
          g.fillText("ITEMS " + std::to_string(parcel.item_count), cx + 8.0,
                     cy + cell_h * 0.50);
        }

        if (parcel.item_count > 0u) {
          g.textAlign("right");
          g.font("700 8px ui-monospace, monospace");
          g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.92));
          g.fillText("x" + std::to_string(parcel.item_count), cx + cell_w - 5.0,
                     cy + 10.5);
          g.textAlign("left");
        }

        std::string cred_lbl;
        if (parcel.cod_credits > 0u) {
          cred_lbl = "COD " + std::to_string(parcel.cod_credits) + " CR";
        } else if (parcel.attached_credits > 0u) {
          cred_lbl = "+" + std::to_string(parcel.attached_credits) + " CR";
        }
        if (!cred_lbl.empty()) {
          g.textAlign("right");
          g.font("700 8px ui-monospace, monospace");
          g.fillStyle(parcel.cod_credits > 0u ? rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.96)
                                              : rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
          g.fillText(cred_lbl, cx + cell_w - 5.0, cy + cell_h - 9.0);
          g.textAlign("left");
        }

        if (parcel.is_insurance) {
          const double tag_w = 48.0;
          const double tag_h = 12.0;
          const double tx = cx + 6.0;
          const double ty = cy + cell_h - 34.0;
          g.fillStyle("rgba(14, 44, 66, 0.92)");
          g.beginPath();
          g.roundRect(tx, ty, tag_w, tag_h, 2.5);
          g.fill();
          g.strokeStyle("rgba(92, 212, 252, 0.95)");
          g.lineWidth(1.0);
          g.beginPath();
          g.roundRect(tx, ty, tag_w, tag_h, 2.5);
          g.stroke();
          g.font("700 7.5px ui-monospace, monospace");
          g.textAlign("center");
          g.fillStyle("rgba(176, 236, 255, 0.98)");
          g.fillText("[INSURED]", tx + tag_w * 0.5, ty + tag_h * 0.5 + 0.5);
          g.textAlign("left");
        }

        if (hovered) {
          hovered_idx = idx;
          hovered_tooltip = parcel.subject + " (" + parcel.sender + ") | LMB: CLAIM PARCEL";
        }
      }
    } else if (active_tab == 4) {
      // QUESTS tab: up to 20 tactical contract cards aligned 1:1 with grid_cells.
      if (static_cast<std::size_t>(idx) < s.quests.size()) {
        const HudQuestEntry& quest = s.quests[static_cast<std::size_t>(idx)];
        const int st = std::clamp(quest.status, 0, 3);
        int sr = kAmberR;
        int sg = kAmberG;
        int sb = kAmberB;
        const char* status_badge = "AVAILABLE [LMB: ACCEPT]";
        if (st == 1) {
          sr = kBlueR;
          sg = kBlueG;
          sb = kBlueB;
          status_badge = "ACTIVE";
        } else if (st == 2) {
          sr = 86;
          sg = 212;
          sb = 146;
          status_badge = "COMPLETE [LMB: CLAIM TO MAIL]";
        } else if (st == 3) {
          sr = kMutedR;
          sg = kMutedG;
          sb = kMutedB;
          status_badge = "DONE";
        }

        g.fillStyle(rgbaCss(sr, sg, sb, 0.94));
        g.beginPath();
        g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
        g.fill();

        const bool compact = (cell_w < 140.0 || cell_h < 92.0);
        const std::string issuer_lbl =
            quest.faction_name.empty() ? "SECTOR" : quest.faction_name;

        g.font(compact ? "700 7.5px ui-monospace, monospace"
                       : "700 8px ui-monospace, monospace");
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(sr, sg, sb, 0.96));
        g.fillText(issuer_lbl, cx + 8.0, cy + 11.0, cell_w - 12.0);

        char font_buf[64];
        std::snprintf(font_buf, sizeof(font_buf),
                      "700 %.1fpx ui-monospace, monospace", cell_font_size);
        g.font(std::string(font_buf));
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
        g.fillText(quest.title.empty() ? ("CONTRACT #" + std::to_string(idx + 1))
                                       : quest.title,
                   cx + 8.0, cy + 24.0, cell_w - 12.0);

        if (!compact && !quest.description.empty()) {
          g.font("500 7.5px ui-monospace, monospace");
          g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.90));
          g.fillText(quest.description, cx + 8.0, cy + 37.0, cell_w - 12.0);
        }

        // Progress readout + bar.
        const std::uint32_t target =
            std::max<std::uint32_t>(1u, quest.target_count);
        const std::uint32_t cur = std::min(quest.current_count, target);
        const std::string prog_txt =
            std::to_string(cur) + "/" + std::to_string(target);
        const double prog_y = compact ? (cy + cell_h - 54.0) : (cy + cell_h - 52.0);
        g.font("700 8px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.92));
        g.fillText("PROGRESS " + prog_txt, cx + 8.0, prog_y, cell_w - 12.0);

        const double pbar_frac =
            static_cast<double>(cur) / static_cast<double>(target);
        drawBar(g, cx + 8.0, prog_y + 7.0, std::max(20.0, cell_w - 16.0), 5.0,
                pbar_frac, sr, sg, sb, 0.96);

        // Reward credits.
        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle(rgbaCss(245, 212, 96, 0.98));
        g.fillText("+" + std::to_string(quest.reward_credits) + " CR",
                   cx + 8.0, cy + cell_h - 28.0, cell_w - 12.0);

        // Color-coded status badge strip at bottom of card.
        const double badge_h = compact ? 15.0 : 16.0;
        const double badge_y = cy + cell_h - badge_h - 4.0;
        g.fillStyle(rgbaCss(sr, sg, sb, 0.22));
        g.beginPath();
        g.roundRect(cx + 6.0, badge_y, cell_w - 12.0, badge_h, 2.5);
        g.fill();
        g.strokeStyle(rgbaCss(sr, sg, sb, 0.92));
        g.lineWidth(1.0);
        g.beginPath();
        g.roundRect(cx + 6.0, badge_y, cell_w - 12.0, badge_h, 2.5);
        g.stroke();
        g.font(compact ? "700 6.5px ui-monospace, monospace"
                       : "700 7.5px ui-monospace, monospace");
        g.textAlign("center");
        g.fillStyle(rgbaCss(sr, sg, sb, 0.98));
        g.fillText(status_badge, cx + cell_w * 0.5, badge_y + badge_h * 0.5 + 0.5,
                   cell_w - 14.0);
        g.textAlign("left");

        if (hovered) {
          hovered_idx = idx;
          std::string action_hint = "LMB: ACCEPT CONTRACT";
          if (st == 1) {
            action_hint = "IN PROGRESS";
          } else if (st == 2) {
            action_hint = "LMB: CLAIM REWARD TO MAIL";
          } else if (st == 3) {
            action_hint = "COMPLETED";
          }
          hovered_tooltip =
              quest.title + " [" + issuer_lbl + "] (" + prog_txt + ") | " +
              std::to_string(quest.reward_credits) + " CR | " + action_hint;
        }
      }
    } else if (active_tab == 5) {
      // HIDEOUT tab: clickable safe-zone module upgrade cards. Each card shows
      // the module name, its current level, the next upgrade cost, and the bonus
      // that level unlocks. `HudTraderOffer::offer_id` packs
      // `(module_kind << 8) | current_level`, so the card can draw the level pips
      // without any extra HUD state.
      if (static_cast<std::size_t>(idx) < s.hideout_offers.size()) {
        const HudTraderOffer& offer = s.hideout_offers[static_cast<std::size_t>(idx)];
        const int module_level = static_cast<int>(offer.offer_id & 0xFFu);
        const bool maxed = module_level >= 3;
        g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
        g.beginPath();
        g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
        g.fill();

        bool drew_icon = false;
        if (!offer.icon_key.empty() && cell_w >= 52.0) {
          const auto it = icons.find(offer.icon_key);
          if (it != icons.end() && it->second) {
            const double avail_h = std::max(16.0, cell_h - 40.0);
            const double icon_sz =
                std::clamp(std::min(cell_w * 0.34, avail_h), 18.0, 34.0);
            const double ix = cx + cell_w - icon_sz - 8.0;
            const double iy = cy + 14.0 + std::max(0.0, (avail_h - icon_sz) * 0.3);
            g.drawImage(it->second, ix, iy, icon_sz, icon_sz);
            drew_icon = true;
          }
        }

        char font_buf[64];
        std::snprintf(font_buf, sizeof(font_buf),
                      "700 %.1fpx ui-monospace, monospace", cell_font_size);
        g.font(std::string(font_buf));
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
        g.fillText(offer.label, cx + 8.0, cy + 11.0,
                   drew_icon ? (cell_w - 48.0) : (cell_w - 12.0));

        // Module level pips: one filled block per owned level out of three.
        const double pip_w = 12.0;
        const double pip_h = 5.0;
        for (int pip = 0; pip < 3; ++pip) {
          const double px = cx + 8.0 + static_cast<double>(pip) * (pip_w + 3.0);
          g.fillStyle(pip < module_level ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.96)
                                         : "rgba(255, 255, 255, 0.10)");
          g.beginPath();
          g.roundRect(px, cy + 20.0, pip_w, pip_h, 1.5);
          g.fill();
        }
        g.font("700 7.5px ui-monospace, monospace");
        g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
        g.fillText("LVL " + std::to_string(module_level) + "/3",
                   cx + 8.0 + 3.0 * (pip_w + 3.0) + 3.0, cy + 22.5);

        g.font("500 7.5px ui-monospace, monospace");
        g.fillStyle(rgbaCss(178, 208, 186, 0.92));
        g.fillText(offer.description, cx + 8.0, cy + cell_h - 27.0,
                   cell_w - 16.0);

        if (module_level >= 3) {
          g.font("700 8.5px ui-monospace, monospace");
          g.fillStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.98));
          g.fillText("MAX LEVEL", cx + 8.0, cy + cell_h - 10.0);
        } else {
          g.font("700 8.5px ui-monospace, monospace");
          g.fillStyle(rgbaCss(245, 212, 96, 0.98));
          g.fillText(std::to_string(offer.price_credits) + " CR",
                     cx + 8.0, cy + cell_h - 10.0);
          g.textAlign("right");
          g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
          g.fillText("LMB: UPGRADE", cx + cell_w - 6.0, cy + cell_h - 10.0);
          g.textAlign("left");
        }

        if (hovered) {
          hovered_idx = idx;
          hovered_tooltip = offer.label + " - " + offer.description + " | " +
                            (maxed ? std::string("MAX LEVEL")
                                   : (std::to_string(offer.price_credits) + " CR")) +
                            " | LMB: UPGRADE";
        }
      }
    } else if (active_tab == 6) {
      // CRAFT/MKT tab: workbench recipes first, then the live Flea Market board.
      if (static_cast<std::size_t>(idx) < s.craft_market_offers.size()) {
        const HudTraderOffer& offer =
            s.craft_market_offers[static_cast<std::size_t>(idx)];
        // `offer_id` 1..99 is a workbench recipe, 100+ is a Flea Market listing.
        const bool is_market = offer.offer_id >= 100u;

        g.fillStyle(is_market ? rgbaCss(kBlueR, kBlueG, kBlueB, 0.94)
                              : rgbaCss(kAmberR, kAmberG, kAmberB, 0.94));
        g.beginPath();
        g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
        g.fill();

        bool drew_icon = false;
        if (!offer.icon_key.empty() && cell_w >= 52.0) {
          const auto it = icons.find(offer.icon_key);
          if (it != icons.end() && it->second) {
            const double avail_h = std::max(16.0, cell_h - 34.0);
            const double icon_sz =
                std::clamp(std::min(cell_w * 0.38, avail_h), 18.0, 34.0);
            const double ix = cx + cell_w - icon_sz - 8.0;
            const double iy = cy + 13.0 + std::max(0.0, (avail_h - icon_sz) * 0.3);
            g.drawImage(it->second, ix, iy, icon_sz, icon_sz);
            drew_icon = true;
          }
        }

        char font_buf[64];
        std::snprintf(font_buf, sizeof(font_buf),
                      "700 %.1fpx ui-monospace, monospace", cell_font_size);
        g.font(std::string(font_buf));
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
        g.fillText(offer.label, cx + 8.0, cy + 11.0,
                   drew_icon ? (cell_w - 48.0) : (cell_w - 12.0));

        g.font("500 8px ui-monospace, monospace");
        g.fillStyle(rgbaCss(is_market ? 176 : 190, 208, 220, 0.92));
        g.fillText(offer.description, cx + 8.0, cy + 25.0, cell_w - 16.0);

        g.font("700 8.5px ui-monospace, monospace");
        g.textAlign("left");
        g.fillStyle(is_market ? rgbaCss(96, 206, 232, 0.98)
                              : rgbaCss(245, 212, 96, 0.98));
        g.fillText(std::to_string(offer.price_credits) + " CR",
                   cx + 8.0, cy + cell_h - 10.0);
        g.textAlign("right");
        g.font("700 8px ui-monospace, monospace");
        g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
        g.fillText(is_market ? "LMB: BUY" : "LMB: CRAFT", cx + cell_w - 6.0,
                   cy + cell_h - 10.0);
        g.textAlign("left");

        if (hovered) {
          hovered_idx = idx;
          hovered_tooltip = offer.label + " | " + offer.description + " | " +
                            std::to_string(offer.price_credits) + " CR" +
                            (is_market ? " | LMB: BUY ON MARKET"
                                       : " | LMB: CRAFT AT WORKBENCH");
        }
      }
    } else {
      // BACKPACK (tab 0) and STASH (tab 1) 5x4 grid cells.
      const auto& active_cells = (active_tab == 1) ? s.stash_cells : s.backpack_cells;
      if (static_cast<std::size_t>(idx) < active_cells.size()) {
        const HudInventoryCell& cell = active_cells[static_cast<std::size_t>(idx)];

        int sr = kAmberR;
        int sg = kAmberG;
        int sb = kAmberB;
        switch (cell.category) {
          case 0:
            sr = kAmberR;
            sg = kAmberG;
            sb = kAmberB;
            break;
          case 1:
            sr = kBlueR;
            sg = kBlueG;
            sb = kBlueB;
            break;
          case 2:
            sr = 94;
            sg = 188;
            sb = 126;
            break;
          case 3:
            sr = 112;
            sg = 172;
            sb = 188;
            break;
          case 4:
            sr = 228;
            sg = 202;
            sb = 102;
            break;
          default:
            break;
        }

        g.fillStyle(rgbaCss(sr, sg, sb, 0.92));
        g.beginPath();
        g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
        g.fill();

        bool drew_icon = false;
        if (!cell.icon_key.empty() && cell_w >= 44.0) {
          const auto it = icons.find(cell.icon_key);
          if (it != icons.end() && it->second) {
            const double avail_h = std::max(16.0, cell_h - 24.0);
            const double icon_sz =
                std::clamp(std::min(cell_w * 0.54, avail_h), 18.0, 40.0);
            const double ix = cx + (cell_w - icon_sz) * 0.5;
            const double iy = cy + 14.0 + std::max(0.0, (avail_h - icon_sz) * 0.35);
            g.drawImage(it->second, ix, iy, icon_sz, icon_sz);
            drew_icon = true;
          }
        }

        if (cell.equipped) {
          const double eq_w = 22.0;
          const double eq_h = 13.0;
          const double eq_x = cx + cell_w - eq_w - 3.5;
          const double eq_y = cy + 3.5;
          g.fillStyle("rgba(18, 56, 36, 0.94)");
          g.beginPath();
          g.roundRect(eq_x, eq_y, eq_w, eq_h, 2.5);
          g.fill();
          g.strokeStyle("rgba(86, 224, 148, 0.96)");
          g.lineWidth(1.0);
          g.beginPath();
          g.roundRect(eq_x, eq_y, eq_w, eq_h, 2.5);
          g.stroke();
          g.font("700 8px ui-monospace, monospace");
          g.textAlign("center");
          g.textBaseline("middle");
          g.fillStyle("rgba(174, 252, 210, 0.98)");
          g.fillText("EQ", eq_x + eq_w * 0.5, eq_y + eq_h * 0.5 + 0.5);
        }

        char font_buf[64];
        std::snprintf(font_buf, sizeof(font_buf),
                      "700 %.1fpx ui-monospace, monospace", cell_font_size);
        g.font(std::string(font_buf));
        g.textAlign("left");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
        g.fillText(cell.label, cx + 8.0, cy + 10.5, cell_w - 12.0);

        char qty_buf[24];
        std::snprintf(qty_buf, sizeof(qty_buf), "x%u",
                      static_cast<unsigned>(cell.quantity));
        g.font(drew_icon ? "700 8px ui-monospace, monospace"
                         : "600 8px ui-monospace, monospace");
        g.fillStyle(drew_icon ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.96)
                              : rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
        g.fillText(qty_buf, cx + 8.0, cy + cell_h - 9.0);

        if (cell.value_credits > 0u) {
          g.textAlign("right");
          g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.95));
          g.fillText(std::to_string(cell.value_credits) + " CR", cx + cell_w - 5.0,
                     cy + cell_h - 9.0);
        }
        g.textAlign("left");

        if (hovered) {
          hovered_idx = idx;
          hovered_tooltip =
              cell.label + " (x" + std::to_string(cell.quantity) + ") | " +
              ((active_tab == 1) ? "LMB: WITHDRAW TO PACK" : "LMB: USE/EQUIP/SELL");
        }
      }
    }
  }

  if (active_tab == 7) {
    // Step 16: the BESTIARY view keeps the active crafted countermeasures
    // readable above the grid so the operator always knows how long the
    // PSY-BLOCKER / ANTI-SHOCK window lasts before the next psychic or EMP hit.
    const double strip_h = 18.0;
    const double strip_y = layout.grid_cells[0].y - strip_h - 5.0;
    if (strip_y > layout.tab_bestiary.y + layout.tab_bestiary.h) {
      double sx = mx + 12.0;
      const double strip_right = mx + mw - 12.0;
      if (s.psy_blocker_s > 0.0) {
        char psy_buf[48];
        std::snprintf(psy_buf, sizeof(psy_buf), "[PSY-BLOCKER %.0fs]",
                      std::max(0.0, s.psy_blocker_s));
        sx += drawTacticalStatusPill(g, sx, strip_y, psy_buf, 168, 96, 232, true,
                                     0.6) +
              6.0;
      }
      if (s.anti_shock_s > 0.0) {
        char shk_buf[48];
        std::snprintf(shk_buf, sizeof(shk_buf), "[ANTI-SHOCK %.0fs]",
                      std::max(0.0, s.anti_shock_s));
        sx += drawTacticalStatusPill(g, sx, strip_y, shk_buf, kCyanR, kCyanG,
                                     kCyanB, true, 0.6) +
              6.0;
      }
      if (sx > mx + 12.0 && sx < strip_right) {
        char tot_buf[72];
        std::snprintf(tot_buf, sizeof(tot_buf), "TROPHIES %u | MOBS %zu | LAIRS %zu",
                      static_cast<unsigned>(s.total_mob_trophies),
                      s.alive_mob_count, s.active_lair_count);
        g.font("700 8px ui-monospace, monospace");
        g.textAlign("right");
        g.textBaseline("middle");
        g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG + 30, kCrimsonB + 30, 0.94));
        g.fillText(tot_buf, strip_right, strip_y + 9.0, strip_right - sx);
        g.textAlign("left");
      }
    }
  }

  // Bottom utility action bar inside the modal: CLEAN / REPAIR / INSURE / SEND MAIL.
  auto drawActionButton = [&](const HudRect& r,
                              const std::string& label,
                              bool enabled,
                              int accent_r,
                              int accent_g,
                              int accent_b) {
    g.fillStyle(enabled ? rgbaCss(accent_r, accent_g, accent_b, 0.20)
                        : "rgba(24, 28, 24, 0.72)");
    g.beginPath();
    g.roundRect(r.x, r.y, r.w, r.h, 4.0);
    g.fill();
    g.strokeStyle(enabled ? rgbaCss(accent_r, accent_g, accent_b, 0.88)
                          : "rgba(96, 108, 88, 0.45)");
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(r.x, r.y, r.w, r.h, 4.0);
    g.stroke();
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(enabled ? rgbaCss(kTextR, kTextG, kTextB, 0.98)
                        : rgbaCss(140, 148, 132, 0.78));
    g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 8.0);
  };

  drawActionButton(layout.btn_sell_trophies,
                   "SELL TROPHIES " + std::to_string(s.total_mob_trophies), true,
                   186, 110, 232);
  drawActionButton(layout.btn_clean_weapon,
                   "CLEAN " + std::to_string(s.clean_cost_credits) + " CR", true,
                   kAmberR, kAmberG, kAmberB);
  if (s.in_safe_zone) {
    drawActionButton(layout.btn_repair_weapon,
                     "REPAIR " + std::to_string(s.repair_cost_credits) + " CR", true,
                     kBlueR, kBlueG, kBlueB);
  } else {
    drawActionButton(layout.btn_repair_weapon, "REPAIR SAFE ZONE LOCK", false,
                     128, 138, 122);
  }
  drawActionButton(layout.btn_insure_gear,
                   s.gear_insured ? "INSURED" : "INSURE GEAR",
                   !s.gear_insured, 86, 212, 146);
  drawActionButton(layout.btn_send_parcel, "SEND MAIL", true, kAmberR, kAmberG,
                   kAmberB);

  // Footer tooltip / controls hint inside modal.
  const double foot_y = my + mh - 13.0;
  g.font("600 9px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  if (active_tab == 7 && s.bestiary_rows.empty() && s.wildlife_codex_rows.empty()) {
    g.fillStyle(rgbaCss(206, 150, 246, 0.98));
    g.fillText("BESTIARY EMPTY - HUNT A MOB LAIR, THEN SCAN THE SPECIMEN",
               mx + mw * 0.5, foot_y, mw - 24.0);
  } else if (hovered_idx >= 0) {
    g.fillStyle(rgbaCss(246, 226, 166, 0.98));
    g.fillText(hovered_tooltip, mx + mw * 0.5, foot_y, mw - 24.0);
  } else if (active_tab == 7 && !s.wildlife_codex_rows.empty()) {
    g.fillStyle(rgbaCss(168, 226, 168, 0.96));
    g.fillText(
        "CODEX: ANOMALOUS MOBS + NATURAL WILDLIFE | [E] FIELD DRESS CARCASSES | SELL TROPHIES",
        mx + mw * 0.5, foot_y, mw - 24.0);
  } else {
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
    g.fillText("TAB/I CLOSE | LMB: USE/STASH/BUY/CLAIM/CRAFT | [9/0/U] SCAN MOBS | SELL TROPHIES",
               mx + mw * 0.5, foot_y, mw - 24.0);
  }
  g.textAlign("left");
}

void drawEnemyEspOverlay(fs::Ctx2D& g, const CombatHudState& s) {
  if (!s.dev_enemy_esp || s.esp_markers.empty()) {
    return;
  }
  for (const HudEspMarker& m : s.esp_markers) {
    const double bw = std::max(14.0, m.box_w);
    const double bh = std::max(26.0, m.box_h);
    const double bx = m.screen_x - bw * 0.5;
    const double by = m.screen_y;

    int r = 248;
    int gr = 72;
    int b = 54;
    if (m.occluded) {
      r = 232;
      gr = 168;
      b = 54;
    } else if (!m.hostile) {
      r = 78;
      gr = 188;
      b = 244;
    }

    // Subtle translucent backdrop tint so the tracked silhouette reads cleanly.
    g.fillStyle(rgbaCss(r, gr, b, m.occluded ? 0.08 : 0.12));
    g.fillRect(bx, by, bw, bh);

    // Dark contrast underlay for crisp visibility across bright or dark scenes.
    g.strokeStyle("rgba(6, 8, 8, 0.78)");
    g.lineWidth(4.2);
    if (m.occluded) {
      g.setLineDash({6.0, 4.0});
    }
    g.beginPath();
    g.rect(bx, by, bw, bh);
    g.stroke();

    // Main glowing crimson / amber dashed bounding box.
    g.strokeStyle(rgbaCss(r, gr, b, m.occluded ? 0.88 : 0.94));
    g.lineWidth(m.occluded ? 1.3 : 1.5);
    g.beginPath();
    g.rect(bx, by, bw, bh);
    g.stroke();
    g.setLineDash({});

    // Heavy corner brackets.
    const double cl = std::clamp(std::min(bw, bh) * 0.26, 4.5, 12.0);
    g.strokeStyle(rgbaCss(r, gr, b, 0.98));
    g.lineWidth(2.4);
    g.lineCap("square");
    g.beginPath();
    g.moveTo(bx, by + cl);
    g.lineTo(bx, by);
    g.lineTo(bx + cl, by);
    g.moveTo(bx + bw - cl, by);
    g.lineTo(bx + bw, by);
    g.lineTo(bx + bw, by + cl);
    g.moveTo(bx, by + bh - cl);
    g.lineTo(bx, by + bh);
    g.lineTo(bx + cl, by + bh);
    g.moveTo(bx + bw - cl, by + bh);
    g.lineTo(bx + bw, by + bh);
    g.lineTo(bx + bw, by + bh - cl);
    g.stroke();
    g.lineCap("round");

    // Thin vertical HP bar along left edge of the ESP box.
    const double hp_x = bx - 5.5;
    const double hp_y = by + 1.0;
    const double hp_w = 3.2;
    const double hp_h = std::max(4.0, bh - 2.0);
    g.fillStyle("rgba(8, 12, 10, 0.86)");
    g.fillRect(hp_x - 0.6, hp_y - 0.6, hp_w + 1.2, hp_h + 1.2);
    const double hp_frac = std::clamp(static_cast<double>(m.health_ratio), 0.0, 1.0);
    int hr = 76;
    int hg = 214;
    int hb = 128;
    if (hp_frac < 0.28) {
      hr = kCrimsonR;
      hg = kCrimsonG;
      hb = kCrimsonB;
    } else if (hp_frac < 0.55) {
      hr = kAmberR;
      hg = kAmberG;
      hb = kAmberB;
    }
    const double fill_h = hp_h * hp_frac;
    if (fill_h > 0.5) {
      g.fillStyle(rgbaCss(hr, hg, hb, 0.98));
      g.fillRect(hp_x, hp_y + hp_h - fill_h, hp_w, fill_h);
    }

    // Compact label + distance pill above the box (e.g. "BOT 18m").
    const std::string base_lbl =
        m.label.empty() ? (m.hostile ? "BOT" : "ALLY") : m.label;
    const int dist_m = static_cast<int>(std::lround(std::max(0.0, m.distance_m)));
    const std::string tag = base_lbl + " " + std::to_string(dist_m) + "m";
    g.font("700 8.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    const double text_w = g.measureText(tag).width;
    const double pill_w = std::max(34.0, text_w + 10.0);
    const double pill_h = 13.0;
    const double pill_x = m.screen_x - pill_w * 0.5;
    const double pill_y = by - pill_h - 3.0;
    g.fillStyle("rgba(10, 14, 12, 0.86)");
    g.beginPath();
    g.roundRect(pill_x, pill_y, pill_w, pill_h, 2.5);
    g.fill();
    g.strokeStyle(rgbaCss(r, gr, b, 0.90));
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(pill_x, pill_y, pill_w, pill_h, 2.5);
    g.stroke();
    g.fillStyle(m.occluded ? rgbaCss(252, 224, 146, 0.98)
                           : rgbaCss(254, 214, 204, 0.98));
    g.fillText(tag, m.screen_x, pill_y + pill_h * 0.5 + 0.5, pill_w - 4.0);
  }
  g.textAlign("left");
}

// ---------------------------------------------------------------------------
// Step 11: Gas Mask respirator optics, hazard alert pill, 3D Gunsmith
// workbench, scenario Map Editor bar, and live chat lines.
// ---------------------------------------------------------------------------

/** Fills one compact clickable workbench button with an optional active tint. */
void drawWorkbenchButton(fs::Ctx2D& g,
                        const HudRect& r,
                        const std::string& label,
                        bool active,
                        int accent_r,
                        int accent_g,
                        int accent_b,
                        const char* font_css = "700 9px ui-monospace, monospace") {
  g.fillStyle(active ? rgbaCss(accent_r, accent_g, accent_b, 0.24)
                     : "rgba(21, 28, 24, 0.90)");
  g.beginPath();
  g.roundRect(r.x, r.y, r.w, r.h, 3.5);
  g.fill();
  g.strokeStyle(active ? rgbaCss(accent_r, accent_g, accent_b, 0.98)
                       : kBorderOliveSoft);
  g.lineWidth(active ? 1.5 : 1.0);
  g.beginPath();
  g.roundRect(r.x, r.y, r.w, r.h, 3.5);
  g.stroke();
  g.font(font_css);
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(active ? rgbaCss(252, 242, 202, 0.99)
                     : rgbaCss(kTextR, kTextG, kTextB, 0.94));
  g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 8.0);
}

/** Subtle dark rubber respirator vignette, dual lens curvature, and filter bar. */
void drawGasMaskOverlay(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  if (fw <= 0.0 || fh <= 0.0) {
    return;
  }

  // Dark rubber respirator edge vignette keeps the playfield readable.
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double outer_r = std::hypot(cx, cy);
  const fs::CanvasGradient rubber =
      g.createRadialGradient(cx, cy, std::min(fw, fh) * 0.34, cx, cy, outer_r);
  rubber.addColorStop(0.0, "rgba(10, 12, 11, 0.0)");
  rubber.addColorStop(0.66, "rgba(8, 10, 9, 0.32)");
  rubber.addColorStop(1.0, "rgba(3, 4, 4, 0.80)");
  g.fillStyle(rubber);
  g.fillRect(0.0, 0.0, fw, fh);

  // Dual lens curvature frame: two elliptical optical ports with soft rims.
  const double lens_dx = fw * 0.205;
  const double lens_rx = fw * 0.235;
  const double lens_ry = fh * 0.315;
  for (int side = -1; side <= 1; side += 2) {
    const double lx = cx + static_cast<double>(side) * lens_dx;

    g.strokeStyle("rgba(4, 6, 6, 0.82)");
    g.lineWidth(std::max(3.0, fh * 0.015));
    g.beginPath();
    g.ellipse(lx, cy, lens_rx, lens_ry, 0.0, 0.0, kPi * 2.0, false);
    g.stroke();

    g.strokeStyle("rgba(52, 70, 58, 0.52)");
    g.lineWidth(1.3);
    g.beginPath();
    g.ellipse(lx, cy, lens_rx + 2.5, lens_ry + 2.5, 0.0, 0.0, kPi * 2.0, false);
    g.stroke();
  }

  // Nose bridge shadow between both optical ports.
  const fs::CanvasGradient bridge =
      g.createLinearGradient(cx - fw * 0.05, cy, cx + fw * 0.05, cy);
  bridge.addColorStop(0.0, "rgba(6, 8, 7, 0.0)");
  bridge.addColorStop(0.5, "rgba(6, 8, 7, 0.42)");
  bridge.addColorStop(1.0, "rgba(6, 8, 7, 0.0)");
  g.fillStyle(bridge);
  g.fillRect(cx - fw * 0.05, cy - lens_ry * 0.55, fw * 0.10, lens_ry * 1.10);

  // Compact MASK FILTER <pct>% bar above the quick hotbar.
  const int pct =
      static_cast<int>(std::lround(std::clamp(s.gas_mask_filter, 0.0, 1.0) * 100.0));
  int fr = 88;
  int fg = 196;
  int fb = 128;
  if (pct <= 15) {
    fr = kCrimsonR;
    fg = kCrimsonG;
    fb = kCrimsonB;
  } else if (pct <= 40) {
    fr = kAmberR;
    fg = kAmberG;
    fb = kAmberB;
  }

  const double bw = 216.0;
  const double bh = 25.0;
  const double bx = (fw - bw) * 0.5;
  const double by = std::max(96.0, fh - bh - 78.0);

  g.fillStyle("rgba(10, 14, 12, 0.90)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.fill();
  g.strokeStyle(rgbaCss(fr, fg, fb, 0.88));
  g.lineWidth(1.3);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.stroke();

  char filter_buf[48];
  std::snprintf(filter_buf, sizeof(filter_buf), "MASK FILTER %d%%", pct);
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(fr, fg, fb, 0.98));
  g.fillText(filter_buf, bx + 9.0, by + 9.0);

  drawBar(g, bx + 9.0, by + 15.5, bw - 18.0, 5.0,
          std::clamp(s.gas_mask_filter, 0.0, 1.0), fr, fg, fb, 0.96);
  g.textAlign("left");
}

/** Pulsing yellow/green hazard alert pill above the reticle. */
void drawHazardWarningPill(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!(s.hazard_intensity > 0.05)) {
    return;
  }

  static double hazard_clock = 0.0;
  hazard_clock += 0.22;
  const double pulse = 0.5 + 0.5 * std::sin(hazard_clock);
  const double intensity = std::clamp(s.hazard_intensity, 0.0, 1.0);

  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const std::string text = "! TOXIC GAS / RADIATION - PRESS F7 GAS MASK !";

  g.font("700 9.5px ui-monospace, monospace");
  const double text_w = g.measureText(text).width;
  const double bw = std::min(fw - 24.0, std::max(240.0, text_w + 30.0));
  const double bh = 22.0;
  const double bx = (fw - bw) * 0.5;
  const double by = std::max(84.0, fh * 0.5 - 92.0);

  const int hr = static_cast<int>(std::lround(214.0 + 22.0 * pulse));
  const int hg = static_cast<int>(std::lround(196.0 - 34.0 * pulse));
  const int hb = 54;

  g.fillStyle(rgbaCss(34, 30, 10, 0.86 + 0.10 * intensity));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.fill();
  g.strokeStyle(rgbaCss(hr, hg, hb, 0.62 + 0.36 * pulse));
  g.lineWidth(1.2 + 1.0 * pulse);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.stroke();

  // Left warning chevron block tinted by hazard intensity.
  g.fillStyle(rgbaCss(hr, hg, hb, 0.86));
  g.beginPath();
  g.roundRect(bx + 5.0, by + 4.0, 4.0, bh - 8.0, 2.0);
  g.fill();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(250, 238, 176, 0.96 + 0.04 * pulse));
  g.fillText(text, bx + bw * 0.5 + 3.0, by + bh * 0.5 + 0.5, bw - 16.0);
  g.textAlign("left");
}

/** Draws one compact tactical status pill and returns its occupied width. */
double drawTacticalStatusPill(fs::Ctx2D& g, double x, double y,
                              const std::string& label, int r, int gr, int b,
                              bool bright, double pulse = 0.0) {
  if (label.empty()) {
    return 0.0;
  }
  g.font("700 8.5px ui-monospace, monospace");
  const double text_w = g.measureText(label).width;
  const double pad_x = 7.0;
  const double h = 18.0;
  const double w = text_w + pad_x * 2.0;
  const double glow = std::clamp(pulse, 0.0, 1.0);

  g.fillStyle(rgbaCss(r, gr, b, bright ? 0.24 + 0.12 * glow : 0.14));
  g.beginPath();
  g.roundRect(x, y, w, h, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(r, gr, b, bright ? 0.86 + 0.14 * glow : 0.62));
  g.lineWidth(bright ? 1.6 : 1.1);
  g.beginPath();
  g.roundRect(x, y, w, h, 3.5);
  g.stroke();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(bright ? rgbaCss(238, 252, 246, 0.99)
                     : rgbaCss(kTextR, kTextG, kTextB, 0.94));
  g.fillText(label, x + w * 0.5, y + h * 0.5 + 0.5, w - 4.0);
  g.textAlign("left");
  return w;
}

/**
 * Step 14: true when a full-screen optics, modal, or spectator layer owns the
 * view, so reticle-space overlays (bore marker, cover chips) must stay hidden.
 */
bool reticleLayersSuppressed(const CombatHudState& s) noexcept {
  return s.player_dead || s.replay_active || s.drone_active ||
         s.binoculars_active || s.inventory_open || s.gunsmith_inspect_open;
}

/**
 * Step 14: Height-over-Bore clearance marker.
 *
 * When the sight picture is clear but the barrel is physically buried in a
 * window sill, door jamb, or lintel, a crisp bright amber-orange `X` inside a
 * diamond pins the exact interception point in the viewport, tagged `BORE`, so
 * the operator instantly understands why the shot is refused instead of
 * suspecting a broken trigger.
 */
void drawBoreBlockMarker(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.bore_blocked || reticleLayersSuppressed(s)) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double bx = s.bore_block_screen_x;
  const double by = s.bore_block_screen_y;
  if (!(bx >= -12.0 && bx <= fw + 12.0 && by >= -12.0 && by <= fh + 12.0)) {
    return;
  }

  static double bore_clock = 0.0;
  bore_clock += 0.22;
  const double pulse = 0.5 + 0.5 * std::sin(bore_clock);

  // Bright amber-orange clearance warning, deliberately hotter than the
  // tactical amber so it never reads as a routine status pill.
  constexpr int kBoreR = 252;
  constexpr int kBoreG = 136;
  constexpr int kBoreB = 44;

  const double r = 11.0 + 1.3 * pulse;

  // Dark underlay keeps the marker readable over bright sky and concrete.
  g.strokeStyle("rgba(10, 8, 4, 0.74)");
  g.lineWidth(4.8);
  g.beginPath();
  g.moveTo(bx, by - r);
  g.lineTo(bx + r, by);
  g.lineTo(bx, by + r);
  g.lineTo(bx - r, by);
  g.closePath();
  g.stroke();

  g.strokeStyle(rgbaCss(kBoreR, kBoreG, kBoreB, 0.82 + 0.18 * pulse));
  g.lineWidth(1.9);
  g.beginPath();
  g.moveTo(bx, by - r);
  g.lineTo(bx + r, by);
  g.lineTo(bx, by + r);
  g.lineTo(bx - r, by);
  g.closePath();
  g.stroke();

  // Crisp X core marking the exact sill / jamb point intercepting the barrel.
  const double d = 5.4;
  g.lineCap("round");
  g.strokeStyle("rgba(12, 8, 4, 0.72)");
  g.lineWidth(4.4);
  g.beginPath();
  g.moveTo(bx - d, by - d);
  g.lineTo(bx + d, by + d);
  g.moveTo(bx + d, by - d);
  g.lineTo(bx - d, by + d);
  g.stroke();

  g.strokeStyle(rgbaCss(255, 182, 96, 0.96));
  g.lineWidth(2.1);
  g.beginPath();
  g.moveTo(bx - d, by - d);
  g.lineTo(bx + d, by + d);
  g.moveTo(bx + d, by - d);
  g.lineTo(bx - d, by + d);
  g.stroke();

  g.fillStyle(rgbaCss(kBoreR, kBoreG, kBoreB, 0.96));
  g.beginPath();
  g.arc(bx, by, 1.6, 0.0, kPi * 2.0, false);
  g.fill();

  // Tiny `BORE` tag pinned beside the diamond, flipped inside on the frame edge.
  g.font("700 7.5px ui-monospace, monospace");
  const std::string tag = "BORE";
  const double tw = g.measureText(tag).width;
  const double pw = tw + 9.0;
  const double ph = 12.0;
  double px = bx + r + 4.0;
  if (px + pw > fw - 4.0) {
    px = bx - r - pw - 4.0;
  }
  px = std::clamp(px, 4.0, std::max(4.0, fw - pw - 4.0));
  const double py = std::clamp(by - ph - 2.0, 4.0, std::max(4.0, fh - ph - 4.0));

  g.fillStyle("rgba(30, 16, 4, 0.92)");
  g.beginPath();
  g.roundRect(px, py, pw, ph, 2.5);
  g.fill();
  g.strokeStyle(rgbaCss(kBoreR, kBoreG, kBoreB, 0.92));
  g.lineWidth(1.0);
  g.beginPath();
  g.roundRect(px, py, pw, ph, 2.5);
  g.stroke();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(255, 220, 158, 0.98));
  g.fillText(tag, px + pw * 0.5, py + ph * 0.5 + 0.5, pw - 3.0);
  g.textAlign("left");
}

/**
 * Step 14: compact tactical cover & aperture chip stack.
 *
 * Anchored just below-right of the reticle so the operator reads the live cover
 * type (`WINDOW SILL`, `CORNER LEFT/RIGHT`, `LOW COVER`, `NARROW SLIT`), the
 * cyan `AUTO-PEEK`, the emerald `BRACED` recoil cut, the pulsing amber
 * `BLIND-FIRE`, and the muted amber `WALL TUCK` without losing the sight picture.
 * The contextual cover prompt only takes the interact slot when nothing else
 * already needs it.
 */
void drawCoverApertureIndicator(fs::Ctx2D& g, const CombatHudState& s, int w,
                                int h) {
  if (!(s.cover_active || s.blind_fire_active) || reticleLayersSuppressed(s)) {
    return;
  }

  struct CoverChip {
    std::string label;
    int r = kAmberR;
    int gr = kAmberG;
    int b = kAmberB;
    bool bright = true;
    bool pulsing = false;
  };
  std::vector<CoverChip> chips;

  std::string type_label = s.cover_badge;
  if (!type_label.empty()) {
    if (type_label.front() != '[' || type_label.back() != ']') {
      type_label = "[" + type_label + "]";
    }
    chips.push_back(CoverChip{type_label, kAmberR, kAmberG, kAmberB, true, false});
  }
  if (s.cover_auto_peeking) {
    chips.push_back(CoverChip{"[AUTO-PEEK]", kCyanR, kCyanG, kCyanB, true, false});
  }
  if (s.cover_braced) {
    chips.push_back(
        CoverChip{"[BRACED -60% REC]", kGreenR, kGreenG, kGreenB, true, false});
  }
  if (s.blind_fire_active) {
    chips.push_back(CoverChip{"[BLIND-FIRE]", kAmberR, kAmberG, kAmberB, true, true});
  }
  if (s.weapon_tuck_alpha > 0.45) {
    chips.push_back(CoverChip{"[WALL TUCK]", 178, 140, 74, false, false});
  }

  // Contextual cover prompt: only while resting in cover, never while peeking or
  // blind-firing, and only when no world interact prompt owns the slot.
  const bool show_prompt = s.cover_active && !s.cover_auto_peeking &&
                           !s.blind_fire_active && !s.cover_prompt.empty() &&
                           s.interact_prompt.empty();
  if (chips.empty() && !show_prompt) {
    return;
  }

  static double cover_chip_clock = 0.0;
  cover_chip_clock += 0.18;
  const double pulse = 0.5 + 0.5 * std::sin(cover_chip_clock);

  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double ads = std::clamp(s.ads_alpha, 0.0, 1.0);
  const double spread_px =
      std::max(3.0, s.effective_spread_rad * 700.0 * (1.0 - 0.55 * ads));
  const double chip_h = 17.0;
  const double gap = 4.0;

  g.font("700 8.5px ui-monospace, monospace");
  double widest = 0.0;
  for (const CoverChip& chip : chips) {
    widest = std::max(widest, g.measureText(chip.label).width);
  }
  const double chip_w = std::min(std::max(74.0, widest + 18.0), 210.0);

  // Slightly below-right of the reticle, pulled back inside narrow viewports.
  double x = std::min(cx + spread_px + 26.0, fw - chip_w - 12.0);
  x = std::max(12.0, x);
  double y = cy + 24.0;
  const double count = static_cast<double>(chips.size());
  const double stack_h =
      count > 0.0 ? count * chip_h + (count - 1.0) * gap : 0.0;
  if (stack_h > 0.0 && y + stack_h > fh - 96.0) {
    y = std::max(24.0, fh - 96.0 - stack_h);
  }

  for (const CoverChip& chip : chips) {
    const double glow = chip.pulsing ? pulse : 0.0;
    g.fillStyle(rgbaCss(chip.r, chip.gr, chip.b,
                        chip.bright ? 0.20 + 0.12 * glow : 0.12));
    g.beginPath();
    g.roundRect(x, y, chip_w, chip_h, 3.0);
    g.fill();
    g.strokeStyle(rgbaCss(chip.r, chip.gr, chip.b,
                          chip.bright ? 0.84 + 0.16 * glow : 0.58));
    g.lineWidth(chip.bright ? 1.4 : 1.0);
    g.beginPath();
    g.roundRect(x, y, chip_w, chip_h, 3.0);
    g.stroke();

    // Left status tick keeps the same visual language as the tactical pills.
    g.fillStyle(rgbaCss(chip.r, chip.gr, chip.b, 0.88));
    g.beginPath();
    g.roundRect(x + 4.0, y + 3.5, 2.6, chip_h - 7.0, 1.2);
    g.fill();

    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(chip.bright ? rgbaCss(240, 250, 236, 0.99)
                            : rgbaCss(kTextR, kTextG, kTextB, 0.90));
    g.fillText(chip.label, x + chip_w * 0.5 + 1.5, y + chip_h * 0.5 + 0.5,
               chip_w - 12.0);
    g.textAlign("left");
    y += chip_h + gap;
  }

  // Contextual cover prompt: only while resting in cover, never while peeking or
  // blind-firing, and only when no world interact prompt owns the slot.
  if (show_prompt) {
    g.font("700 9.5px ui-monospace, monospace");
    const double tw = g.measureText(s.cover_prompt).width;
    const double pw = std::min(fw - 24.0, std::max(172.0, tw + 24.0));
    const double ph = 20.0;
    const double px = (fw - pw) * 0.5;
    const double py = std::min(std::max(84.0, cy + 92.0), fh - ph - 12.0);

    g.fillStyle("rgba(14, 22, 18, 0.88)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.82));
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.0);
    g.stroke();

    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(214, 244, 226, 0.98));
    g.fillText(s.cover_prompt, px + pw * 0.5, py + ph * 0.5 + 0.5, pw - 10.0);
    g.textAlign("left");
  }
}

/**
 * Step 12: stance / movement pills anchored beside the bottom-left vitals stack:
 * `[LEAN L]`, `[LEAN R]`, `[PRONE]`, `[SLIDE]`, and the bright
 * `[MOUNTED -65% REC]` brace indicator.
 */
void drawTacticalMovementPills(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  struct Pill {
    std::string label;
    int r;
    int gr;
    int b;
    bool bright;
    bool pulse;
  };
  std::vector<Pill> pills;

  // Cyan is reserved for stable stances, amber for transitional movement.
  const int cyan_r = 84;
  const int cyan_g = 206;
  const int cyan_b = 218;

  if (s.lean_amount > 0.25) {
    pills.push_back(Pill{"[LEAN R]", cyan_r, cyan_g, cyan_b, true, false});
  } else if (s.lean_amount < -0.25) {
    pills.push_back(Pill{"[LEAN L]", cyan_r, cyan_g, cyan_b, true, false});
  }
  if (s.prone_active) {
    pills.push_back(Pill{"[PRONE]", cyan_r, cyan_g, cyan_b, true, false});
  }
  if (s.slide_active) {
    pills.push_back(Pill{"[SLIDE]", kAmberR, kAmberG, kAmberB, true, true});
  }
  if (s.weapon_mounted) {
    pills.push_back(Pill{"[MOUNTED -65% REC]", cyan_r, cyan_g, cyan_b, true, true});
  }
  if (pills.empty()) {
    return;
  }

  static double pill_clock = 0.0;
  pill_clock += 0.16;
  const double pulse = 0.5 + 0.5 * std::sin(pill_clock);

  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double vw = 244.0;
  const double vh = 86.0;
  const double vy = std::max(16.0, fh - vh - 16.0);

  // One horizontal badge row in the vitals band: it clears the squad/chat log
  // above (x <= 308), the centered quick hotbar below (y >= fh - 64) and the
  // weapon info box on the right (x >= fw - 280).
  const double row_x = std::max(320.0, 16.0 + vw + 12.0);
  const double row_right = fw - 280.0 - 8.0;
  const double available = row_right - row_x;
  if (available < 96.0) {
    return;
  }

  const double gap = 6.0;
  double x = row_x;
  const double y = vy + 4.0;

  for (const Pill& pill : pills) {
    g.font("700 8.5px ui-monospace, monospace");
    const double pill_w = g.measureText(pill.label).width + 14.0;
    if (x + pill_w > row_right) {
      break;
    }
    x += drawTacticalStatusPill(g, x, y, pill.label, pill.r, pill.gr, pill.b,
                                pill.bright, pill.pulse ? pulse : 0.0) +
         gap;
  }
  g.textAlign("left");
}

/**
 * Step 12: tactile Check-Mag readout floating just above the weapon info box,
 * fading out with `mag_check_alpha` so it never competes with live ammo.
 */
void drawMagCheckReadout(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (s.mag_check_text.empty() || !(s.mag_check_alpha > 0.02)) {
    return;
  }
  const double alpha = std::clamp(s.mag_check_alpha, 0.0, 1.0);
  const double pw = 264.0;
  const double ph = 92.0;
  const double px = std::max(8.0, static_cast<double>(w) - pw - 16.0);
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

  g.font("700 9px ui-monospace, monospace");
  const double text_w = g.measureText(s.mag_check_text).width;
  const double bh = 20.0;
  const double bw = std::min(pw, std::max(132.0, text_w + 26.0));
  const double bx = px + pw - bw;
  const double by = std::max(8.0, py - bh - 8.0);

  // Amber inspection tint: a qualitative feel check, not a numeric counter.
  g.fillStyle(rgbaCss(30, 26, 12, 0.90 * alpha));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.94 * alpha));
  g.lineWidth(1.3);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.stroke();

  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.94 * alpha));
  g.beginPath();
  g.roundRect(bx + 5.0, by + 4.0, 3.5, bh - 8.0, 1.5);
  g.fill();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(250, 236, 186, 0.98 * alpha));
  g.fillText(s.mag_check_text, bx + bw * 0.5 + 2.0, by + bh * 0.5 + 0.5,
             bw - 14.0);
  g.textAlign("left");
}

/**
 * Step 12: dynamic raid event banner (`"AIRDROP INCOMING - ROOFTOP"`,
 * `"BOSS SQUAD: WARDEN HEAVY-01"`) cleanly centered below the compass.
 */
void drawRaidEventBanner(fs::Ctx2D& g, const CombatHudState& s, int w) {
  if (s.raid_event_banner.empty()) {
    return;
  }
  const double fw = static_cast<double>(w);
  g.font("700 11px ui-monospace, monospace");
  const double text_w = g.measureText(s.raid_event_banner).width;
  const double bw = std::min(fw - 24.0, std::max(220.0, text_w + 40.0));
  const double bh = 24.0;
  const double bx = (fw - bw) * 0.5;
  // Clears the compass panel and its numeric bearing readout above.
  const double by = 70.0 + mobTopStackOffset(s);

  static double banner_clock = 0.0;
  banner_clock += 0.20;
  const double pulse = 0.5 + 0.5 * std::sin(banner_clock);

  g.fillStyle(rgbaCss(34, 24, 10, 0.90 + 0.06 * pulse));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.72 + 0.26 * pulse));
  g.lineWidth(1.3 + 0.8 * pulse);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 5.0);
  g.stroke();

  // Paired amber chevrons frame the event text.
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.90));
  for (int side = 0; side < 2; ++side) {
    const double cx = (side == 0) ? (bx + 11.0) : (bx + bw - 11.0);
    const double dir = (side == 0) ? 1.0 : -1.0;
    g.beginPath();
    g.moveTo(cx - dir * 3.4, by + bh * 0.5 - 4.4);
    g.lineTo(cx + dir * 1.6, by + bh * 0.5);
    g.lineTo(cx - dir * 3.4, by + bh * 0.5 + 4.4);
    g.closePath();
    g.fill();
  }

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(252, 232, 178, 0.98));
  g.fillText(s.raid_event_banner, bx + bw * 0.5, by + bh * 0.5 + 0.5,
             bw - 40.0);
  g.textAlign("left");
}

/** Right-side 3D Gunsmith workbench: 5 hardpoints, live stat bars, RESET/CLOSE. */
void drawGunsmithInspectPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.gunsmith_inspect_open) {
    return;
  }

  const GunsmithInspectLayout layout = computeGunsmithInspectLayout(w, h);
  const HudRect& p = layout.panel;

  drawTacticalFrame(g, p.x, p.y, p.w, p.h, 6.0, true);

  // Header strip.
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.14));
  g.beginPath();
  g.roundRect(p.x + 2.0, p.y + 2.0, p.w - 4.0, 24.0, 4.5);
  g.fill();
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.roundRect(p.x + 8.0, p.y + 8.0, 3.5, 12.0, 1.2);
  g.fill();

  g.font("700 9.5px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.fillText("3D GUNSMITH [F2]", p.x + 16.0, p.y + 14.5,
             std::max(40.0, p.w - 90.0));

  const HudRect& close = layout.btn_close;
  g.fillStyle("rgba(46, 22, 20, 0.90)");
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.90));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.0);
  g.stroke();
  g.font("700 8.5px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(250, 214, 208, 0.98));
  g.fillText("[CLOSE]", close.x + close.w * 0.5, close.y + close.h * 0.5 + 0.5);

  // Five clickable hardpoint sockets, tinted when an attachment occupies them.
  const std::string summary = s.attachment_summary;
  const bool filled[5] = {
      summary.find("SUPP") != std::string::npos,
      summary.find("SCOPE") != std::string::npos ||
          summary.find("REDDOT") != std::string::npos,
      summary.find("GRIP") != std::string::npos,
      summary.find("EXTMAG") != std::string::npos,
      summary.find("LASER") != std::string::npos,
  };
  static const char* const kSlotLabels[5] = {
      "MUZZLE", "OPTIC", "GRIP", "MAGAZINE", "LASER"};
  const HudRect* const slots[5] = {&layout.btn_slot_muzzle,
                                   &layout.btn_slot_optic,
                                   &layout.btn_slot_grip,
                                   &layout.btn_slot_mag,
                                   &layout.btn_slot_laser};
  for (std::size_t i = 0; i < 5u; ++i) {
    drawWorkbenchButton(g, *slots[i], kSlotLabels[i], filled[i],
                        kBlueR, kBlueG, kBlueB);
  }

  // Five clean horizontal stat bars.
  const double pad_x = 10.0;
  const double stats_top = p.y + 140.0;
  g.font("700 8px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
  g.fillText("LIVE 3D STATS", p.x + pad_x, stats_top);
  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(0.9);
  g.beginPath();
  g.moveTo(p.x + pad_x + 84.0, stats_top);
  g.lineTo(p.x + p.w - pad_x, stats_top);
  g.stroke();

  const double bar_x = p.x + pad_x + 62.0;
  const double bar_w = std::max(24.0, p.w - pad_x * 2.0 - 62.0 - 30.0);
  const double row_h = 15.0;
  const double first_row_y = stats_top + 12.0;
  for (std::size_t i = 0; i < 5u; ++i) {
    const double row_y = first_row_y + static_cast<double>(i) * row_h;
    const double value = std::clamp(
        i == 0u ? s.gs_damage_norm
                : (i == 1u ? s.gs_rpm_norm
                           : (i == 2u ? s.gs_accuracy_norm
                                      : (i == 3u ? s.gs_control_norm
                                                 : s.gs_stealth_norm))),
        0.0, 1.0);
    int vr = 92;
    int vg = 194;
    int vb = 126;
    if (value < 0.34) {
      vr = kCrimsonR;
      vg = kCrimsonG;
      vb = kCrimsonB;
    } else if (value < 0.62) {
      vr = kAmberR;
      vg = kAmberG;
      vb = kAmberB;
    }

    g.font("600 8px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
    g.fillText(i == 0u ? "DAMAGE"
                       : (i == 1u ? "FIRE RATE"
                                  : (i == 2u ? "ACCURACY"
                                             : (i == 3u ? "CONTROL" : "STEALTH"))),
               p.x + pad_x, row_y);
    drawBar(g, bar_x, row_y - 3.5, bar_w, 7.0, value, vr, vg, vb, 0.96);
    g.textAlign("right");
    g.font("700 8px ui-monospace, monospace");
    g.fillStyle(rgbaCss(vr, vg, vb, 0.96));
    g.fillText(std::to_string(static_cast<int>(std::lround(value * 100.0))),
               p.x + p.w - pad_x, row_y);
  }

  // Footer: RESET VIEW action + 360-degree drag hint lines underneath.
  drawWorkbenchButton(g, layout.btn_reset_view, "RESET VIEW", false,
                      kAmberR, kAmberG, kAmberB);
  const double hint_y =
      layout.btn_reset_view.y + layout.btn_reset_view.h + 12.0;
  g.font("600 7.5px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.90));
  g.fillText("[DRAG] ROTATE 360 DEG", p.x + p.w * 0.5, hint_y, p.w - 20.0);
  g.fillText("[CLICK] CYCLE HARDPOINT", p.x + p.w * 0.5, hint_y + 12.0,
             p.w - 20.0);
  g.textAlign("left");
}

/** Right-side compact scenario Map Editor bar with brush, place, undo, export. */
void drawMapEditorPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.map_editor_open) {
    return;
  }

  const MapEditorLayout layout = computeMapEditorLayout(w, h);
  const HudRect& p = layout.panel;

  drawTacticalFrame(g, p.x, p.y, p.w, p.h, 6.0, true);

  // Header strip.
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.14));
  g.beginPath();
  g.roundRect(p.x + 2.0, p.y + 2.0, p.w - 4.0, 24.0, 4.5);
  g.fill();
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.roundRect(p.x + 8.0, p.y + 8.0, 3.5, 12.0, 1.2);
  g.fill();

  g.font("700 9.5px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.fillText("MAP EDITOR [F3]", p.x + 16.0, p.y + 14.5,
             std::max(40.0, p.w - 60.0));

  const HudRect& close = layout.btn_close;
  g.fillStyle("rgba(46, 22, 20, 0.90)");
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.90));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.0);
  g.stroke();
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(250, 214, 208, 0.98));
  g.fillText("X", close.x + close.w * 0.5, close.y + close.h * 0.5 + 0.5);

  // Active brush row: < PREV | brush label | NEXT >.
  drawWorkbenchButton(g, layout.btn_prev_brush, "< PREV", false,
                      kAmberR, kAmberG, kAmberB);
  drawWorkbenchButton(g, layout.btn_next_brush, "NEXT >", false,
                      kAmberR, kAmberG, kAmberB);

  const std::string brush =
      s.map_editor_brush.empty() ? "EXPLOSIVE BARREL" : s.map_editor_brush;
  const double brush_x = layout.btn_prev_brush.x + layout.btn_prev_brush.w + 4.0;
  const double brush_w = layout.btn_next_brush.x - brush_x - 4.0;
  if (brush_w > 8.0) {
    g.fillStyle("rgba(21, 28, 24, 0.88)");
    g.beginPath();
    g.roundRect(brush_x, layout.btn_prev_brush.y, brush_w,
                layout.btn_prev_brush.h, 3.5);
    g.fill();
    g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.62));
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(brush_x, layout.btn_prev_brush.y, brush_w,
                layout.btn_prev_brush.h, 3.5);
    g.stroke();
    g.font("700 8.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(246, 226, 168, 0.98));
    g.fillText(brush, brush_x + brush_w * 0.5,
               layout.btn_prev_brush.y + layout.btn_prev_brush.h * 0.5 + 0.5,
               brush_w - 6.0);
  }

  drawWorkbenchButton(g, layout.btn_place, "PLACE AT AIM", true,
                      kAmberR, kAmberG, kAmberB, "700 10px ui-monospace, monospace");
  drawWorkbenchButton(g, layout.btn_undo, "UNDO", false,
                      kBlueR, kBlueG, kBlueB);
  drawWorkbenchButton(g, layout.btn_clear, "CLEAR", false,
                      kCrimsonR, kCrimsonG, kCrimsonB);
  drawWorkbenchButton(g, layout.btn_export_json, "EXPORT JSON", false,
                      92, 194, 126);
  drawWorkbenchButton(g, layout.btn_import_json, "IMPORT JSON", false,
                      kBlueR, kBlueG, kBlueB);

  // Placed object count + crosshair snap hint.
  char count_buf[64];
  std::snprintf(count_buf, sizeof(count_buf), "PLACED OBJECTS: %zu",
                s.map_editor_count);
  const double row_y = layout.btn_export_json.y + layout.btn_export_json.h;
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText(count_buf, p.x + 10.0, row_y + 14.0, p.w - 20.0);

  g.font("600 8px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
  g.fillText("SNAPS TO CROSSHAIR BVH HIT POINT", p.x + 10.0, row_y + 27.0,
             p.w - 20.0);
  // Compact CLI hint: any authored building mesh can replace the arena floor plan.
  g.fillStyle(rgbaCss(kBlueR, kBlueG, kBlueB, 0.94));
  g.fillText(s.custom_glb_name.empty()
                 ? std::string("CLI: --glb <file.glb>")
                 : ("CLI: --glb " + s.custom_glb_name),
             p.x + 10.0, row_y + 40.0, p.w - 20.0);
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
  g.fillText("[F3] CLOSE EDITOR", p.x + 10.0, row_y + 53.0, p.w - 20.0);
  g.textAlign("left");
}

void drawDevSandboxPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.dev_panel_open) {
    return;
  }
  const DevPanelLayout layout = computeDevPanelLayout(w, h);
  const HudRect& p = layout.panel;
  const int emerald_r = 52;
  const int emerald_g = 204;
  const int emerald_b = 132;
  const int orange_r = 240;
  const int orange_g = 96;
  const int orange_b = 52;

  // Compact dark gunmetal docked panel.
  g.fillStyle("rgba(11, 16, 14, 0.92)");
  g.beginPath();
  g.roundRect(p.x, p.y, p.w, p.h, 6.0);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.78));
  g.lineWidth(1.4);
  g.beginPath();
  g.roundRect(p.x, p.y, p.w, p.h, 6.0);
  g.stroke();

  // Header bar.
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.14));
  g.beginPath();
  g.roundRect(p.x + 2.0, p.y + 2.0, p.w - 4.0, 26.0, 4.5);
  g.fill();
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.roundRect(p.x + 9.0, p.y + 9.0, 3.5, 12.0, 1.2);
  g.fill();

  g.font("700 10px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.fillText("DEV SANDBOX [F1]", p.x + 18.0, p.y + 15.5, std::max(40.0, p.w - 54.0));

  // Close button.
  const HudRect& cls = layout.btn_close;
  g.fillStyle("rgba(46, 22, 20, 0.90)");
  g.beginPath();
  g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.90));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(cls.x, cls.y, cls.w, cls.h, 3.0);
  g.stroke();
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle(rgbaCss(250, 214, 208, 0.98));
  g.fillText("X", cls.x + cls.w * 0.5, cls.y + cls.h * 0.5 + 0.5);

  auto drawDevButton = [&](const HudRect& r,
                           const std::string& label,
                           bool active,
                           int ar,
                           int ag,
                           int ab) {
    g.fillStyle(active ? rgbaCss(ar, ag, ab, 0.24) : "rgba(22, 29, 25, 0.88)");
    g.beginPath();
    g.roundRect(r.x, r.y, r.w, r.h, 3.5);
    g.fill();
    g.strokeStyle(active ? rgbaCss(ar, ag, ab, 0.98) : "rgba(116, 134, 102, 0.42)");
    g.lineWidth(active ? 1.5 : 1.0);
    g.beginPath();
    g.roundRect(r.x, r.y, r.w, r.h, 3.5);
    g.stroke();
    g.font(active ? "700 9px ui-monospace, monospace"
                  : "600 9px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(active ? rgbaCss(252, 240, 198, 0.99)
                       : rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
    g.fillText(label, r.x + r.w * 0.5, r.y + r.h * 0.5 + 0.5, r.w - 8.0);
  };

  drawDevButton(layout.btn_god_mode, "GOD MODE", s.dev_god_mode,
                emerald_r, emerald_g, emerald_b);
  drawDevButton(layout.btn_enemy_esp, "ENEMY ESP", s.dev_enemy_esp,
                orange_r, orange_g, orange_b);
  drawDevButton(layout.btn_third_person, "3RD PERSON", s.dev_third_person,
                kAmberR, kAmberG, kAmberB);
  drawDevButton(layout.btn_orbit_cam, "360 ORBIT", s.dev_orbit_cam,
                kAmberR, kAmberG, kAmberB);
  drawDevButton(layout.btn_test_pickup, "TEST PICKUP", false,
                kBlueR, kBlueG, kBlueB);
  drawDevButton(layout.btn_test_vault, "TEST VAULT", false,
                kBlueR, kBlueG, kBlueB);
  drawDevButton(layout.btn_spawn_weapon, "DROP WEAPON", false,
                emerald_r, emerald_g, emerald_b);

  char speed_buf[32];
  if (std::abs(s.dev_time_scale - 0.25) < 0.02) {
    std::snprintf(speed_buf, sizeof(speed_buf), "SPEED 0.25x");
  } else if (std::abs(s.dev_time_scale - 0.5) < 0.02) {
    std::snprintf(speed_buf, sizeof(speed_buf), "SPEED 0.5x");
  } else {
    std::snprintf(speed_buf, sizeof(speed_buf), "SPEED %.1fx", s.dev_time_scale);
  }
  drawDevButton(layout.btn_slow_mo, speed_buf, s.dev_time_scale < 0.99,
                kAmberR, kAmberG, kAmberB);

  // Mount socket section divider + label.
  const double sec_y = layout.btn_mount_back_left.y - 14.0;
  g.font("700 8px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.92));
  g.fillText("HOLSTER MOUNT SOCKET", p.x + 10.0, sec_y);
  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(0.9);
  g.beginPath();
  g.moveTo(p.x + 132.0, sec_y);
  g.lineTo(p.x + p.w - 10.0, sec_y);
  g.stroke();

  drawDevButton(layout.btn_mount_back_left, "BACK LEFT", s.dev_mount_slot == 1,
                emerald_r, emerald_g, emerald_b);
  drawDevButton(layout.btn_mount_back_right, "BACK RIGHT", s.dev_mount_slot == 2,
                emerald_r, emerald_g, emerald_b);
  drawDevButton(layout.btn_mount_pack_side, "PACK SIDE", s.dev_mount_slot == 3,
                emerald_r, emerald_g, emerald_b);
  drawDevButton(layout.btn_mount_chest, "CHEST RIG", s.dev_mount_slot == 4,
                emerald_r, emerald_g, emerald_b);

  // Step 16: mob spawn section - a cycling mob-pack spawn plus the apex behemoth.
  const double spawn_sec_y = layout.btn_spawn_mob.y - 14.0;
  g.font("700 8px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG + 24, kCrimsonB + 18, 0.94));
  g.fillText("STEP-16 MOB SPAWN", p.x + 10.0, spawn_sec_y);
  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(0.9);
  g.beginPath();
  g.moveTo(p.x + 126.0, spawn_sec_y);
  g.lineTo(p.x + p.w - 10.0, spawn_sec_y);
  g.stroke();

  drawDevButton(layout.btn_spawn_mob, "SPAWN MOB PACK",
                s.alive_mob_count > 0u, orange_r, orange_g, orange_b);
  drawDevButton(layout.btn_spawn_boss, "SPAWN BEHEMOTH", s.mob_boss_active,
                kCrimsonR, kCrimsonG, kCrimsonB);

  // Footer controls legend.
  const double foot_y = layout.btn_spawn_mob.y + layout.btn_spawn_mob.h + 14.0;
  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(0.9);
  g.beginPath();
  g.moveTo(p.x + 10.0, foot_y - 4.0);
  g.lineTo(p.x + p.w - 10.0, foot_y - 4.0);
  g.stroke();

  g.font("600 8.2px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
  g.fillText("[F1] PANEL  [F5] 1P/3P  [F] PICKUP", p.x + 10.0, foot_y + 8.0,
             p.w - 20.0);
  g.fillText("[SPACE] VAULT FENCE  [Q/E] ORBIT", p.x + 10.0, foot_y + 21.0,
             p.w - 20.0);
  g.fillText("[RMB DRAG] 360 CAMERA ORBIT", p.x + 10.0, foot_y + 34.0,
             p.w - 20.0);
  g.textAlign("left");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

#if SH_HAS_PROGRESSIVE_ENGINE

namespace {

// ---------------------------------------------------------------------------
// Step 13: FPV recon drone, binocular rangefinder, thermal vision, replay /
// killcam transport bar, commo-rose radial wheel, and the contract objective
// widget with the ALPHA-2 ally pill and fighter level / LOD badge.
// ---------------------------------------------------------------------------

/**
 * Builds the union outline of two equal circles (a "peanut" dual-optic shape).
 *
 * With `anticlockwise = false` the outline is walked in the winding direction of a
 * clockwise screen rect, so it paints solid on its own.
 * With `anticlockwise = true` the exact same outline is walked in the reversed
 * direction, so under the standard `"nonzero"` fill rule it subtracts cleanly from
 * a clockwise `rect(0, 0, fw, fh)` and leaves both optical tubes as true holes
 * (the shared lens overlap is one single negative-winding lobe, so it stays clear
 * too). The two cusps make the perimeter identical in both directions.
 * The caller must already have called `beginPath()`, because the reverse walk has to
 * live in the same path as the clockwise full-screen rect to subtract from it.
 */
void dualLensPath(fs::Ctx2D& g,
                  double cx,
                  double cy,
                  double sep_m,
                  double radius,
                  bool anticlockwise = false) {
  const double half = std::clamp(sep_m * 0.5, 0.0, radius * 0.985);
  const double theta = std::acos(std::clamp(half / std::max(1e-3, radius), -1.0, 1.0));
  const double ax = cx - half;
  const double bx = cx + half;
  const double chord_y = radius * std::sin(theta);

  if (!anticlockwise) {
    g.moveTo(ax + radius * std::cos(theta), cy + chord_y);
    // Left lobe: outer arc sweep around the left optical tube.
    g.arc(ax, cy, radius, theta, 2.0 * kPi - theta, false);
    // Right lobe: outer arc sweep around the right optical tube.
    g.arc(bx, cy, radius, kPi + theta, 3.0 * kPi - theta, false);
  } else {
    // Reversed walk: right lobe first, then the left lobe, both counter-clockwise.
    g.moveTo(cx, cy - chord_y);
    g.arc(ax, cy, radius, -theta, theta - 2.0 * kPi, true);
    g.arc(bx, cy, radius, kPi - theta, theta - kPi, true);
  }
  g.closePath();
}

/**
 * Cyan FPV downlink framing: thin wide corner brackets with a cleanly open
 * center (no bulky box over the sight picture), gimbal ticks, battery bar and
 * the flight-control hint line.
 */
void drawDroneHud(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.drone_active) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double inset = 26.0;
  const double arm = 30.0;
  const double x0 = inset;
  const double y0 = inset;
  const double x1 = fw - inset;
  const double y1 = fh - inset;

  // Synthetic-aperture framing vignette so the drone feed reads as a downlink.
  const fs::CanvasGradient vig = g.createRadialGradient(
      cx, cy, std::min(fw, fh) * 0.34, cx, cy, std::hypot(cx, cy));
  vig.addColorStop(0.0, rgbaCss(2, 20, 26, 0.0));
  vig.addColorStop(0.72, rgbaCss(2, 16, 22, 0.16));
  vig.addColorStop(1.0, rgbaCss(1, 8, 12, 0.58));
  g.fillStyle(vig);
  g.fillRect(0.0, 0.0, fw, fh);

  // Four thin wide cyan corner L-brackets. Nothing crosses the middle of the
  // downlink, so the pilot keeps a perfectly unobstructed sight picture.
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.88));
  g.lineWidth(2.0);
  g.beginPath();
  g.moveTo(x0, y0 + arm);
  g.lineTo(x0, y0);
  g.lineTo(x0 + arm, y0);
  g.moveTo(x1 - arm, y0);
  g.lineTo(x1, y0);
  g.lineTo(x1, y0 + arm);
  g.moveTo(x0, y1 - arm);
  g.lineTo(x0, y1);
  g.lineTo(x0 + arm, y1);
  g.moveTo(x1 - arm, y1);
  g.lineTo(x1, y1);
  g.lineTo(x1, y1 - arm);
  g.stroke();

  // Tiny center dot only: no crosshair arms and no box blocking the flight view.
  g.fillStyle(rgbaCss(150, 244, 255, 0.92));
  g.beginPath();
  g.arc(cx, cy, 1.8, 0.0, kPi * 2.0, false);
  g.fill();

  // Battery bar + percentage docked under the left bracket.
  const double battery = std::clamp(s.drone_battery, 0.0, 1.0);
  int br = kGreenR;
  int bg = kGreenG;
  int bb = kGreenB;
  if (battery < 0.18) {
    br = kCrimsonR;
    bg = kCrimsonG;
    bb = kCrimsonB;
  } else if (battery < 0.42) {
    br = kAmberR;
    bg = kAmberG;
    bb = kAmberB;
  }
  const int pct = static_cast<int>(std::lround(battery * 100.0));
  const double panel_w = 150.0;
  const double px = x0 + 4.0;
  const double py = y1 - 64.0;

  // Crisp bottom-left telemetry block: no opaque plate, just live readouts.
  char bat_buf[64];
  std::snprintf(bat_buf, sizeof(bat_buf), "BATTERY %d%%", pct);
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(br, bg, bb, 0.98));
  g.fillText(bat_buf, px, py);
  drawBar(g, px, py + 8.0, panel_w, 7.0, battery, br, bg, bb, 0.96);

  // Compact downlink id badge docked top-left inside the brackets.
  const std::string id_label = "FPV RECON DRONE [0: RECALL]";
  g.font("700 9px ui-monospace, monospace");
  const double id_w = std::min(fw - 28.0, g.measureText(id_label).width + 20.0);
  const double id_x = x0 + 4.0;
  const double id_y = y0 + 4.0;
  g.fillStyle("rgba(6, 18, 22, 0.78)");
  g.beginPath();
  g.roundRect(id_x, id_y, id_w, 18.0, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.86));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(id_x, id_y, id_w, 18.0, 3.5);
  g.stroke();
  g.fillStyle(rgbaCss(198, 248, 252, 0.98));
  g.fillText(id_label, id_x + 7.0, id_y + 9.5, id_w - 12.0);

  // Flight-control hint line across the bottom of the downlink frame.
  const std::string hint =
      "WASD/MOUSE FLY | SHIFT TURBO | SPACE/CTRL ALT | LMB PING | 0 RECALL";
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("center");
  const double hint_w = std::min(fw - 28.0, g.measureText(hint).width + 22.0);
  const double hint_x = (fw - hint_w) * 0.5;
  const double hint_y = y1 - 26.0;
  g.fillStyle("rgba(6, 18, 22, 0.80)");
  g.beginPath();
  g.roundRect(hint_x, hint_y, hint_w, 20.0, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.72));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(hint_x, hint_y, hint_w, 20.0, 4.0);
  g.stroke();
  g.fillStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.96));
  g.fillText(hint, fw * 0.5, hint_y + 10.5, hint_w - 12.0);

  // Faint cyan scanlines travelling through the downlink frame.
  g.fillStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.05));
  for (double sy = y0 + 20.0; sy < y1 - 46.0; sy += 6.0) {
    g.fillRect(x0 + 2.0, sy, std::max(0.0, x1 - x0 - 4.0), 1.0);
  }
  g.textAlign("left");
}

/** Circular dual-optic binocular mask with mil-ticks and a live laser rangefinder. */
void drawBinocularsHud(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.binoculars_active) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double lens_r = std::max(90.0, std::min(std::min(fw * 0.40, fh * 0.47), 360.0));
  const double sep = std::min(fw * 0.34, lens_r * 0.98);

  // Optical housing mask: a clockwise full-screen rect plus the identical twin-lens
  // outline walked counter-clockwise. Under the standard `"nonzero"` fill rule the
  // reversed inner path is a true hole, so both optical tubes stay 100% crystal
  // clear with zero dark fill anywhere inside the glass.
  g.fillStyle("rgba(3, 5, 4, 0.97)");
  g.beginPath();
  g.rect(0.0, 0.0, fw, fh);
  dualLensPath(g, cx, cy, sep, lens_r, /*anticlockwise=*/true);
  g.fill();

  // Crisp green optical edge rim: a soft rubber halo just outside the glass plus a
  // single thin phosphor-green hairline exactly on the aperture perimeter.
  g.strokeStyle("rgba(6, 10, 8, 0.86)");
  g.lineWidth(7.0);
  g.beginPath();
  dualLensPath(g, cx, cy, sep, lens_r + 4.0, false);
  g.stroke();

  g.strokeStyle(rgbaCss(126, 214, 142, 0.62));
  g.lineWidth(1.6);
  g.beginPath();
  dualLensPath(g, cx, cy, sep, lens_r, false);
  g.stroke();

  g.strokeStyle(rgbaCss(186, 252, 202, 0.34));
  g.lineWidth(1.0);
  g.beginPath();
  dualLensPath(g, cx, cy, sep, lens_r + 2.4, false);
  g.stroke();

  // Mil-tick ladder on the shared vertical and horizontal stadia.
  const double tick_span = lens_r * 0.62;
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.80));
  g.lineWidth(1.0);
  g.beginPath();
  g.moveTo(cx - tick_span, cy);
  g.lineTo(cx + tick_span, cy);
  g.moveTo(cx, cy - tick_span);
  g.lineTo(cx, cy + tick_span);
  g.stroke();

  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.66));
  for (int m = -4; m <= 4; ++m) {
    if (m == 0) {
      continue;
    }
    const double off = static_cast<double>(m) * (tick_span / 4.5);
    const double len = (m % 2 == 0) ? 9.0 : 5.0;
    g.beginPath();
    g.moveTo(cx + off, cy - len);
    g.lineTo(cx + off, cy + len);
    g.moveTo(cx - len, cy + off);
    g.lineTo(cx + len, cy + off);
    g.stroke();
  }

  // Center mil reticle.
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.94));
  g.lineWidth(1.4);
  g.beginPath();
  g.moveTo(cx - 16.0, cy);
  g.lineTo(cx - 5.0, cy);
  g.moveTo(cx + 5.0, cy);
  g.lineTo(cx + 16.0, cy);
  g.moveTo(cx, cy - 16.0);
  g.lineTo(cx, cy - 5.0);
  g.moveTo(cx, cy + 5.0);
  g.lineTo(cx, cy + 16.0);
  g.stroke();
  g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.96));
  g.beginPath();
  g.arc(cx, cy, 1.8, 0.0, kPi * 2.0, false);
  g.fill();

  // Zoom level pill inside the upper lens band.
  const double zoom = std::max(1.0, s.binoculars_zoom);
  char zoom_buf[32];
  std::snprintf(zoom_buf, sizeof(zoom_buf), "ZOOM %.0fx", zoom);
  const double zx = cx - 74.0;
  const double zy = std::max(10.0, cy - lens_r * 0.82);
  g.fillStyle("rgba(10, 14, 12, 0.86)");
  g.beginPath();
  g.roundRect(zx, zy, 148.0, 20.0, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.86));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(zx, zy, 148.0, 20.0, 3.5);
  g.stroke();
  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(198, 248, 252, 0.98));
  g.fillText(zoom_buf, zx + 74.0, zy + 10.5);

  // Live laser distance readout + target tag under the center reticle.
  char rng_buf[48];
  std::snprintf(rng_buf, sizeof(rng_buf), "RNG: %.1f m", std::max(0.0, s.rangefinder_m));
  const std::string tag = s.rangefinder_tag.empty() ? "TARGET: NONE" : s.rangefinder_tag;
  g.font("700 11px ui-monospace, monospace");
  const double rng_w = g.measureText(rng_buf).width + 18.0;
  const double rng_x = cx - rng_w * 0.5;
  const double rng_y = cy + lens_r * 0.62;
  g.fillStyle("rgba(10, 14, 12, 0.86)");
  g.beginPath();
  g.roundRect(rng_x, rng_y, rng_w, 20.0, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.90));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(rng_x, rng_y, rng_w, 20.0, 3.5);
  g.stroke();
  g.fillStyle(rgbaCss(252, 232, 178, 0.98));
  g.fillText(rng_buf, cx, rng_y + 10.5);

  g.font("700 9px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.96));
  g.fillText(tag, cx, rng_y + 31.0, std::min(fw - 40.0, 420.0));

  // Zoom / thermal cycle hint at the very bottom of the optic.
  const std::string hint = s.thermal_active
                               ? "[WHEEL/PGUP/PGDN] ZOOM | [F9 / SHIFT+N] THERMAL ON"
                               : "[WHEEL/PGUP/PGDN] ZOOM | [F9 / SHIFT+N] THERMAL";
  g.font("600 8.5px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.88));
  g.fillText(hint, cx, std::min(fh - 12.0, cy + lens_r + 16.0), fw - 40.0);
  g.textAlign("left");
}

/**
 * Cold FLIR world grade: deep-navy thermal wash, scrolling crisp scanlines, a
 * heavy cold vignette, amber corner brackets and a bright WHITE-HOT header badge.
 */
void drawThermalVisionOverlay(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.thermal_active) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  if (fw <= 0.0 || fh <= 0.0) {
    return;
  }
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;

  // 1) Cool deep-navy FLIR world grade: warm bodies stay bright against the cold.
  g.fillStyle("rgba(8, 22, 54, 0.44)");
  g.fillRect(0.0, 0.0, fw, fh);

  // 2) Crisp scanlines: 1 px rows every 3 px with a slow vertical crawl.
  static double flir_scan_phase = 0.0;
  flir_scan_phase = std::fmod(flir_scan_phase + 0.65, 3.0);
  for (double y = -3.0; y < fh; y += 3.0) {
    g.fillStyle(rgbaCss(4, 12, 32, 0.30));
    g.fillRect(0.0, y + flir_scan_phase, fw, 1.0);
  }
  // A brighter sweep line keeps the downlink visibly live.
  static double flir_sweep = 0.0;
  flir_sweep = std::fmod(flir_sweep + 2.4, std::max(1.0, fh));
  g.fillStyle(rgbaCss(210, 240, 255, 0.10));
  g.fillRect(0.0, flir_sweep, fw, 2.0);

  // 3) Heavy cold edge vignette so the optic reads as a tube, not a tint.
  const fs::CanvasGradient cold =
      g.createRadialGradient(cx, cy, std::min(fw, fh) * 0.34, cx, cy,
                            std::hypot(cx, cy));
  cold.addColorStop(0.0, "rgba(6, 16, 40, 0.0)");
  cold.addColorStop(0.58, "rgba(6, 18, 46, 0.26)");
  cold.addColorStop(1.0, "rgba(2, 6, 18, 0.80)");
  g.fillStyle(cold);
  g.fillRect(0.0, 0.0, fw, fh);

  // 4) Amber corner brackets framing the thermal viewport.
  const double arm = 30.0;
  const double m = 14.0;
  g.strokeStyle(rgbaCss(248, 174, 72, 0.94));
  g.lineWidth(2.0);
  g.beginPath();
  g.moveTo(m, m + arm);
  g.lineTo(m, m);
  g.lineTo(m + arm, m);
  g.moveTo(fw - m - arm, m);
  g.lineTo(fw - m, m);
  g.lineTo(fw - m, m + arm);
  g.moveTo(m, fh - m - arm);
  g.lineTo(m, fh - m);
  g.lineTo(m + arm, fh - m);
  g.moveTo(fw - m - arm, fh - m);
  g.lineTo(fw - m, fh - m);
  g.lineTo(fw - m, fh - m - arm);
  g.stroke();

  // 5) Bright WHITE-HOT header badge, centered at the top of the optic.
  const std::string tag = "FLIR THERMAL WHITE-HOT [F9 / SHIFT+N]";
  g.font("800 11px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  const double tag_w = std::min(fw - 28.0, g.measureText(tag).width + 30.0);
  const double tx = (fw - tag_w) * 0.5;
  const double ty = m + 6.0;
  g.fillStyle("rgba(8, 18, 40, 0.92)");
  g.beginPath();
  g.roundRect(tx, ty, tag_w, 24.0, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(255, 226, 148, 0.98));
  g.lineWidth(1.4);
  g.beginPath();
  g.roundRect(tx, ty, tag_w, 24.0, 4.0);
  g.stroke();
  g.fillStyle(rgbaCss(255, 250, 226, 0.99));
  g.fillText(tag, fw * 0.5, ty + 12.5, tag_w - 14.0);

  // 6) Live rangefinder track line: the mode is never in doubt about its target.
  char track_buf[96];
  std::snprintf(track_buf, sizeof(track_buf), "TRACK %s",
                s.rangefinder_tag.empty() ? "SCANNING" : s.rangefinder_tag.c_str());
  g.font("700 9px ui-monospace, monospace");
  g.fillStyle(rgbaCss(176, 214, 255, 0.96));
  g.fillText(track_buf, cx, ty + 40.0, std::min(fw - 40.0, fw * 0.7));

  // 7) Thin crosshair-free footer readout keeps the sight picture unobstructed.
  g.font("700 8.5px ui-monospace, monospace");
  g.fillStyle(rgbaCss(212, 238, 255, 0.76));
  g.fillText("SENSOR GAIN AUTO | PALETTE WHITE-HOT", cx, fh - m - 10.0, fw - 32.0);
  g.textAlign("left");
}

/** Bottom 3D replay / killcam transport bar with markers and camera state. */
void drawReplayBar(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.replay_active) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double bar_w = std::min(fw - 28.0, 880.0);
  const double bar_h = 74.0;
  const double bx = (fw - bar_w) * 0.5;
  const double by = std::max(24.0, fh - bar_h - 16.0);

  g.fillStyle("rgba(10, 14, 18, 0.92)");
  g.beginPath();
  g.roundRect(bx, by, bar_w, bar_h, 6.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.72));
  g.lineWidth(1.4);
  g.beginPath();
  g.roundRect(bx, by, bar_w, bar_h, 6.0);
  g.stroke();

  // Header row: transport state on the left, camera + speed on the right.
  g.font("700 10px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.98));
  g.fillText(s.replay_playing ? "3D REPLAY / KILLCAM  [>] PLAYING"
                              : "3D REPLAY / KILLCAM  [||] PAUSED",
             bx + 12.0, by + 13.0);

  char speed_buf[48];
  std::snprintf(speed_buf, sizeof(speed_buf), "%s  %.2fx", s.replay_cam_label.c_str(),
                s.replay_speed);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText(speed_buf, bx + bar_w - 12.0, by + 13.0);

  // Timecode on the left of the progress track.
  g.font("700 9.5px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.96));
  const std::string time_lbl = s.replay_time_label.empty() ? "00:00 / 00:00"
                                                           : s.replay_time_label;
  g.fillText(time_lbl, bx + 12.0, by + 32.0);

  const double track_x = bx + 12.0;
  const double track_w = bar_w - 24.0;
  const double track_y = by + 41.0;
  drawBar(g, track_x, track_y, track_w, 7.0, std::clamp(s.replay_progress, 0.0, 1.0),
          kCyanR, kCyanG, kCyanB, 0.96);

  // Marker notches along the track for kills / headshots / deaths / C4.
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.85));
  for (int i = 1; i < 8; ++i) {
    const double mx = track_x + track_w * (static_cast<double>(i) / 8.0);
    g.fillRect(mx - 0.5, track_y - 3.0, 1.0, 13.0);
  }

  // Playhead pip.
  const double head_x = track_x + track_w * std::clamp(s.replay_progress, 0.0, 1.0);
  g.fillStyle(rgbaCss(248, 240, 196, 0.98));
  g.beginPath();
  g.arc(head_x, track_y + 3.5, 4.2, 0.0, kPi * 2.0, false);
  g.fill();

  // Active marker label and the control hint.
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("left");
  if (!s.replay_marker_label.empty()) {
    g.fillStyle(rgbaCss(252, 232, 178, 0.98));
    g.fillText("MARKER: " + s.replay_marker_label, bx + 12.0, by + 58.0,
               bar_w * 0.40);
  } else {
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.90));
    g.fillText("NO MARKER IN WINDOW", bx + 12.0, by + 58.0, bar_w * 0.36);
  }
  g.font("600 8.5px ui-monospace, monospace");
  g.textAlign("right");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
  g.fillText("[SPACE] Play | [ / ] Scrub | [V] Cam | [B] Speed | [F10] Exit",
             bx + bar_w - 12.0, by + 58.0, bar_w * 0.60);
  g.textAlign("left");
}

/** Step-15 tactical radio ping colour triplet (Enemy/Sniper/Breach/Extract/NeedHelp). */
void radioPingColor(int kind, int& r, int& gr, int& b) noexcept {
  switch (kind) {
    case 1:  // SNIPER
      r = 196;
      gr = 106;
      b = 236;
      break;
    case 2:  // BREACH
      r = 246;
      gr = 148;
      b = 54;
      break;
    case 3:  // EXTRACT
      r = kGreenR;
      gr = kGreenG;
      b = kGreenB;
      break;
    case 4:  // NEED HELP
      r = kCyanR;
      gr = kCyanG;
      b = kCyanB;
      break;
    case 0:
    default:  // ENEMY
      r = 232;
      gr = 72;
      b = 62;
      break;
  }
}

/**
 * Step 15: crisp 45-degree canted micro red-dot reticle plus the `[45 DEG RDS]`
 * badge. Drawn whenever the backup sight is rolled into the sight picture and the
 * primary magnified lens is not already owning the viewport.
 */
void drawCantedSightReticle(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.canted_sight_active || s.scope_4x_overlay || s.player_dead ||
      s.binoculars_active || s.drone_active || s.replay_active ||
      s.gunsmith_inspect_open || s.optiwand_active) {
    return;
  }
  const double cx = static_cast<double>(w) * 0.5;
  const double cy = static_cast<double>(h) * 0.5;

  // Tilted lens housing: the whole micro optic rolls 45 degrees with the rifle.
  g.save();
  g.translate(cx, cy);
  g.rotate(-kPi * 0.25);

  // Dark optic body with a thin machined bezel.
  g.fillStyle("rgba(12, 16, 14, 0.72)");
  g.beginPath();
  g.arc(0.0, 0.0, 15.0, 0.0, kPi * 2.0, false);
  g.fill();
  g.strokeStyle("rgba(150, 168, 140, 0.68)");
  g.lineWidth(1.3);
  g.beginPath();
  g.arc(0.0, 0.0, 15.0, 0.0, kPi * 2.0, false);
  g.stroke();

  // Soft crimson glass tint inside the tube.
  const fs::CanvasGradient tube =
      g.createRadialGradient(0.0, 0.0, 2.0, 0.0, 0.0, 14.0);
  tube.addColorStop(0.0, "rgba(96, 14, 12, 0.42)");
  tube.addColorStop(1.0, "rgba(28, 4, 4, 0.10)");
  g.fillStyle(tube);
  g.beginPath();
  g.arc(0.0, 0.0, 14.0, 0.0, kPi * 2.0, false);
  g.fill();

  // Crisp micro red-dot: bright core with a faint bloom ring.
  g.fillStyle("rgba(255, 78, 62, 0.28)");
  g.beginPath();
  g.arc(0.0, 0.0, 5.4, 0.0, kPi * 2.0, false);
  g.fill();
  g.fillStyle("rgba(255, 96, 76, 0.99)");
  g.beginPath();
  g.arc(0.0, 0.0, 2.1, 0.0, kPi * 2.0, false);
  g.fill();
  g.fillStyle("rgba(255, 232, 226, 0.99)");
  g.beginPath();
  g.arc(0.0, 0.0, 0.9, 0.0, kPi * 2.0, false);
  g.fill();

  // Four short ticks at 45-degree cardinals around the tube rim.
  g.strokeStyle("rgba(212, 226, 204, 0.86)");
  g.lineWidth(1.2);
  g.beginPath();
  for (int i = 0; i < 4; ++i) {
    const double ang = kPi * 0.25 + static_cast<double>(i) * (kPi * 0.5);
    const double c = std::cos(ang);
    const double sn = std::sin(ang);
    g.moveTo(c * 9.0, sn * 9.0);
    g.lineTo(c * 14.5, sn * 14.5);
  }
  g.stroke();
  g.restore();

  // `[45 DEG RDS]` badge tucked below the tilted tube.
  const std::string badge = "[45 DEG RDS]";
  g.font("700 9px ui-monospace, monospace");
  const double tw = g.measureText(badge).width;
  const double bw = tw + 16.0;
  const double bh = 17.0;
  const double bx = cx - bw * 0.5;
  const double by = cy + 34.0;

  g.fillStyle("rgba(26, 10, 8, 0.90)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.92));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 3.5);
  g.stroke();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(252, 202, 194, 0.99));
  g.fillText(badge, cx, by + bh * 0.5 + 0.5, bw - 6.0);
  g.textAlign("left");
}

/**
 * Step 15: Optiwand / snake-cam viewfinder.
 *
 * The fiber-optic aperture is a dark circular vignette with faint horizontal
 * scanlines and a live `OPTIWAND // <status>` caption. Every tagged hostile or
 * gadget latching onto the probe renders a projected diamond and label, and the
 * diamonds keep glowing for their full linger window even after the wand is
 * retracted so tagged contacts are never lost.
 */
void drawOptiwandViewfinder(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const bool wand_up = s.optiwand_active;
  if (!wand_up && s.optiwand_tags.empty()) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;

  if (wand_up) {
    const double aperture_r = std::max(70.0, std::min(fw, fh) * 0.34);

    // Opaque fiber-optic housing with a circular aperture cut out (even-odd).
    g.fillStyle("rgba(2, 4, 3, 0.96)");
    g.beginPath();
    g.rect(0.0, 0.0, fw, fh);
    constexpr int kSegs = 64;
    g.moveTo(cx + aperture_r, cy);
    for (int i = 1; i < kSegs; ++i) {
      const double ang = (2.0 * kPi * static_cast<double>(i)) /
                         static_cast<double>(kSegs);
      g.lineTo(cx + std::cos(ang) * aperture_r, cy + std::sin(ang) * aperture_r);
    }
    g.closePath();
    g.fillEvenOdd();

    // Heavy rubber eyepiece rim + a thin machined steel inner ring.
    g.strokeStyle("rgba(6, 9, 8, 0.99)");
    g.lineWidth(9.0);
    g.beginPath();
    g.arc(cx, cy, aperture_r + 2.0, 0.0, kPi * 2.0, false);
    g.stroke();
    g.strokeStyle("rgba(104, 122, 96, 0.72)");
    g.lineWidth(1.8);
    g.beginPath();
    g.arc(cx, cy, aperture_r - 1.0, 0.0, kPi * 2.0, false);
    g.stroke();

    // Warm fiber-bundle phosphor tint and rolling lens vignette inside the tube.
    const fs::CanvasGradient phosphor = g.createRadialGradient(
        cx, cy, aperture_r * 0.12, cx, cy, aperture_r);
    phosphor.addColorStop(0.0, "rgba(58, 128, 74, 0.16)");
    phosphor.addColorStop(0.62, "rgba(24, 62, 34, 0.24)");
    phosphor.addColorStop(1.0, "rgba(1, 6, 3, 0.92)");
    g.fillStyle(phosphor);
    g.beginPath();
    g.arc(cx, cy, aperture_r, 0.0, kPi * 2.0, false);
    g.fill();

    // Faint horizontal fiber scanlines every 4 px, clipped to the aperture.
    g.save();
    g.beginPath();
    g.arc(cx, cy, aperture_r - 1.5, 0.0, kPi * 2.0, false);
    g.clip();
    g.fillStyle("rgba(6, 30, 16, 0.20)");
    for (double y = cy - aperture_r; y < cy + aperture_r; y += 4.0) {
      g.fillRect(cx - aperture_r, y, aperture_r * 2.0, 1.4);
    }
    // Rolling brightness band drifting down the fiber bundle.
    static double wand_scan_phase = 0.0;
    wand_scan_phase = std::fmod(wand_scan_phase + 0.012, 1.0);
    const double band_y = cy - aperture_r + wand_scan_phase * aperture_r * 2.0;
    const fs::CanvasGradient band = g.createLinearGradient(
        cx, band_y - 22.0, cx, band_y + 22.0);
    band.addColorStop(0.0, "rgba(150, 240, 178, 0.0)");
    band.addColorStop(0.5, "rgba(150, 240, 178, 0.12)");
    band.addColorStop(1.0, "rgba(150, 240, 178, 0.0)");
    g.fillStyle(band);
    g.fillRect(cx - aperture_r, band_y - 22.0, aperture_r * 2.0, 44.0);
    g.restore();

    // Center witness cross on the probe boresight.
    g.strokeStyle("rgba(196, 246, 210, 0.42)");
    g.lineWidth(1.0);
    g.beginPath();
    g.moveTo(cx - 11.0, cy);
    g.lineTo(cx - 4.0, cy);
    g.moveTo(cx + 4.0, cy);
    g.lineTo(cx + 11.0, cy);
    g.moveTo(cx, cy - 11.0);
    g.lineTo(cx, cy - 4.0);
    g.moveTo(cx, cy + 4.0);
    g.lineTo(cx, cy + 11.0);
    g.stroke();

    // `OPTIWAND // <status>` caption above the aperture with a live REC pip.
    const std::string status =
        s.optiwand_status.empty() ? std::string("FIBER LINK ACTIVE") : s.optiwand_status;
    const std::string caption = "OPTIWAND // " + status;
    g.font("700 10px ui-monospace, monospace");
    const double cw = std::min(fw - 24.0, g.measureText(caption).width + 30.0);
    const double chh = 20.0;
    const double cxp = cx - cw * 0.5;
    const double cyp = std::max(8.0, cy - aperture_r - chh - 10.0);
    g.fillStyle("rgba(8, 16, 11, 0.92)");
    g.beginPath();
    g.roundRect(cxp, cyp, cw, chh, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.78));
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(cxp, cyp, cw, chh, 4.0);
    g.stroke();

    static double wand_rec_clock = 0.0;
    wand_rec_clock += 0.2;
    const double rec = 0.5 + 0.5 * std::sin(wand_rec_clock);
    g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.55 + 0.42 * rec));
    g.beginPath();
    g.arc(cxp + 11.0, cyp + chh * 0.5, 3.2, 0.0, kPi * 2.0, false);
    g.fill();

    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(196, 250, 214, 0.98));
    g.fillText(caption, cxp + 20.0, cyp + chh * 0.5 + 0.5, cw - 26.0);

    g.font("600 8px ui-monospace, monospace");
    g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
    g.textAlign("center");
    g.fillText("[U] RETRACT WAND | TAGS PERSIST 12S", cx,
               std::min(fh - 12.0, cy + aperture_r + 18.0), fw - 30.0);
    g.textAlign("left");
  }

  // Projected tag diamonds. They survive the wand retraction for their linger
  // window, so a tagged contact never disappears the instant the probe pulls out.
  for (const HudOptiwandTag& tag : s.optiwand_tags) {
    const double tx = tag.screen_x;
    const double ty = tag.screen_y;
    if (!(tx >= -16.0 && tx <= fw + 16.0 && ty >= -16.0 && ty <= fh + 16.0)) {
      continue;
    }
    const int tr = tag.is_gadget ? kCyanR : 248;
    const int tg = tag.is_gadget ? kCyanG : 122;
    const int tb = tag.is_gadget ? kCyanB : 108;
    const double d = tag.is_gadget ? 6.5 : 7.5;

    g.strokeStyle("rgba(4, 8, 6, 0.88)");
    g.lineWidth(3.4);
    g.beginPath();
    g.moveTo(tx, ty - d);
    g.lineTo(tx + d, ty);
    g.lineTo(tx, ty + d);
    g.lineTo(tx - d, ty);
    g.closePath();
    g.stroke();

    g.strokeStyle(rgbaCss(tr, tg, tb, wand_up ? 0.98 : 0.62));
    g.lineWidth(1.6);
    g.beginPath();
    g.moveTo(tx, ty - d);
    g.lineTo(tx + d, ty);
    g.lineTo(tx, ty + d);
    g.lineTo(tx - d, ty);
    g.closePath();
    g.stroke();

    g.fillStyle(rgbaCss(tr, tg, tb, wand_up ? 0.34 : 0.16));
    g.beginPath();
    g.moveTo(tx, ty - d);
    g.lineTo(tx + d, ty);
    g.lineTo(tx, ty + d);
    g.lineTo(tx - d, ty);
    g.closePath();
    g.fill();

    char tag_buf[64];
    std::snprintf(tag_buf, sizeof(tag_buf), "%s %.0fM",
                  tag.label.empty() ? "CONTACT" : tag.label.c_str(),
                  std::max(0.0, tag.distance_m));
    g.font("700 7.5px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle("rgba(4, 8, 6, 0.86)");
    g.fillText(tag_buf, tx + d + 5.0, ty + 1.0, 96.0);
    g.fillStyle(rgbaCss(tr, tg, tb, wand_up ? 0.98 : 0.72));
    g.fillText(tag_buf, tx + d + 4.0, ty, 96.0);
  }
  g.textAlign("left");
}

/**
 * Step 15: color-coded 3D tactical radio ping markers projected into the viewport.
 * Each ping is a small diamond with a tag pill carrying the short label and range.
 */
void drawRadioPingMarkers(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (s.radio_ping_markers.empty()) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  for (const HudRadioPingMarker& ping : s.radio_ping_markers) {
    const double px = ping.screen_x;
    const double py = ping.screen_y;
    if (!(px >= -24.0 && px <= fw + 24.0 && py >= -24.0 && py <= fh + 24.0)) {
      continue;
    }
    int pr = 0;
    int pg = 0;
    int pb = 0;
    radioPingColor(ping.kind, pr, pg, pb);

    const double d = 8.0;
    g.fillStyle(rgbaCss(pr, pg, pb, 0.30));
    g.beginPath();
    g.moveTo(px, py - d);
    g.lineTo(px + d, py);
    g.lineTo(px, py + d);
    g.lineTo(px - d, py);
    g.closePath();
    g.fill();
    g.strokeStyle("rgba(4, 6, 5, 0.86)");
    g.lineWidth(3.0);
    g.beginPath();
    g.moveTo(px, py - d);
    g.lineTo(px + d, py);
    g.lineTo(px, py + d);
    g.lineTo(px - d, py);
    g.closePath();
    g.stroke();
    g.strokeStyle(rgbaCss(pr, pg, pb, 0.98));
    g.lineWidth(1.6);
    g.beginPath();
    g.moveTo(px, py - d);
    g.lineTo(px + d, py);
    g.lineTo(px, py + d);
    g.lineTo(px - d, py);
    g.closePath();
    g.stroke();

    // Short mast tying the diamond to its world anchor pixel.
    g.strokeStyle(rgbaCss(pr, pg, pb, 0.72));
    g.lineWidth(1.2);
    g.beginPath();
    g.moveTo(px, py + d);
    g.lineTo(px, py + d + 7.0);
    g.stroke();

    g.font("700 8px ui-monospace, monospace");
    const std::string label = ping.label.empty() ? std::string("PING") : ping.label;
    char range_buf[32];
    std::snprintf(range_buf, sizeof(range_buf), "%.0fM",
                  std::max(0.0, ping.distance_m));
    const double lw = g.measureText(label).width + 12.0;
    const double rw = g.measureText(range_buf).width + 10.0;
    const double pill_w = lw + rw;
    const double pill_h = 16.0;
    const double pill_x = std::clamp(px - pill_w * 0.5, 2.0,
                                     std::max(2.0, fw - pill_w - 2.0));
    const double pill_y = py + d + 9.0;

    g.fillStyle("rgba(10, 14, 12, 0.90)");
    g.beginPath();
    g.roundRect(pill_x, pill_y, pill_w, pill_h, 3.0);
    g.fill();
    g.strokeStyle(rgbaCss(pr, pg, pb, 0.86));
    g.lineWidth(1.1);
    g.beginPath();
    g.roundRect(pill_x, pill_y, pill_w, pill_h, 3.0);
    g.stroke();

    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(pr, pg, pb, 0.99));
    g.fillText(label, pill_x + 6.0, pill_y + pill_h * 0.5 + 0.5, lw - 2.0);
    g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.94));
    g.fillText(range_buf, pill_x + lw + 1.0, pill_y + pill_h * 0.5 + 0.5,
               rw - 2.0);
  }
  g.textAlign("left");
}

/**
 * Step 15: Squad AI 2.0 hostile radio callout banner.
 *
 * Hostile squad chatter is deliberately adversarial intel: it renders ember-red
 * and hangs top-center-low, just under the compass cluster, so the operator reads
 * what the opposing squad is coordinating without it being confused for squad comms.
 */
void drawAiRadioCallout(fs::Ctx2D& g, const CombatHudState& s, int w) {
  if (s.ai_radio_callout.empty() || s.lobby_scoreboard_open) {
    return;
  }
  const double fw = static_cast<double>(w);
  g.font("700 10px ui-monospace, monospace");
  const std::string text = "[AI RADIO] " + s.ai_radio_callout;
  const double tw = g.measureText(text).width;
  const double bw = std::min(fw - 24.0, std::max(200.0, tw + 26.0));
  const double bh = 20.0;
  const double bx = (fw - bw) * 0.5;

  // Top-center-low: clear of the compass, objective card, and safe-zone chip.
  const double raid_offset = s.raid_event_banner.empty() ? 0.0 : 28.0;
  const double by = 186.0 + raid_offset + mobTopStackOffset(s);

  static double callout_clock = 0.0;
  callout_clock += 0.2;
  const double pulse = 0.5 + 0.5 * std::sin(callout_clock);

  g.fillStyle("rgba(30, 12, 10, 0.92)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.62 + 0.30 * pulse));
  g.lineWidth(1.3);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.stroke();

  // Left speaker tick in the same crimson language as hostile markers.
  g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.92));
  g.beginPath();
  g.roundRect(bx + 6.0, by + 4.5, 2.8, bh - 9.0, 1.3);
  g.fill();

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(252, 214, 204, 0.99));
  g.fillText(text, bx + bw * 0.5 + 2.0, by + bh * 0.5 + 0.5, bw - 18.0);
  g.textAlign("left");
}

/**
 * Step 15: vertical traversal posture badge.
 *
 * `[LADDER CLIMB]` while scaling a steel ladder, `[ZIPLINE]` while riding a
 * catenary descent, upgraded to `[ZIPLINE - 1H FIRE]` when the sidearm or SMG
 * lets the operator fire one-handed mid-ride.
 */
void drawVerticalTraversalBadge(fs::Ctx2D& g, const CombatHudState& s, int w,
                                int h) {
  if (s.vertical_mode == 0) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  std::string label;
  int br = kAmberR;
  int bg = kAmberG;
  int bb = kAmberB;
  if (s.vertical_mode == 1) {
    label = "[LADDER CLIMB]";
    br = kCyanR;
    bg = kCyanG;
    bb = kCyanB;
  } else if (s.one_handed_zipline) {
    label = "[ZIPLINE - 1H FIRE]";
    br = kGreenR;
    bg = kGreenG;
    bb = kGreenB;
  } else {
    label = "[ZIPLINE]";
  }

  static double vert_clock = 0.0;
  vert_clock += 0.2;
  const double pulse = 0.5 + 0.5 * std::sin(vert_clock);

  g.font("700 11px ui-monospace, monospace");
  const double tw = g.measureText(label).width;
  const double bw = std::min(fw - 24.0, tw + 30.0);
  const double bh = 24.0;
  const double bx = (fw - bw) * 0.5;
  const double by = std::min(std::max(120.0, fh * 0.5 + 74.0), fh - bh - 96.0);

  g.fillStyle(rgbaCss(10, 18, 14, 0.92));
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.fill();
  g.strokeStyle(rgbaCss(br, bg, bb, 0.72 + 0.26 * pulse));
  g.lineWidth(1.5);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.5);
  g.stroke();

  // Directional chevrons flanking the label reinforce the vertical motion.
  g.strokeStyle(rgbaCss(br, bg, bb, 0.92));
  g.lineWidth(1.6);
  g.lineCap("round");
  g.beginPath();
  g.moveTo(bx + 8.0, by + bh * 0.5 - 4.0);
  g.lineTo(bx + 12.5, by + bh * 0.5);
  g.lineTo(bx + 8.0, by + bh * 0.5 + 4.0);
  g.moveTo(bx + bw - 8.0, by + bh * 0.5 - 4.0);
  g.lineTo(bx + bw - 12.5, by + bh * 0.5);
  g.lineTo(bx + bw - 8.0, by + bh * 0.5 + 4.0);
  g.stroke();
  g.lineCap("butt");

  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(238, 252, 240, 0.99));
  g.fillText(label, bx + bw * 0.5, by + bh * 0.5 + 0.5, bw - 34.0);
  g.textAlign("left");
}

/**
 * Step 15: compact standalone barrel-heat gauge shown whenever the barrel or
 * suppressor is hot enough to matter (`> 0.25`). Docks above the weapon panel.
 */
void drawBarrelHeatGauge(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!(s.barrel_heat > 0.25) || s.scope_4x_overlay) {
    return;
  }
  const double heat = std::clamp(s.barrel_heat, 0.0, 1.0);
  const int hr = static_cast<int>(std::lround(kAmberR + (kCrimsonR - kAmberR) * heat));
  const int hg = static_cast<int>(std::lround(kAmberG + (kCrimsonG - kAmberG) * heat));
  const int hb = static_cast<int>(std::lround(kAmberB + (kCrimsonB - kAmberB) * heat));

  const double bw = 148.0;
  const double bh = 18.0;
  const double bx = std::max(8.0, static_cast<double>(w) - bw - 16.0);
  const double by = std::max(16.0, static_cast<double>(h) - 92.0 - bh - 8.0);

  char buf[32];
  std::snprintf(buf, sizeof(buf), "BARREL %d%%",
                static_cast<int>(std::lround(heat * 100.0)));

  g.fillStyle("rgba(14, 18, 15, 0.88)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(hr, hg, hb, 0.82));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.stroke();

  g.font("700 8px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(hr, hg, hb, 0.98));
  g.fillText(buf, bx + 7.0, by + bh * 0.5 + 0.5);
  drawBar(g, bx + 74.0, by + 6.0, bw - 82.0, 6.0, heat, hr, hg, hb, 0.98);
  g.textAlign("left");
}

/**
 * Centered 6-segment commo-rose ring issuing squad orders to ALPHA-2.
 * Step 15 adds the sixth `BREACH & FLASH` wedge beside the five original orders.
 */
void drawCommoRose(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  if (!s.commo_rose_open) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const double cx = fw * 0.5;
  const double cy = fh * 0.5;
  const double outer_r = std::min(std::min(fw, fh) * 0.27, 190.0);
  const double inner_r = outer_r * 0.52;

  // Darken the world behind the wheel so the orders read cleanly.
  g.fillStyle("rgba(6, 9, 8, 0.42)");
  g.fillRect(0.0, 0.0, fw, fh);

  // Step 15: six wedges - the five original orders plus BREACH & FLASH on [6].
  static const char* const kOrder[6] = {"FOLLOW",        "HOLD",      "ASSAULT",
                                        "COVER",         "REVIVE",    "BREACH & FLASH"};
  const std::string active = s.squadmate_order_label;
  constexpr double kWedgeSweep = 2.0 * kPi / 6.0;

  for (int i = 0; i < 6; ++i) {
    // Sector i spans from -90 deg onward, six equal 60-degree slices.
    const double a0 = -kPi * 0.5 + static_cast<double>(i) * kWedgeSweep;
    const double a1 = a0 + kWedgeSweep;
    const bool is_active = (active == kOrder[i]);
    // The breach wedge reads hotter: amber instead of recon cyan.
    const bool is_breach = (i == 5);
    int ar = is_breach ? kAmberR : kCyanR;
    int ag = is_breach ? kAmberG : kCyanG;
    int ab = is_breach ? kAmberB : kCyanB;
    if (is_active) {
      ar = kGreenR;
      ag = kGreenG;
      ab = kGreenB;
    }

    g.fillStyle(rgbaCss(ar, ag, ab, is_active ? 0.34 : 0.14));
    g.beginPath();
    g.arc(cx, cy, outer_r, a0, a1, false);
    g.arc(cx, cy, inner_r, a1, a0, true);
    g.closePath();
    g.fill();

    g.strokeStyle(rgbaCss(ar, ag, ab, is_active ? 0.98 : 0.62));
    g.lineWidth(is_active ? 2.0 : 1.2);
    g.beginPath();
    g.arc(cx, cy, outer_r, a0, a1, false);
    g.stroke();

    // Radial divider between neighbouring sectors.
    g.strokeStyle(rgbaCss(116, 134, 102, 0.42));
    g.lineWidth(1.0);
    g.beginPath();
    g.moveTo(cx + std::cos(a0) * inner_r, cy + std::sin(a0) * inner_r);
    g.lineTo(cx + std::cos(a0) * outer_r, cy + std::sin(a0) * outer_r);
    g.stroke();

    const double mid = (a0 + a1) * 0.5;
    const double label_r = (inner_r + outer_r) * 0.5;
    const double lx = cx + std::cos(mid) * label_r;
    const double ly = cy + std::sin(mid) * label_r;

    char key_buf[8];
    std::snprintf(key_buf, sizeof(key_buf), "%d", i + 1);
    g.font("700 13px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(250, 250, 240, 0.98));
    g.fillText(key_buf, lx, ly - 8.0);

    g.font(is_breach ? "700 8px ui-monospace, monospace"
                     : "700 9px ui-monospace, monospace");
    g.fillStyle(is_active ? rgbaCss(196, 252, 220, 0.99)
                          : rgbaCss(kTextR, kTextG, kTextB, 0.94));
    g.fillText(kOrder[i], lx, ly + 7.0, outer_r * 0.62);
  }

  // Center hub with the live order and the wheel legend.
  g.fillStyle("rgba(10, 14, 12, 0.94)");
  g.beginPath();
  g.arc(cx, cy, inner_r - 2.0, 0.0, kPi * 2.0, false);
  g.fill();
  g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.72));
  g.lineWidth(1.3);
  g.beginPath();
  g.arc(cx, cy, inner_r - 2.0, 0.0, kPi * 2.0, false);
  g.stroke();

  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.96));
  g.fillText("ALPHA-2", cx, cy - 9.0);
  g.font("700 11px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.fillText(active.empty() ? "FOLLOW" : active, cx, cy + 7.0, inner_r * 1.5);

  g.font("600 8.5px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
  g.fillText("[1-6] ISSUE ORDER  |  [\\] / [/] CLOSE", cx,
             cy + outer_r + 20.0, std::min(fw - 30.0, 420.0));
  g.textAlign("left");
}

/**
 * Step 16: Apex boss health bar plus the pulsing telegraph warning banner,
 * stacked top-center directly beneath the compass bearing readout. The crimson
 * bar carries the boss name, the `PHASE I/II/III` pips and the live HP percent;
 * the banner is a high-contrast combat alert so the correct counter never gets
 * lost in the middle of a boss phase transition.
 */
void drawMobTopCombatStack(fs::Ctx2D& g, const CombatHudState& s, int w) {
  const double fw = static_cast<double>(w);
  // Stacks under the compass bearing readout, and under the Step-12 raid event
  // banner whenever that banner owns the slot immediately below the compass.
  const double raid_offset = s.raid_event_banner.empty() ? 0.0 : 28.0;
  double y = kMobStackTopY + raid_offset;

  static double mob_clock = 0.0;
  mob_clock += 0.18;
  const double pulse = 0.5 + 0.5 * std::sin(mob_clock);

  if (s.mob_boss_active) {
    const double bw = std::min(fw - 24.0, std::max(260.0, fw * 0.52));
    const double bh = kMobBossBarH;
    const double bx = (fw - bw) * 0.5;
    const double hp = std::clamp(static_cast<double>(s.mob_boss_hp_ratio), 0.0, 1.0);
    const std::string boss_name =
        s.mob_boss_name.empty() ? std::string("GRAV-BEHEMOTH") : s.mob_boss_name;

    // Menacing crimson/amber slab with a heavy double stroke.
    g.fillStyle("rgba(26, 10, 10, 0.94)");
    g.beginPath();
    g.roundRect(bx, y, bw, bh, 5.0);
    g.fill();
    g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.78 + 0.20 * pulse));
    g.lineWidth(1.8);
    g.beginPath();
    g.roundRect(bx, y, bw, bh, 5.0);
    g.stroke();
    g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.42));
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(bx + 2.5, y + 2.5, bw - 5.0, bh - 5.0, 4.0);
    g.stroke();

    // Left apex tag block.
    g.fillStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.94));
    g.beginPath();
    g.roundRect(bx + 6.0, y + 6.0, 4.0, bh - 12.0, 2.0);
    g.fill();

    g.font("700 11px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(252, 226, 208, 0.99));
    g.fillText("APEX // " + boss_name, bx + 15.0, y + 12.0, bw - 118.0);

    // `PHASE I / II / III` pips on the right of the title row.
    const std::uint8_t phase =
        static_cast<std::uint8_t>(std::clamp<int>(static_cast<int>(s.mob_boss_phase), 1, 3));
    const double pip_w = 44.0;
    const double pip_h = 12.0;
    const double pip_gap = 4.0;
    double pip_x = bx + bw - 8.0 - (pip_w * 3.0 + pip_gap * 2.0);
    static const char* const kPhaseLabel[3] = {"I", "II", "III"};
    for (int i = 0; i < 3; ++i) {
      const bool lit = (static_cast<int>(phase) >= i + 1);
      g.fillStyle(lit ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.30)
                      : "rgba(24, 18, 16, 0.80)");
      g.beginPath();
      g.roundRect(pip_x, y + 6.0, pip_w, pip_h, 2.5);
      g.fill();
      g.strokeStyle(lit ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.96)
                        : "rgba(120, 104, 96, 0.44)");
      g.lineWidth(lit ? 1.2 : 0.9);
      g.beginPath();
      g.roundRect(pip_x, y + 6.0, pip_w, pip_h, 2.5);
      g.stroke();
      g.font("700 8px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle(lit ? rgbaCss(252, 236, 186, 0.99)
                      : rgbaCss(kMutedR, kMutedG, kMutedB, 0.80));
      g.fillText(std::string("PHASE ") + kPhaseLabel[i], pip_x + pip_w * 0.5,
                 y + 6.0 + pip_h * 0.5 + 0.5, pip_w - 3.0);
      pip_x += pip_w + pip_gap;
    }
    g.textAlign("left");

    // Heavy HP rail: crimson body, amber-hot leading edge, tick marks per decile.
    const double rail_x = bx + 15.0;
    const double rail_w = bw - 78.0;
    const double rail_y = y + bh - 17.0;
    const double rail_h = 11.0;
    g.fillStyle("rgba(255, 255, 255, 0.08)");
    g.beginPath();
    g.roundRect(rail_x, rail_y, rail_w, rail_h, 2.5);
    g.fill();
    if (hp > 0.0) {
      const double fill_w = std::max(2.0, rail_w * hp);
      const fs::CanvasGradient rail =
          g.createLinearGradient(rail_x, rail_y, rail_x + rail_w, rail_y);
      rail.addColorStop(0.0, rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.98));
      rail.addColorStop(0.62, rgbaCss(226, 96, 52, 0.98));
      rail.addColorStop(1.0, rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
      g.fillStyle(rail);
      g.beginPath();
      g.roundRect(rail_x, rail_y, fill_w, rail_h, 2.5);
      g.fill();
      // Hot leading edge catches the eye on every chip of damage.
      if (fill_w > 4.0) {
        g.fillStyle(rgbaCss(255, 236, 190, 0.62 + 0.30 * pulse));
        g.beginPath();
        g.roundRect(rail_x + fill_w - 3.0, rail_y + 1.0, 3.0, rail_h - 2.0, 1.5);
        g.fill();
      }
    }
    g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.34));
    g.lineWidth(0.9);
    for (int tick = 1; tick < 10; ++tick) {
      const double tx = rail_x + rail_w * (static_cast<double>(tick) / 10.0);
      g.beginPath();
      g.moveTo(tx, rail_y + 1.0);
      g.lineTo(tx, rail_y + rail_h - 1.0);
      g.stroke();
    }

    const int hp_pct = static_cast<int>(std::lround(hp * 100.0));
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("right");
    g.fillStyle(rgbaCss(252, 214, 176, 0.99));
    g.fillText(std::to_string(hp_pct) + "%", bx + bw - 15.0, rail_y + rail_h * 0.5 + 0.5);
    g.textAlign("left");

    y += bh + kMobTopGap;
  }

  if (!s.mob_warning_banner.empty()) {
    const double bh = kMobWarnBarH;
    g.font("700 11.5px ui-monospace, monospace");
    const double text_w = g.measureText(s.mob_warning_banner).width;
    const double bw = std::min(fw - 24.0, std::max(250.0, text_w + 54.0));
    const double bx = (fw - bw) * 0.5;

    const int wr = static_cast<int>(std::lround(232.0 + 20.0 * pulse));
    const int wg = static_cast<int>(std::lround(96.0 + 84.0 * pulse));
    const int wb = static_cast<int>(std::lround(64.0 - 30.0 * pulse));

    g.fillStyle(rgbaCss(30, 10, 8, 0.90 + 0.08 * pulse));
    g.beginPath();
    g.roundRect(bx, y, bw, bh, 4.5);
    g.fill();
    g.strokeStyle(rgbaCss(wr, wg, wb, 0.74 + 0.24 * pulse));
    g.lineWidth(1.4 + 1.0 * pulse);
    g.beginPath();
    g.roundRect(bx, y, bw, bh, 4.5);
    g.stroke();

    // Paired pulsing hazard chevrons flanking the telegraph text.
    g.fillStyle(rgbaCss(wr, wg, wb, 0.88 + 0.10 * pulse));
    for (int side = 0; side < 2; ++side) {
      const double cx = (side == 0) ? (bx + 13.0) : (bx + bw - 13.0);
      const double dir = (side == 0) ? 1.0 : -1.0;
      g.beginPath();
      g.moveTo(cx - dir * 4.0, y + bh * 0.5 - 5.5);
      g.lineTo(cx + dir * 2.0, y + bh * 0.5);
      g.lineTo(cx - dir * 4.0, y + bh * 0.5 + 5.5);
      g.closePath();
      g.fill();
    }

    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(255, 228, 202, 0.94 + 0.05 * pulse));
    g.fillText(s.mob_warning_banner, bx + bw * 0.5, y + bh * 0.5 + 0.5, bw - 44.0);
    g.textAlign("left");
  }
}

/**
 * Step 16: psychic + toxic + EMP screen-space interference.
 *
 * - Psy-Weaver lock / disorientation: pulsing magenta/violet edge vignette with a
 *   central lock progress arc and a `[PSY-LOCK]` readout.
 * - VoltPack EMP: brief cyan horizontal scanline interference plus `[EMP DISRUPTED]`.
 * - Acid Husk pools: bubbling neon-green haze climbing the lower screen edge.
 */
void drawMobStatusInterference(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  if (fw <= 0.0 || fh <= 0.0) {
    return;
  }

  static double psy_clock = 0.0;
  psy_clock += 0.16;
  const double psy_pulse = 0.5 + 0.5 * std::sin(psy_clock);

  // --- Psy-Weaver lock & disorientation vignette (magenta / violet). ---
  const double lock = std::clamp(s.psy_lock_progress, 0.0, 1.0);
  const double disorient = std::clamp(s.psy_disorient_alpha, 0.0, 1.0);
  if (lock > 0.0 || disorient > 0.0) {
    const double strength = std::clamp(std::max(lock, disorient), 0.0, 1.0);
    const double cx = fw * 0.5;
    const double cy = fh * 0.5;
    const double outer_r = std::hypot(fw * 0.5, fh * 0.5);

    // Pulsing violet rim: the closer the psy-lock gets to release, the further in
    // the tint creeps, so the player reads the danger closing in.
    const double inner_r = std::min(fw, fh) * (0.42 - 0.16 * strength);
    const fs::CanvasGradient vig =
        g.createRadialGradient(cx, cy, inner_r, cx, cy, outer_r);
    vig.addColorStop(0.0, rgbaCss(146, 52, 208, 0.0));
    vig.addColorStop(0.58, rgbaCss(150, 48, 206, 0.14 * strength * (0.7 + 0.3 * psy_pulse)));
    vig.addColorStop(1.0, rgbaCss(92, 20, 148, 0.68 * strength * (0.78 + 0.22 * psy_pulse)));
    g.fillStyle(vig);
    g.fillRect(0.0, 0.0, fw, fh);

    // Magenta scanline shimmer that only shows while disoriented.
    if (disorient > 0.05) {
      g.fillStyle(rgbaCss(196, 86, 232, 0.10 * disorient));
      for (double sy = 0.0; sy < fh; sy += 6.0) {
        g.fillRect(0.0, sy, fw, 1.0);
      }
    }

    if (lock > 0.0) {
      // Central lock progress arc: an incomplete violet ring that closes as the
      // psychic suppressant charges up, ringed by a tighter crimson warning arc.
      const double ring_r = std::min(fw, fh) * 0.16;
      g.strokeStyle(rgbaCss(58, 18, 82, 0.72));
      g.lineWidth(5.0);
      g.beginPath();
      g.arc(cx, cy, ring_r, 0.0, kPi * 2.0, false);
      g.stroke();

      g.strokeStyle(rgbaCss(206, 96, 236, 0.90 + 0.08 * psy_pulse));
      g.lineWidth(4.2);
      g.beginPath();
      g.arc(cx, cy, ring_r, -kPi * 0.5, -kPi * 0.5 + kPi * 2.0 * lock, false);
      g.stroke();

      if (lock > 0.72) {
        g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.62 + 0.34 * psy_pulse));
        g.lineWidth(1.8);
        g.beginPath();
        g.arc(cx, cy, ring_r + 7.0, 0.0, kPi * 2.0, false);
        g.stroke();
      }

      // Crosshair tritium pips so the suppressed operator still knows where the
      // weapon is pointing while the psychic field washes the screen.
      g.fillStyle(rgbaCss(236, 172, 250, 0.86));
      for (int side = 0; side < 4; ++side) {
        const double ang = kPi * 0.5 * static_cast<double>(side);
        const double px = cx + std::cos(ang) * (ring_r + 13.0);
        const double py = cy + std::sin(ang) * (ring_r + 13.0);
        g.beginPath();
        g.arc(px, py, 1.8, 0.0, kPi * 2.0, false);
        g.fill();
      }

      char lock_buf[48];
      std::snprintf(lock_buf, sizeof(lock_buf), "%d%%",
                    static_cast<int>(std::lround(lock * 100.0)));
      g.font("700 11px ui-monospace, monospace");
      g.textAlign("center");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(248, 216, 255, 0.98));
      g.fillText(lock_buf, cx, cy + ring_r + 30.0);

      g.font("700 9px ui-monospace, monospace");
      g.fillText("[PSY-LOCK] BREAK LINE OF SIGHT",
                 cx, std::max(96.0, cy - ring_r - 24.0), fw - 40.0);
      g.textAlign("left");
    }
  }

  // --- Step 19: -75 C Cryo frost edge vignette. ---
  const double cryo = std::clamp(s.dungeon_cryo_vignette, 0.0, 1.0);
  if (cryo > 0.02) {
    const double cx = fw * 0.5;
    const double cy = fh * 0.5;
    const double outer_r = std::hypot(cx, cy);
    const double inner_r = std::min(fw, fh) * (0.45 - 0.15 * cryo);
    const fs::CanvasGradient frost =
        g.createRadialGradient(cx, cy, inner_r, cx, cy, outer_r);
    frost.addColorStop(0.0, "rgba(125, 211, 252, 0.0)");
    frost.addColorStop(0.68, rgbaCss(125, 211, 252, 0.16 * cryo));
    frost.addColorStop(1.0, rgbaCss(186, 230, 253, 0.56 * cryo));
    g.fillStyle(frost);
    g.fillRect(0.0, 0.0, fw, fh);
  }

  // --- VoltPack EMP glitch bar: cyan horizontal scanline interference. ---
  const double emp = std::clamp(s.emp_disrupt_alpha, 0.0, 1.0);
  if (emp > 0.02) {
    static double emp_clock = 0.0;
    emp_clock += 0.37;
    const double emp_pulse = 0.5 + 0.5 * std::sin(emp_clock * 1.7);

    // Sparse torn scanlines, deliberately not a solid overlay so the operator can
    // still fight through the disruption.
    for (int i = 0; i < 14; ++i) {
      const double t = static_cast<double>(i) / 14.0;
      const double sy = std::fmod(t * fh + emp_clock * 31.0, fh);
      const double sh = 1.0 + 2.6 * ((i % 3 == 0) ? 1.0 : 0.35);
      const double sx = std::fmod(emp_clock * (7.0 + static_cast<double>(i)), fw);
      const double sw = std::max(60.0, fw * (0.32 + 0.30 * ((i % 4) * 0.22)));
      g.fillStyle(rgbaCss(kCyanR, kCyanG, kCyanB, (0.16 + 0.14 * emp_pulse) * emp));
      if (sx + sw <= fw) {
        g.fillRect(sx, sy, sw, sh);
      } else {
        g.fillRect(sx, sy, fw - sx, sh);
        g.fillRect(0.0, sy, sw - (fw - sx), sh);
      }
    }

    // Thin chromatic tear lines that sweep across the whole viewport.
    g.fillStyle(rgbaCss(140, 246, 255, 0.10 * emp));
    for (double sy = std::fmod(emp_clock * 19.0, 28.0); sy < fh; sy += 28.0) {
      g.fillRect(0.0, sy, fw, 1.0);
    }

    const std::string emp_tag = "[EMP DISRUPTED]";
    g.font("700 11px ui-monospace, monospace");
    const double tag_w = g.measureText(emp_tag).width + 26.0;
    const double tag_h = 22.0;
    const double tag_x = (fw - tag_w) * 0.5;
    const double tag_y = std::max(96.0, fh * 0.5 - 148.0);
    g.fillStyle(rgbaCss(6, 32, 38, 0.90));
    g.beginPath();
    g.roundRect(tag_x, tag_y, tag_w, tag_h, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.72 + 0.26 * emp_pulse));
    g.lineWidth(1.4);
    g.beginPath();
    g.roundRect(tag_x, tag_y, tag_w, tag_h, 4.0);
    g.stroke();
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(198, 250, 255, 0.99));
    g.fillText(emp_tag, tag_x + tag_w * 0.5, tag_y + tag_h * 0.5 + 0.5);
    g.textAlign("left");
  }

  // --- Acid pool toxic haze: bubbling neon-green lower-edge vignette. ---
  const double acid = std::clamp(s.acid_pool_intensity, 0.0, 1.0);
  if (acid > 0.02) {
    static double acid_clock = 0.0;
    acid_clock += 0.13;
    const double acid_pulse = 0.5 + 0.5 * std::sin(acid_clock);

    const fs::CanvasGradient haze = g.createLinearGradient(0.0, fh, 0.0, fh * 0.52);
    haze.addColorStop(0.0, rgbaCss(112, 226, 66, 0.46 * acid));
    haze.addColorStop(0.42, rgbaCss(88, 208, 52, 0.22 * acid));
    haze.addColorStop(1.0, rgbaCss(60, 168, 40, 0.0));
    g.fillStyle(haze);
    g.fillRect(0.0, fh * 0.52, fw, fh * 0.48);

    // Rising bubbles: deterministic lattice so the haze never strobes randomly.
    for (int i = 0; i < 18; ++i) {
      const double seed = static_cast<double>((i * 2654435761u) % 997u) / 997.0;
      const double bx = seed * fw;
      const double speed = 22.0 + seed * 38.0;
      const double by = fh - std::fmod(acid_clock * speed + seed * fh, fh * 0.42);
      const double br = 1.6 + seed * 3.4 + acid_pulse * 0.8;
      g.fillStyle(rgbaCss(168, 248, 116, (0.16 + 0.16 * acid_pulse) * acid));
      g.beginPath();
      g.arc(bx, by, br, 0.0, kPi * 2.0, false);
      g.fill();
    }

    g.font("700 9px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(198, 252, 158, 0.86 + 0.12 * acid_pulse));
    g.fillText("[ACID POOL] MOVE OUT - F7 GAS MASK", fw * 0.5,
               std::max(140.0, fh - 132.0), fw - 40.0);
    g.textAlign("left");
  }
}

/**
 * Step 16: compact mob / lair / trophy telemetry chip plus the active crafted
 * countermeasure badges. Docked in the bottom-left vitals band, one row above the
 * Step-12 stance pills, so it never competes with a live panel for space.
 */
void drawMobCountermeasurePills(fs::Ctx2D& g, const CombatHudState& s, int w,
                                int h) {
  const bool has_mobs = (s.alive_mob_count > 0u || s.active_lair_count > 0u ||
                         s.total_mob_trophies > 0u);
  if (!has_mobs && !(s.psy_blocker_s > 0.0) && !(s.anti_shock_s > 0.0)) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  // Anchored in the bottom-left vitals band, immediately to the right of the
  // Step-12 stance pills row and left of the weapon box, so it shares the one
  // horizontal strip that is already guaranteed clear of every other panel.
  const double vw = 244.0;
  const double vy = std::max(16.0, fh - 86.0 - 16.0);
  const double row_x = std::max(320.0, 16.0 + vw + 12.0);
  const double row_right = fw - 280.0 - 8.0;
  if (row_right - row_x < 96.0) {
    return;
  }

  static double cm_clock = 0.0;
  cm_clock += 0.16;
  const double pulse = 0.5 + 0.5 * std::sin(cm_clock);

  const double gap = 6.0;
  double x = row_x;
  // Second line: the first line is owned by the stance pills, so the mob chips
  // stack one band higher to stay readable without competing for the same slot.
  const double y = vy + 4.0 - 22.0;
  if (y < 8.0) {
    return;
  }

  if (has_mobs) {
    char chip_buf[96];
    std::snprintf(chip_buf, sizeof(chip_buf), "[MOBS:%zu LAIRS:%zu TROPHIES:%u]",
                  s.alive_mob_count, s.active_lair_count,
                  static_cast<unsigned>(s.total_mob_trophies));
    g.font("700 8.5px ui-monospace, monospace");
    const double pill_w = g.measureText(chip_buf).width + 14.0;
    if (x + pill_w <= row_right) {
      x += drawTacticalStatusPill(g, x, y, chip_buf, kCrimsonR, kCrimsonG + 12,
                                  kCrimsonB + 26, s.alive_mob_count > 0u,
                                  s.alive_mob_count > 0u ? pulse : 0.0) +
           gap;
    }
  }
  if (s.psy_blocker_s > 0.0) {
    char psy_buf[40];
    std::snprintf(psy_buf, sizeof(psy_buf), "[PSY-BLK %.0fs]",
                  std::max(0.0, s.psy_blocker_s));
    g.font("700 8.5px ui-monospace, monospace");
    const double pill_w = g.measureText(psy_buf).width + 14.0;
    if (x + pill_w <= row_right) {
      x += drawTacticalStatusPill(g, x, y, psy_buf, 168, 96, 232, true) + gap;
    }
  }
  if (s.anti_shock_s > 0.0) {
    char shk_buf[40];
    std::snprintf(shk_buf, sizeof(shk_buf), "[ANTI-SHK %.0fs]",
                  std::max(0.0, s.anti_shock_s));
    g.font("700 8.5px ui-monospace, monospace");
    const double pill_w = g.measureText(shk_buf).width + 14.0;
    if (x + pill_w <= row_right) {
      x += drawTacticalStatusPill(g, x, y, shk_buf, kCyanR, kCyanG, kCyanB, true) +
           gap;
    }
  }
  g.textAlign("left");
}

/**
 * Step 15: Squad Lobby & Live Scoreboard overlay (`F12`).
 *
 * Centered panel computed by `computeLobbyScoreboardLayout`: five mode selector
 * buttons on a single tiling strip, the Room Code badge, a sorted K/D/HS/Ping/Role
 * scoreboard table, and five clickable quick-ping buttons on the footer.
 */
void drawLobbyScoreboardOverlay(fs::Ctx2D& g, const CombatHudState& s, int w,
                                int h) {
  if (!s.lobby_scoreboard_open) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);
  const LobbyScoreboardLayout layout = computeLobbyScoreboardLayout(w, h);

  // Dim the live world so the roster reads cleanly.
  g.fillStyle("rgba(5, 8, 7, 0.74)");
  g.fillRect(0.0, 0.0, fw, fh);

  const double px = layout.panel.x;
  const double py = layout.panel.y;
  const double pw = layout.panel.w;
  const double ph = layout.panel.h;

  drawTacticalFrame(g, px, py, pw, ph, 7.0, true);

  // Header strip: title on the left, connection mode + room code summary right.
  const double header_h = 30.0;
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.14));
  g.beginPath();
  g.roundRect(px + 3.0, py + 3.0, pw - 6.0, header_h, 5.0);
  g.fill();
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.roundRect(px + 11.0, py + header_h * 0.5 - 4.0, 4.0, 11.0, 1.5);
  g.fill();

  g.font("700 12px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.fillText("SQUAD LOBBY // LIVE SCOREBOARD [F12]", px + 21.0,
             py + header_h * 0.5 + 2.0, std::max(80.0, pw - 220.0));

  // Clickable `[X]` close chip.
  const HudRect& close = layout.btn_close;
  g.fillStyle("rgba(40, 22, 20, 0.90)");
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.5);
  g.fill();
  g.strokeStyle(rgbaCss(kCrimsonR, kCrimsonG, kCrimsonB, 0.90));
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(close.x, close.y, close.w, close.h, 3.5);
  g.stroke();
  g.font("700 9px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle(rgbaCss(246, 214, 208, 0.98));
  g.fillText("[X] CLOSE", close.x + close.w * 0.5, close.y + close.h * 0.5 + 0.5,
             close.w - 4.0);

  // Room Code badge: inline in the header strip, between the title and `[X] CLOSE`.
  {
    const std::string code =
        s.lobby_room_code.empty() ? std::string("PE-4812") : s.lobby_room_code;
    const std::string room_text = "ROOM " + code;
    g.font("700 9px ui-monospace, monospace");
    const double rw = g.measureText(room_text).width + 16.0;
    const double rh = 18.0;
    const double rx = close.x - rw - 8.0;
    const double ry = py + header_h * 0.5 - rh * 0.5 + 1.0;
    g.fillStyle("rgba(12, 26, 20, 0.92)");
    g.beginPath();
    g.roundRect(rx, ry, rw, rh, 3.5);
    g.fill();
    g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.86));
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(rx, ry, rw, rh, 3.5);
    g.stroke();
    g.textAlign("center");
    g.fillStyle(rgbaCss(196, 250, 214, 0.99));
    g.fillText(room_text, rx + rw * 0.5, ry + rh * 0.5 + 0.5, rw - 6.0);
    g.textAlign("left");
  }

  // Five mode selector buttons: the selected mode reads bright amber, others muted.
  static const char* const kModeLabel[5] = {
      "CO-OP RAID", "PvPvE EXTRACTION", "4v4 DOMINATION", "SNIPER DUEL",
      "LAIR PURGE"};
  for (int i = 0; i < 5; ++i) {
    const HudRect& btn = layout.btn_mode[i];
    const bool active = (s.selected_online_mode == i);
    g.fillStyle(active ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.28)
                       : "rgba(20, 27, 23, 0.88)");
    g.beginPath();
    g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
    g.fill();
    g.strokeStyle(active ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.98)
                         : kBorderOliveSoft);
    g.lineWidth(active ? 1.7 : 1.0);
    g.beginPath();
    g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
    g.stroke();

    g.font(active ? "700 8.5px ui-monospace, monospace"
                  : "600 8.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(active ? rgbaCss(250, 228, 164, 0.99)
                       : rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
    g.fillText(kModeLabel[i], btn.x + btn.w * 0.5, btn.y + btn.h * 0.5 + 0.5,
               btn.w - 6.0);
  }

  // Sorted scoreboard table: rank / callsign / role / K / D / HS / PING.
  {
    const double table_x = px + 12.0;
    const double table_w = std::max(60.0, pw - 24.0);
    const double head_y = layout.btn_mode[0].y + layout.btn_mode[0].h + 12.0;
    const double head_h = 16.0;
    const double row_h = 18.0;
    const double row_gap = 2.0;
    const double footer_top = layout.btn_ping[0].y - 10.0;

    // Column anchors keep the numbers aligned to the pixel across every row.
    const double col_rank = table_x + 6.0;
    const double col_name = table_x + 26.0;
    const double col_role = table_x + table_w * 0.50;
    const double col_k = table_x + table_w * 0.70;
    const double col_d = table_x + table_w * 0.78;
    const double col_hs = table_x + table_w * 0.86;
    const double col_ping = table_x + table_w - 6.0;

    g.fillStyle("rgba(12, 18, 15, 0.94)");
    g.beginPath();
    g.roundRect(table_x, head_y, table_w, head_h, 3.0);
    g.fill();

    g.font("700 8px ui-monospace, monospace");
    g.textBaseline("middle");
    g.textAlign("left");
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.94));
    g.fillText("#", col_rank, head_y + head_h * 0.5 + 0.5);
    g.fillText("OPERATOR", col_name, head_y + head_h * 0.5 + 0.5);
    g.fillText("ROLE", col_role, head_y + head_h * 0.5 + 0.5);
    g.textAlign("center");
    g.fillText("K", col_k, head_y + head_h * 0.5 + 0.5);
    g.fillText("D", col_d, head_y + head_h * 0.5 + 0.5);
    g.fillText("HS", col_hs, head_y + head_h * 0.5 + 0.5);
    g.textAlign("right");
    g.fillText("PING", col_ping, head_y + head_h * 0.5 + 0.5);
    g.textAlign("left");

    double ry = head_y + head_h + 4.0;
    const std::size_t max_rows = static_cast<std::size_t>(
        std::max(0.0, std::floor((footer_top - ry) / (row_h + row_gap))));
    const std::size_t rows = std::min(max_rows, s.scoreboard_rows.size());

    if (rows == 0u) {
      g.font("600 9px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
      g.fillText("AWAITING ROSTER SYNC...", table_x + table_w * 0.5,
                 ry + row_h * 0.5);
      g.textAlign("left");
    }

    for (std::size_t i = 0; i < rows; ++i) {
      const HudScoreboardRow& row = s.scoreboard_rows[i];
      const bool is_blue = (row.team_id == 0u);
      const int tr = row.is_local ? kAmberR : (is_blue ? kBlueR : kCrimsonR);
      const int tg = row.is_local ? kAmberG : (is_blue ? kBlueG : kCrimsonG);
      const int tb = row.is_local ? kAmberB : (is_blue ? kBlueB : kCrimsonB);

      g.fillStyle(row.is_local ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.16)
                               : "rgba(18, 24, 20, 0.86)");
      g.beginPath();
      g.roundRect(table_x, ry, table_w, row_h, 3.0);
      g.fill();
      if (row.is_local) {
        g.strokeStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.72));
        g.lineWidth(1.1);
        g.beginPath();
        g.roundRect(table_x, ry, table_w, row_h, 3.0);
        g.stroke();
      }

      // Team colour tick so BLU / RED sides are readable at a glance.
      g.fillStyle(rgbaCss(tr, tg, tb, 0.90));
      g.beginPath();
      g.roundRect(table_x + 2.0, ry + 3.0, 2.4, row_h - 6.0, 1.2);
      g.fill();

      char rank_buf[16];
      std::snprintf(rank_buf, sizeof(rank_buf), "%u",
                    static_cast<unsigned>(i + 1u));
      g.font("700 8px ui-monospace, monospace");
      g.textBaseline("middle");
      g.textAlign("left");
      g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
      g.fillText(rank_buf, col_rank, ry + row_h * 0.5 + 0.5);

      g.font(row.is_local ? "700 9px ui-monospace, monospace"
                          : "600 9px ui-monospace, monospace");
      g.fillStyle(row.alive ? rgbaCss(tr, tg, tb, 0.99)
                            : rgbaCss(kMutedR, kMutedG, kMutedB, 0.72));
      std::string name = row.callsign.empty() ? std::string("OPERATOR") : row.callsign;
      if (!row.alive) {
        name = "[DOWN] " + name;
      }
      g.fillText(name, col_name, ry + row_h * 0.5 + 0.5, col_role - col_name - 6.0);

      g.font("600 8px ui-monospace, monospace");
      g.fillStyle(rgbaCss(kCyanR, kCyanG, kCyanB, 0.92));
      g.fillText(row.role_tag.empty() ? "ALLY" : row.role_tag, col_role,
                 ry + row_h * 0.5 + 0.5, col_k - col_role - 6.0);

      g.font("700 9px ui-monospace, monospace");
      g.textAlign("center");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
      g.fillText(std::to_string(row.kills), col_k, ry + row_h * 0.5 + 0.5);
      g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
      g.fillText(std::to_string(row.deaths), col_d, ry + row_h * 0.5 + 0.5);
      g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
      g.fillText(std::to_string(row.headshots), col_hs, ry + row_h * 0.5 + 0.5);

      const int ping = std::max(0, row.ping_ms);
      const int pr2 = ping <= 60 ? kGreenR : (ping <= 140 ? kAmberR : kCrimsonR);
      const int pg2 = ping <= 60 ? kGreenG : (ping <= 140 ? kAmberG : kCrimsonG);
      const int pb2 = ping <= 60 ? kGreenB : (ping <= 140 ? kAmberB : kCrimsonB);
      g.textAlign("right");
      g.fillStyle(rgbaCss(pr2, pg2, pb2, 0.96));
      g.fillText(std::to_string(ping) + "ms", col_ping, ry + row_h * 0.5 + 0.5);
      g.textAlign("left");

      ry += row_h + row_gap;
    }
  }

  // Five clickable quick-ping buttons on the footer strip.
  static const char* const kPingLabel[5] = {"ENEMY", "SNIPER", "BREACH", "EXTRACT",
                                            "NEED HELP"};
  for (int i = 0; i < 5; ++i) {
    const HudRect& btn = layout.btn_ping[i];
    const int pr = i == 0 ? 232 : (i == 1 ? 196 : (i == 2 ? 246 : (i == 3 ? kGreenR : kCyanR)));
    const int pg = i == 0 ? 72 : (i == 1 ? 106 : (i == 2 ? 148 : (i == 3 ? kGreenG : kCyanG)));
    const int pb = i == 0 ? 62 : (i == 1 ? 236 : (i == 2 ? 54 : (i == 3 ? kGreenB : kCyanB)));

    g.fillStyle(rgbaCss(pr, pg, pb, 0.18));
    g.beginPath();
    g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
    g.fill();
    g.strokeStyle(rgbaCss(pr, pg, pb, 0.86));
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(btn.x, btn.y, btn.w, btn.h, 4.0);
    g.stroke();

    g.font("700 8.5px ui-monospace, monospace");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle(rgbaCss(240, 250, 240, 0.98));
    g.fillText(kPingLabel[i], btn.x + btn.w * 0.5, btn.y + btn.h * 0.5 + 0.5,
               btn.w - 8.0);

    // Numeric hotkey pip in the top-left corner of each ping chip.
    char key_buf[8];
    std::snprintf(key_buf, sizeof(key_buf), "%d", i + 1);
    g.font("700 7px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(pr, pg, pb, 0.92));
    g.fillText(key_buf, btn.x + 4.0, btn.y + 7.0);
  }

  g.font("600 8px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
  g.fillText("CLICK A MODE OR PING  |  [F12] CLOSE", px + pw * 0.5,
             ph > 340.0 ? py + ph - 5.0 : py + ph - 4.0, pw - 24.0);
  g.textAlign("left");
}

/**
 * Top-right objective cluster: the active contract / killhouse banner with its
 * progress bar, the ALPHA-2 ally HP + order pill, and the fighter level / LOD
 * badge. It docks under the radar footer and slides clear of the right-side
 * workbench panels so nothing ever overlaps.
 */
void drawContractAndSquadObjective(fs::Ctx2D& g, const CombatHudState& s, int w) {
  // Step 19: right-column dungeon status strip + bottom-center tactical build bar.
  if (s.dungeon_hud_active) {
    const double fw = static_cast<double>(w);
    const double right_reserve =
        (s.gunsmith_inspect_open || s.map_editor_open) ? kRightPanelReserve : 0.0;
    const double pw = std::min(250.0, std::max(190.0, fw * 0.24));
    const double px = std::max(8.0, fw - pw - 16.0 - right_reserve);
    const double py = kBiomeContractDockY + biomeHudPillReserve(s) + wildlifeHudPillReserve(s);
    const double ph = 46.0;
    const bool cold = (s.dungeon_temp_c <= -15.0 && !s.dungeon_warmed_by_stove);
    const int ar = cold ? 125 : (s.dungeon_radar_online ? kGreenR : kAmberR);
    const int ag = cold ? 211 : (s.dungeon_radar_online ? kGreenG : kAmberG);
    const int ab = cold ? 252 : (s.dungeon_radar_online ? kGreenB : kAmberB);

    g.fillStyle("rgba(10, 14, 18, 0.90)");
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.5);
    g.fill();
    g.strokeStyle(rgbaCss(ar, ag, ab, 0.72));
    g.lineWidth(1.2);
    g.beginPath();
    g.roundRect(px, py, pw, ph, 4.5);
    g.stroke();

    g.fillStyle(rgbaCss(ar, ag, ab, 0.96));
    g.beginPath();
    g.roundRect(px + 4.0, py + 6.0, 3.5, ph - 12.0, 1.5);
    g.fill();

    g.font("700 8.5px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle("rgba(236, 244, 250, 0.98)");
    g.fillText(s.dungeon_floor_label.empty() ? "SUBTERRANEAN DUNGEON" : s.dungeon_floor_label,
               px + 13.0, py + 12.0, pw - 20.0);

    char env_buf[96];
    std::snprintf(env_buf, sizeof(env_buf), "TEMP %.0fC | BAT %d%% | MESH %s",
                  s.dungeon_temp_c,
                  static_cast<int>(std::lround(std::clamp(s.dungeon_suit_battery, 0.0, 1.0) * 100.0)),
                  s.dungeon_radar_online ? "OK" : "JAM");
    g.font("600 7.5px ui-monospace, monospace");
    g.fillStyle(cold ? "rgba(186, 230, 253, 0.98)" : rgbaCss(kMutedR, kMutedG, kMutedB, 0.96));
    g.fillText(env_buf, px + 13.0, py + 24.5, pw - 20.0);

    char bld_buf[96];
    std::snprintf(bld_buf, sizeof(bld_buf), "SCRAP %u  ELEC %u  BUILT %u  [INS] BUILD",
                  static_cast<unsigned>(s.dungeon_scrap_parts),
                  static_cast<unsigned>(s.dungeon_electronics_parts),
                  static_cast<unsigned>(s.dungeon_built_count));
    g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.95));
    g.fillText(bld_buf, px + 13.0, py + 36.5, pw - 20.0);
  }

  // Main objective card.
  const bool has_contract = !s.contract_objective.empty();
  if (!has_contract && !s.killhouse_active) {
    return;
  }
  const double fw = static_cast<double>(w);
  const double widget_w = std::min(250.0, std::max(190.0, fw * 0.24));
  const double right_reserve =
      (s.gunsmith_inspect_open || s.map_editor_open) ? kRightPanelReserve : 0.0;
  const double wx = std::max(8.0, fw - widget_w - 16.0 - right_reserve);
  // Docked 4 px under the radar footer; the top telemetry strip and the compass
  // live far above, so the widget never touches either of them. Step 17 slides the
  // whole cluster down by the biome pill's own reserved band so the two never
  // overlap when the pill owns the right column, Step 18 adds the wildlife
  // hunting strip's band, and Step 19 adds the subterranean dungeon strip.
  double wy = kBiomeContractDockY + biomeHudPillReserve(s) + wildlifeHudPillReserve(s) +
              dungeonHudPillReserve(s);
  const double header_h = 18.0;
  const double body_h = 30.0;
  const double card_h = header_h + body_h + 10.0;
  drawTacticalFrame(g, wx, wy, widget_w, card_h, 5.0, true);

  g.font("700 8.5px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText(s.killhouse_active ? "KILLHOUSE TIME-TRIAL" : "RAID CONTRACT",
             wx + 9.0, wy + 10.0);

  if (s.killhouse_active) {
    char kh_buf[72];
    std::snprintf(kh_buf, sizeof(kh_buf), "KILLHOUSE %.2fs | TARGETS: %zu",
                  std::max(0.0, s.killhouse_timer_s),
                  static_cast<std::size_t>(s.killhouse_targets_left));
    g.font("700 10px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
    g.fillText(kh_buf, wx + 9.0, wy + header_h + 8.0, widget_w - 18.0);

    const std::size_t left = s.killhouse_targets_left;
    const double ratio = left == 0u ? 1.0 : std::clamp(1.0 - static_cast<double>(left) / 8.0, 0.0, 1.0);
    drawBar(g, wx + 9.0, wy + header_h + 18.0, widget_w - 18.0, 6.0, ratio,
            kGreenR, kGreenG, kGreenB, 0.96);
  } else {
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("left");
    g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
    g.fillText(s.contract_objective, wx + 9.0, wy + header_h + 8.0, widget_w - 18.0);
    drawBar(g, wx + 9.0, wy + header_h + 18.0, widget_w - 18.0, 6.0,
            std::clamp(s.contract_progress, 0.0, 1.0), kAmberR, kAmberG, kAmberB, 0.96);
  }
  wy += card_h + 6.0;

  // ALPHA-2 ally pill: callsign, HP bar and the live order.
  const double pill_h = 25.0;
  g.fillStyle(kPanelInset);
  g.beginPath();
  g.roundRect(wx, wy, widget_w, pill_h, 4.0);
  g.fill();
  g.strokeStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.68));
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(wx, wy, widget_w, pill_h, 4.0);
  g.stroke();

  g.font("700 8.5px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kGreenR, kGreenG, kGreenB, 0.98));
  g.fillText("ALPHA-2", wx + 8.0, wy + 9.0);

  g.textAlign("right");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.94));
  g.fillText(s.squadmate_order_label.empty() ? "FOLLOW" : s.squadmate_order_label,
             wx + widget_w - 8.0, wy + 9.0, widget_w * 0.52);
  g.textAlign("left");
  drawBar(g, wx + 8.0, wy + 15.0, widget_w - 16.0, 6.0,
          std::clamp(static_cast<double>(s.squadmate_hp_ratio), 0.0, 1.0),
          kGreenR, kGreenG, kGreenB, 0.96);
  wy += pill_h + 5.0;

  // Fighter level, clan tag, parts and the live LOD streaming counters.
  const double badge_h = 20.0;
  g.fillStyle(rgbaCss(10, 16, 14, 0.88));
  g.beginPath();
  g.roundRect(wx, wy, widget_w, badge_h, 4.0);
  g.fill();
  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(1.0);
  g.beginPath();
  g.roundRect(wx, wy, widget_w, badge_h, 4.0);
  g.stroke();

  char badge_buf[96];
  std::snprintf(badge_buf, sizeof(badge_buf), "LVL %u | LOD %zu/%zu",
                static_cast<unsigned>(s.fighter_level), s.lod_visible_chunks,
                s.lod_loaded_chunks);
  g.font("700 8.5px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText(badge_buf, wx + 8.0, wy + badge_h * 0.5 + 0.5, widget_w * 0.62);

  g.textAlign("right");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.96));
  const std::string clan = s.clan_tag.empty() ? "PE-LAB" : s.clan_tag;
  g.fillText("[" + clan + "] S" + std::to_string(s.scrap_parts) + " E" +
                 std::to_string(s.electronics_parts),
             wx + widget_w - 8.0, wy + badge_h * 0.5 + 0.5, widget_w * 0.48);
  g.textAlign("left");
}

}  // namespace

#endif  // SH_HAS_PROGRESSIVE_ENGINE

double biomeHudPillReserve(const CombatHudState& s) noexcept {
  if (!s.biome_hud_active) {
    return 0.0;
  }
  double reserve = kBiomePillHeight + kBiomeStackGap;
  if (biomeRiftStripShownImpl(s)) {
    reserve += kBiomeRiftStripHeight + kBiomeStackGap;
  }
  return reserve;
}

double wildlifeHudPillReserve(const CombatHudState& s) noexcept {
  if (!s.wildlife_hud_active) {
    return 0.0;
  }
  return kWildlifeStripHeight + kWildlifeStripGap +
         kWildlifeBagRowHeight * static_cast<double>(wildlifeHunterRowCountImpl(s));
}

double dungeonHudPillReserve(const CombatHudState& s) noexcept {
  if (!s.dungeon_hud_active) {
    return 0.0;
  }
  return 46.0 + 4.0;
}

void CombatHudState::triggerHitMarker(HitMarkerKind kind, double duration_s) {
  if (kind == HitMarkerKind::None || !(duration_s > 0.0)) {
    hit_marker = HitMarkerKind::None;
    hit_marker_timer_s = 0.0;
    return;
  }
  hit_marker = kind;
  hit_marker_timer_s = duration_s;
}

void CombatHudState::addDamageDirection(double relative_angle_rad, double intensity) {
  if (!(intensity > 0.0)) {
    return;
  }
  constexpr std::size_t kMaxDamageIndicators = 12u;
  if (damage_indicators.size() >= kMaxDamageIndicators) {
    damage_indicators.erase(damage_indicators.begin());
  }
  DamageIndicator ind{};
  ind.relative_angle_rad = relative_angle_rad;
  ind.intensity = std::clamp(intensity, 0.0, 1.0);
  ind.age_s = 0.0;
  ind.lifetime_s = kDamageIndicatorLifetimeS;
  damage_indicators.push_back(ind);
}

void CombatHudState::pushKillFeed(std::string text, bool is_headshot) {
  if (kill_feed.size() >= kMaxKillFeedEntries) {
    kill_feed.erase(kill_feed.begin());
  }
  KillFeedEntry entry{};
  entry.text = std::move(text);
  entry.age_s = 0.0;
  entry.lifetime_s = kKillFeedLifetimeS;
  entry.is_headshot = is_headshot;
  kill_feed.push_back(std::move(entry));
}

void CombatHudState::step(double dt_s) {
  if (!(dt_s > 0.0)) {
    return;
  }

  if (hit_marker_timer_s > 0.0) {
    hit_marker_timer_s -= dt_s;
    if (hit_marker_timer_s <= 0.0) {
      hit_marker_timer_s = 0.0;
      hit_marker = HitMarkerKind::None;
    }
  }

  for (DamageIndicator& ind : damage_indicators) {
    ind.age_s += dt_s;
  }
  std::erase_if(damage_indicators, [](const DamageIndicator& ind) {
    return ind.lifetime_s <= 0.0 || ind.age_s >= ind.lifetime_s;
  });

  for (KillFeedEntry& entry : kill_feed) {
    entry.age_s += dt_s;
  }
  std::erase_if(kill_feed, [](const KillFeedEntry& entry) {
    return entry.lifetime_s <= 0.0 || entry.age_s >= entry.lifetime_s;
  });
}

void CombatHudRenderer::init(int width, int height) {
  width_ = std::max(0, width);
  height_ = std::max(0, height);
  const std::size_t pixel_bytes =
      static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4u;
  rgba_.assign(pixel_bytes, 0u);
#if SH_HAS_PROGRESSIVE_ENGINE
  if (width_ > 0 && height_ > 0) {
    canvas_ = fs::Canvas(width_, height_);
  } else {
    canvas_ = fs::Canvas();
  }
#endif
  ++version_;
}

void CombatHudRenderer::resize(int width, int height) {
  const int new_w = std::max(0, width);
  const int new_h = std::max(0, height);
  if (new_w == width_ && new_h == height_) {
    return;
  }
  init(new_w, new_h);
}

void CombatHudRenderer::paint(const CombatHudState& state) {
  if (width_ <= 0 || height_ <= 0) {
    return;
  }

  const std::size_t expected_bytes =
      static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4u;
  if (rgba_.size() != expected_bytes) {
    rgba_.assign(expected_bytes, 0u);
  }

#if SH_HAS_PROGRESSIVE_ENGINE
  if (!canvas_) {
    std::fill(rgba_.begin(), rgba_.end(), 0u);
    ++version_;
    return;
  }

  fs::Ctx2D g = canvas_.getContext2D();
  if (!g) {
    std::fill(rgba_.begin(), rgba_.end(), 0u);
    ++version_;
    return;
  }

  g.clearRect(0.0, 0.0, static_cast<double>(width_), static_cast<double>(height_));
  g.lineJoin("round");

  // NVG green phosphor overlay drawn FIRST so all HUD text stays crisp on top.
  if (state.nvg_enabled) {
    drawNvgOverlay(g, width_, height_);
  }

  // Step 11: dark rubber respirator vignette + dual lens curvature frame.
  if (state.gas_mask_on) {
    drawGasMaskOverlay(g, state, width_, height_);
  }

  // Step 13: thermal vision tint and binocular optics sit under the HUD panels
  // so every crisp readout stays legible on top of the scan.
  if (state.thermal_active) {
    drawThermalVisionOverlay(g, state, width_, height_);
  }
  if (state.binoculars_active) {
    drawBinocularsHud(g, state, width_, height_);
  } else if (state.drone_active) {
    drawDroneHud(g, state, width_, height_);
  }

  // Screen-space FX layers behind UI panels.
  drawScreenEffects(g, state, width_, height_);
  // Step 18: toxic spider-venom edge vignette sits under every crisp readout.
  drawVenomVignette(g, state, width_, height_);

  // Core combat center overlays.
  if (state.scope_4x_overlay) {
    drawScope4xOverlay(g, state, width_, height_);
  } else {
    // Step 15: the 45-degree canted micro red-dot takes the sight picture when
    // the primary magnified lens is stowed.
    drawCantedSightReticle(g, state, width_, height_);
    drawCrosshair(g, state, width_, height_);
  }
  // Step 15: Optiwand / snake-cam fiber-optic viewfinder (and lingering tags).
  drawOptiwandViewfinder(g, state, width_, height_);
  // Step 15: projected 3D tactical radio ping markers.
  drawRadioPingMarkers(g, state, width_, height_);
  drawHitMarker(g, state, width_, height_);
  drawDamageIndicators(g, state, width_, height_);
  // Step 14: Height-over-Bore clearance marker and the tactical cover/aperture
  // chip stack sit directly beside the sight picture, above the lower panels.
  drawBoreBlockMarker(g, state, width_, height_);
  drawCoverApertureIndicator(g, state, width_, height_);
  // Step 15: vertical traversal badge and the standalone barrel heat gauge.
  drawVerticalTraversalBadge(g, state, width_, height_);
  drawBarrelHeatGauge(g, state, width_, height_);
  drawConsumableProgressBar(g, state, width_, height_);
  drawHazardWarningPill(g, state, width_, height_);
  drawInteractPrompt(g, state, width_, height_);
  // Step 18: lower-center hunting field-dress / sell-haul prompt chip.
  drawHuntingPrompt(g, state, width_, height_);
  // Step 19: bottom-center Tactical Build Bar when Build Mode is active.
  if (state.dungeon_hud_active && state.dungeon_build_mode &&
      !state.inventory_open && !state.player_dead) {
    const double fw = static_cast<double>(width_);
    const double fh = static_cast<double>(height_);
    const double bw = std::min(fw - 28.0, 520.0);
    const double bh = 52.0;
    const double bx = fw * 0.5 - bw * 0.5;
    const double by = std::max(80.0, fh - 178.0);
    const bool ok = state.dungeon_ghost_valid;
    const int sr = ok ? 34 : 239;
    const int sg = ok ? 197 : 68;
    const int sb = ok ? 94 : 68;
    g.fillStyle("rgba(10, 15, 18, 0.92)");
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.fill();
    g.strokeStyle(rgbaCss(sr, sg, sb, 0.88));
    g.lineWidth(1.5);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 6.0);
    g.stroke();
    g.textAlign("left");
    g.textBaseline("middle");
    g.font("700 10px ui-monospace, monospace");
    g.fillStyle(rgbaCss(sr, sg, sb, 0.98));
    g.fillText("TACTICAL BUILD: " + state.dungeon_selected_buildable,
               bx + 10.0, by + 13.0, bw * 0.56);
    g.textAlign("right");
    g.font("700 9px ui-monospace, monospace");
    const std::string tag = ok ? "[VALID - ENTER TO PLACE]"
                               : ("[BLOCKED: " + state.dungeon_ghost_reason + "]");
    g.fillText(tag, bx + bw - 10.0, by + 13.0, bw * 0.42);
    g.textAlign("left");
    g.font("600 8.5px ui-monospace, monospace");
    g.fillStyle("rgba(216, 228, 220, 0.94)");
    g.fillText(state.dungeon_build_hint.empty()
                   ? "[PgUp/PgDn] Cycle 5 Buildables | [Enter] Place | [Ins] Close"
                   : (state.dungeon_build_hint + " | [PgUp/PgDn] Cycle | [Enter] Place"),
               bx + 10.0, by + 35.0, bw - 20.0);
  }

  // Step 16: psychic / EMP / acid screen-space interference sits low in the stack
  // so every crisp HUD readout stays legible over the distorted field.
  drawMobStatusInterference(g, state, width_, height_);

  // Tactical Survival MMO HUD panels.
  drawTopTacticalTelemetry(g, state, width_);
  drawEnemyEspOverlay(g, state);
  drawCompassAndObjective(g, state, width_);
  // Step 12: live raid event banner sits directly below the compass.
  drawRaidEventBanner(g, state, width_);
  if (state.in_safe_zone) {
    drawSafeZoneBadge(g, state, width_);
  }
  drawMinimapRadar(g, state, width_);
  // Step 17: biome / region / season pill docked under the radar footer, with the
  // pulsing Deep Rift Chasm warning strip hanging off its bottom edge.
  drawBiomeHudPill(g, state, width_);
  // Step 18: compact wind & hunting strip docked under the biome pill.
  drawWildlifeHuntingStrip(g, state, width_);
  drawSquadFrame(g, state);
  // Step 16: mob / lair / trophy telemetry chip + crafted countermeasure badges,
  // docked above the stance pills in the bottom-left vitals band.
  drawMobCountermeasurePills(g, state, width_, height_);
  // Step 15: hostile Squad AI 2.0 radio callout banner (top-center-low).
  drawAiRadioCallout(g, state, width_);
  drawVitalsAndLog(g, state, height_);
  // Step 12: stance / movement pills beside the vitals stack.
  drawTacticalMovementPills(g, state, width_, height_);
  drawQuickHotbar(g, state, icons_, width_, height_);
  drawWeaponPanel(g, state, width_, height_);
  // Step 12: tactile check-mag readout above the weapon info box.
  drawMagCheckReadout(g, state, width_, height_);
  if (state.weapon_jammed) {
    drawWeaponJammedBanner(g, state, width_, height_);
  }
  drawDevSandboxPanel(g, state, width_, height_);

  // Step 16: apex boss health bar + pulsing telegraph warning stack, docked
  // top-center just under the compass bearing readout.
  drawMobTopCombatStack(g, state, width_);
  // Step 18: natural wildlife threat banner (bear rear-up / wolf pack / boar),
  // stacked under the Step-16 telegraph banners it defers to.
  drawWildlifeWarningBanner(g, state, width_);

  // Step 13: contract / killhouse objective cluster with the ALPHA-2 ally pill
  // and the fighter level / LOD badge, docked under the radar.
  drawContractAndSquadObjective(g, state, width_);

  // Step 11: right-side 3D Gunsmith workbench and scenario Map Editor bar.
  drawGunsmithInspectPanel(g, state, width_, height_);
  drawMapEditorPanel(g, state, width_, height_);

  // Downed / bleedout overlay.
  if (state.player_downed && !state.player_dead) {
    drawDownedOverlay(g, state, width_, height_);
  }

  // Step 13: centered commo-rose radial wheel and the bottom replay transport
  // bar sit above the modal so the wheel never hides behind a panel.
  drawCommoRose(g, state, width_, height_);

  // Toggleable Grid Inventory & Stash modal.
  if (state.inventory_open) {
    drawInventoryModal(g, state, icons_, width_, height_);
  }

  // Step 13: 3D replay / killcam transport bar under the modal layer.
  drawReplayBar(g, state, width_, height_);

  // Eliminated / Respawn screen overlay (suppressed while the killcam owns the view).
  if (state.player_dead && !state.replay_active) {
    drawEliminatedOverlay(g, state, width_, height_);
  }

  // Step 15: Squad Lobby & live Scoreboard overlay (`F12`) is painted last, so it is
  // the topmost HUD layer and its clickable buttons always win pointer priority.
  drawLobbyScoreboardOverlay(g, state, width_, height_);

  const int handle = canvas_.el().handle();
  if (handle != 0) {
    int out_w = 0;
    int out_h = 0;
    if (fs::canvasNative::pixels(handle, rgba_, out_w, out_h, true, false)) {
      width_ = out_w;
      height_ = out_h;
    } else {
      rgba_.assign(expected_bytes, 0u);
    }
  } else {
    rgba_.assign(expected_bytes, 0u);
  }
#else
  (void)state;
  std::fill(rgba_.begin(), rgba_.end(), 0u);
#endif
  ++version_;
}

#if SH_HAS_PROGRESSIVE_ENGINE
fs::OverlayImage CombatHudRenderer::overlayImage() const noexcept {
  fs::OverlayImage img{};
  img.rgba = rgba_.empty() ? nullptr : rgba_.data();
  img.width = width_;
  img.height = height_;
  img.version = version_;
  return img;
}

void CombatHudRenderer::installSdlOverlay() {
  fs::sdlOverlayHook = [this]() { return this->overlayImage(); };
}

void CombatHudRenderer::uninstallSdlOverlay() {
  fs::sdlOverlayHook = nullptr;
}

void CombatHudRenderer::registerIcon(const std::string& icon_key, const fs::Image& img) {
  if (icon_key.empty() || !img) {
    return;
  }
  icons_[icon_key] = img;
}

#ifndef __EMSCRIPTEN__
void CombatHudRenderer::loadIconsFromDirectory(const std::string& icons_dir) {
  namespace fs_path = std::filesystem;
  std::error_code ec;
  if (!fs_path::exists(icons_dir, ec) || !fs_path::is_directory(icons_dir, ec)) {
    return;
  }

  struct PendingIcon {
    std::string key;
    fs::Task<fs::Image> task;
  };
  std::vector<PendingIcon> pending;

  for (const auto& entry : fs_path::directory_iterator(icons_dir, ec)) {
    if (ec) {
      break;
    }
    if (!entry.is_regular_file(ec)) {
      continue;
    }
    if (entry.path().extension() != ".png") {
      continue;
    }
    fs::Bytes bytes;
    if (!fs::plat::native::readFile(entry.path().string(), bytes) || bytes.empty()) {
      continue;
    }
    const std::string key = entry.path().stem().string();
    pending.push_back(PendingIcon{key, fs::decodeImage(std::move(bytes), "image/png")});
  }

  // Pump native host until all background PNG decodes complete.
  int spins = 0;
  while (spins < 20000) {
    bool all_done = true;
    for (const auto& p : pending) {
      if (!p.task.done()) {
        all_done = false;
        break;
      }
    }
    if (all_done) {
      break;
    }
    fs::plat::native::pump();
    if (fs::plat::native::networkBusy() > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ++spins;
  }

  for (const auto& p : pending) {
    if (p.task.done()) {
      const fs::Image img = p.task.get();
      if (img) {
        registerIcon(p.key, img);
      }
    }
  }
}
#else
void CombatHudRenderer::loadIconsFromDirectory(const std::string& /*icons_dir*/) {}
#endif
#endif

LobbyScoreboardLayout computeLobbyScoreboardLayout(int view_w, int view_h) noexcept {
  LobbyScoreboardLayout layout{};
  const double fw = static_cast<double>(std::max(0, view_w));
  const double fh = static_cast<double>(std::max(0, view_h));
  const bool narrow = (fw < 820.0);

  // Centered squad-lobby / live scoreboard panel: wide enough for the five
  // scoreboard columns plus the role tag, short enough to leave the world visible
  // above and below on every sane viewport.
  const double pw = std::min(std::max(320.0, fw - 24.0),
                             std::max(360.0, fw * (narrow ? 0.94 : 0.74)));
  const double ph = std::min(std::max(300.0, fh - 24.0),
                             std::max(340.0, fh * (narrow ? 0.88 : 0.82)));
  const double px = (fw - pw) * 0.5;
  const double py = (fh - ph) * 0.5;
  layout.panel = HudRect{px, py, pw, ph};

  // Header `[X] CLOSE` chip in the top-right corner of the title strip.
  const double close_w = 62.0;
  const double close_h = 20.0;
  layout.btn_close = HudRect{px + pw - close_w - 10.0, py + 7.0, close_w, close_h};

  const double pad_x = 12.0;
  const double inner_w = std::max(60.0, pw - pad_x * 2.0);

  // Five equal-width mode selector buttons tiling the strip exactly:
  // CO-OP RAID / PvPvE EXTRACTION / 4v4 DOMINATION / SNIPER DUEL / LAIR PURGE.
  // The gutter and the width both derive from the inner panel width, so the five
  // chips always tile the strip with exactly four gutters and never overlap at
  // any viewport size.
  const double mode_y = py + 40.0;
  const double mode_h = 24.0;
  const double mode_gap = std::clamp(inner_w * 0.010, 4.0, 7.0);
  const double mode_w = std::max(1.0, (inner_w - mode_gap * 4.0) / 5.0);
  for (int i = 0; i < 5; ++i) {
    layout.btn_mode[i] = HudRect{
        px + pad_x + static_cast<double>(i) * (mode_w + mode_gap),
        mode_y,
        mode_w,
        mode_h,
    };
  }

  // Five equal-width quick-ping buttons along the footer strip.
  const double ping_h = 26.0;
  const double ping_y = py + ph - ping_h - 12.0;
  const double ping_gap = std::clamp(inner_w * 0.010, 4.0, 7.0);
  const double ping_w = std::max(1.0, (inner_w - ping_gap * 4.0) / 5.0);
  for (int i = 0; i < 5; ++i) {
    layout.btn_ping[i] = HudRect{
        px + pad_x + static_cast<double>(i) * (ping_w + ping_gap),
        ping_y,
        ping_w,
        ping_h,
    };
  }

  return layout;
}

InventoryModalLayout computeInventoryModalLayout(int view_w, int view_h) noexcept {
  InventoryModalLayout layout{};
  const double fw = static_cast<double>(std::max(0, view_w));
  const double fh = static_cast<double>(std::max(0, view_h));
  const bool narrow = (fw < 700.0);

  const double mw = std::min(std::max(300.0, fw - 20.0),
                             std::max(320.0, fw * (narrow ? 0.94 : 0.76)));
  const double mh = std::min(std::max(260.0, fh - 20.0),
                             std::max(320.0, fh * (narrow ? 0.86 : 0.80)));
  const double mx = (fw - mw) * 0.5;
  const double my = (fh - mh) * 0.5;
  layout.modal = HudRect{mx, my, mw, mh};

  const double header_h = std::max(26.0, std::min(38.0, mh * 0.075));
  const double close_w = 68.0;
  const double close_h = 20.0;
  layout.close_button = HudRect{
      mx + mw - close_w - 10.0,
      my + (header_h - close_h) * 0.5,
      close_w,
      close_h,
  };

  const double pad_x = 12.0;
  const double inner_w = std::max(120.0, mw - pad_x * 2.0);

  // Eight equal-width header tabs side-by-side (Step 13 adds HIDEOUT and
  // CRAFT/MKT, Step 16 adds BESTIARY): BACKPACK / STASH / TRADER / MAIL /
  // QUESTS / HIDEOUT / CRAFT-MKT / BESTIARY. The gap and the width derive from
  // the modal inner width, so the eight chips always tile the strip exactly with
  // a single gutter between neighbours and no pixel of overlap at any viewport
  // size.
  const double tab_y = my + header_h + 8.0;
  const double tab_h = std::clamp(mh * 0.045, 22.0, 28.0);
  const double tab_gap = std::clamp(inner_w * 0.008, 3.0, 5.0);
  const double tab_w = std::max(1.0, (inner_w - tab_gap * 7.0) / 8.0);
  layout.tab_backpack = HudRect{mx + pad_x, tab_y, tab_w, tab_h};
  layout.tab_stash = HudRect{mx + pad_x + (tab_w + tab_gap), tab_y, tab_w, tab_h};
  layout.tab_trader = HudRect{mx + pad_x + (tab_w + tab_gap) * 2.0, tab_y, tab_w, tab_h};
  layout.tab_mail = HudRect{mx + pad_x + (tab_w + tab_gap) * 3.0, tab_y, tab_w, tab_h};
  layout.tab_quests = HudRect{mx + pad_x + (tab_w + tab_gap) * 4.0, tab_y, tab_w, tab_h};
  layout.tab_hideout = HudRect{mx + pad_x + (tab_w + tab_gap) * 5.0, tab_y, tab_w, tab_h};
  layout.tab_market = HudRect{mx + pad_x + (tab_w + tab_gap) * 6.0, tab_y, tab_w, tab_h};
  layout.tab_bestiary = HudRect{mx + pad_x + (tab_w + tab_gap) * 7.0, tab_y, tab_w,
                                tab_h};

  // Bottom utility action bar: CLEAN / REPAIR / INSURE / SEND MAIL plus the
  // Step-16 SELL TROPHIES chip in its own leading slot.
  const double footer_h = 22.0;
  const double btn_h = 28.0;
  const double btn_gap = 6.0;
  const double btn_y = my + mh - footer_h - btn_h - 6.0;
  const double btn_w = std::max(40.0, (inner_w - btn_gap * 4.0) / 5.0);
  layout.btn_sell_trophies = HudRect{mx + pad_x, btn_y, btn_w, btn_h};
  layout.btn_clean_weapon =
      HudRect{mx + pad_x + (btn_w + btn_gap), btn_y, btn_w, btn_h};
  layout.btn_repair_weapon =
      HudRect{mx + pad_x + (btn_w + btn_gap) * 2.0, btn_y, btn_w, btn_h};
  layout.btn_insure_gear =
      HudRect{mx + pad_x + (btn_w + btn_gap) * 3.0, btn_y, btn_w, btn_h};
  layout.btn_send_parcel =
      HudRect{mx + pad_x + (btn_w + btn_gap) * 4.0, btn_y, btn_w, btn_h};

  // 5x4 Grid cleanly between header tabs and bottom action bar.
  const double grid_top = tab_y + tab_h + 10.0;
  const double grid_bottom = btn_y - 10.0;
  const double grid_h = std::max(100.0, grid_bottom - grid_top);
  constexpr int kCols = 5;
  constexpr int kRows = 4;
  const double cell_gap = 6.0;
  const double cell_w = std::max(20.0, (inner_w - cell_gap * static_cast<double>(kCols - 1)) /
                                           static_cast<double>(kCols));
  const double cell_h = std::max(20.0, (grid_h - cell_gap * static_cast<double>(kRows - 1)) /
                                           static_cast<double>(kRows));

  for (int idx = 0; idx < kCols * kRows; ++idx) {
    const int col = idx % kCols;
    const int row = idx / kCols;
    const double cx = mx + pad_x + static_cast<double>(col) * (cell_w + cell_gap);
    const double cy = grid_top + static_cast<double>(row) * (cell_h + cell_gap);
    layout.grid_cells[idx] = HudRect{cx, cy, cell_w, cell_h};
  }

  return layout;
}

GunsmithInspectLayout computeGunsmithInspectLayout(int view_w, int view_h) noexcept {
  GunsmithInspectLayout layout{};
  const double fw = static_cast<double>(std::max(0, view_w));
  const double fh = static_cast<double>(std::max(0, view_h));

  // Right-side workbench docked below the top-right radar so it never covers it.
  const double pw = 290.0;
  const double ph = 300.0;
  const double px = std::max(8.0, fw - pw - 16.0);
  const double py = std::max(8.0, std::min(fh - ph - 12.0, 184.0));
  layout.panel = HudRect{px, py, pw, ph};

  const double pad_x = 10.0;
  const double inner_w = std::max(1.0, pw - pad_x * 2.0);

  // Header [CLOSE] chip sits top-right of the title strip.
  const double close_w = 52.0;
  const double close_h = 17.0;
  layout.btn_close = HudRect{px + pw - close_w - 8.0, py + 5.0, close_w, close_h};

  // Five hardpoint sockets: two 2-column rows plus a full-width LASER row.
  const double btn_h = 24.0;
  const double col_gap = 6.0;
  const double btn_w = std::max(1.0, (inner_w - col_gap) * 0.5);
  const double row1_y = py + 42.0;
  const double row2_y = row1_y + btn_h + 4.0;
  const double row3_y = row2_y + btn_h + 4.0;
  layout.btn_slot_muzzle = HudRect{px + pad_x, row1_y, btn_w, btn_h};
  layout.btn_slot_optic = HudRect{px + pad_x + btn_w + col_gap, row1_y, btn_w, btn_h};
  layout.btn_slot_grip = HudRect{px + pad_x, row2_y, btn_w, btn_h};
  layout.btn_slot_mag = HudRect{px + pad_x + btn_w + col_gap, row2_y, btn_w, btn_h};
  layout.btn_slot_laser = HudRect{px + pad_x, row3_y, inner_w, btn_h};

  // RESET VIEW action underneath the five live stat bars.
  layout.btn_reset_view = HudRect{px + pad_x, py + 232.0, inner_w, 24.0};
  return layout;
}

MapEditorLayout computeMapEditorLayout(int view_w, int view_h) noexcept {
  MapEditorLayout layout{};
  const double fw = static_cast<double>(std::max(0, view_w));
  const double fh = static_cast<double>(std::max(0, view_h));

  // Compact right-side editor bar docked directly under the workbench slot.
  const double pw = 280.0;
  const double ph = 220.0;
  const double px = std::max(8.0, fw - pw - 16.0);
  constexpr double kWorkbenchBottomY = 184.0 + 300.0 + 8.0;
  const double py = std::max(8.0, std::min(fh - ph - 12.0, kWorkbenchBottomY));
  layout.panel = HudRect{px, py, pw, ph};

  const double pad_x = 10.0;
  const double inner_w = std::max(1.0, pw - pad_x * 2.0);

  // Header [X] chip.
  layout.btn_close = HudRect{px + pw - 24.0 - 8.0, py + 6.0, 24.0, 16.0};

  // Brush selector row: < PREV | active brush name | NEXT >.
  const double brush_y = py + 32.0;
  const double brush_h = 22.0;
  const double arrow_w = 52.0;
  layout.btn_prev_brush = HudRect{px + pad_x, brush_y, arrow_w, brush_h};
  layout.btn_next_brush =
      HudRect{px + pad_x + inner_w - arrow_w, brush_y, arrow_w, brush_h};

  // PLACE AT AIM primary action.
  layout.btn_place = HudRect{px + pad_x, py + 60.0, inner_w, 26.0};

  // UNDO / CLEAR half-width row.
  const double act_gap = 6.0;
  const double act_w = std::max(1.0, (inner_w - act_gap) * 0.5);
  layout.btn_undo = HudRect{px + pad_x, py + 92.0, act_w, 22.0};
  layout.btn_clear = HudRect{px + pad_x + act_w + act_gap, py + 92.0, act_w, 22.0};

  // EXPORT / IMPORT JSON half-width footer action row: the import chip sits
  // immediately to the right of the export chip on the same baseline, with an
  // 8 px gutter, so both stay inside `panel` and never overlap the brush,
  // PLACE, UNDO or CLEAR controls above them.
  constexpr double kJsonGap = 8.0;
  const double json_w = std::max(1.0, (inner_w - kJsonGap) * 0.5);
  layout.btn_export_json = HudRect{px + pad_x, py + 120.0, json_w, 24.0};
  layout.btn_import_json =
      HudRect{px + pad_x + json_w + kJsonGap, py + 120.0, json_w, 24.0};
  return layout;
}

DevPanelLayout computeDevPanelLayout(int view_w, int view_h) noexcept {
  DevPanelLayout layout{};
  const double fw = static_cast<double>(std::max(0, view_w));
  const double fh = static_cast<double>(std::max(0, view_h));
  // Docked left/top-left so the center 3D character is never obscured while
  // inspecting third-person animations and weapon mount sockets.
  const double pw = std::min(310.0, std::max(0.0, fw - 24.0));
  // Tall enough for the two 2-column action rows, the four holster mount sockets
  // and the Step-16 mob-spawn rows, so nothing is ever clipped by the frame.
  const double ph = 356.0;
  const double px = 12.0;
  const double py =
      std::max(8.0, std::min(std::max(72.0, (fh - ph) * 0.45), fh - ph - 8.0));
  layout.panel = HudRect{px, py, pw, ph};

  // Header: `DEV SANDBOX [F1]` title on the left, `btn_close` on the right.
  const double close_w = 24.0;
  const double close_h = 18.0;
  layout.btn_close = HudRect{
      px + pw - close_w - 6.0,
      py + 8.0,
      close_w,
      close_h,
  };

  const double pad_x = 10.0;
  const double inner_w = std::max(1.0, pw - pad_x * 2.0);
  const double col_gap = 6.0;
  const double btn_w = std::max(1.0, (inner_w - col_gap) * 0.5);
  const double btn_h = 26.0;
  const double row_gap = 6.0;
  const double col0_x = px + pad_x;
  const double col1_x = col0_x + btn_w + col_gap;

  const double row1_y = py + 34.0;
  layout.btn_god_mode = HudRect{col0_x, row1_y, btn_w, btn_h};
  layout.btn_enemy_esp = HudRect{col1_x, row1_y, btn_w, btn_h};

  const double row2_y = row1_y + btn_h + row_gap;
  layout.btn_third_person = HudRect{col0_x, row2_y, btn_w, btn_h};
  layout.btn_orbit_cam = HudRect{col1_x, row2_y, btn_w, btn_h};

  const double row3_y = row2_y + btn_h + row_gap;
  layout.btn_test_pickup = HudRect{col0_x, row3_y, btn_w, btn_h};
  layout.btn_test_vault = HudRect{col1_x, row3_y, btn_w, btn_h};

  const double row4_y = row3_y + btn_h + row_gap;
  layout.btn_spawn_weapon = HudRect{col0_x, row4_y, btn_w, btn_h};
  layout.btn_slow_mo = HudRect{col1_x, row4_y, btn_w, btn_h};

  // Mount Socket selector section: a section label gap, then two 2-column rows.
  const double row5_y = row4_y + btn_h + 18.0;
  layout.btn_mount_back_left = HudRect{col0_x, row5_y, btn_w, btn_h};
  layout.btn_mount_back_right = HudRect{col1_x, row5_y, btn_w, btn_h};

  const double row6_y = row5_y + btn_h + row_gap;
  layout.btn_mount_pack_side = HudRect{col0_x, row6_y, btn_w, btn_h};
  layout.btn_mount_chest = HudRect{col1_x, row6_y, btn_w, btn_h};

  // Step 16: spawn section - SPAWN MOB PACK / SPAWN BEHEMOTH, then the footer.
  const double row7_y = row6_y + btn_h + 20.0;
  layout.btn_spawn_mob = HudRect{col0_x, row7_y, btn_w, btn_h};
  layout.btn_spawn_boss = HudRect{col1_x, row7_y, btn_w, btn_h};

  return layout;
}

}  // namespace shooter::render
