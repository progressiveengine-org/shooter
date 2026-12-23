# Shooter

C++26 shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose & Ecosystem Separation

`shooter` develops clean-room (`AGPL-3.0-only`) combat, spatial, and networking foundations for future fun and online/MMO-scale shooter games without duplicating work across sibling repositories:

- **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** — core 3D runtime, C++26 foundation, and additive opt-in upgrades (3D spatial audio + RIFF/WAVE decoder, binary WebSocket frames, `pe_sdl`, and upcoming `pe_spatial`, `pe_net`, hybrid `SkinnedMesh`).
- **[DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)** — vehicles, road networks, large-world streaming, and interior-modeled `.glb` buildings (e.g. multi-story parking structures tagged with `FS_COLLIDER` / `FS_DRIVABLE`).
- **[Body Simulator](https://github.com/progressiveengine-org/body-simulator)** — living character embodiment (FPS/TPS locomotion, running, falling, death, first-person viewmodel, IK/grips, trauma physiology, baseline agent AI). Connected via `ICharacterProxy`.
- **[Material Simulator](https://github.com/progressiveengine-org/material-simulator)** — universal material registry (`pe_materials`), exterior/terminal ballistics, armor penetration, spallation, and structural fracture (`pe_physics_mat`). Connected via `IImpactBallistics` and `MaterialSurfaceId`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) for the full clean-room technical specification and milestone roadmap.

## Implemented Core Modules (Steps 1–3)

- `src/core/shooter_types.hpp` — shared Y-up double-precision math, collision layers, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `IImpactBallistics`, and `ICharacterProxy` contracts.
- `src/spatial/bvh3d.{hpp,cpp}` — allocation-free 3D binned-SAH BVH with layer masks, `raycast`, `raycastAll`, `anyHit`, analytic `sweepSphere`, `overlapAabb`, and direct Progressive Engine `BufferGeometry` / `gltf::Model` (`FS_COLLIDER`/`FS_DRIVABLE`) ingestion.
- `src/weapons/weapon_core.{hpp,cpp}` — deterministic fixed-tick weapon state machine (carbine, pistol, DMR), fire modes (`Semi`/`Burst`/`Auto`), `+1` chambered tactical vs empty reloads, ADS, and recoil/spread impulses.
- `src/combat/ballistics_and_grenades.{hpp,cpp}` — SoA ballistic `ProjectilePool` (drag, gravity, multi-wall penetration, ricochet via `IImpactBallistics`) and 3D bouncing `GrenadeSim` with BVH cover-occluded blast damage.
- `src/net/{bitstream,hitbox_history,sim_loopback}.{hpp,cpp}` — compact binary bitstream (~29.5 B/entity full snapshots), 12-capsule humanoid proxy & circular `HitboxHistory`, headless 60 Hz `AuthoritativeCellWorld` with RTT Lag Compensation and AoI filtering, `LoopbackNetChannel`, and `PredictedClient`.
- `src/net/{udp_transport,net_protocol,dedicated_server}.{hpp,cpp}` & `src/app/shooter_server_main.cpp` — non-blocking IPv4 UDP transport, delta-compressed binary snapshots (~9 B/unchanged entity), combat event replication, live headless **`sh_server`**, and `UdpShooterClient` (verified on 2-client matches and 200-entity MMO stress benchmarks).
- `src/net/cell_cluster.{hpp,cpp}` — clean-room multi-cell MMO spatial sharding coordinator (`Cell` partitioning, boundary `GhostEntity` mirroring, hysteresis-guarded seamless player handoff, cross-cell ballistic projectile transfer, and dynamic X-boundary load rebalancing).
- `src/ai/tactical_ai_alife.{hpp,cpp}` — BVH-aware `TacticalCombatBrain` (`Patrol`/`SeekCover`/`PeekAndFire`/`Suppress`/`ReloadInCover`/`Flank` + cover-flushing grenades) and persistent offline/online `ALifeWorldSimulator` with faction skirmishes and hysteresis materialization.
- `src/render/{combat_vfx,combat_hud,pe_shooter_scene}.{hpp,cpp}` & `src/app/shooter_sandbox_main.cpp` — hybrid GPU `fs::SkinnedMesh` targets (`AnimationMixer` + procedural flinch blending), instanced impact decals/particles/tracers, dynamic muzzle/explosion `PointLight`, 3D spatial combat audio via `fs::audio::SpatialAudioEngine`, vector `CombatHudRenderer` over `fs::sdlOverlayHook`, optional `--glb <path.glb>` level loading, and live UDP multiplayer (`--connect host:port`) in **`sh_sandbox`**.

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

### Running Dedicated Server (`sh_server`) + Interactive 3D Client (`sh_sandbox`)

```bash
# Terminal 1: launch headless authoritative UDP server
./build/sh_server --port 27015 --bots 3 --aoi 120

# Terminal 2 (and 3 for multiplayer): connect SDL3 + GLES3 client with 3D spatial audio
./build/sh_sandbox --connect 127.0.0.1:27015

# Or run standalone local loopback mode (with optional GLB building):
./build/sh_sandbox
./build/sh_sandbox --glb /path/to/building.glb
```

Controls: `WASD` move, `Shift` sprint, `Ctrl` crouch, `Space` jump, click window to lock mouse, `LMB` fire, `RMB` ADS, `R` reload, `G` throw grenade, `B` fire mode, `1`/`2` switch weapon, `P` cycle emulated RTT (`0 / 50 / 150 ms` in loopback mode), `H` toggle live + rewound server hitbox overlay, `T` spawn A-Life Raider squad, `L` toggle A-Life simulation, `Esc` release pointer / quit.
