// SPDX-License-Identifier: AGPL-3.0-only
#include "render/combat_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#if SH_HAS_PROGRESSIVE_ENGINE
#include <cstdio>

#include "platform/native/canvas_native.h"
#endif

namespace shooter::render {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kMaxKillFeedEntries = 5u;
constexpr double kDamageIndicatorLifetimeS = 1.1;
constexpr double kKillFeedLifetimeS = 6.0;

#if SH_HAS_PROGRESSIVE_ENGINE

constexpr double kDefaultHitMarkerDurationS = 0.22;

int clampInt(int v, int lo, int hi) noexcept {
  return std::max(lo, std::min(hi, v));
}

std::string rgbaCss(int r, int g, int b, double a) {
  const double clamped_a = std::clamp(a, 0.0, 1.0);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "rgba(%d, %d, %d, %.3f)",
                clampInt(r, 0, 255), clampInt(g, 0, 255), clampInt(b, 0, 255), clamped_a);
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
  g.strokeStyle("rgba(4, 10, 16, 0.55)");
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

  // Primary tactical crosshair arms.
  g.strokeStyle("rgba(232, 246, 255, 0.92)");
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

  // Subtle center dot when aiming down sights.
  if (ads > 0.5) {
    g.fillStyle(rgbaCss(255, 76, 72, 0.95));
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

  int r = 245;
  int gr = 250;
  int b = 255;
  double alpha = fade * 0.95;
  double line_width = 2.6;

  switch (s.hit_marker) {
    case HitMarkerKind::Body:
      break;
    case HitMarkerKind::Armor:
      r = 255;
      gr = 190;
      b = 48;
      break;
    case HitMarkerKind::Headshot:
    case HitMarkerKind::Kill:
      r = 255;
      gr = 28;
      b = 36;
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

    g.strokeStyle(rgbaCss(235, 42, 44, alpha * 0.72));
    g.lineWidth(11.0);
    g.lineCap("round");
    g.beginPath();
    g.arc(cx, cy, radius, start_angle, end_angle, false);
    g.stroke();

    g.strokeStyle(rgbaCss(255, 108, 104, alpha * 0.95));
    g.lineWidth(3.2);
    g.beginPath();
    g.arc(cx, cy, radius, start_angle, end_angle, false);
    g.stroke();
  }
}

void drawVitalsPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double px = 16.0;
  const double pw = 228.0;
  const double ph = 70.0;
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

  g.fillStyle("rgba(10, 16, 24, 0.68)");
  g.beginPath();
  g.roundRect(px, py, pw, ph, 8.0);
  g.fill();

  g.strokeStyle("rgba(130, 185, 220, 0.35)");
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(px, py, pw, ph, 8.0);
  g.stroke();

  const double hp = std::max(0.0, static_cast<double>(s.health));
  const double max_hp = std::max(0.0, static_cast<double>(s.max_health));
  const double hp_frac = max_hp > 0.0 ? std::clamp(hp / max_hp, 0.0, 1.0) : 0.0;

  int hp_r = 72;
  int hp_g = 222;
  int hp_b = 128;
  if (hp_frac <= 0.25) {
    hp_r = 245;
    hp_g = 62;
    hp_b = 70;
  } else if (hp_frac <= 0.50) {
    hp_r = 255;
    hp_g = 196;
    hp_b = 64;
  }

  const double ar = std::max(0.0, static_cast<double>(s.armor));
  const double max_ar = std::max(0.0, static_cast<double>(s.max_armor));
  const double ar_frac = max_ar > 0.0 ? std::clamp(ar / max_ar, 0.0, 1.0) : 0.0;

  const double bar_x = px + 58.0;
  const double bar_w = pw - 110.0;
  const double bar_h = 10.0;

  g.font("700 12px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");

  // HP row.
  const double hp_row_y = py + 22.0;
  g.fillStyle("rgba(220, 236, 248, 0.92)");
  g.fillText("HP", px + 12.0, hp_row_y);
  g.fillStyle("rgba(255, 255, 255, 0.14)");
  g.beginPath();
  g.roundRect(bar_x, hp_row_y - bar_h * 0.5, bar_w, bar_h, 3.0);
  g.fill();
  if (hp_frac > 0.0) {
    g.fillStyle(rgbaCss(hp_r, hp_g, hp_b, 0.95));
    g.beginPath();
    g.roundRect(bar_x, hp_row_y - bar_h * 0.5, std::max(2.0, bar_w * hp_frac), bar_h, 3.0);
    g.fill();
  }
  g.textAlign("right");
  g.fillStyle(rgbaCss(hp_r, hp_g, hp_b, 0.98));
  g.fillText(std::to_string(static_cast<int>(std::lround(hp))), px + pw - 12.0, hp_row_y);

  // Armor row.
  const double ar_row_y = py + 48.0;
  g.textAlign("left");
  g.fillStyle("rgba(220, 236, 248, 0.92)");
  g.fillText("ARMOR", px + 12.0, ar_row_y);
  g.fillStyle("rgba(255, 255, 255, 0.14)");
  g.beginPath();
  g.roundRect(bar_x, ar_row_y - bar_h * 0.5, bar_w, bar_h, 3.0);
  g.fill();
  if (ar_frac > 0.0) {
    g.fillStyle("rgba(64, 214, 250, 0.95)");
    g.beginPath();
    g.roundRect(bar_x, ar_row_y - bar_h * 0.5, std::max(2.0, bar_w * ar_frac), bar_h, 3.0);
    g.fill();
  }
  g.textAlign("right");
  g.fillStyle("rgba(104, 224, 255, 0.98)");
  g.fillText(std::to_string(static_cast<int>(std::lround(ar))), px + pw - 12.0, ar_row_y);
  g.textAlign("left");
}

void drawConsumablesStrip(fs::Ctx2D& g, const CombatHudState& s, int h) {
  const double px = 16.0;
  const double pw = 228.0;
  const double ph = 70.0;
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);
  const double sy = std::max(8.0, py - 24.0);
  const double sh = 20.0;

  g.fillStyle("rgba(10, 16, 24, 0.68)");
  g.beginPath();
  g.roundRect(px, sy, pw, sh, 6.0);
  g.fill();

  g.strokeStyle("rgba(130, 185, 220, 0.35)");
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(px, sy, pw, sh, 6.0);
  g.stroke();

  const std::string text = "[4] PLATES: " + std::to_string(s.armor_plates) +
                           "  [5] MEDKIT: " + std::to_string(s.medkits);
  g.font("700 11px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle("rgba(208, 228, 244, 0.95)");
  g.fillText(text, px + 10.0, sy + sh * 0.5 + 0.5);
}

void drawAttachmentBadge(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double pw = 244.0;
  const double ph = 70.0;
  const double px = std::max(8.0, static_cast<double>(w) - pw - 16.0);
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);
  const double sy = std::max(8.0, py - 24.0);
  const double sh = 20.0;

  g.fillStyle("rgba(10, 16, 24, 0.68)");
  g.beginPath();
  g.roundRect(px, sy, pw, sh, 6.0);
  g.fill();

  g.strokeStyle("rgba(130, 185, 220, 0.35)");
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(px, sy, pw, sh, 6.0);
  g.stroke();

  std::string summary = s.attachment_summary.empty() ? "STOCK" : s.attachment_summary;
  std::string text;
  if (!summary.empty() && summary.front() == '[') {
    text = summary;
  } else {
    text = "[" + summary + "]";
  }
  g.font("700 11px ui-monospace, monospace");
  g.textAlign("right");
  g.textBaseline("middle");
  g.fillStyle("rgba(176, 228, 255, 0.96)");
  g.fillText(text, px + pw - 10.0, sy + sh * 0.5 + 0.5);
  g.textAlign("left");
}

void drawObjectiveBar(fs::Ctx2D& g, const CombatHudState& s, int w) {
  static double pulse_clock = 0.0;
  pulse_clock += 0.18;
  const double pulse = 0.5 + 0.5 * std::sin(pulse_clock);

  const bool has_zones = !s.zones.empty();
  const bool is_extraction =
      !has_zones && (s.extraction_progress > 0.0 || s.mode_label == "EXTRACTION");

  const double obj_w =
      std::max(120.0, std::min(static_cast<double>(w) - 24.0, 380.0));
  const double obj_x = (static_cast<double>(w) - obj_w) * 0.5;
  const double obj_y = 46.0;
  const double pad_x = 12.0;
  const double pad_y = 8.0;
  const double header_h = 20.0;
  const double row_gap = 5.0;

  double content_h = header_h;
  double score_h = 0.0;
  double badges_h = 0.0;
  double victory_h = 0.0;
  double credits_h = 0.0;
  double ext_bar_h = 0.0;

  if (has_zones) {
    score_h = 18.0;
    badges_h = 26.0;
    victory_h = (s.winner_team >= 0) ? 22.0 : 0.0;
    content_h += row_gap + score_h + row_gap + badges_h;
    if (victory_h > 0.0) {
      content_h += row_gap + victory_h;
    }
  } else if (is_extraction) {
    credits_h = 18.0;
    ext_bar_h = (s.extraction_progress > 0.0) ? 12.0 : 0.0;
    content_h += row_gap + credits_h;
    if (ext_bar_h > 0.0) {
      content_h += row_gap + ext_bar_h;
    }
  }

  const double panel_h = pad_y * 2.0 + content_h;
  const std::string border_color =
      is_extraction ? "rgba(52, 211, 153, 0.55)" : "rgba(130, 185, 220, 0.42)";

  g.fillStyle("rgba(10, 16, 24, 0.74)");
  g.beginPath();
  g.roundRect(obj_x, obj_y, obj_w, panel_h, 8.0);
  g.fill();

  g.strokeStyle(border_color);
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(obj_x, obj_y, obj_w, panel_h, 8.0);
  g.stroke();

  double y = obj_y + pad_y;
  const std::string header = s.map_label + "  |  " + s.mode_label;
  g.font("700 12px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle("rgba(232, 244, 255, 0.96)");
  g.fillText(header, obj_x + obj_w * 0.5, y + header_h * 0.5 + 0.5);
  y += header_h + row_gap;

  if (has_zones) {
    // Score pill: BLU <team0> | RED <team1>
    g.fillStyle("rgba(20, 30, 44, 0.85)");
    g.beginPath();
    g.roundRect(obj_x + pad_x, y, obj_w - pad_x * 2.0, score_h, 5.0);
    g.fill();

    const std::string score_text =
        "BLU " + std::to_string(static_cast<int>(std::lround(s.team0_score))) +
        "  |  RED " + std::to_string(static_cast<int>(std::lround(s.team1_score)));
    g.font("700 11px ui-monospace, monospace");
    g.fillStyle("rgba(224, 240, 252, 0.95)");
    g.fillText(score_text, obj_x + obj_w * 0.5, y + score_h * 0.5 + 0.5);
    y += score_h + row_gap;

    // Colored capture zone badges.
    const std::size_t n = std::min<std::size_t>(s.zones.size(), 6u);
    const double bs = 24.0;
    const double gap = 8.0;
    const double total_w = static_cast<double>(n) * bs +
                           static_cast<double>(n > 1u ? n - 1u : 0u) * gap;
    double bx = obj_x + (obj_w - total_w) * 0.5;
    const double by = y + (badges_h - bs) * 0.5;

    for (std::size_t i = 0; i < n; ++i) {
      const HudZoneBadge& z = s.zones[i];
      int cr = 148;
      int cg = 163;
      int cb = 184;
      if (z.owner_team == 0) {
        cr = 64;
        cg = 156;
        cb = 255;
      } else if (z.owner_team == 1) {
        cr = 239;
        cg = 68;
        cb = 68;
      }

      g.fillStyle(rgbaCss(cr, cg, cb, 0.28));
      g.beginPath();
      g.roundRect(bx, by, bs, bs, 5.0);
      g.fill();

      // Capture progress fill (bottom-up, signed by team direction).
      const double prog = std::clamp(z.progress, -1.0, 1.0);
      const double mag = std::abs(prog);
      if (mag > 1e-4) {
        const double fill_h = bs * mag;
        const int fr = prog > 0.0 ? 64 : 239;
        const int fg = prog > 0.0 ? 156 : 68;
        const int fb = prog > 0.0 ? 255 : 68;
        g.fillStyle(rgbaCss(fr, fg, fb, 0.55));
        g.beginPath();
        g.roundRect(bx + 1.5, by + bs - fill_h, bs - 3.0, std::max(2.0, fill_h - 1.5), 3.5);
        g.fill();
      }

      if (z.contested) {
        const double pulse_alpha = 0.55 + 0.45 * pulse;
        g.strokeStyle(rgbaCss(245, 158, 11, pulse_alpha));
        g.lineWidth(2.2);
      } else {
        g.strokeStyle(rgbaCss(cr, cg, cb, 0.92));
        g.lineWidth(1.4);
      }
      g.beginPath();
      g.roundRect(bx, by, bs, bs, 5.0);
      g.stroke();

      const std::string lbl =
          z.label.empty() ? std::to_string(i + 1u) : z.label;
      g.font("700 12px ui-monospace, monospace");
      g.fillStyle("rgba(248, 252, 255, 0.98)");
      g.fillText(lbl, bx + bs * 0.5, by + bs * 0.5 + 0.5);

      bx += bs + gap;
    }
    y += badges_h;

    if (victory_h > 0.0) {
      y += row_gap;
      const bool victory = (s.winner_team == 0);
      const int vr = victory ? 16 : 239;
      const int vg = victory ? 185 : 68;
      const int vb = victory ? 129 : 68;
      g.fillStyle(rgbaCss(vr, vg, vb, 0.32));
      g.beginPath();
      g.roundRect(obj_x + pad_x, y, obj_w - pad_x * 2.0, victory_h, 5.0);
      g.fill();
      g.strokeStyle(rgbaCss(vr, vg, vb, 0.92));
      g.lineWidth(1.3);
      g.beginPath();
      g.roundRect(obj_x + pad_x, y, obj_w - pad_x * 2.0, victory_h, 5.0);
      g.stroke();

      g.font("700 12px ui-monospace, monospace");
      g.fillStyle(rgbaCss(vr, vg, vb, 0.98));
      g.fillText(victory ? "VICTORY" : "DEFEAT",
                 obj_x + obj_w * 0.5, y + victory_h * 0.5 + 0.5);
    }
  } else if (is_extraction) {
    const std::string cred_text =
        "BACKPACK: " + std::to_string(s.backpack_credits) +
        " CR  |  BANKED: " + std::to_string(s.extracted_credits) + " CR";
    g.font("700 11px ui-monospace, monospace");
    g.fillStyle("rgba(196, 245, 224, 0.96)");
    g.fillText(cred_text, obj_x + obj_w * 0.5, y + credits_h * 0.5 + 0.5);
    y += credits_h;

    if (ext_bar_h > 0.0) {
      y += row_gap;
      const double bx = obj_x + pad_x;
      const double bw = obj_w - pad_x * 2.0;
      g.fillStyle("rgba(255, 255, 255, 0.14)");
      g.beginPath();
      g.roundRect(bx, y, bw, ext_bar_h, 4.0);
      g.fill();
      const double prog = std::clamp(s.extraction_progress, 0.0, 1.0);
      if (prog > 0.0) {
        g.fillStyle("rgba(16, 185, 129, 0.96)");
        g.beginPath();
        g.roundRect(bx, y, std::max(3.0, bw * prog), ext_bar_h, 4.0);
        g.fill();
      }
      g.strokeStyle("rgba(52, 211, 153, 0.72)");
      g.lineWidth(1.0);
      g.beginPath();
      g.roundRect(bx, y, bw, ext_bar_h, 4.0);
      g.stroke();
    }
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

  g.font("700 11px ui-monospace, monospace");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillStyle("rgba(245, 214, 120, 0.96)");
  g.fillText(label, bx + bw * 0.5, std::max(14.0, by - 9.0));

  g.fillStyle("rgba(10, 16, 24, 0.78)");
  g.beginPath();
  g.roundRect(bx - 2.0, by - 2.0, bw + 4.0, bh + 4.0, 6.0);
  g.fill();

  g.fillStyle("rgba(255, 255, 255, 0.15)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.fill();

  if (prog > 0.0) {
    g.fillStyle("rgba(245, 200, 76, 0.96)");
    g.beginPath();
    g.roundRect(bx, by, std::max(3.0, bw * prog), bh, 4.0);
    g.fill();
  }

  g.strokeStyle("rgba(245, 200, 76, 0.70)");
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 4.0);
  g.stroke();
  g.textAlign("left");
}

void drawWeaponPanel(fs::Ctx2D& g, const CombatHudState& s, int w, int h) {
  const double pw = 244.0;
  const double ph = 70.0;
  const double px = std::max(8.0, static_cast<double>(w) - pw - 16.0);
  const double py = std::max(16.0, static_cast<double>(h) - ph - 16.0);

  g.fillStyle("rgba(10, 16, 24, 0.68)");
  g.beginPath();
  g.roundRect(px, py, pw, ph, 8.0);
  g.fill();

  g.strokeStyle("rgba(130, 185, 220, 0.35)");
  g.lineWidth(1.2);
  g.beginPath();
  g.roundRect(px, py, pw, ph, 8.0);
  g.stroke();

  // Weapon name.
  g.font("700 12px ui-monospace, monospace");
  g.textBaseline("middle");
  g.textAlign("left");
  g.fillStyle("rgba(226, 240, 252, 0.95)");
  g.fillText(s.weapon_name, px + 12.0, py + 16.0);

  // Fire mode badge.
  const std::string mode_text = fireModeLabel(s.fire_mode);
  const double badge_w = 52.0;
  const double badge_h = 18.0;
  const double badge_x = px + pw - badge_w - 12.0;
  const double badge_y = py + 7.0;
  g.fillStyle("rgba(64, 160, 255, 0.26)");
  g.beginPath();
  g.roundRect(badge_x, badge_y, badge_w, badge_h, 4.0);
  g.fill();
  g.strokeStyle("rgba(96, 196, 255, 0.85)");
  g.lineWidth(1.0);
  g.beginPath();
  g.roundRect(badge_x, badge_y, badge_w, badge_h, 4.0);
  g.stroke();
  g.font("700 10px ui-monospace, monospace");
  g.textAlign("center");
  g.fillStyle("rgba(176, 228, 255, 0.98)");
  g.fillText(mode_text, badge_x + badge_w * 0.5, badge_y + badge_h * 0.5 + 0.5);

  // Magazine ammo count with optional +1 chamber indicator.
  const bool low_ammo = (s.ammo_in_mag <= 5);
  const bool empty_ammo = (s.ammo_in_mag == 0 && !s.round_in_chamber);
  const int ammo_r = empty_ammo ? 245 : (low_ammo ? 255 : 250);
  const int ammo_g = empty_ammo ? 62 : (low_ammo ? 196 : 252);
  const int ammo_b = empty_ammo ? 70 : (low_ammo ? 64 : 255);

  std::string mag_text = std::to_string(s.ammo_in_mag);
  if (s.round_in_chamber) {
    mag_text += "+1";
  }

  g.font("700 24px ui-monospace, monospace");
  g.textAlign("left");
  g.fillStyle(rgbaCss(ammo_r, ammo_g, ammo_b, 0.98));
  g.fillText(mag_text, px + 12.0, py + 38.0);

  const double mag_w = g.measureText(mag_text).width;
  const std::string reserve_text = "/ " + std::to_string(s.reserve_ammo);
  g.font("600 14px ui-monospace, monospace");
  g.fillStyle("rgba(176, 200, 220, 0.90)");
  g.fillText(reserve_text, px + 12.0 + mag_w + 10.0, py + 42.0);

  // Reload progress bar.
  if (isReloadingPhase(s.weapon_phase, s.reload_progress)) {
    const double progress = std::clamp(s.reload_progress, 0.0, 1.0);
    const double rx = px + 12.0;
    const double rw = pw - 24.0;
    const double ry = py + ph - 12.0;
    g.fillStyle("rgba(255, 255, 255, 0.14)");
    g.beginPath();
    g.roundRect(rx, ry, rw, 5.0, 2.5);
    g.fill();
    if (progress > 0.0) {
      g.fillStyle("rgba(64, 214, 250, 0.95)");
      g.beginPath();
      g.roundRect(rx, ry, std::max(2.0, rw * progress), 5.0, 2.5);
      g.fill();
    }
  }
  g.textAlign("left");
}

void drawTelemetryBar(fs::Ctx2D& g, const CombatHudState& s) {
  const std::string mode_text = s.is_networked_udp ? "MODE: UDP LIVE" : "MODE: LOOPBACK";
  const std::string rtt_text =
      "RTT: " + std::to_string(static_cast<long long>(std::lround(s.rtt_ms))) + " ms";
  const std::string aoi_text = "AOI: " + std::to_string(s.aoi_entity_count);
  const std::string alife_text = "A-LIFE: " + std::to_string(s.alife_online_squads) +
                                " on / " + std::to_string(s.alife_offline_squads) + " off";
  const std::string full_text =
      mode_text + "  |  " + rtt_text + "  |  " + aoi_text + "  |  " + alife_text;

  g.font("600 12px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");
  const double tw = g.measureText(full_text).width;
  const double bx = 12.0;
  const double by = 12.0;
  const double bw = tw + 20.0;
  const double bh = 26.0;

  g.fillStyle("rgba(10, 16, 24, 0.66)");
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 6.0);
  g.fill();

  g.strokeStyle(s.is_networked_udp ? "rgba(72, 214, 162, 0.55)"
                                   : "rgba(130, 185, 220, 0.35)");
  g.lineWidth(1.1);
  g.beginPath();
  g.roundRect(bx, by, bw, bh, 6.0);
  g.stroke();

  g.fillStyle("rgba(224, 240, 252, 0.94)");
  g.fillText(full_text, bx + 10.0, by + bh * 0.5 + 0.5);
}

void drawKillFeed(fs::Ctx2D& g, const CombatHudState& s, int w) {
  if (s.kill_feed.empty()) {
    return;
  }

  const double row_h = 24.0;
  const double row_gap = 5.0;
  const double right_margin = 14.0;
  double y = 14.0;

  g.font("700 12px ui-monospace, monospace");
  g.textAlign("left");
  g.textBaseline("middle");

  // Render newest entry first at the top-right corner.
  for (auto it = s.kill_feed.rbegin(); it != s.kill_feed.rend(); ++it) {
    const KillFeedEntry& entry = *it;
    if (entry.lifetime_s <= 0.0 || entry.age_s >= entry.lifetime_s) {
      continue;
    }
    const double remaining = std::clamp(1.0 - (entry.age_s / entry.lifetime_s), 0.0, 1.0);
    const double alpha = std::clamp(remaining * 1.15, 0.0, 1.0);
    if (alpha <= 0.02) {
      continue;
    }

    const double tw = g.measureText(entry.text).width;
    const double bw = std::min(static_cast<double>(w) - 28.0, tw + 24.0);
    const double bx = std::max(8.0, static_cast<double>(w) - right_margin - bw);

    g.fillStyle(rgbaCss(10, 16, 24, 0.62 * alpha));
    g.beginPath();
    g.roundRect(bx, y, bw, row_h, 5.0);
    g.fill();

    g.fillStyle(entry.is_headshot ? rgbaCss(255, 38, 46, 0.96 * alpha)
                                  : rgbaCss(96, 178, 236, 0.85 * alpha));
    g.beginPath();
    g.roundRect(bx, y, 4.0, row_h, 2.0);
    g.fill();

    g.fillStyle(entry.is_headshot ? rgbaCss(255, 118, 122, alpha)
                                  : rgbaCss(236, 244, 252, alpha));
    g.fillText(entry.text, bx + 12.0, y + row_h * 0.5 + 0.5);

    y += row_h + row_gap;
  }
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

  drawCrosshair(g, state, width_, height_);
  drawHitMarker(g, state, width_, height_);
  drawDamageIndicators(g, state, width_, height_);
  drawObjectiveBar(g, state, width_);
  drawConsumableProgressBar(g, state, width_, height_);
  drawConsumablesStrip(g, state, height_);
  drawVitalsPanel(g, state, width_, height_);
  drawAttachmentBadge(g, state, width_, height_);
  drawWeaponPanel(g, state, width_, height_);
  drawTelemetryBar(g, state);
  drawKillFeed(g, state, width_);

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
