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
#if SH_HAS_PROGRESSIVE_ENGINE
  testCombatHudRendererPaintAndOverlay();
#else
  testCombatHudRendererFallback();
#endif
  std::printf("combat_hud_test passed\n");
  return 0;
}
