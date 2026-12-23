# Shooter — System Architecture

## 1. Vision & Incubation Mandate

Shooter is an open-source (`AGPL-3.0-only`), pure **C++26** shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** (native Linux + WebAssembly target parity).

Its mission is two-fold:

1. **Gameplay Mechanics Laboratory**: Develop, tune, and validate deterministic shooter fundamentals — weapon handling, exterior ballistics, projectile cover occlusion, grenade bounce and blast rules, lag-compensated hit detection, client-side prediction, and tactical AI — in headless, testable C++26 libraries.
2. **MMO-Scale Gameplay & Networking Incubator**: Prototype and benchmark the simulation, spatial query, binary replication, and rendering subsystems required to scale from a single-player training range up to multi-cell online shooter arenas with hundreds of concurrent combatants, vehicles, and destructible environments.
3. **Engine Co-Evolution**: Drive additive, strictly non-breaking improvements upstream into Progressive Engine so sibling repositories (DriveSim, Body Simulator, Material Simulator) inherit reusable capabilities without regression.

---

## 2. Strict Clean-Room FOSS Policy

Shooter is **100% original `AGPL-3.0-only` C++26 code** authored from first principles.

- **Zero proprietary or leaked source code**: No proprietary game engine source, leaked SDK headers, decompiled binaries, or copied asset pipelines are used or referenced.
- **Algorithmic inspiration from public engineering literature**: Designs are grounded in published research papers, open GDC/SIGGRAPH technical talks, and publicly documented algorithmic patterns from shooter, MMO, and open-world engines:
  - **MMO Cell / Base / Client scaling & AoI / Ghosting**: Inspired by publicly documented BigWorld-style distributed cell topologies — authoritative simulation cells stepped at fixed tick rate, spatial Area-of-Interest (AoI) snapshot budgets, and boundary entity ghosting for seamless shard handoff.
  - **GPU-efficient rendering, decals & ballistics**: Inspired by Core Engine technical disclosures — batched/instanced decals, pooled tracer/particle/casing buffers, and deterministic server-authoritative projectile stepping decoupled from visual effects.
  - **Offline/online agent ecology & modding-friendly data**: Inspired by OpenXRay A-Life architectural concepts — persistent squads, offline simulation tiers, dynamic light awareness, and data-driven weapon/world tables.
  - **Large-world streaming & responsive character physics**: Inspired by RAGE technical disclosures — cell-based streaming, layered animation/skinning, and responsive camera/weapon feel coupled to physics state.
- **Clean-room interfaces**: Replacement seams (`ICharacterProxy`, `IImpactBallistics`, `MaterialSurfaceId`, `HitZone`) isolate shooter gameplay from sibling simulators so each subsystem can evolve independently while remaining binary- and semantic-compatible.

---

## 3. Progressive Engine Ecosystem Separation of Concerns

Shooter **must not duplicate** physics, anatomy, material science, or vehicle simulation already owned by sibling repositories. Each repository owns one domain and exchanges data through explicit, replaceable contracts:

| Repository | Domain Ownership (Single Source of Truth) | Integration Contract with Shooter |
|---|---|---|
| **`body-simulator`** | Living character embodiment: FPS/TPS procedural locomotion (walk, run, jump, fall, prone/crouch, death ragdoll), first-person viewmodel and hands, IK/grip placement, musculoskeletal exertions, trauma physiology (`TraumaSurvivalEngine`), and baseline human/agent AI. | Shooter connects via the replaceable `ICharacterProxy` interface (`buildHitboxes`, `eyePosition`), `CharacterProxyState`, `HitZone` anatomical tags, and the fixed-tick state contract (`stepCharacterKinematics` until `DirectEmbodimentController` is bound). |
| **`material-simulator`** | Universal SI material catalog (`pe_materials`), exterior/terminal ballistics, projectile penetration/ricochet/spallation physics (`pe_physics_mat`), and structural destruction / fracture solvers. | Shooter connects via `IImpactBallistics::evaluateImpact(BallisticImpactQuery)` and compact `MaterialSurfaceId` identifiers. Shooter ships only `StubImpactBallistics` as a deterministic placeholder until `material-simulator` links upstream. |
| **`driving-simulator.cpp` (DriveSim)** | Vehicles, road networks, large-world streaming, and interior-modeled `.glb` architecture (e.g., multi-story structures such as the Baunatal ZOB parking garage tagged with `FS_COLLIDER` / `FS_DRIVABLE`). | Shooter ingests DriveSim-style `.glb` interior buildings directly into its 3D BVH via `appendFromGltfModel`, honoring `FS_COLLIDER` and `FS_DRIVABLE` primitive tags without modifying DriveSim models. |
| **`progressive-engine`** | Shared engine layers (`pe_core`, `pe_platform`, `pe_engine`, `pe_i18n`) plus additive opt-in upgrades incubated in Shooter. | Shooter drives additive upstream features: `pe_spatial` (3D BVH), `pe_net` (binary transport, bitstream snapshots, AoI replication), upgraded 3D `pe_audio` (spatial attenuation, occlusion, WAV/OGG, bullet-crack flyby), hybrid GPU `SkinnedMesh` (`.glb` animations + procedural `body-simulator` bone injection), decals/particles/local lights, and action-mapped input. |

### 3.1 Non-Breaking Engine Stewardship (DriveSim 3.0.10 Compatibility Gate)

Every engine extension proposed by Shooter follows the Progressive Engine stewardship invariant:

- **Additive and opt-in**: New capabilities (`pe_spatial`, `pe_net`, upgraded `pe_audio`, hybrid `SkinnedMesh`, decals/lights, action mapping) reside behind dedicated libraries or optional interfaces. Existing `pe_engine` and `pe_platform` signatures remain intact.
- **DriveSim 3.0.10 compatibility gate**: Any upstream PR to Progressive Engine must build and pass DriveSim regression checks across its 3.0.10 migration without changing DriveSim rendering output, WebGL2/GLES3 fallback paths, or `.glb` metadata semantics.

| Layer | Role | Shooter Usage & Upstream Plan |
|---|---|---|
| `pe_core` | ThreadPool (`parallelFor`), math utilities, hashing, diagnostics | Reused as-is |
| `pe_platform` | SDL3 windowing/input, EGL/GLES3 + Emscripten WASM/WebGL2, timers, networking | Reused as-is |
| `pe_engine` | Scene graph, PBR pipeline, camera, GLB loader (`fs::gltf::Model`), `BufferGeometry` | Extended additively (hybrid `SkinnedMesh`, decals, instanced FX, local lights) |
| `pe_spatial` *(graduated from `shooter::spatial`)* | 3D binned-SAH BVH with layer masks, sphere sweeps, GLB collider extraction | Shared by Shooter, DriveSim, and future open-world games |
| `pe_net` *(graduated from `shooter::net`)* | Bitstream serializer, binary WebSocket/UDP transport, delta snapshots, AoI filtering, lag compensation helpers | Shared replication & transport layer |
| `pe_audio` *(upgraded)* | 3D spatial attenuation, raycast occlusion, WAV/OGG decoders, bullet-crack flyby, impulse pools | Native + web audio parity |
| `pe_i18n` | Locale detection and string formatting | Reused with strict `l10n/` isolation |

---

## 4. Step-1 Vertical Slice Architecture

The Step-1 prototype establishes a complete end-to-end deterministic vertical slice in pure C++26 with zero external gameplay dependencies and optional Progressive Engine visualization.

```text
+-------------------------------------------------------------------------+
|                          Application / Sandbox                          |
|                 src/app/shooter_sandbox_main.cpp (SDL3 + PE)            |
|           3D range + multi-story garage + HUD + server-ghost overlay     |
+------------------------------------+------------------------------------+
                                     |
              +----------------------+----------------------+
              |                                             |
+-------------v-------------+                   +-------------v-------------+
|   Render / Scene Layer    |                   |   Headless 60 Hz Core     |
| src/render/pe_shooter_scene|                  | src/net/sim_loopback.hpp  |
|  - Camera (FPS / Orbit)   |                   |  - PredictedClient        |
|  - Tracers / Impacts      |                   |  - AuthoritativeCellWorld |
|  - Hitbox debug ghosts    |                   |  - LoopbackNetChannel     |
+-------------+-------------+                   +-------------+-------------+
              |                                               |
              +----------------------+------------------------+
                                     |
       +-----------------------------+-----------------------------+
       |                             |                             |
+------v-------+            +--------v--------+           +--------v--------+
|  Spatial     |            |    Weapons      |           |    Combat       |
|  src/spatial |            |  src/weapons    |           |   src/combat    |
|    bvh3d.*   |            |  weapon_core.*  |           | ballistics_and_ |
|  binned-SAH  |            | modes/recoil/   |           | grenades.*      |
|  ray/sweep   |            | reload/ADS      |           | pool + grenade  |
+------+-------+            +--------+--------+           +--------+--------+
       |                             |                             |
       +-----------------------------+-----------------------------+
                                     |
                      +--------------v--------------+
                      |        Core Contracts       |
                      | src/core/shooter_types.hpp  |
                      | Vec3, Aabb3, HitZone,       |
                      | ICharacterProxy,            |
                      | IImpactBallistics,          |
                      | MaterialSurfaceId, InputCmd |
                      +-----------------------------+
```

### 4.1 Core Contracts (`src/core/shooter_types.hpp`)

- **Fixed-tick deterministic timebase**: `kDefaultTickHz = 60`, `kFixedDt = 1/60 s`, `kGravityMps2 = 9.80665`.
- **Coordinate convention**: Right-handed, Y-up, `double`-precision `Vec3` matching Progressive Engine cameras (`lookDirection(yaw_rad, pitch_rad)` where yaw `0` faces `-Z`, `+yaw` turns left, `+pitch` looks up).
- **Geometry primitives**: `Aabb3` (centroid, extent, surface area for SAH, overlap tests), `Capsule3`, `RayQuery`, `RayHit`.
- **Collision layers (`CollisionLayer`)**: Bitmask filtering separating `kWorldStatic`, `kPenetrableCover`, `kDrivable`, `kHitbox`, `kProjectile`, `kSoundOcclusion`, `kTrigger`, and `kAll`.
- **Cross-repo bridge enums**:
  - `MaterialSurfaceId` (`Generic`, `Concrete`, `BrickMasonry`, `SteelRha`, `WoodTimber`, `GlassSodaLime`, `SoilAsphalt`, `ArmorCeramic`, `SoftTissue`) linking BVH triangles to `material-simulator`.
  - `HitZone` (12 anatomical tags: `Head`, `Neck`, `TorsoUpper`, `TorsoLower`, arms, forearms, thighs, shins) linking server hitboxes to `body-simulator` trauma models.
- **Replaceable interfaces**:
  - `ICharacterProxy`: generates `HitboxCapsule` arrays and eye positions from `CharacterProxyState`.
  - `IImpactBallistics`: evaluates `BallisticImpactQuery` into `BallisticImpactOutcome` (ricochet, penetration, residual speed, outgoing direction, energy).
- **Network input contract**: Compact `InputCmd` carrying tick, sequence, clamped move axes, yaw/pitch radians, 10-bit `InputButton` bitmask, and client RTT hint.

### 4.2 3D Spatial Acceleration (`src/spatial/bvh3d.*`)

- **Clean-room binned-SAH BVH (`Bvh3D`)** designed to graduate directly into Progressive Engine as `pe_spatial`.
- **Deterministic build**: Binned Surface Area Heuristic (SAH) with per-node `layer_union` masks for early layer rejection during traversal.
- **Thread-safe concurrent reads**: Once `build()` completes, `raycast`, `anyHit`, `raycastAll`, `sweepSphere`, and `overlapAabb` are read-only and allocation-free (except output vectors).
- **Procedural & asset builders**:
  - `appendBoxTriangles` / `appendRampTriangles` for boots-free range geometry, ramps, and ballistic cover tests.
  - `appendFromBufferGeometry` for direct `fs::BufferGeometry` triangulation.
  - `appendFromGltfModel` (when `SH_HAS_PROGRESSIVE_ENGINE=1`) extracts collision geometry from `fs::gltf::Model` while honoring DriveSim tags (`Primitive::colliderTag` = `FS_COLLIDER`, `Primitive::drivableTag` = `FS_DRIVABLE`), enabling multi-story interiors such as the Baunatal ZOB parking garage to serve natively as collision worlds.

### 4.3 Weapon Core (`src/weapons/weapon_core.*`)

- **Pure deterministic state machine**: `stepWeapon` advances `WeaponState` from `WeaponStepInput` at fixed `dt_s` using explicit `rng_seed` (no global RNG state), ensuring bit-identical simulation across server and predicting client.
- **Mechanics modeled**:
  - `FireMode`: `Semi`, `Burst` (configurable `burst_count`), and `Auto`.
  - `WeaponPhase`: `Ready`, `Equipping`, `Cycling` (bolt/recoil lockout), `ReloadingTactical` (chambered round retained), `ReloadingEmpty` (requires chambering).
  - Aim-down-sights (`ads_alpha` interpolation, separate in/out timings, FOV scale).
  - Deterministic recoil pitch/yaw impulse + recovery rate, exported in `WeaponStepEvent` to drive camera and future `body-simulator` upper-body IK.
  - State-dependent shot dispersion: hip vs ADS base cone, movement, airborne, and crouching modifiers, exponential bloom accumulation and decay.
- **Built-in presets**: `presetCarbine556()`, `presetPistol9mm()`, `presetDmr762()`.

### 4.4 Ballistics & Grenade Simulation (`src/combat/ballistics_and_grenades.*`)

- **`StubImpactBallistics`**: Clean-room constitutive approximation implementing `IImpactBallistics` (angle-dependent ricochet, simple penetration energy budget, material density weighting) until `material-simulator` replaces it.
- **`ProjectilePool`**:
  - SoA pool of active projectiles stepped deterministically at 60 Hz.
  - Aerodynamic quadratic drag plus gravity integration.
  - Per-tick segment sweep `[prev_position, next_position]`: first queries `Bvh3D` for the nearest world/cover/drivable obstacle, clamps the character segment to `world_t_max` so geometry genuinely occludes targets behind walls, then invokes the decoupled `CharHitFn` callback (feeding lag-compensated hitboxes), and finally resolves world impacts (penetration continuation or ricochet bounce, up to per-projectile budgets).
  - Emits `ProjectileImpactEvent` and `TracerSegment` records for replication and visual effects.
- **`GrenadeSim`**:
  - Integrates ballistic flight, gravity, and 3D sphere-reflection bounces against `Bvh3D` with restitution and tangential friction (`GrenadeKind::Frag`, `Smoke`, `Flash`).
  - Deterministic fuse detonation producing `GrenadeDetonationEvent`.
  - `evaluateBlastDamage`: radial falloff combined with 3D cover line-of-sight occlusion via `Bvh3D::anyHit`, preventing blast damage across solid walls while respecting stairwells and raised decks.

### 4.5 Networking, Prediction & AoI (`src/net/*`)

- **`bitstream.hpp`**: Compact `BitWriter` / `BitReader` with bit-level packing and quantized floating-point primitives for `InputCmd` and `WorldSnapshotPacket` serialization (designed to graduate into `pe_net`).
- **`hitbox_history.hpp`**:
  - `DefaultCharacterProxy`: 12-capsule anatomical humanoid fallback (head, neck, upper/lower torso, upper/forearms, thighs, shins) adjusting geometry for `Standing`, `Crouching`, and `Prone`.
  - `intersectSegmentCapsule`: exact segment-vs-capsule intersection with hit normal and fractional `t`.
  - `HitboxHistory`: 64-frame ring buffer (>1.0 s at 60 Hz) storing per-tick world-space capsules. On weapon fire, `queryRewoundSegment` linearly interpolates capsule endpoints between bracketing frames to the shooter's latency-corrected timestamp, supporting both lag compensation and debug `sampleHitboxesAt` ghost rendering.
- **`sim_loopback.hpp`**:
  - **`AuthoritativeCellWorld`**: Headless BigWorld-inspired authoritative simulation cell running pure 60 Hz logic: SoA player/bot slots (two weapon slots per player), pending input queue, per-tick hitbox history recording, lag-compensated projectile stepping, grenade simulation, and spatial AoI filtering in `buildSnapshotFor(viewer_id)`.
  - **`LoopbackNetChannel`**: In-process binary packet emulator injecting deterministic one-way latency, jitter, and packet loss for testing prediction stability and lag compensation.
  - **`PredictedClient`**: Client-side input prediction via `stepCharacterKinematics`, unacknowledged input ring, server reconciliation with error measurement (`lastReconciliationErrorMeters`), and remote entity state tracking.

### 4.6 3D Sandbox & Interactive Range (`src/render/pe_shooter_scene.*`, `src/app/shooter_sandbox_main.cpp`)

- **Progressive Engine scene (`pe_shooter_scene.*`)**: Renders the Step-1 multi-level concrete range/garage arena (ramps, walls, penetrable cover, pillars), first-person weapon/camera view, live tracers, impact markers, grenade detonation rings, wired hitbox capsules (including rewound server ghosts), and an interactive HUD (tick, RTT/packet loss, lag-compensation status, reconciliation error, AoI visible count, weapon/ammo/recoil telemetry).
- **Sandbox runtime (`shooter_sandbox_main.cpp`)**: SDL3 interactive range loop supporting WASD/mouse look, fire/ADS/reload/mode-switch/grenade inputs, bot patrol targets, runtime toggle of artificial latency/loss/lag-compensation, and camera switching between first-person and orbit overview.
- **Build-mode isolation**: All headless gameplay/networking code compiles cleanly with `SH_HAS_PROGRESSIVE_ENGINE=0`, ensuring CI and server-only builds require no graphics stack.

---

## 5. Repository Language Policy & `l10n/` Isolation

Shooter enforces a **strict positive-allowlist English-only policy** everywhere outside localized user-facing assets:

- **Positive Latin allowlist**: `tools/check_english_only.py` verifies that every Unicode letter (`L*`) in checked text files, filenames, commit messages, and PR metadata belongs to the English Latin alphabet (`A-Z`, `a-z`, plus optional standard European Latin diacritics for proper names and bibliographic citations). File paths must be printable ASCII.
- **Enforcement points**: Local git hooks installed via `tools/install_hooks.sh` (`.githooks/pre-commit`, `commit-msg`, `pre-push`), GitHub Actions CI (`.github/workflows/english-only.yml`), and post-write verification during development.
- **`l10n/` isolation**: Localized UI strings, HUD labels, weapon display names, and translated tutorials belong exclusively under `l10n/`. Within `l10n/`, `l10n/README.md` and `l10n/ui/en.json` remain canonical English and are force-checked by `tools/check_english_only.py`. Runtime locale selection uses `pe_i18n`, falling back to English (`en`).
