// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/security_and_events.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace shooter::gameplay {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kCameraHitRadiusM = 0.68;
constexpr double kTurretHitRadiusM = 0.78;
// The pan/tilt head (housing + lens) hangs this far below the ceiling bracket,
// which is where the player actually aims when shooting a camera.
constexpr double kCameraHousingOffsetYM = 0.28;
// Default cameras and turrets are kept clear of a 15 m bubble around the spawn
// point; the extra 0.6 m keeps the hardware meshes fully outside that bubble.
constexpr double kSpawnBubbleClearanceM = 15.6;
constexpr double kTurretPivotOffsetYM = 0.72;
constexpr double kTurretMuzzleOffsetYM = 1.05;
constexpr double kPlayerEyeOffsetYM = 1.45;
constexpr double kTurretAimOffsetYM = 1.25;

constexpr double kCameraAlertRisePerS = 1.15;
constexpr double kCameraAlertDecayPerS = 0.45;
constexpr double kCameraAlertClearThreshold = 0.25;
constexpr double kCameraRadioCooldownS = 6.0;
constexpr double kCameraMinVisibilityScale = 0.35;
constexpr double kCameraMaxVisibilityScale = 1.35;
constexpr double kCameraMountHeightAboveGroundM = 2.85;
constexpr double kCameraMountHeightAboveMidM = 2.55;
constexpr double kCameraMountHeightAboveUpperM = 2.20;
constexpr double kCameraFloorProbeDropM = 1.5;

constexpr double kTurretFloorProbeLiftM = 0.5;
constexpr double kTurretYawSlewRadS = 4.2;
constexpr double kTurretPitchSlewRadS = 2.8;
constexpr double kTurretMaxPitchRad = 0.75;
constexpr double kTurretIdleSweepRadS = 0.32;
constexpr double kTurretIdlePitchRad = -0.08;

constexpr double kAirdropInitialSmokeS = 120.0;
constexpr std::uint32_t kAirdropDefaultCredits = 850;
constexpr std::uint16_t kAirdropDefaultKeycard = 101;
constexpr std::uint16_t kAirdropDefaultWeapon = 7;

constexpr std::size_t kMaxAlertedBots = 3;

constexpr float kBossHeavyHp = 260.0f;
constexpr float kBossHeavyArmor = 120.0f;
constexpr float kEscortEliteHp = 140.0f;
constexpr float kEscortEliteArmor = 80.0f;
constexpr std::uint8_t kHostileTeamId = 1;

[[nodiscard]] double normalizeAngleRad(double angle_rad) noexcept {
  if (!std::isfinite(angle_rad)) {
    return 0.0;
  }
  double wrapped = std::fmod(angle_rad + kPi, kTwoPi);
  if (wrapped < 0.0) {
    wrapped += kTwoPi;
  }
  return wrapped - kPi;
}

[[nodiscard]] bool intersectRaySphere(const Vec3& origin,
                                      const Vec3& unit_dir,
                                      const Vec3& center,
                                      double radius,
                                      double max_t,
                                      double& out_t) noexcept {
  if (radius <= 0.0 || max_t < 0.0) {
    return false;
  }
  const Vec3 oc = origin - center;
  const double b = dot(oc, unit_dir);
  const double c = dot(oc, oc) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) {
    return false;
  }
  const double sqrt_disc = std::sqrt(disc);
  double t = -b - sqrt_disc;
  if (t < 0.0) {
    t = -b + sqrt_disc;
  }
  if (t < 0.0 || t > max_t) {
    return false;
  }
  out_t = t;
  return true;
}

[[nodiscard]] bool hasClearLineOfSight(const spatial::Bvh3D& bvh,
                                       const Vec3& from,
                                       const Vec3& to) noexcept {
  if (bvh.empty()) {
    return true;
  }
  const Vec3 delta = to - from;
  const double dist = length(delta);
  if (dist <= 1e-4) {
    return true;
  }
  const Vec3 dir = delta * (1.0 / dist);
  RayQuery rq{};
  rq.origin = from;
  rq.dir = dir;
  rq.t_min = 0.05;
  rq.t_max = std::max(0.05, dist - 0.05);
  rq.layer_mask = CollisionLayer::kWorldStatic | CollisionLayer::kDrivable;
  rq.backface_cull = false;
  return !bvh.anyHit(rq);
}

void overrideSquadMemberStats(net::AuthoritativeCellWorld* world,
                              EntityId entity_id,
                              float hp,
                              float armor,
                              std::uint8_t team_id) {
  if (world == nullptr) {
    return;
  }
  for (auto& slot : world->playersMut()) {
    if (slot.character.entity_id == entity_id) {
      slot.character.health = hp;
      slot.character.armor = armor;
      slot.character.alive = true;
      slot.character.team_id = team_id;
      break;
    }
  }
}

void redirectNearestHostileBots(net::AuthoritativeCellWorld* world,
                                const Vec3& target_pos) {
  if (world == nullptr) {
    return;
  }
  auto& players = world->playersMut();
  std::vector<std::pair<double, std::size_t>> candidates;
  for (std::size_t i = 0; i < players.size(); ++i) {
    const auto& slot = players[i];
    if (!slot.is_bot || !slot.character.alive ||
        slot.character.team_id == 0) {
      continue;
    }
    candidates.emplace_back(distance(slot.character.position, target_pos), i);
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  const std::size_t limit = std::min(candidates.size(), kMaxAlertedBots);
  for (std::size_t k = 0; k < limit; ++k) {
    auto& slot = players[candidates[k].second];
    slot.bot_patrol_a = slot.character.position;
    slot.bot_patrol_b = target_pos;
    slot.bot_heading_to_b = true;
  }
}

[[nodiscard]] bool isAirdropInRange(const AirdropSupplyEvent& airdrop,
                                    const Vec3& player_pos,
                                    double max_dist_m) noexcept {
  const double limit_m = std::max(0.0, max_dist_m);
  const double dist_3d = distance(player_pos, airdrop.position);
  const double dist_xz =
      std::hypot(player_pos.x - airdrop.position.x,
                 player_pos.z - airdrop.position.z);
  return std::min(dist_3d, dist_xz) <= limit_m;
}

/**
 * Pushes `pos` radially (XZ) outward until it clears `min_horizontal_m` from
 * `origin`. Default security hardware must never sit on the spawn camp.
 */
[[nodiscard]] Vec3 clampOutsideSpawnBubble(const Vec3& pos,
                                          const Vec3& origin,
                                          double min_horizontal_m,
                                          double fallback_angle_rad) noexcept {
  const double dx = pos.x - origin.x;
  const double dz = pos.z - origin.z;
  const double horiz = std::hypot(dx, dz);
  if (horiz >= min_horizontal_m) {
    return pos;
  }
  double dir_x = 0.0;
  double dir_z = 0.0;
  if (horiz > 1e-4) {
    dir_x = dx / horiz;
    dir_z = dz / horiz;
  } else {
    dir_x = std::cos(fallback_angle_rad);
    dir_z = std::sin(fallback_angle_rad);
  }
  return {origin.x + dir_x * min_horizontal_m, pos.y, origin.z + dir_z * min_horizontal_m};
}

/**
 * Yaw that faces radially away from `origin`, so a freshly spawned camera or
 * turret never watches (and never aims into) the spawn Safe Zone.
 */
[[nodiscard]] double outwardYawRad(const Vec3& pos,
                                   const Vec3& origin,
                                   double fallback_yaw_rad) noexcept {
  const double dx = pos.x - origin.x;
  const double dz = pos.z - origin.z;
  if (std::hypot(dx, dz) <= 1e-4) {
    return fallback_yaw_rad;
  }
  return std::atan2(-dx, -dz);
}

}  // namespace

void SecurityAndEventsSystem::clear() {
  next_cam_id_ = 1;
  next_turret_id_ = 1;
  next_event_id_ = 1;
  default_airdrop_pad_ = Vec3{0.0, 0.0, -18.0};
  cameras_.clear();
  turrets_.clear();
  airdrop_ = AirdropSupplyEvent{};
  boss_ = BossPatrolEvent{};
}

void SecurityAndEventsSystem::spawnDefaultSecurity(
    const Vec3& spawn_pos,
    const std::vector<double>& floor_ys,
    const Vec3& rooftop_pos) {
  cameras_.clear();
  turrets_.clear();
  next_cam_id_ = 1;
  next_turret_id_ = 1;
  default_airdrop_pad_ = rooftop_pos;

  const double ground_y = floor_ys.empty() ? spawn_pos.y : floor_ys.front();
  const double mid_y = (floor_ys.size() >= 2) ? floor_ys[1] : (ground_y + 3.85);
  const double upper_y = (floor_ys.size() >= 3) ? floor_ys.back() : mid_y;

  // Every fixture is clamped outside the 15 m spawn bubble and yawed radially
  // outward (plus a small lateral lead), so no default camera or turret ever
  // watches or aims into the spawn camp Safe Zone.
  constexpr double kCameraLateralLeadRad = 0.52;
  constexpr double kTurretLateralLeadRad = 0.62;

  auto placeCamera = [&](SecurityCamera& cam,
                         const Vec3& desired,
                         double lateral_lead_rad,
                         double pitch_down_rad) {
    cam.mount_pos = clampOutsideSpawnBubble(desired, spawn_pos,
                                            kSpawnBubbleClearanceM,
                                            cam.base_yaw_rad);
    cam.base_yaw_rad =
        outwardYawRad(cam.mount_pos, spawn_pos, cam.base_yaw_rad) + lateral_lead_rad;
    cam.current_yaw_rad = cam.base_yaw_rad;
    cam.pitch_down_rad = pitch_down_rad;
    addCamera(cam);
  };

  auto placeTurret = [&](AutoTurret& turret,
                         const Vec3& desired,
                         double lateral_lead_rad) {
    turret.base_pos = clampOutsideSpawnBubble(desired, spawn_pos,
                                              kSpawnBubbleClearanceM,
                                              turret.yaw_rad);
    turret.yaw_rad = normalizeAngleRad(
        outwardYawRad(turret.base_pos, spawn_pos, turret.yaw_rad) + lateral_lead_rad);
    turret.team_id = kHostileTeamId;
    addTurret(turret);
  };

  SecurityCamera lobby_cam{};
  lobby_cam.floor_index = 0;
  lobby_cam.label = "GROUND LOBBY CCTV";
  lobby_cam.base_yaw_rad = -0.15;
  placeCamera(lobby_cam,
              spawn_pos + Vec3{-12.5,
                               (ground_y - spawn_pos.y) + kCameraMountHeightAboveGroundM,
                               -13.5},
              -kCameraLateralLeadRad, -0.32);

  SecurityCamera mid_cam{};
  mid_cam.floor_index = 1;
  mid_cam.label = "MID DECK CORRIDOR CCTV";
  mid_cam.base_yaw_rad = 0.65;
  placeCamera(mid_cam,
              spawn_pos + Vec3{12.5,
                               (mid_y - spawn_pos.y) + kCameraMountHeightAboveMidM,
                               -10.5},
              kCameraLateralLeadRad, -0.34);

  SecurityCamera upper_cam{};
  upper_cam.floor_index = (floor_ys.size() >= 3) ? 2 : 1;
  upper_cam.label = "UPPER OVERLOOK CCTV";
  upper_cam.base_yaw_rad = 0.0;
  placeCamera(upper_cam,
              spawn_pos + Vec3{0.0,
                               (upper_y - spawn_pos.y) + kCameraMountHeightAboveUpperM,
                               -17.8},
              -kCameraLateralLeadRad, -0.28);

  AutoTurret mid_turret{};
  mid_turret.floor_index = 1;
  mid_turret.label = "MID DECK FLANK TURRET";
  mid_turret.yaw_rad = 0.55;
  mid_turret.pitch_rad = -0.08;
  placeTurret(mid_turret,
              spawn_pos + Vec3{-11.5, mid_y - spawn_pos.y, -11.5},
              kTurretLateralLeadRad);

  AutoTurret upper_turret{};
  upper_turret.floor_index = (floor_ys.size() >= 3) ? 2 : 1;
  upper_turret.label = "UPPER DECK CHOKE TURRET";
  upper_turret.yaw_rad = -0.35;
  upper_turret.pitch_rad = -0.08;
  placeTurret(upper_turret,
              spawn_pos + Vec3{6.5, upper_y - spawn_pos.y, -18.2},
              -kTurretLateralLeadRad);
}

std::uint32_t SecurityAndEventsSystem::addCamera(const SecurityCamera& cam) {
  SecurityCamera placed = cam;
  if (placed.camera_id == 0) {
    placed.camera_id = next_cam_id_++;
  } else if (placed.camera_id >= next_cam_id_) {
    next_cam_id_ = placed.camera_id + 1;
  }
  placed.current_yaw_rad =
      placed.base_yaw_rad + std::sin(placed.sweep_phase_rad) * placed.sweep_arc_rad;
  const std::uint32_t id = placed.camera_id;
  cameras_.push_back(std::move(placed));
  return id;
}

std::uint32_t SecurityAndEventsSystem::addTurret(const AutoTurret& turret) {
  AutoTurret placed = turret;
  if (placed.turret_id == 0) {
    placed.turret_id = next_turret_id_++;
  } else if (placed.turret_id >= next_turret_id_) {
    next_turret_id_ = placed.turret_id + 1;
  }
  const std::uint32_t id = placed.turret_id;
  turrets_.push_back(std::move(placed));
  return id;
}

bool SecurityAndEventsSystem::applyBulletHit(const Vec3& ray_origin,
                                             const Vec3& ray_dir,
                                             double max_t,
                                             double damage,
                                             std::string* out_log) {
  if (!std::isfinite(max_t) || max_t < 0.0 || !std::isfinite(damage)) {
    return false;
  }
  const Vec3 dir = normalized(ray_dir, {0.0, 0.0, 0.0});
  if (lengthSq(dir) <= 0.5) {
    return false;
  }

  bool hit_any = false;
  double closest_t = max_t;
  bool hit_camera = false;
  std::size_t closest_index = 0;

  for (std::size_t i = 0; i < cameras_.size(); ++i) {
    const SecurityCamera& cam = cameras_[i];
    if (cam.destroyed) {
      continue;
    }
    // Test both the ceiling bracket and the hanging pivot housing (housing + lens),
    // then keep whichever sphere the ray reaches first. Players aim at the visible
    // hanging body, while older tests aim at `mount_pos`; both must register.
    const Vec3 camera_spheres[2] = {
        cam.mount_pos,
        cam.mount_pos + Vec3{0.0, -kCameraHousingOffsetYM, 0.0},
    };
    double best_t = 0.0;
    bool camera_hit = false;
    for (const Vec3& sphere_center : camera_spheres) {
      double t = 0.0;
      if (intersectRaySphere(ray_origin, dir, sphere_center, kCameraHitRadiusM, max_t, t) &&
          (!camera_hit || t < best_t)) {
        camera_hit = true;
        best_t = t;
      }
    }
    if (camera_hit && (!hit_any || best_t < closest_t)) {
      hit_any = true;
      closest_t = best_t;
      hit_camera = true;
      closest_index = i;
    }
  }

  for (std::size_t i = 0; i < turrets_.size(); ++i) {
    const AutoTurret& turret = turrets_[i];
    if (turret.destroyed) {
      continue;
    }
    const Vec3 center = turret.base_pos + Vec3{0.0, kTurretPivotOffsetYM, 0.0};
    double t = 0.0;
    if (intersectRaySphere(ray_origin, dir, center, kTurretHitRadiusM, max_t, t) &&
        (!hit_any || t < closest_t)) {
      hit_any = true;
      closest_t = t;
      hit_camera = false;
      closest_index = i;
    }
  }

  if (!hit_any) {
    return false;
  }

  const double applied_damage = std::max(0.0, damage);
  if (hit_camera) {
    SecurityCamera& cam = cameras_[closest_index];
    cam.hp -= applied_damage;
    if (cam.hp <= 0.0) {
      cam.hp = 0.0;
      cam.destroyed = true;
      cam.alerted = false;
      cam.alert_level = 0.0;
      if (out_log != nullptr) {
        *out_log =
            "[SECURITY] CCTV CAM #" + std::to_string(cam.camera_id) + " DESTROYED";
      }
    }
    return true;
  }

  AutoTurret& turret = turrets_[closest_index];
  turret.hp -= applied_damage;
  if (turret.hp <= 0.0) {
    turret.hp = 0.0;
    turret.destroyed = true;
    turret.locked_on = false;
    if (out_log != nullptr) {
      *out_log =
          "[SECURITY] AUTO TURRET #" + std::to_string(turret.turret_id) + " DESTROYED";
    }
  }
  return true;
}

void SecurityAndEventsSystem::triggerAirdrop(const Vec3& drop_ground_pos,
                                             double drop_altitude_m) {
  airdrop_ = AirdropSupplyEvent{};
  airdrop_.drop_id = next_event_id_++;
  airdrop_.active = true;
  airdrop_.landed = false;
  airdrop_.looted = false;
  airdrop_.ground_y = drop_ground_pos.y;
  const double altitude_m =
      (std::isfinite(drop_altitude_m) && drop_altitude_m > 0.0) ? drop_altitude_m : 0.0;
  airdrop_.position = {drop_ground_pos.x, drop_ground_pos.y + altitude_m, drop_ground_pos.z};
  airdrop_.smoke_remaining_s = kAirdropInitialSmokeS;
  airdrop_.reward_credits = kAirdropDefaultCredits;
  airdrop_.reward_keycard_id = kAirdropDefaultKeycard;
  airdrop_.reward_weapon_id = kAirdropDefaultWeapon;
}

void SecurityAndEventsSystem::triggerBossPatrol(const Vec3& anchor_pos,
                                                net::AuthoritativeCellWorld* world) {
  boss_ = BossPatrolEvent{};
  boss_.event_id = next_event_id_++;
  boss_.active = true;
  boss_.defeated = false;
  boss_.anchor_pos = anchor_pos;
  boss_.squad_entity_ids.clear();

  if (world == nullptr) {
    return;
  }

  const Vec3 boss_a = anchor_pos;
  const Vec3 boss_b = anchor_pos + Vec3{3.5, 0.0, -3.5};
  const EntityId boss_id =
      world->spawnPatrolBot(boss_a, boss_b, 3.8, kHostileTeamId);
  overrideSquadMemberStats(world, boss_id, kBossHeavyHp, kBossHeavyArmor, kHostileTeamId);
  boss_.squad_entity_ids.push_back(boss_id);

  const Vec3 escort_offsets[2] = {{-2.4, 0.0, -1.5}, {2.4, 0.0, -1.5}};
  const Vec3 escort_legs[2] = {{-4.8, 0.0, -4.6}, {4.8, 0.0, -4.6}};
  for (int i = 0; i < 2; ++i) {
    const Vec3 a = anchor_pos + escort_offsets[i];
    const Vec3 b = anchor_pos + escort_legs[i];
    const EntityId escort_id =
        world->spawnPatrolBot(a, b, 4.4, kHostileTeamId);
    overrideSquadMemberStats(world, escort_id, kEscortEliteHp, kEscortEliteArmor,
                             kHostileTeamId);
    boss_.squad_entity_ids.push_back(escort_id);
  }
}

std::string SecurityAndEventsSystem::lootAirdropNearest(
    const Vec3& player_pos,
    InteractiveWorldSystem* iw,
    std::uint32_t* out_credits,
    std::uint16_t* out_weapon_id,
    double max_dist_m) {
  if (out_credits != nullptr) {
    *out_credits = 0;
  }
  if (out_weapon_id != nullptr) {
    *out_weapon_id = 0;
  }
  if (!airdrop_.active || !airdrop_.landed || airdrop_.looted ||
      !isAirdropInRange(airdrop_, player_pos, max_dist_m)) {
    return {};
  }

  airdrop_.looted = true;
  if (iw != nullptr) {
    iw->grantKeycard(airdrop_.reward_keycard_id);
  }
  if (out_credits != nullptr) {
    *out_credits = airdrop_.reward_credits;
  }
  if (out_weapon_id != nullptr) {
    *out_weapon_id = airdrop_.reward_weapon_id;
  }
  return "[AIRDROP] LOOTED +850 CR + KEYCARD #101 + RARE LAUNCHER";
}

std::string SecurityAndEventsSystem::nearestAirdropPrompt(
    const Vec3& player_pos,
    double max_dist_m) const {
  if (!airdrop_.active || !airdrop_.landed || airdrop_.looted ||
      !isAirdropInRange(airdrop_, player_pos, max_dist_m)) {
    return {};
  }
  return "[E] LOOT AIRDROP CRATE (KEYCARD #101 + 850 CR)";
}

SecurityEventTickOutput SecurityAndEventsSystem::step(
    double dt_s,
    const Vec3& player_pos,
    bool player_alive,
    bool player_in_safe_zone,
    double stealth_visibility_scale,
    const spatial::Bvh3D& bvh,
    const InteractiveWorldSystem& iw,
    net::AuthoritativeCellWorld* world) {
  SecurityEventTickOutput out{};
  const double dt =
      (std::isfinite(dt_s) && dt_s > 0.0) ? std::min(dt_s, 0.25) : 0.0;

  const double vis_scale =
      std::isfinite(stealth_visibility_scale)
          ? std::clamp(stealth_visibility_scale,
                       kCameraMinVisibilityScale,
                       kCameraMaxVisibilityScale)
          : 1.0;
  const Vec3 player_eye = player_pos + Vec3{0.0, kPlayerEyeOffsetYM, 0.0};

  // 1) Security cameras
  for (SecurityCamera& cam : cameras_) {
    cam.powered = iw.isFloorPowered(cam.mount_pos.y - kCameraFloorProbeDropM);
    if (cam.radio_cooldown_s > 0.0 && dt > 0.0) {
      cam.radio_cooldown_s = std::max(0.0, cam.radio_cooldown_s - dt);
    }
    if (cam.destroyed || !cam.powered) {
      cam.alert_level = 0.0;
      cam.alerted = false;
      continue;
    }

    cam.sweep_phase_rad += cam.sweep_speed_rad_s * dt;
    cam.current_yaw_rad =
        cam.base_yaw_rad + std::sin(cam.sweep_phase_rad) * cam.sweep_arc_rad;
    const Vec3 cam_dir = lookDirection(cam.current_yaw_rad, cam.pitch_down_rad);

    bool seen = false;
    if (player_alive && !player_in_safe_zone) {
      const Vec3 to_eye = player_eye - cam.mount_pos;
      const double dist_m = length(to_eye);
      const double eff_range_m = cam.detection_range_m * vis_scale;
      if (dist_m > 1e-4 && dist_m <= eff_range_m) {
        const Vec3 dir_to_eye = to_eye * (1.0 / dist_m);
        const double cos_angle = std::clamp(dot(cam_dir, dir_to_eye), -1.0, 1.0);
        const double angle_rad = std::acos(cos_angle);
        if (angle_rad <= cam.cone_half_angle_rad) {
          seen = hasClearLineOfSight(bvh, cam.mount_pos, player_eye);
        }
      }
    }

    if (seen) {
      cam.alert_level = std::min(1.0, cam.alert_level + dt * kCameraAlertRisePerS);
      if (cam.alert_level >= 1.0) {
        cam.alerted = true;
        cam.last_spotted_pos = player_pos;
        if (cam.radio_cooldown_s <= 0.0) {
          out.camera_alarm_triggered = true;
          out.alarm_pos = player_pos;
          cam.radio_cooldown_s = kCameraRadioCooldownS;
          out.log_messages.push_back(
              "[SECURITY ALARM] CCTV DETECTED HOSTILE - PATROLS ALERTED");
          redirectNearestHostileBots(world, player_pos);
        }
      }
    } else {
      cam.alert_level =
          std::max(0.0, cam.alert_level - dt * kCameraAlertDecayPerS);
      if (cam.alert_level < kCameraAlertClearThreshold) {
        cam.alerted = false;
      }
    }
  }

  // 2) Automated defense turrets
  for (AutoTurret& turret : turrets_) {
    turret.powered = iw.isFloorPowered(turret.base_pos.y + kTurretFloorProbeLiftM);
    if (turret.fire_cooldown_s > 0.0 && dt > 0.0) {
      turret.fire_cooldown_s = std::max(0.0, turret.fire_cooldown_s - dt);
    }
    if (turret.destroyed || !turret.powered) {
      turret.locked_on = false;
      continue;
    }

    const Vec3 muzzle = turret.base_pos + Vec3{0.0, kTurretMuzzleOffsetYM, 0.0};
    const Vec3 target_point = player_pos + Vec3{0.0, kTurretAimOffsetYM, 0.0};
    bool has_target = false;
    if (player_alive && !player_in_safe_zone) {
      const Vec3 to_target = target_point - muzzle;
      const double dist_m = length(to_target);
      if (dist_m > 1e-4 && dist_m <= turret.range_m) {
        has_target = hasClearLineOfSight(bvh, muzzle, target_point);
      }
    }

    if (has_target) {
      const Vec3 dir = normalized(target_point - muzzle, {0.0, 0.0, -1.0});
      const double horiz = std::hypot(dir.x, dir.z);
      const double desired_yaw = std::atan2(-dir.x, -dir.z);
      const double desired_pitch = std::atan2(dir.y, std::max(horiz, 1e-6));

      const double yaw_step = kTurretYawSlewRadS * dt;
      const double delta_yaw = normalizeAngleRad(desired_yaw - turret.yaw_rad);
      turret.yaw_rad = normalizeAngleRad(
          turret.yaw_rad + std::clamp(delta_yaw, -yaw_step, yaw_step));

      const double pitch_step = kTurretPitchSlewRadS * dt;
      const double delta_pitch = desired_pitch - turret.pitch_rad;
      turret.pitch_rad = std::clamp(
          turret.pitch_rad + std::clamp(delta_pitch, -pitch_step, pitch_step),
          -kTurretMaxPitchRad, kTurretMaxPitchRad);

      turret.locked_on = true;
      turret.aim_target_pos = target_point;
      if (turret.fire_cooldown_s <= 0.0) {
        turret.fire_cooldown_s = std::max(0.02, turret.fire_interval_s);
        out.turret_fired = true;
        out.turret_muzzle = muzzle;
        out.turret_target = turret.aim_target_pos;
        out.player_damage_taken += turret.damage_per_shot;
      }
    } else {
      turret.locked_on = false;
      if (dt > 0.0) {
        turret.yaw_rad =
            normalizeAngleRad(turret.yaw_rad + kTurretIdleSweepRadS * dt);
        const double blend = std::min(1.0, dt * 2.0);
        turret.pitch_rad += (kTurretIdlePitchRad - turret.pitch_rad) * blend;
      }
    }
  }

  // 3) Airdrop descent and smoke timer
  if (airdrop_.active && !airdrop_.landed) {
    airdrop_.position.y -= airdrop_.descent_speed_mps * dt;
    if (airdrop_.position.y <= airdrop_.ground_y) {
      airdrop_.position.y = airdrop_.ground_y;
      airdrop_.landed = true;
      out.airdrop_landed_now = true;
      out.log_messages.push_back(
          "[AIRDROP] SUPPLY CRATE LANDED - FOLLOW ORANGE SMOKE");
    }
  }
  if (airdrop_.active && airdrop_.landed && airdrop_.smoke_remaining_s > 0.0) {
    airdrop_.smoke_remaining_s =
        std::max(0.0, airdrop_.smoke_remaining_s - dt);
  }

  // 4) Elite boss patrol defeat detection
  if (boss_.active && !boss_.defeated && world != nullptr &&
      !boss_.squad_entity_ids.empty()) {
    bool any_alive = false;
    for (EntityId id : boss_.squad_entity_ids) {
      const auto* slot = world->findPlayer(id);
      if (slot != nullptr && slot->character.alive && slot->character.health > 0.0f) {
        any_alive = true;
        break;
      }
    }
    if (!any_alive) {
      boss_.defeated = true;
      out.boss_defeated_now = true;
      out.log_messages.push_back(
          "[BOSS DEFEATED] " + boss_.boss_callsign + " ELIMINATED (+" +
          std::to_string(boss_.bounty_credits) + " CR)");
    }
  }

  return out;
}

std::size_t SecurityAndEventsSystem::activeCameraCount() const noexcept {
  std::size_t count = 0;
  for (const SecurityCamera& cam : cameras_) {
    if (!cam.destroyed && cam.powered) {
      ++count;
    }
  }
  return count;
}

std::size_t SecurityAndEventsSystem::activeTurretCount() const noexcept {
  std::size_t count = 0;
  for (const AutoTurret& turret : turrets_) {
    if (!turret.destroyed && turret.powered) {
      ++count;
    }
  }
  return count;
}

}  // namespace shooter::gameplay
