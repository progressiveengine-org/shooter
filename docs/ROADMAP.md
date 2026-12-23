# Shooter — Milestone Roadmap (Date-Free)

Milestones are gated by concrete deliverables, automated verification suites, and compatibility gates rather than calendar dates.

---

## Phase 1 — Bootstrap, Clean-Room Architecture & Core Step-1 Vertical Slice

**Goal**: Establish the repository foundation, strict English-only and clean-room policies, and a deterministic headless 60 Hz gameplay/network vertical slice with an optional Progressive Engine 3D range.

- [x] Create `progressiveengine-org/shooter` repository (`AGPL-3.0-only`) with Progressive Engine submodule (`external/progressive-engine`).
- [x] Enforce strict English-only policy (positive Latin allowlist `tools/check_english_only.py`, local `.githooks`, GitHub Actions CI) and `l10n/` isolation.
- [x] Publish clean-room system architecture (`docs/ARCHITECTURE.md`) and date-free roadmap (`docs/ROADMAP.md`).
- [x] Implement core contracts (`src/core/shooter_types.hpp`): Y-up `Vec3`/`Aabb3`/`Capsule3`, `CollisionLayer`, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `ICharacterProxy`, `IImpactBallistics`.
- [x] Implement clean-room 3D binned-SAH BVH (`src/spatial/bvh3d.*`) with layer-masked raycast, `anyHit`, sphere sweep, AABB overlap, box/ramp builders, and Progressive Engine GLB collider extraction honoring `FS_COLLIDER` / `FS_DRIVABLE` tags.
- [x] Implement deterministic weapon core (`src/weapons/weapon_core.*`): `Semi`/`Burst`/`Auto`, chambered tactical vs empty reloads, ADS interpolation, recoil impulses, movement/air/stance/bloom spread, and presets (`carbine_556`, `pistol_9mm`, `dmr_762`).
- [x] Implement projectile pool and grenade simulator (`src/combat/ballistics_and_grenades.*`): quadratic drag + gravity, wall-occluded character segment checks, penetration/ricochet budgets, `StubImpactBallistics`, 3D bouncing grenades, and 3D cover-occluded blast evaluation.
- [x] Implement headless 60 Hz client/server loopback (`src/net/*`): `BitWriter`/`BitReader`, 12-capsule `DefaultCharacterProxy` + 64-tick `HitboxHistory` lag compensation, `AuthoritativeCellWorld` with AoI snapshot filtering, `LoopbackNetChannel` latency/jitter/loss emulator, and `PredictedClient` reconciliation.
- [x] Build Progressive Engine 3D sandbox (`src/render/pe_shooter_scene.*`, `src/app/shooter_sandbox_main.cpp`) and passing Step-1 automated unit tests (`SH_TESTS=ON`).
- [ ] Complete WASM/Emscripten build verification and browser interactive range smoke test.

---

## Phase 2 — Engine Graduation & DriveSim 3.0.10 Compatibility Gate

**Goal**: Graduate verified Shooter infrastructure into additive Progressive Engine layers without regressing DriveSim or sibling builds.

- [ ] Upstream `pe_spatial` library (3D binned-SAH BVH, GLB `FS_COLLIDER`/`FS_DRIVABLE` extraction, parallel build option via `pe_core::parallelFor`) and switch Shooter + DriveSim consumers to opt-in usage.
- [ ] Create `pe_net` library: move `BitWriter`/`BitReader`, snapshot codecs, and AoI helpers upstream; add real async binary WebSocket (native + Emscripten) and UDP transport with connection lifecycle, heartbeat, MTU-safe packet fragmentation, and channel reliability classes (reliable ordered vs unreliable sequenced).
- [ ] Upgrade `pe_audio` in Progressive Engine: 3D spatial attenuation/panning, BVH acoustic occlusion (`CollisionLayer::kSoundOcclusion`), WAV/OGG decoding (native + browser WebAudio), weapon sound variation pools, and supersonic bullet-crack flyby synthesis.
- [ ] Add action-mapped input layer (`pe_input`) with runtime remapping, gamepad + keyboard/mouse support, and deadzone/curve normalization.
- [ ] Run and pass the **DriveSim 3.0.10 compatibility gate**: build DriveSim against updated Progressive Engine, verify WebGL2/GLES3 rendering output, `.glb` interior asset loading, and headless tests remain green.

---

## Phase 3 — Hybrid `SkinnedMesh`, Decals, Instanced FX & Multi-Story Interior Arenas

**Goal**: Elevate visual and mechanical fidelity for third-person characters, armored interiors, and combat feedback on Progressive Engine.

- [ ] Implement hybrid GPU `SkinnedMesh` in Progressive Engine:
  - Native glTF `skins` + `animations` playback (matrix palette / compute skinning when `pe_rhi_webgpu` is enabled, WebGL2/GLES3 fallback).
  - Procedural bone injection API allowing `body-simulator` joints and kinematic tracks to override or blend with glTF skeletal animation in the same vertex stage.
- [ ] Implement GPU-instanced impact decals (projectile holes, ricochets, grenade scorch marks, blood/spatter hooks) with ring-buffer atlas budget and surface-normal alignment.
- [ ] Implement pooled/instanced combat FX: batched tracers, muzzle flashes, brass casings with lightweight bounce physics, smoke/flash/fragmentation particle effects, and temporary dynamic lights (muzzle flash pulse, muzzle glow, grenade flash).
- [ ] Author and benchmark multi-story interior combat arenas using DriveSim `.glb` interior architecture, including the **Baunatal ZOB parking garage** (`FS_COLLIDER` / `FS_DRIVABLE`) stress scene: ramps, multi-deck verticality, cover occlusion, grenade roll/bounce down stairs, and line-of-sight verification.
- [ ] Add automated BVH and rendering performance budgets across native desktop and WASM targets.

---

## Phase 4 — Dedicated Headless Server, Multi-Client Scaling & Clean-Room Cell Sharding

**Goal**: Prove MMO-scale multiplayer feasibility under realistic client populations and network impairment.

- [ ] Extract standalone native dedicated server binary (`shooter_server`) running `AuthoritativeCellWorld` at 60 Hz with zero graphics/window dependencies.
- [ ] Implement delta-compressed snapshot encoding (baseline + per-tick field deltas, quantized velocity/angles/health) and bandwidth accounting telemetry.
- [ ] Implement prioritized AoI filtering: distance + view-cone + weapon-relevance priorities with hysteresis, entity enter/leave lifetime events, and explicit per-client snapshot bitrate caps.
- [ ] Build automated multi-client stress harness: **100 to 500 simultaneous entities** (human-like input drivers + scripted bots) under simulated 30-150 ms RTT, jitter, and 1-5% packet loss; verify server tick-time budget, zero desyncs, and bounded snapshot sizes.
- [ ] Implement clean-room BigWorld-inspired **multi-cell sharding & boundary ghosting**:
  - Spatial partition into authoritative simulation cells with per-cell tick ownership.
  - Cross-cell entity ghosting (replicated proxy state, shooting, grenade crossing, target handoff) for seamless migration of players and projectiles across cell boundaries.
  - Graceful client cell transition and re-AoI subscription.

---

## Phase 5 — Tactical Combat AI, A-Life-Style World Simulation & Complete Gameplay Loop

**Goal**: Populate arenas with persistent tactical squads and deliver a playable shooter loop (HUD, inventory, modes).

- [ ] Implement tactical combat AI on top of the deterministic cell loop:
  - Cover querying via BVH (line-of-sight checks, crouch/lean cover selection, firing lanes, grenade avoidance/clearing).
  - Squad coordination: bounding overwatch, flanking routes, suppression fire state, target prioritization, and reactive blind-fire/peek cycles.
  - Weapon-aware decision making (ammo-awareness, reload behind cover, ADS range switching, grenade usage).
- [ ] Implement clean-room offline/online world simulation inspired by A-Life architecture:
  - Persistent squad and patrol state when players are distant from a cell (coarse online-to-offline LOD transitions without despawning squads).
  - Dynamic ambient sound/danger propagation, cross-squad alerting, and scheduled territory activity.
- [ ] Implement interactive combat HUD (`pe_i18n` + `l10n/` strings): crosshair/dynamic spread indicator, ammo/chamber/fire-mode display, health/armor/stance, hitmarkers, directional damage arcs, and scoreboard/telemetry overlay.
- [ ] Implement basic inventory, weapon switching, pickup/loot containers, and multi-mode arena rulesets (Team Deathmatch, Objective/Extraction, Training Range with live telemetry toggles).

---

## Phase 6 — Ecosystem Convergence (Body, Material & Vehicle Integration)

**Goal**: Unify the Progressive Engine ecosystem into combined-arms MMO combat arenas without code duplication.

- [ ] Link **`body-simulator`**:
  - Replace `stepCharacterKinematics` and `DefaultCharacterProxy` with `DirectEmbodimentController` and dynamic skeletal hitbox proxies.
  - Feed weapon recoil impulses/arm IK grip targets into viewmodel/arms and export `HitZone` impacts into `TraumaSurvivalEngine` survival/damage outcomes.
  - Render embodied characters via Progressive Engine's hybrid `SkinnedMesh` with procedural `body-simulator` bone updates and adaptive crowd LOD.
- [ ] Link **`material-simulator`**:
  - Replace `StubImpactBallistics` with `pe_materials` / `pe_physics_mat` constitutive impact solver (accurate armor penetration, slope ricochet, spallation, debris).
  - Connect BVH `MaterialSurfaceId` and structural elements to real-time destruction/breach events (penetrable walls, shattered glass, building breach cavities) synchronized across network clients.
- [ ] Link **DriveSim**:
  - Integrate DriveSim vehicle streams and road networks alongside Shooter cells.
  - Support combined-arms gameplay: mounted weapons, vehicle vulnerability via `material-simulator` armor profiles, occupant/driver trauma handoff to `body-simulator`, and streaming transition between open-road DriveSim and interior Shooter structures (such as Baunatal ZOB parking garage).
- [ ] Cross-repository continuous integration gate: verify clean native + WASM builds and regression tests across Shooter, Progressive Engine, DriveSim, Body Simulator, and Material Simulator.
