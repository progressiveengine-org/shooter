# Shooter

C++26 shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose & Ecosystem Separation

`shooter` develops clean-room (`AGPL-3.0-only`) combat, spatial, and networking foundations for future fun and online/MMO-scale shooter games without duplicating work across sibling repositories:

- **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** — core 3D runtime, C++26 foundation, and additive opt-in upgrades (3D spatial audio + RIFF/WAVE decoder, binary WebSocket frames, `pe_sdl`, hybrid GPU `SkinnedMesh` + `AnimationMixer`, `pe_spatial` BVH3D, `pe_net` BitStream/UDP, and rebindable `ActionMap`).
- **[DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)** — vehicles, road networks, large-world streaming, and interior-modeled `.glb` buildings (e.g. multi-story parking structures tagged with `FS_COLLIDER` / `FS_DRIVABLE`).
- **[Body Simulator](https://github.com/progressiveengine-org/body-simulator)** — living character embodiment (FPS/TPS locomotion, running, falling, death, first-person viewmodel, IK/grips, trauma physiology, baseline agent AI). Connected via `ICharacterProxy` and `BodySimRigAdapter`.
- **[Material Simulator](https://github.com/progressiveengine-org/material-simulator)** — universal material registry (`pe_materials`), exterior/terminal ballistics, armor penetration, spallation, and structural fracture (`pe_physics_mat`). Connected via `IImpactBallistics`, `MaterialSurfaceId`, and `CalibratedBallisticsAdapter`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) for the full clean-room technical specification and milestone roadmap.

## Implemented Core Modules (Steps 1-4)

- `src/core/shooter_types.hpp` — shared Y-up double-precision math, collision layers, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `IImpactBallistics`, and `ICharacterProxy` contracts.
- `src/spatial/bvh3d.{hpp,cpp}` — allocation-free 3D binned-SAH BVH with layer masks, `raycast`, `raycastAll`, `anyHit`, analytic `sweepSphere`, `overlapAabb`, and direct Progressive Engine `BufferGeometry` / `gltf::Model` (`FS_COLLIDER`/`FS_DRIVABLE`) ingestion (graduated to `pe_spatial`).
- `src/weapons/weapon_core.{hpp,cpp}` — deterministic fixed-tick weapon state machine (carbine, pistol, DMR), fire modes (`Semi`/`Burst`/`Auto`), `+1` chambered tactical vs empty reloads, ADS, and recoil/spread impulses.
- `src/combat/ballistics_and_grenades.{hpp,cpp}` — SoA ballistic `ProjectilePool` (drag, gravity, multi-wall penetration, ricochet via `IImpactBallistics`) and 3D bouncing `GrenadeSim` with BVH cover-occluded blast damage.
- `src/net/{bitstream,hitbox_history,sim_loopback}.{hpp,cpp}` — compact binary bitstream (~29.5 B/entity full snapshots, graduated to `pe_net`), 12-capsule humanoid proxy & circular `HitboxHistory`, headless 60 Hz `AuthoritativeCellWorld` with RTT Lag Compensation and AoI filtering, `LoopbackNetChannel`, and `PredictedClient`.
- `src/net/{udp_transport,net_protocol,dedicated_server,ws_bridge}.{hpp,cpp}` & `src/app/shooter_server_main.cpp` — non-blocking IPv4 UDP transport (graduated to `pe_net`), RFC 6455 binary WebSocket crossplay bridge (`--ws-port`) + `WsShooterClient`, delta-compressed binary snapshots (~9 B/unchanged entity), combat event replication, live headless **`sh_server`**, and `UdpShooterClient` (verified on 2-client native/browser crossplay matches and 200-entity MMO stress benchmarks).
- `src/net/cell_cluster.{hpp,cpp}` — clean-room multi-cell MMO spatial sharding coordinator (`Cell` partitioning, boundary `GhostEntity` mirroring, hysteresis-guarded seamless player handoff, cross-cell ballistic projectile transfer, and dynamic X-boundary load rebalancing).
- `src/ai/tactical_ai_alife.{hpp,cpp}` — BVH-aware `TacticalCombatBrain` (`Patrol`/`SeekCover`/`PeekAndFire`/`Suppress`/`ReloadInCover`/`Flank` + cover-flushing grenades) and persistent offline/online `ALifeWorldSimulator` with faction skirmishes and hysteresis materialization.
- `src/gameplay/inventory_and_modes.{hpp,cpp}` — weight- and slot-limited `Inventory` with ammo pooling and live `Attachment` stat stacking (`Suppressor`, `Optic2x`, `ExtendedMag`, `Compensator`, `Grip`) plus `DominationMode` (3-zone capture & ticket bleed) and `ExtractionMode` (loot crates, timed extraction zones, death loot drops).
- `src/adapters/ecosystem_bridges.{hpp,cpp}` — drop-in ecosystem adapters: `CalibratedBallisticsAdapter` (material-simulator calibrated penetration/ricochet/spallation + body armor classes `NIJ IIA`..`Level IV`) and `BodySimRigAdapter` (20-joint humanoid rig -> 12 hitboxes, procedural bone matrix export to `fs::Skeleton`, and locomotion/fall/ragdoll feedback).
- `src/render/{combat_vfx,combat_hud,pe_shooter_scene}.{hpp,cpp}`, `src/app/shooter_sandbox_main.cpp`, & `src/app/shooter_web_main.cpp` + `web/{index.html,sw.js}` — hybrid GPU `fs::SkinnedMesh` targets (`AnimationMixer` + procedural flinch blending), instanced impact decals/particles/tracers, dynamic muzzle/explosion `PointLight`, 3D spatial combat audio via `fs::audio::SpatialAudioEngine`, vector `CombatHudRenderer` over `fs::sdlOverlayHook`, optional `--glb <path.glb>` level loading, live native UDP multiplayer (`--connect host:port`) in **`sh_sandbox`**, and Emscripten WebGL 2 + WebSocket crossplay client in **`shooter_web`**.

## License

This project is licensed under **GNU Affero General Public License v3.0 only** (`AGPL-3.0-only`). See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).

## Repository Language Policy

All source code, comments, file paths, documentation, commit messages, and pull request metadata in this repository are strictly **English-only**, enforced locally via `.githooks` and in CI via `.github/workflows/english-only.yml`. Localized user-facing strings belong exclusively under `l10n/`.

Install local hooks right after cloning:

```bash
bash tools/install_hooks.sh
```

## Quick Start (Native Linux C++26)

```bash
git clone --recursive https://github.com/progressiveengine-org/shooter.git
cd shooter
bash tools/install_hooks.sh
cmake -B build -G Ninja -DSH_TESTS=ON -DSH_SANDBOX=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Running Dedicated Server (`sh_server`) + Native & Browser Crossplay Clients

```bash
# Terminal 1: launch headless authoritative UDP + WebSocket crossplay server
./build/sh_server --port 27015 --ws-port 27016 --bots 3 --aoi 120

# Terminal 2: connect native SDL3 + GLES3 client with 3D spatial audio (UDP)
./build/sh_sandbox --connect 127.0.0.1:27015

# Browser WebAssembly build (Emscripten 3.1.74+):
emcmake cmake -S . -B build-web -G Ninja -DSH_TESTS=OFF -DSH_SANDBOX=OFF
cmake --build build-web -j4
# Serve build-web/site/ over HTTP and open ?connect=ws://127.0.0.1:27016

# Or run standalone local loopback mode (with optional GLB building):
./build/sh_sandbox
./build/sh_sandbox --glb /path/to/building.glb
```

Controls: `WASD` move, `Shift` sprint, `Ctrl` crouch, `Space` jump, click window to lock mouse, `LMB` fire, `RMB` ADS, `R` reload, `G` throw grenade, `B` fire mode, `1`/`2` switch weapon, `P` cycle emulated RTT (`0 / 50 / 150 ms` in loopback mode), `H` toggle live + rewound server hitbox overlay, `T` spawn A-Life Raider squad, `L` toggle A-Life simulation, `Esc` release pointer / quit.
