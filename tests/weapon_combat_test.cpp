// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

#include "combat/ballistics_and_grenades.hpp"
#include "spatial/bvh3d.hpp"
#include "weapons/weapon_core.hpp"

namespace {

using namespace shooter;
using namespace shooter::weapons;
using namespace shooter::combat;
using namespace shooter::spatial;

bool nearlyEqual(double a, double b, double eps = 1e-6) {
  return std::abs(a - b) <= eps;
}

void testWeaponPresetsAndEquip() {
  const WeaponSpec& carbine = presetCarbine556();
  const WeaponSpec& pistol = presetPistol9mm();
  const WeaponSpec& dmr = presetDmr762();

  assert(carbine.weapon_id == 1);
  assert(carbine.mag_capacity == 30);
  assert(carbine.supports_chamber_round);
  assert(nearlyEqual(carbine.rpm, 720.0));
  assert(nearlyEqual(carbine.muzzle_velocity_mps, 880.0));
  assert((carbine.fire_modes_mask & (1u << 0)) != 0);
  assert((carbine.fire_modes_mask & (1u << 1)) != 0);
  assert((carbine.fire_modes_mask & (1u << 2)) != 0);

  assert(pistol.weapon_id == 2);
  assert(pistol.mag_capacity == 15);
  assert(nearlyEqual(pistol.rpm, 400.0));
  assert(nearlyEqual(pistol.muzzle_velocity_mps, 370.0));
  assert(pistol.fire_modes_mask == (1u << 0));

  assert(dmr.weapon_id == 3);
  assert(dmr.mag_capacity == 20);
  assert(nearlyEqual(dmr.rpm, 300.0));
  assert(nearlyEqual(dmr.muzzle_velocity_mps, 830.0));
  assert(dmr.fire_modes_mask == (1u << 0));

  assert(findWeaponPreset(1).weapon_id == 1);
  assert(findWeaponPreset(2).weapon_id == 2);
  assert(findWeaponPreset(3).weapon_id == 3);
  assert(findWeaponPreset(999).weapon_id == 1);

  // Initial carbine: 30+1, pistol: 15+1, DMR: 20+1.
  WeaponState cstate = makeInitialWeaponState(carbine, 120);
  assert(cstate.ammo_in_mag == 30);
  assert(cstate.round_in_chamber);
  assert(cstate.reserve_ammo == 120);

  WeaponState pstate = makeInitialWeaponState(pistol, 60);
  assert(pstate.ammo_in_mag == 15);
  assert(pstate.round_in_chamber);
  assert(pstate.fire_mode == FireMode::Semi);

  WeaponState dstate = makeInitialWeaponState(dmr, 40);
  assert(dstate.ammo_in_mag == 20);
  assert(dstate.round_in_chamber);
  assert(dstate.fire_mode == FireMode::Semi);

  // Equip lock: cannot fire during equipping phase.
  WeaponStepInput fire_input{};
  fire_input.fire_held = true;
  fire_input.rng_seed = 42;
  startEquipWeapon(cstate, carbine);
  assert(cstate.phase == WeaponPhase::Equipping);
  assert(nearlyEqual(cstate.phase_timer_s, carbine.equip_time_s));
  assert(cstate.burst_remaining == 0);

  const WeaponStepEvent lock_ev = stepWeapon(cstate, carbine, fire_input, 0.0, 0.0, kFixedDt);
  assert(!lock_ev.fired);
  assert(cstate.phase == WeaponPhase::Equipping);

  // Step through equip timer; once ready, held trigger fires (auto mode).
  bool equipped_fired = false;
  for (int i = 0; i < 40; ++i) {
    const WeaponStepEvent ev = stepWeapon(cstate, carbine, fire_input, 0.0, 0.0, kFixedDt);
    if (ev.fired) {
      equipped_fired = true;
      break;
    }
  }
  assert(equipped_fired);
}

void testFireModesAndCadence() {
  const WeaponSpec& carbine = presetCarbine556();
  const WeaponSpec& pistol = presetPistol9mm();

  // Auto cadence at 720 RPM over 1.0s -> ~12 shots.
  WeaponState state = makeInitialWeaponState(carbine, 120);
  assert(state.fire_mode == FireMode::Auto);
  int auto_shots = 0;
  WeaponStepInput in{};
  in.fire_held = true;
  in.rng_seed = 100;
  for (int tick = 0; tick < 60; ++tick) {
    const WeaponStepEvent ev = stepWeapon(state, carbine, in, 0.0, 0.0, kFixedDt);
    if (ev.fired) {
      ++auto_shots;
    }
  }
  assert(auto_shots == 12);
  assert(state.shot_counter == 12u);

  // Toggle Auto -> Semi -> Burst -> Auto.
  WeaponState mode_state = makeInitialWeaponState(carbine, 120);
  WeaponStepInput toggle_in{};
  toggle_in.toggle_fire_mode_pressed = true;
  WeaponStepEvent tev = stepWeapon(mode_state, carbine, toggle_in, 0.0, 0.0, kFixedDt);
  assert(tev.fire_mode_changed);
  assert(mode_state.fire_mode == FireMode::Semi);

  toggle_in.toggle_fire_mode_pressed = false;
  (void)stepWeapon(mode_state, carbine, toggle_in, 0.0, 0.0, kFixedDt);
  toggle_in.toggle_fire_mode_pressed = true;
  tev = stepWeapon(mode_state, carbine, toggle_in, 0.0, 0.0, kFixedDt);
  assert(tev.fire_mode_changed);
  assert(mode_state.fire_mode == FireMode::Burst);

  // Burst fires 3 rounds from a single trigger pull even while held.
  WeaponStepInput burst_in{};
  burst_in.fire_held = true;
  burst_in.rng_seed = 777;
  int burst_shots = 0;
  for (int tick = 0; tick < 40; ++tick) {
    const WeaponStepEvent ev = stepWeapon(mode_state, carbine, burst_in, 0.0, 0.0, kFixedDt);
    if (ev.fired) {
      ++burst_shots;
    }
  }
  assert(burst_shots == 3);
  assert(mode_state.burst_remaining == 0);

  // Semi-auto pistol fires once per pull and rejects fire mode toggle.
  WeaponState pstate = makeInitialWeaponState(pistol, 60);
  toggle_in.toggle_fire_mode_pressed = false;
  (void)stepWeapon(pstate, pistol, toggle_in, 0.0, 0.0, kFixedDt);
  toggle_in.toggle_fire_mode_pressed = true;
  tev = stepWeapon(pstate, pistol, toggle_in, 0.0, 0.0, kFixedDt);
  assert(!tev.fire_mode_changed);
  assert(pstate.fire_mode == FireMode::Semi);

  WeaponStepInput semi_in{};
  semi_in.fire_held = true;
  semi_in.rng_seed = 55;
  int semi_shots = 0;
  for (int tick = 0; tick < 30; ++tick) {
    const WeaponStepEvent ev = stepWeapon(pstate, pistol, semi_in, 0.0, 0.0, kFixedDt);
    if (ev.fired) {
      ++semi_shots;
    }
  }
  assert(semi_shots == 1);

  semi_in.fire_held = false;
  (void)stepWeapon(pstate, pistol, semi_in, 0.0, 0.0, kFixedDt);
  semi_in.fire_held = true;
  const WeaponStepEvent second_pull = stepWeapon(pstate, pistol, semi_in, 0.0, 0.0, kFixedDt);
  assert(second_pull.fired);
}

void testReloadAndDryFire() {
  const WeaponSpec& carbine = presetCarbine556();
  WeaponState state = makeInitialWeaponState(carbine, 120);

  // Fire one shot: consumes chamber, auto-feeds from mag -> 29 in mag + 1 chambered.
  WeaponStepInput in{};
  in.fire_held = true;
  in.rng_seed = 11;
  const WeaponStepEvent first = stepWeapon(state, carbine, in, 0.0, 0.0, kFixedDt);
  assert(first.fired);
  assert(state.ammo_in_mag == 29);
  assert(state.round_in_chamber);
  assert(state.phase == WeaponPhase::Cycling);

  // Wait for cycle and release trigger.
  in.fire_held = false;
  for (int i = 0; i < 6; ++i) {
    (void)stepWeapon(state, carbine, in, 0.0, 0.0, kFixedDt);
  }
  assert(state.phase == WeaponPhase::Ready);

  // Tactical reload: 29 + 1 -> 30 + 1, reserve 120 -> 119.
  WeaponStepInput reload_in{};
  reload_in.reload_pressed = true;
  const WeaponStepEvent rstart = stepWeapon(state, carbine, reload_in, 0.0, 0.0, kFixedDt);
  assert(rstart.reload_started);
  assert(state.phase == WeaponPhase::ReloadingTactical);
  assert(nearlyEqual(state.phase_timer_s, carbine.reload_tactical_s));

  bool finished = false;
  reload_in.reload_pressed = false;
  for (int i = 0; i < 200; ++i) {
    const WeaponStepEvent ev = stepWeapon(state, carbine, reload_in, 0.0, 0.0, kFixedDt);
    if (ev.reload_finished) {
      finished = true;
      break;
    }
  }
  assert(finished);
  assert(state.phase == WeaponPhase::Ready);
  assert(state.ammo_in_mag == 30);
  assert(state.round_in_chamber);
  assert(state.reserve_ammo == 119);

  // Empty the weapon completely (30 mag + 1 chambered = 31 rounds).
  WeaponState empty_state = makeInitialWeaponState(carbine, 90);
  WeaponStepInput auto_in{};
  auto_in.fire_held = true;
  auto_in.rng_seed = 999;
  int fired_count = 0;
  for (int tick = 0; tick < 240; ++tick) {
    const WeaponStepEvent ev = stepWeapon(empty_state, carbine, auto_in, 0.0, 0.0, kFixedDt);
    if (ev.fired) {
      ++fired_count;
    }
  }
  assert(fired_count == 31);
  assert(empty_state.ammo_in_mag == 0);
  assert(!empty_state.round_in_chamber);

  // Dry fire on fresh trigger pull when empty.
  auto_in.fire_held = false;
  (void)stepWeapon(empty_state, carbine, auto_in, 0.0, 0.0, kFixedDt);
  auto_in.fire_held = true;
  const WeaponStepEvent dry = stepWeapon(empty_state, carbine, auto_in, 0.0, 0.0, kFixedDt);
  assert(dry.dry_fired);
  assert(!dry.fired);

  // Empty reload: 0 + 0 -> 29 in mag + 1 chambered, reserve 90 -> 60.
  auto_in.fire_held = false;
  (void)stepWeapon(empty_state, carbine, auto_in, 0.0, 0.0, kFixedDt);
  WeaponStepInput empty_reload{};
  empty_reload.reload_pressed = true;
  const WeaponStepEvent erstart = stepWeapon(empty_state, carbine, empty_reload, 0.0, 0.0, kFixedDt);
  assert(erstart.reload_started);
  assert(empty_state.phase == WeaponPhase::ReloadingEmpty);
  assert(nearlyEqual(empty_state.phase_timer_s, carbine.reload_empty_s));

  bool empty_finished = false;
  empty_reload.reload_pressed = false;
  for (int i = 0; i < 200; ++i) {
    const WeaponStepEvent ev = stepWeapon(empty_state, carbine, empty_reload, 0.0, 0.0, kFixedDt);
    if (ev.reload_finished) {
      empty_finished = true;
      break;
    }
  }
  assert(empty_finished);
  assert(empty_state.ammo_in_mag == 29);
  assert(empty_state.round_in_chamber);
  assert(empty_state.reserve_ammo == 60);
}

void testAdsSpreadAndDeterminism() {
  const WeaponSpec& carbine = presetCarbine556();

  // Hip fire spread vs ADS spread.
  WeaponState hip = makeInitialWeaponState(carbine, 120);
  WeaponState ads = makeInitialWeaponState(carbine, 120);
  WeaponStepInput idle{};
  WeaponStepInput ads_settle{};
  ads_settle.ads_held = true;
  for (int i = 0; i < 30; ++i) {
    (void)stepWeapon(hip, carbine, idle, 0.0, 0.0, kFixedDt);
    (void)stepWeapon(ads, carbine, ads_settle, 0.0, 0.0, kFixedDt);
  }
  assert(nearlyEqual(hip.ads_alpha, 0.0));
  assert(ads.ads_alpha > 0.99);

  WeaponStepInput hip_fire{};
  hip_fire.fire_held = true;
  hip_fire.rng_seed = 12345;
  WeaponStepInput ads_fire = hip_fire;
  ads_fire.ads_held = true;

  const WeaponStepEvent hip_ev = stepWeapon(hip, carbine, hip_fire, 0.0, 0.0, kFixedDt);
  const WeaponStepEvent ads_ev = stepWeapon(ads, carbine, ads_fire, 0.0, 0.0, kFixedDt);
  assert(hip_ev.fired && ads_ev.fired);
  assert(ads_ev.effective_spread_rad < hip_ev.effective_spread_rad * 0.5);

  // Crouch and ADS both reduce spread.
  WeaponState crouch = makeInitialWeaponState(carbine, 120);
  WeaponStepInput crouch_fire = hip_fire;
  crouch_fire.stance = Stance::Crouching;
  const WeaponStepEvent crouch_ev = stepWeapon(crouch, carbine, crouch_fire, 0.0, 0.0, kFixedDt);
  assert(crouch_ev.effective_spread_rad < hip_ev.effective_spread_rad);

  // Deterministic repeatability with identical seed and input sequence.
  WeaponState run_a = makeInitialWeaponState(carbine, 120);
  WeaponState run_b = makeInitialWeaponState(carbine, 120);
  WeaponStepInput seq{};
  seq.fire_held = true;
  seq.rng_seed = 20260101;
  for (int tick = 0; tick < 30; ++tick) {
    const WeaponStepEvent ea = stepWeapon(run_a, carbine, seq, 0.15, -0.05, kFixedDt);
    const WeaponStepEvent eb = stepWeapon(run_b, carbine, seq, 0.15, -0.05, kFixedDt);
    assert(ea.fired == eb.fired);
    assert(ea.effective_spread_rad == eb.effective_spread_rad);
    assert(ea.recoil_kick_pitch_rad == eb.recoil_kick_pitch_rad);
    assert(ea.recoil_kick_yaw_rad == eb.recoil_kick_yaw_rad);
    assert(ea.shot_dir.x == eb.shot_dir.x);
    assert(ea.shot_dir.y == eb.shot_dir.y);
    assert(ea.shot_dir.z == eb.shot_dir.z);
  }
  assert(run_a.shot_counter == run_b.shot_counter);
  assert(run_a.ammo_in_mag == run_b.ammo_in_mag);
  assert(run_a.round_in_chamber == run_b.round_in_chamber);
}

void testProjectilesAndBallistics() {
  const StubImpactBallistics ballistics;

  // 1. Bullet drop under gravity in empty world.
  {
    Bvh3D empty_world;
    ProjectilePool pool;
    ProjectileSpawnParams sp{};
    sp.owner_id = 10;
    sp.origin = {0.0, 0.0, 0.0};
    sp.velocity = {100.0, 0.0, 0.0};
    sp.mass_kg = 0.004;
    sp.drag_coeff = 0.05;
    (void)pool.spawn(sp);

    std::vector<ProjectileImpactEvent> impacts;
    std::vector<TracerSegment> tracers;
    for (int i = 0; i < 30; ++i) {
      pool.stepWorldOnly(empty_world, ballistics, kFixedDt, impacts, tracers);
    }
    assert(pool.activeCount() == 1);
    const auto& p = pool.active()[0];
    assert(p.position.x > 40.0);
    assert(p.position.y < -0.5);
  }

  // 2. Glass and wood penetration with residual velocity.
  {
    std::vector<Triangle> tris;
    appendBoxTriangles(tris, {10.0, 0.0, 0.0}, {0.01, 2.0, 2.0}, 1,
                       CollisionLayer::kPenetrableCover, MaterialSurfaceId::GlassSodaLime, 0.02);
    Bvh3D world;
    world.build(std::move(tris));

    ProjectilePool pool;
    ProjectileSpawnParams sp{};
    sp.owner_id = 11;
    sp.origin = {0.0, 0.0, 0.0};
    sp.velocity = {880.0, 0.0, 0.0};
    sp.mass_kg = 0.004;
    sp.drag_coeff = 0.28;
    (void)pool.spawn(sp);

    std::vector<ProjectileImpactEvent> impacts;
    std::vector<TracerSegment> tracers;
    pool.stepWorldOnly(world, ballistics, kFixedDt, impacts, tracers);
    assert(!impacts.empty());
    assert(impacts[0].material == MaterialSurfaceId::GlassSodaLime);
    assert(impacts[0].penetrated);
    assert(!impacts[0].ricocheted);
    assert(pool.activeCount() == 1);
    assert(pool.active()[0].velocity.x > 400.0);
    assert(impacts[0].impact_speed_mps > 800.0 && impacts[0].impact_speed_mps < 900.0);
  }

  {
    std::vector<Triangle> tris;
    appendBoxTriangles(tris, {8.0, 0.0, 0.0}, {0.025, 2.0, 2.0}, 2,
                       CollisionLayer::kPenetrableCover, MaterialSurfaceId::WoodTimber, 0.05);
    Bvh3D world;
    world.build(std::move(tris));

    ProjectilePool pool;
    ProjectileSpawnParams sp{};
    sp.owner_id = 12;
    sp.origin = {0.0, 0.0, 0.0};
    sp.velocity = {880.0, 0.0, 0.0};
    sp.mass_kg = 0.004;
    sp.drag_coeff = 0.28;
    (void)pool.spawn(sp);

    std::vector<ProjectileImpactEvent> impacts;
    std::vector<TracerSegment> tracers;
    pool.stepWorldOnly(world, ballistics, kFixedDt, impacts, tracers);
    assert(!impacts.empty());
    assert(impacts[0].material == MaterialSurfaceId::WoodTimber);
    assert(impacts[0].penetrated);
    assert(pool.activeCount() == 1);
    const double ratio = pool.active()[0].velocity.x / impacts[0].impact_speed_mps;
    assert(ratio > 0.55 && ratio < 0.72);
  }

  // 3. Multi-wall penetration in a single tick (two thin wood panels).
  {
    std::vector<Triangle> tris;
    appendBoxTriangles(tris, {4.0, 0.0, 0.0}, {0.02, 2.0, 2.0}, 10,
                       CollisionLayer::kPenetrableCover, MaterialSurfaceId::WoodTimber, 0.04);
    appendBoxTriangles(tris, {10.0, 0.0, 0.0}, {0.02, 2.0, 2.0}, 11,
                       CollisionLayer::kPenetrableCover, MaterialSurfaceId::WoodTimber, 0.04);
    Bvh3D world;
    world.build(std::move(tris));

    ProjectilePool pool;
    ProjectileSpawnParams sp{};
    sp.owner_id = 13;
    sp.origin = {0.0, 0.0, 0.0};
    sp.velocity = {880.0, 0.0, 0.0};
    sp.mass_kg = 0.004;
    sp.drag_coeff = 0.28;
    (void)pool.spawn(sp);

    std::vector<ProjectileImpactEvent> impacts;
    std::vector<TracerSegment> tracers;
    pool.stepWorldOnly(world, ballistics, kFixedDt, impacts, tracers);
    assert(impacts.size() >= 2);
    assert(impacts[0].penetrated && impacts[1].penetrated);
    assert(pool.activeCount() == 1);
    assert(pool.active()[0].penetrations_left == 0);
  }

  // 4. Grazing steel ricochet.
  {
    std::vector<Triangle> tris;
    appendBoxTriangles(tris, {0.0, -0.5, 0.0}, {10.0, 0.5, 10.0}, 20,
                       CollisionLayer::kWorldStatic, MaterialSurfaceId::SteelRha, 1.0);
    Bvh3D world;
    world.build(std::move(tris));

    ProjectilePool pool;
    ProjectileSpawnParams sp{};
    sp.owner_id = 14;
    sp.origin = {-0.5, 0.3, 0.0};
    sp.velocity = {400.0, -100.0, 0.0};
    sp.mass_kg = 0.004;
    sp.drag_coeff = 0.28;
    (void)pool.spawn(sp);

    std::vector<ProjectileImpactEvent> impacts;
    std::vector<TracerSegment> tracers;
    pool.stepWorldOnly(world, ballistics, kFixedDt, impacts, tracers);
    assert(!impacts.empty());
    assert(impacts[0].material == MaterialSurfaceId::SteelRha);
    assert(impacts[0].ricocheted);
    assert(!impacts[0].penetrated);
    assert(pool.activeCount() == 1);
    assert(pool.active()[0].velocity.y > 0.0);
    assert(pool.active()[0].ricochets_left == 0);
  }

  // 5. Concrete wall stops projectile.
  {
    std::vector<Triangle> tris;
    appendBoxTriangles(tris, {10.0, 0.0, 0.0}, {0.25, 3.0, 3.0}, 30,
                       CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
    Bvh3D world;
    world.build(std::move(tris));

    ProjectilePool pool;
    ProjectileSpawnParams sp{};
    sp.owner_id = 15;
    sp.origin = {0.0, 0.0, 0.0};
    sp.velocity = {880.0, 0.0, 0.0};
    sp.mass_kg = 0.004;
    sp.drag_coeff = 0.28;
    (void)pool.spawn(sp);

    std::vector<ProjectileImpactEvent> impacts;
    std::vector<TracerSegment> tracers;
    pool.stepWorldOnly(world, ballistics, kFixedDt, impacts, tracers);
    assert(impacts.size() == 1);
    assert(impacts[0].material == MaterialSurfaceId::Concrete);
    assert(!impacts[0].penetrated);
    assert(!impacts[0].ricocheted);
    assert(pool.activeCount() == 0);
  }
}

void testGrenadesAndBlastOcclusion() {
  // World with floor and vertical wall for 3D bounce test.
  std::vector<Triangle> tris;
  appendBoxTriangles(tris, {0.0, -0.5, 0.0}, {20.0, 0.5, 20.0}, 100,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  appendBoxTriangles(tris, {4.0, 2.0, 0.0}, {0.5, 2.0, 10.0}, 101,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 1.0);
  Bvh3D bounce_world;
  bounce_world.build(std::move(tris));

  GrenadeSim sim;
  (void)sim.spawn(7, GrenadeKind::Frag, {-2.0, 1.0, 0.0}, {9.0, -1.0, 1.0}, 1.8);

  std::vector<GrenadeDetonationEvent> detonations;
  for (int i = 0; i < 60; ++i) {
    sim.step(bounce_world, kFixedDt, detonations);
  }
  assert(detonations.empty());
  assert(sim.active().size() == 1);
  assert(sim.active()[0].bounce_count >= 2);
  assert(std::abs(sim.active()[0].velocity.y) < 5.0);

  // Advance past fuse detonation.
  for (int i = 0; i < 120; ++i) {
    sim.step(bounce_world, kFixedDt, detonations);
  }
  assert(detonations.size() == 1);
  assert(sim.active().empty());
  assert(detonations[0].grenade_id == 1);
  assert(detonations[0].kind == GrenadeKind::Frag);
  assert(detonations[0].blast_radius_m > 0.0);
  assert(detonations[0].max_damage > 0.0);

  // Blast damage in open LOS.
  GrenadeDetonationEvent blast{};
  blast.grenade_id = 1;
  blast.kind = GrenadeKind::Frag;
  blast.position = {0.0, 0.5, 0.0};
  blast.blast_radius_m = 8.0;
  blast.max_damage = 140.0;

  Bvh3D open_world;
  const GrenadeDamageResult open_res =
      GrenadeSim::evaluateBlastDamage(blast, {0.0, 1.0, 2.0}, open_world);
  assert(!open_res.occluded);
  assert(open_res.damage > 80.0);
  assert(open_res.damage <= blast.max_damage);

  // Blast damage blocked by concrete column.
  std::vector<Triangle> col_tris;
  appendBoxTriangles(col_tris, {0.0, 1.0, 1.0}, {1.0, 1.5, 0.25}, 200,
                     CollisionLayer::kWorldStatic, MaterialSurfaceId::Concrete, 0.5);
  Bvh3D occluded_world;
  occluded_world.build(std::move(col_tris));

  const GrenadeDamageResult occ_res =
      GrenadeSim::evaluateBlastDamage(blast, {0.0, 1.0, 2.0}, occluded_world);
  assert(occ_res.occluded);
  assert(nearlyEqual(occ_res.damage, 0.0));

  // Target outside blast radius takes zero damage.
  const GrenadeDamageResult far_res =
      GrenadeSim::evaluateBlastDamage(blast, {20.0, 0.5, 0.0}, open_world);
  assert(nearlyEqual(far_res.damage, 0.0));
}

}  // namespace

int main() {
  testWeaponPresetsAndEquip();
  testFireModesAndCadence();
  testReloadAndDryFire();
  testAdsSpreadAndDeterminism();
  testProjectilesAndBallistics();
  testGrenadesAndBlastOcclusion();
  std::printf("weapon_combat_test passed\n");
  return 0;
}
