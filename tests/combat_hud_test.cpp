// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "render/combat_hud.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "platform/overlay.h"
#endif

namespace {

using namespace shooter::render;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testCombatHudStateTimersAndCap() {
  CombatHudState state;
  assert(state.hit_marker == HitMarkerKind::None);
  assert(nearlyEqual(state.hit_marker_timer_s, 0.0));
  assert(state.damage_indicators.empty());
  assert(state.kill_feed.empty());

  // Hit marker timer decay and expiry.
  state.triggerHitMarker(HitMarkerKind::Headshot, 0.20);
  assert(state.hit_marker == HitMarkerKind::Headshot);
  assert(nearlyEqual(state.hit_marker_timer_s, 0.20));

  state.step(0.05);
  assert(state.hit_marker == HitMarkerKind::Headshot);
  assert(nearlyEqual(state.hit_marker_timer_s, 0.15));

  state.step(0.20);
  assert(state.hit_marker == HitMarkerKind::None);
  assert(nearlyEqual(state.hit_marker_timer_s, 0.0));

  // Explicit None clears any active hit marker immediately.
  state.triggerHitMarker(HitMarkerKind::Kill, 0.30);
  assert(state.hit_marker == HitMarkerKind::Kill);
  state.triggerHitMarker(HitMarkerKind::None);
  assert(state.hit_marker == HitMarkerKind::None);
  assert(nearlyEqual(state.hit_marker_timer_s, 0.0));

  // Damage direction indicators accumulate and expire after lifetime.
  state.addDamageDirection(0.0, 1.0);
  state.addDamageDirection(1.5708, 0.6);
  state.addDamageDirection(-1.5708, 0.4);
  assert(state.damage_indicators.size() == 3u);

  state.step(0.50);
  assert(state.damage_indicators.size() == 3u);
  assert(nearlyEqual(state.damage_indicators[0].age_s, 0.50));
  assert(nearlyEqual(state.damage_indicators[1].age_s, 0.50));

  state.step(0.70);
  assert(state.damage_indicators.empty());

  // Zero/negative intensity directions are ignored.
  state.addDamageDirection(0.5, 0.0);
  assert(state.damage_indicators.empty());

  // Kill feed caps at 5 entries and prunes the oldest.
  state.pushKillFeed("KILL_1");
  state.pushKillFeed("KILL_2", false);
  state.pushKillFeed("KILL_3", true);
  state.pushKillFeed("KILL_4");
  state.pushKillFeed("KILL_5");
  state.pushKillFeed("KILL_6");
  state.pushKillFeed("KILL_7", true);
  assert(state.kill_feed.size() == 5u);
  assert(state.kill_feed.front().text == "KILL_3");
  assert(state.kill_feed.front().is_headshot);
  assert(state.kill_feed.back().text == "KILL_7");
  assert(state.kill_feed.back().is_headshot);
  assert(nearlyEqual(state.kill_feed.back().age_s, 0.0));

  // Kill feed entries age and expire after lifetime.
  state.step(2.0);
  assert(state.kill_feed.size() == 5u);
  assert(nearlyEqual(state.kill_feed.back().age_s, 2.0));

  state.step(4.5);
  assert(state.kill_feed.empty());

  std::printf("[PASS] CombatHudState timers, damage indicators, and kill feed cap\n");
}

void testStep18WildlifeHudReserveAndPaint() {
  // A default state must reserve exactly zero Step-18 vertical space so every
  // pre-Step-18 layout stays pixel-identical.
  CombatHudState idle{};
  assert(!idle.wildlife_hud_active);
  assert(nearlyEqual(idle.venom_intensity, 0.0));
  assert(nearlyEqual(idle.ghillie_buff_s, 0.0));
  assert(idle.wildlife_codex_rows.empty());
  assert(idle.wildlife_warning_banner.empty());
  assert(idle.hunting_prompt.empty());
  assert(nearlyEqual(wildlifeHudPillReserve(idle), 0.0));

  // Wildlife HUD on, no bag and no ghillie: base strip band only.
  CombatHudState active{};
  active.wildlife_hud_active = true;
  const double base_reserve = wildlifeHudPillReserve(active);
  assert(base_reserve > 0.0);
  // Flipping the flag on must be the only reason the band appears.
  CombatHudState active_no_bag = active;
  active_no_bag.hunting_trophies_carried = 0u;
  active_no_bag.ghillie_buff_s = 0.0;
  assert(wildlifeHudPillReserve(active_no_bag) == base_reserve);

  // The hunting bag and the ghillie badge each own one extra hunter row, so the
  // contract cluster below always slides clear instead of overlapping them.
  CombatHudState bagged = active;
  bagged.hunting_trophies_carried = 3u;
  const double bagged_reserve = wildlifeHudPillReserve(bagged);
  assert(bagged_reserve > base_reserve);

  CombatHudState ghillie = active;
  ghillie.ghillie_buff_s = 32.0;
  const double ghillie_reserve = wildlifeHudPillReserve(ghillie);
  assert(ghillie_reserve > base_reserve);

  // Both live summaries stack two rows, and the band is the exact sum of them.
  CombatHudState both = bagged;
  both.ghillie_buff_s = 32.0;
  const double both_reserve = wildlifeHudPillReserve(both);
  assert(both_reserve > bagged_reserve);
  assert(both_reserve > ghillie_reserve);
  assert(nearlyEqual(both_reserve - base_reserve,
                     (bagged_reserve - base_reserve) * 2.0, 1e-9));

  // Step-18 radar blips extend the enum without disturbing the legacy ordinals.
  assert(static_cast<std::uint8_t>(RadarBlipKind::Loot) == 4);
  assert(static_cast<std::uint8_t>(RadarBlipKind::Ping) == 5);
  assert(static_cast<std::uint8_t>(RadarBlipKind::Wildlife) == 6);
  assert(static_cast<std::uint8_t>(RadarBlipKind::Carcass) == 7);

  std::printf("[PASS] Step-18 wildlife reserves and radar blip ordinals\n");
}

#if SH_HAS_PROGRESSIVE_ENGINE

std::uint64_t sumAlphaInBox(const std::vector<std::uint8_t>& rgba, int w, int h,
                            int x0, int y0, int x1, int y1) {
  assert(rgba.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
  const int cx0 = std::max(0, x0);
  const int cy0 = std::max(0, y0);
  const int cx1 = std::min(w, x1);
  const int cy1 = std::min(h, y1);
  std::uint64_t sum = 0u;
  for (int y = cy0; y < cy1; ++y) {
    for (int x = cx0; x < cx1; ++x) {
      const std::size_t idx =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4u;
      sum += rgba[idx + 3u];
    }
  }
  return sum;
}

std::uint64_t sumRedInBox(const std::vector<std::uint8_t>& rgba, int w, int h,
                          int x0, int y0, int x1, int y1) {
  assert(rgba.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);
  const int cx0 = std::max(0, x0);
  const int cy0 = std::max(0, y0);
  const int cx1 = std::min(w, x1);
  const int cy1 = std::min(h, y1);
  std::uint64_t sum = 0u;
  for (int y = cy0; y < cy1; ++y) {
    for (int x = cx0; x < cx1; ++x) {
      const std::size_t idx =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4u;
      sum += rgba[idx + 0u];
    }
  }
  return sum;
}

void testCombatHudRendererPaintAndOverlay() {
  CombatHudRenderer renderer;
  renderer.init(640, 360);
  assert(renderer.width() == 640);
  assert(renderer.height() == 360);
  assert(renderer.rgbaPixels().size() == static_cast<std::size_t>(640 * 360 * 4));

  CombatHudState baseline{};
  baseline.is_networked_udp = true;
  baseline.rtt_ms = 24.0;
  baseline.aoi_entity_count = 7u;
  baseline.alife_online_squads = 2u;
  baseline.alife_offline_squads = 3u;
  baseline.ads_alpha = 0.0;
  baseline.effective_spread_rad = 0.015;

  renderer.paint(baseline);
  const std::uint64_t baseline_version = renderer.version();
  const auto& base_pixels = renderer.rgbaPixels();
  assert(base_pixels.size() == static_cast<std::size_t>(640 * 360 * 4));

  // Non-zero drawn pixels around crosshair and each HUD panel.
  const int cx = 320;
  const int cy = 180;
  const std::uint64_t crosshair_alpha = sumAlphaInBox(base_pixels, 640, 360, cx - 30, cy - 30, cx + 30, cy + 30);
  const std::uint64_t vitals_alpha = sumAlphaInBox(base_pixels, 640, 360, 16, 274, 244, 344);
  const std::uint64_t weapon_alpha = sumAlphaInBox(base_pixels, 640, 360, 380, 274, 624, 344);
  const std::uint64_t telemetry_alpha = sumAlphaInBox(base_pixels, 640, 360, 12, 12, 360, 40);
  assert(crosshair_alpha > 0u);
  assert(vitals_alpha > 0u);
  assert(weapon_alpha > 0u);
  assert(telemetry_alpha > 0u);

  const std::uint64_t baseline_center_red =
      sumRedInBox(base_pixels, 640, 360, cx - 80, cy - 80, cx + 80, cy + 80);

  // Trigger Headshot hit marker, front damage indicator, and kill feed entry.
  baseline.triggerHitMarker(HitMarkerKind::Headshot, 0.22);
  baseline.addDamageDirection(0.0, 1.0);
  baseline.pushKillFeed("YOU > VANGUARD [HEADSHOT]", true);

  renderer.paint(baseline);
  assert(renderer.version() > baseline_version);
  const auto& hit_pixels = renderer.rgbaPixels();
  assert(hit_pixels.size() == static_cast<std::size_t>(640 * 360 * 4));

  const std::uint64_t hit_center_red =
      sumRedInBox(hit_pixels, 640, 360, cx - 80, cy - 80, cx + 80, cy + 80);
  assert(hit_center_red > baseline_center_red);

  // Verify top-right kill feed rendered pixels.
  const std::uint64_t kill_feed_alpha = sumAlphaInBox(hit_pixels, 640, 360, 360, 10, 632, 50);
  assert(kill_feed_alpha > 0u);

  // Verify overlayImage matches backing buffer, dimensions, and version.
  const fs::OverlayImage img = renderer.overlayImage();
  assert(img.rgba == renderer.rgbaPixels().data());
  assert(img.width == 640);
  assert(img.height == 360);
  assert(img.version == renderer.version());

  // Verify SDL overlay hook installation and removal.
  renderer.installSdlOverlay();
  const fs::OverlayImage hooked = fs::sdlOverlay();
  assert(hooked.rgba == img.rgba);
  assert(hooked.width == img.width);
  assert(hooked.height == img.height);
  assert(hooked.version == img.version);
  renderer.uninstallSdlOverlay();
  assert(fs::sdlOverlay().rgba == nullptr);

  // Verify resize reallocates the backing pixel buffer.
  renderer.resize(800, 450);
  assert(renderer.width() == 800);
  assert(renderer.height() == 450);
  assert(renderer.rgbaPixels().size() == static_cast<std::size_t>(800 * 450 * 4));

  std::printf("[PASS] CombatHudRenderer paint, hit marker red delta, overlay hook, and resize\n");
}

/**
 * Step 18: a fully-populated hunting HUD must paint clean, non-zero RGBA over the
 * wildlife strip, the venom vignette, the warning banner, the hunting prompt, the
 * dual-section codex, and the two new radar blip kinds.
 */
void testStep18WildlifeHudPaint() {
  CombatHudRenderer renderer;
  renderer.init(640, 360);

  CombatHudState state{};
  state.wildlife_hud_active = true;
  state.wind_relative_angle_rad = 2.356194490192345;
  state.wind_speed_mps = 3.6;
  state.wind_compass_label = "NE 3.6m/s";
  state.wind_favorable_upwind = true;
  state.alive_wildlife_count = 5u;
  state.harvestable_carcass_count = 2u;
  state.hunting_bag_weight_kg = 12.5;
  state.hunting_bag_value_credits = 480u;
  state.hunting_trophies_carried = 3u;
  state.venom_intensity = 0.65;
  state.ghillie_buff_s = 32.0;
  state.hunting_prompt = "[E] FIELD DRESS ROE DEER (PRISTINE)";
  state.wildlife_warning_banner = "[! BEAR THREAT DISPLAY ! BACK OFF]";
  state.heading_deg = 45.0;

  // Both the anomalous-mob lane and the natural-wildlife lane carry entries.
  for (int i = 0; i < 7; ++i) {
    HudBestiaryRow row{};
    row.name = "MOB ARCHETYPE " + std::to_string(i + 1);
    row.ability_summary = "PHASE SHIFT";
    row.weakpoint_hint = "OCCIPITAL PLATE";
    row.counterplay_hint = "BREAK LINE OF SIGHT";
    row.trophy_name = "GLAND";
    row.trophy_credits = 240u;
    row.kills = static_cast<std::uint32_t>(i);
    row.trophy_count = static_cast<std::uint16_t>(i);
    row.discovered = true;
    row.scanned = (i % 2 == 0);
    state.bestiary_rows.push_back(row);
  }
  for (int i = 0; i < 8; ++i) {
    HudBestiaryRow row{};
    row.name = "FOREST SPECIES " + std::to_string(i + 1);
    row.ability_summary = "FLEES UPWIND";
    row.weakpoint_hint = "NECK";
    row.counterplay_hint = "STALK DOWNWIND";
    row.trophy_name = "PELT";
    row.trophy_credits = 120u;
    row.kills = static_cast<std::uint32_t>(i);
    row.trophy_count = static_cast<std::uint16_t>(i);
    row.discovered = true;
    row.scanned = (i % 3 == 0);
    state.wildlife_codex_rows.push_back(row);
  }

  // Radar carries one wildlife diamond and one carcass cross.
  HudRadarBlip wildlife_blip{};
  wildlife_blip.rel_right_m = 18.0;
  wildlife_blip.rel_forward_m = 24.0;
  wildlife_blip.kind = RadarBlipKind::Wildlife;
  wildlife_blip.tag = "ROE DEER";
  state.radar_blips.push_back(wildlife_blip);

  HudRadarBlip carcass_blip{};
  carcass_blip.rel_right_m = -12.0;
  carcass_blip.rel_forward_m = 30.0;
  carcass_blip.kind = RadarBlipKind::Carcass;
  carcass_blip.tag = "CARCASS";
  state.radar_blips.push_back(carcass_blip);

  renderer.paint(state);
  const auto& pixels = renderer.rgbaPixels();
  assert(pixels.size() == static_cast<std::size_t>(640 * 360 * 4));

  // Whole frame is non-empty.
  const std::uint64_t frame_alpha = sumAlphaInBox(pixels, 640, 360, 0, 0, 640, 360);
  assert(frame_alpha > 0u);

  // Right column: the wildlife strip docks at y = 184 (no biome pill active) and
  // grows to 58 + 2 * 14 = 86 px tall with both hunter rows live.
  const std::uint64_t strip_alpha =
      sumAlphaInBox(pixels, 640, 360, 456, 184, 626, 272);
  assert(strip_alpha > 0u);
  const std::uint64_t bag_chip_alpha =
      sumAlphaInBox(pixels, 640, 360, 456, 240, 626, 272);
  assert(bag_chip_alpha > 0u);

  // Venom vignette greens the frame edges well outside the HUD panels.
  assert(sumAlphaInBox(pixels, 640, 360, 0, 340, 60, 360) > 0u);
  assert(sumAlphaInBox(pixels, 640, 360, 580, 340, 640, 360) > 0u);

  // Top-center wildlife threat banner.
  const std::uint64_t banner_alpha =
      sumAlphaInBox(pixels, 640, 360, 120, 66, 520, 104);
  assert(banner_alpha > 0u);

  // Left-column venom chip docked just above the vitals panel: y = 360 - 130 = 230.
  const std::uint64_t venom_chip_alpha =
      sumAlphaInBox(pixels, 640, 360, 16, 228, 320, 254);
  assert(venom_chip_alpha > 0u);

  // Lower-center hunting prompt chip at y = max(84, 180 + 66) = 246.
  const std::uint64_t prompt_alpha =
      sumAlphaInBox(pixels, 640, 360, 130, 244, 510, 274);
  assert(prompt_alpha > 0u);

  // Radar well contains the two Step-18 blips.
  const std::uint64_t radar_alpha =
      sumAlphaInBox(pixels, 640, 360, 484, 12, 624, 152);
  assert(radar_alpha > 0u);

  // Every channel carries real colour, not just alpha.
  std::uint64_t colour_sum = 0u;
  for (std::size_t i = 0; i + 3u < pixels.size(); i += 4u) {
    colour_sum += pixels[i] + pixels[i + 1u] + pixels[i + 2u];
  }
  assert(colour_sum > 0u);

  std::printf("[PASS] Step-18 wildlife strip, venom vignette, banner, prompt, codex, radar\n");
}

/**
 * Step 18: the Bestiary tab must render both codex sections side by side without
 * clipping, and never regress the single-section layout when the wildlife lane is
 * empty.
 */
void testStep18BestiaryTwoSectionLayout() {
  CombatHudRenderer renderer;
  renderer.init(1280, 720);

  CombatHudState state{};
  state.inventory_open = true;
  state.inventory_tab = 7;

  for (int i = 0; i < 7; ++i) {
    HudBestiaryRow row{};
    row.name = "MOB " + std::to_string(i + 1);
    row.ability_summary = "TELEGRAPHS A CHARGED SLAM";
    row.weakpoint_hint = "EXPOSED CORE";
    row.counterplay_hint = "STRAFE ON THE WIND-UP";
    row.trophy_name = "PLATE";
    row.trophy_credits = 260u;
    row.kills = static_cast<std::uint32_t>(4 + i);
    row.discovered = true;
    row.scanned = true;
    state.bestiary_rows.push_back(row);
  }

  // Legacy path: no wildlife rows, so the Step-16 single-section codex paints.
  renderer.paint(state);
  const auto legacy_pixels = renderer.rgbaPixels();
  const std::uint64_t legacy_alpha =
      sumAlphaInBox(legacy_pixels, 1280, 720, 160, 160, 1120, 560);
  assert(legacy_alpha > 0u);

  // Step-18 path: the wildlife lane appends eight more species.
  for (int i = 0; i < 8; ++i) {
    HudBestiaryRow row{};
    row.name = "SPECIES " + std::to_string(i + 1);
    row.ability_summary = "BOLTS AT THE FIRST SOUND";
    row.weakpoint_hint = "LOWER NECK";
    row.counterplay_hint = "APPROACH DOWNWIND + CROUCH";
    row.trophy_name = "PELT";
    row.trophy_credits = 140u;
    row.kills = static_cast<std::uint32_t>(2 + i);
    row.trophy_count = static_cast<std::uint16_t>(1 + i);
    row.discovered = true;
    row.scanned = (i % 2 == 0);
    state.wildlife_codex_rows.push_back(row);
  }

  renderer.paint(state);
  const auto& pixels = renderer.rgbaPixels();
  assert(pixels.size() == static_cast<std::size_t>(1280 * 720 * 4));

  const std::uint64_t dual_alpha =
      sumAlphaInBox(pixels, 1280, 720, 160, 160, 1120, 560);
  assert(dual_alpha > 0u);

  // The dual layout restructures the whole band, so the painted coverage must
  // actually differ from the single-section Step-16 codex.
  std::uint64_t diff_bytes = 0u;
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    if (pixels[i] != legacy_pixels[i]) {
      ++diff_bytes;
    }
  }
  assert(diff_bytes > 0u);

  // Left lane (mob section) and right lane (wildlife section) both draw pixels.
  const std::uint64_t left_lane =
      sumAlphaInBox(pixels, 1280, 720, 170, 200, 620, 540);
  const std::uint64_t right_lane =
      sumAlphaInBox(pixels, 1280, 720, 660, 200, 1110, 540);
  assert(left_lane > 0u);
  assert(right_lane > 0u);

  // Footer hint advertises the hunting loop on the codex tab.
  const std::uint64_t footer_alpha =
      sumAlphaInBox(pixels, 1280, 720, 200, 618, 1080, 660);
  assert(footer_alpha > 0u);

  std::printf("[PASS] Step-18 dual-section bestiary codex layout\n");
}

#else

void testCombatHudRendererFallback() {
  CombatHudRenderer renderer;
  renderer.init(320, 180);
  assert(renderer.width() == 320);
  assert(renderer.height() == 180);
  assert(renderer.rgbaPixels().size() == static_cast<std::size_t>(320 * 180 * 4));

  CombatHudState state{};
  const std::uint64_t v0 = renderer.version();
  renderer.paint(state);
  assert(renderer.version() > v0);
  assert(renderer.rgbaPixels().size() == static_cast<std::size_t>(320 * 180 * 4));

  renderer.resize(640, 360);
  assert(renderer.width() == 640);
  assert(renderer.height() == 360);
  assert(renderer.rgbaPixels().size() == static_cast<std::size_t>(640 * 360 * 4));

  std::printf("[PASS] CombatHudRenderer fallback state and buffer\n");
}

#endif

}  // namespace

int main() {
  testCombatHudStateTimersAndCap();
  testStep18WildlifeHudReserveAndPaint();
#if SH_HAS_PROGRESSIVE_ENGINE
  testCombatHudRendererPaintAndOverlay();
  testStep18WildlifeHudPaint();
  testStep18BestiaryTwoSectionLayout();
#else
  testCombatHudRendererFallback();
#endif
  std::printf("combat_hud_test passed\n");
  return 0;
}
