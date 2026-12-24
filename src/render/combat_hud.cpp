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

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/native/canvas_native.h"
#endif

namespace shooter::render {

namespace {

constexpr std::size_t kMaxKillFeedEntries = 5u;
constexpr double kDamageIndicatorLifetimeS = 1.1;
constexpr double kKillFeedLifetimeS = 6.0;

#if SH_HAS_PROGRESSIVE_ENGINE

constexpr double kPi = 3.14159265358979323846;
constexpr double kDefaultHitMarkerDurationS = 0.22;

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
  const double cy = 12.0;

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
  const double obj_y = 52.0;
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
    }

    g.fillStyle(rgbaCss(br, bg, bb, 0.96));
    if (blip.kind == RadarBlipKind::Objective || blip.kind == RadarBlipKind::Ping) {
      // Tactical diamond for objectives and pings.
      g.beginPath();
      g.moveTo(bx, by - br_size);
      g.lineTo(bx + br_size, by);
      g.lineTo(bx, by + br_size);
      g.lineTo(bx - br_size, by);
      g.closePath();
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
  const double lh = 104.0;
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
      g.fillText(entry.text, px + 10.0, row_y + 7.0);
    }
  }
  g.textAlign("left");
}

void drawQuickHotbar(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  std::array<HudQuickSlot, 6> slots{};
  for (int i = 0; i < 6; ++i) {
    slots[static_cast<std::size_t>(i)].slot_number = i + 1;
  }

  if (s.quick_slots.empty()) {
    slots[0].label = "CARBINE";
    slots[0].count = -1;
    slots[0].active = true;
    slots[1].label = "PISTOL";
    slots[1].count = -1;
    slots[2].label = "DMR";
    slots[2].count = -1;
    slots[3].label = "PLATE";
    slots[3].count = static_cast<int>(s.armor_plates);
    slots[4].label = "MEDKIT";
    slots[4].count = static_cast<int>(s.medkits);
    slots[5].label = "UTILITY";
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

  const double slot_size = 44.0;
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

    // Slot key number top-left.
    g.font("700 9px ui-monospace, monospace");
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle(q.active ? rgbaCss(kAmberR, kAmberG, kAmberB, 0.98)
                         : rgbaCss(kMutedR, kMutedG, kMutedB, 0.88));
    g.fillText(std::to_string(q.slot_number), x + 5.0, hy + 9.0);

    // Short label center.
    std::string lbl = q.label.empty() ? "SLOT" : q.label;
    if (lbl.size() > 6u) {
      lbl.resize(6u);
    }
    g.font("700 8px ui-monospace, monospace");
    g.textAlign("center");
    g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
    g.fillText(lbl, x + slot_size * 0.5, hy + slot_size * 0.54);

    // Stack count bottom-right.
    if (q.count >= 0) {
      g.font("700 10px ui-monospace, monospace");
      g.textAlign("right");
      g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
      g.fillText(std::to_string(q.count), x + slot_size - 5.0, hy + slot_size - 9.0);
    }
  }
  g.textAlign("left");
}

void drawWeaponPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double pw = 264.0;
  const double ph = 86.0;
  const double px = std::max(8.0, static_cast<double>(w) - pw - 16.0);
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

  drawTacticalFrame(g, px, py, pw, ph, 5.0, false);

  // Weapon name.
  g.font("700 12px ui-monospace, monospace");
  g.textBaseline("middle");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText(s.weapon_name, px + 10.0, py + 15.0);

  // Fire mode badge.
  const std::string mode_text = fireModeLabel(s.fire_mode);
  const double badge_w = 46.0;
  const double badge_h = 16.0;
  const double badge_x = px + pw - badge_w - 10.0;
  const double badge_y = py + 7.0;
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
  g.font("600 9px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
  g.fillText("CAL " + cal, px + 10.0, py + 29.0);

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

  g.font("700 24px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(ammo_r, ammo_g, ammo_b, 0.98));
  g.fillText(mag_text, px + 10.0, py + 48.0);

  const double mag_w = g.measureText(mag_text).width;
  const std::string reserve_text = "/ " + std::to_string(s.reserve_ammo);
  g.font("600 13px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.95));
  g.fillText(reserve_text, px + 10.0 + mag_w + 8.0, py + 51.0);

  // Equipped attachment strip at bottom.
  std::string summary = s.attachment_summary.empty() ? "STOCK" : s.attachment_summary;
  std::string att_text;
  if (!summary.empty() && summary.front() == '[') {
    att_text = summary;
  } else {
    att_text = "[" + summary + "]";
  }
  g.font("600 9px ui-monospace, monospace");
  g.textAlign("right");
  g.fillStyle(rgbaCss(kBlueR, kBlueG, kBlueB, 0.96));
  g.fillText(att_text, px + pw - 10.0, py + ph - 12.0);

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

void drawInventoryModal(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double fw = static_cast<double>(w);
  const double fh = static_cast<double>(h);

  // Dim gameplay backdrop behind modal.
  g.fillStyle("rgba(6, 9, 8, 0.68)");
  g.fillRect(0.0, 0.0, fw, fh);

  const double mw = std::max(280.0, fw * 0.62);
  const double mh = std::max(200.0, fh * 0.62);
  const double mx = (fw - mw) * 0.5;
  const double my = (fh - mh) * 0.5;

  // Modal base window.
  g.fillStyle("rgba(15, 20, 18, 0.94)");
  g.beginPath();
  g.roundRect(mx, my, mw, mh, 6.0);
  g.fill();
  g.strokeStyle(kBorderOlive);
  g.lineWidth(1.6);
  g.beginPath();
  g.roundRect(mx, my, mw, mh, 6.0);
  g.stroke();

  // Top header strip.
  const double header_h = std::max(24.0, mh * 0.09);
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.16));
  g.beginPath();
  g.roundRect(mx + 2.0, my + 2.0, mw - 4.0, header_h, 4.0);
  g.fill();
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.beginPath();
  g.roundRect(mx + 10.0, my + header_h * 0.5 - 5.0, 4.0, 10.0, 1.5);
  g.fill();

  g.font("700 12px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.98));
  g.fillText("TACTICAL GRID INVENTORY & STASH", mx + 20.0, my + header_h * 0.5 + 0.5);

  const double body_y = my + header_h + 10.0;
  const double body_h = mh - header_h - 16.0;
  const double pad = 14.0;
  const double split_x = mx + mw * 0.42;
  const double left_x = mx + pad;
  const double left_w = split_x - left_x - 8.0;
  const double right_x = split_x + 8.0;
  const double right_w = mx + mw - pad - right_x;

  // Divider.
  g.strokeStyle(kBorderOliveSoft);
  g.lineWidth(1.0);
  g.beginPath();
  g.moveTo(split_x, body_y);
  g.lineTo(split_x, body_y + body_h);
  g.stroke();

  // Left column: EQUIPPED GEAR.
  g.font("700 11px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText("EQUIPPED GEAR", left_x, body_y + 8.0);

  double ly = body_y + 22.0;
  const double box_h = std::max(34.0, (body_h - 40.0) / 4.0);

  auto drawGearBox = [&](double bx, double by, double bw, double bh) {
    g.fillStyle(kPanelInset);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 4.0);
    g.fill();
    g.strokeStyle(kBorderOliveSoft);
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(bx, by, bw, bh, 4.0);
    g.stroke();
  };

  // 1) Primary Weapon box.
  drawGearBox(left_x, ly, left_w, box_h);
  g.font("700 10px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText(s.weapon_name + "  [" +
                 (s.caliber_label.empty() ? "5.56x45" : s.caliber_label) + "]",
             left_x + 8.0, ly + box_h * 0.32);
  g.font("600 9px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kBlueR, kBlueG, kBlueB, 0.96));
  g.fillText("ATT: " + (s.attachment_summary.empty() ? "[STOCK]" : s.attachment_summary),
             left_x + 8.0, ly + box_h * 0.72);
  ly += box_h + 6.0;

  // 2) Armor status box.
  drawGearBox(left_x, ly, left_w, box_h);
  g.font("700 10px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText("ARMOR: " + std::to_string(static_cast<int>(std::lround(s.armor))) +
                 " / " + std::to_string(static_cast<int>(std::lround(s.max_armor))),
             left_x + 8.0, ly + box_h * 0.32);
  g.font("600 9px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kBlueR, kBlueG, kBlueB, 0.94));
  g.fillText("PLATES: " + std::to_string(s.armor_plates) +
                 "   MEDKITS: " + std::to_string(s.medkits),
             left_x + 8.0, ly + box_h * 0.72);
  ly += box_h + 6.0;

  // 3) Carry Weight box.
  drawGearBox(left_x, ly, left_w, box_h);
  const double max_w = std::max(1.0, s.max_carry_weight_kg);
  const double w_frac = std::clamp(s.carry_weight_kg / max_w, 0.0, 1.0);
  char weight_buf[64];
  std::snprintf(weight_buf, sizeof(weight_buf), "%.1f / %.1f kg",
                s.carry_weight_kg, s.max_carry_weight_kg);
  g.font("700 10px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText("CARRY WEIGHT", left_x + 8.0, ly + box_h * 0.30);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText(weight_buf, left_x + left_w - 8.0, ly + box_h * 0.30);
  g.textAlign("left");
  drawBar(g, left_x + 8.0, ly + box_h * 0.66, left_w - 16.0, 7.0, w_frac,
          kStaminaR, kStaminaG, kStaminaB, 0.94);
  ly += box_h + 6.0;

  // 4) Credits box.
  drawGearBox(left_x, ly, left_w, box_h);
  g.font("700 10px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
  g.fillText("CREDITS", left_x + 8.0, ly + box_h * 0.32);
  g.textAlign("right");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.98));
  g.fillText("BACKPACK: " + std::to_string(s.backpack_credits) + " CR",
             left_x + left_w - 8.0, ly + box_h * 0.32);
  g.fillStyle(rgbaCss(kStaminaR, kStaminaG, kStaminaB, 0.96));
  g.fillText("BANKED STASH: " + std::to_string(s.extracted_credits) + " CR",
             left_x + left_w - 8.0, ly + box_h * 0.72);
  g.textAlign("left");

  // Right column: BACKPACK GRID (5x4).
  g.font("700 11px ui-monospace, monospace");
  g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.96));
  g.fillText("BACKPACK GRID (5x4)", right_x, body_y + 8.0);

  const double grid_top = body_y + 22.0;
  const double footer_h = 20.0;
  const double grid_h = std::max(80.0, body_h - 22.0 - footer_h);
  constexpr int kCols = 5;
  constexpr int kRows = 4;
  const double cell_gap = 4.0;
  const double cell_w = (right_w - cell_gap * static_cast<double>(kCols - 1)) / kCols;
  const double cell_h = (grid_h - cell_gap * static_cast<double>(kRows - 1)) / kRows;
  const double cell_font_size = std::clamp(mw * 0.013, 8.0, 10.5);

  for (int idx = 0; idx < kCols * kRows; ++idx) {
    const int col = idx % kCols;
    const int row = idx / kCols;
    const double cx = right_x + static_cast<double>(col) * (cell_w + cell_gap);
    const double cy = grid_top + static_cast<double>(row) * (cell_h + cell_gap);

    g.fillStyle("rgba(20, 27, 23, 0.88)");
    g.beginPath();
    g.roundRect(cx, cy, cell_w, cell_h, 3.0);
    g.fill();
    g.strokeStyle("rgba(116, 134, 102, 0.42)");
    g.lineWidth(1.0);
    g.beginPath();
    g.roundRect(cx, cy, cell_w, cell_h, 3.0);
    g.stroke();

    if (static_cast<std::size_t>(idx) < s.backpack_cells.size()) {
      const HudInventoryCell& cell = s.backpack_cells[static_cast<std::size_t>(idx)];

      int sr = kAmberR;
      int sg = kAmberG;
      int sb = kAmberB;
      switch (cell.category) {
        case 0:  // ammo
          sr = kAmberR;
          sg = kAmberG;
          sb = kAmberB;
          break;
        case 1:  // armor
          sr = kBlueR;
          sg = kBlueG;
          sb = kBlueB;
          break;
        case 2:  // med
          sr = 94;
          sg = 188;
          sb = 126;
          break;
        case 3:  // attachment
          sr = 112;
          sg = 172;
          sb = 188;
          break;
        case 4:  // intel
          sr = 228;
          sg = 202;
          sb = 102;
          break;
        default:
          break;
      }

      // Category color stripe along left edge.
      g.fillStyle(rgbaCss(sr, sg, sb, 0.92));
      g.beginPath();
      g.roundRect(cx + 2.0, cy + 2.0, 3.5, cell_h - 4.0, 1.5);
      g.fill();

      char font_buf[64];
      std::snprintf(font_buf, sizeof(font_buf), "700 %.1fpx ui-monospace, monospace",
                    cell_font_size);
      g.font(std::string(font_buf));

      g.textAlign("left");
      g.textBaseline("middle");
      g.fillStyle(rgbaCss(kTextR, kTextG, kTextB, 0.96));
      g.fillText(cell.label, cx + 9.0, cy + cell_h * 0.28, cell_w - 13.0);

      char qty_buf[24];
      std::snprintf(qty_buf, sizeof(qty_buf), "x%u",
                    static_cast<unsigned>(cell.quantity));
      g.font("600 8px ui-monospace, monospace");
      g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.92));
      g.fillText(qty_buf, cx + 9.0, cy + cell_h - 10.0);

      if (cell.value_credits > 0u) {
        g.textAlign("right");
        g.fillStyle(rgbaCss(kAmberR, kAmberG, kAmberB, 0.95));
        g.fillText(std::to_string(cell.value_credits) + " CR",
                   cx + cell_w - 5.0, cy + cell_h - 10.0);
      }
      g.textAlign("left");
    }
  }

  // Footer controls hint inside modal.
  const double foot_y = my + mh - 15.0;
  g.font("600 10px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle(rgbaCss(kMutedR, kMutedG, kMutedB, 0.94));
  g.fillText("[TAB / I] Close Inventory  |  [E] Loot  |  [F] Attachments",
             mx + mw * 0.5, foot_y);
  g.textAlign("left");
}

#endif  // SH_HAS_PROGRESSIVE_ENGINE

}  // namespace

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

  // Screen-space FX layers behind UI panels.
  drawScreenEffects(g, state, width_, height_);

  // Core combat center overlays.
  drawCrosshair(g, state, width_, height_);
  drawHitMarker(g, state, width_, height_);
  drawDamageIndicators(g, state, width_, height_);
  drawConsumableProgressBar(g, state, width_, height_);

  // Tactical Survival MMO HUD panels.
  drawCompassAndObjective(g, state, width_);
  drawMinimapRadar(g, state, width_);
  drawSquadFrame(g, state);
  drawVitalsAndLog(g, state, height_);
  drawQuickHotbar(g, state, width_, height_);
  drawWeaponPanel(g, state, width_, height_);

  // Toggleable Grid Inventory & Stash modal.
  if (state.inventory_open) {
    drawInventoryModal(g, state, width_, height_);
  }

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
#endif

}  // namespace shooter::render
