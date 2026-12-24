# Shooter

C++26 shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose & Ecosystem Separation

`shooter` develops clean-room (`AGPL-3.0-only`) combat, spatial, and networking foundations for future fun and online/MMO-scale shooter games without duplicating work across sibling repositories:

- **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** — core 3D runtime, C++26 foundation, and additive opt-in upgrades (3D spatial audio + RIFF/WAVE decoder, binary WebSocket frames, `pe_sdl`, hybrid GPU `SkinnedMesh` + `AnimationMixer`, `pe_spatial` BVH3D, `pe_net` BitStream/UDP, and rebindable `ActionMap`).
- **[DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)** — vehicles, road networks, large-world streaming, and interior-modeled `.glb` buildings (e.g. multi-story parking structures tagged with `FS_COLLIDER` / `FS_DRIVABLE`).
- **[Body Simulator](https://github.com/progressiveengine-org/body-simulator)** — living character embodiment (FPS/TPS locomotion, running, falling, death, first-person viewmodel, IK/grips, trauma physiology, baseline agent AI). Connected via `ICharacterProxy` and `BodySimRigAdapter`.
- **[Material Simulator](https://github.com/progressiveengine-org/material-simulator)** — universal material registry (`pe_materials`), exterior/terminal ballistics, armor penetration, spallation, and structural fracture (`pe_physics_mat`). Connected via `IImpactBallistics`, `MaterialSurfaceId`, and `CalibratedBallisticsAdapter`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) for the full clean-room technical specification and milestone roadmap.

## Implemented Core Modules (Steps 1-6)

- `src/core/shooter_types.hpp` — shared Y-up double-precision math, collision layers, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `IImpactBallistics`, and `ICharacterProxy` contracts.
- `src/spatial/bvh3d.{hpp,cpp}` & `src/spatial/parkhaus_glb.{hpp,cpp}` — allocation-free 3D binned-SAH BVH with layer masks, `raycast`, `raycastAll`, `anyHit`, analytic `sweepSphere`, `overlapAabb`, Progressive Engine `BufferGeometry` / `gltf::Model` (`FS_COLLIDER`/`FS_DRIVABLE`) ingestion (graduated to `pe_spatial`), plus a self-contained 4-story DriveSim-compatible Parkhaus glTF 2.0 `.glb` generator/arena (`EG`, `OG1`, `OG2`, `Roof`, 3 walkable ramps, concrete cover pillars, penetrable glass stairwells, ricocheting steel ramp rails).
- `src/weapons/weapon_core.{hpp,cpp}` — deterministic fixed-tick weapon state machine (carbine, pistol, DMR), fire modes (`Semi`/`Burst`/`Auto`), `+1` chambered tactical vs empty reloads, ADS, and recoil/spread impulses.
- `src/combat/ballistics_and_grenades.{hpp,cpp}` — SoA ballistic `ProjectilePool` (drag, gravity, multi-wall penetration, ricochet via `IImpactBallistics`) and 3D bouncing `GrenadeSim` with BVH cover-occluded blast damage.
- `src/net/{bitstream,hitbox_history,sim_loopback,client_interp}.{hpp,cpp}` — compact binary bitstream (~29.5 B/entity full snapshots, graduated to `pe_net`), walkable slope & step-up kinematics, 12-capsule humanoid proxy & circular `HitboxHistory`, headless 60 Hz `AuthoritativeCellWorld` with RTT Lag Compensation and AoI filtering, `LoopbackNetChannel`, `PredictedClient`, and buffered `SnapshotInterpolator` (shortest-arc angular blending + bounded dead-reckoning extrapolation).
- `src/net/{udp_transport,net_protocol,dedicated_server,ws_bridge}.{hpp,cpp}` & `src/app/shooter_server_main.cpp` — non-blocking IPv4 UDP transport (graduated to `pe_net`), RFC 6455 binary WebSocket crossplay bridge (`--ws-port`) + `WsShooterClient`, delta-compressed binary snapshots (~9 B/unchanged entity), combat event replication, live headless **`sh_server`**, and `UdpShooterClient`.
- `src/net/{cell_cluster,mmo_cluster_net,match_replay}.{hpp,cpp}` & `src/app/{shooter_base_router_main,shooter_cell_node_main}.cpp` — clean-room multi-cell MMO spatial sharding (`CellClusterCoordinator`) and multi-process socket-connected **`sh_router`** (`BaseAppRouter` with both UDP and `--ws-port` WebSocket clients, 2D `2x2` X+Z boundary rebalancing, and atomic persistent `PlayerStashStore`) + **`sh_cell_node`** (`CellAppNode`) cluster, plus binary `MatchReplayRecorder` / `MatchReplayPlayer` for deterministic Killcam & netcode auditing.
- `src/ai/tactical_ai_alife.{hpp,cpp}` — BVH-aware `TacticalCombatBrain` (`Patrol`/`SeekCover`/`PeekAndFire`/`Suppress`/`ReloadInCover`/`Flank` + multi-floor cover/LOS + cover-flushing grenades) and persistent offline/online `ALifeWorldSimulator` with faction skirmishes and hysteresis materialization.
- `src/gameplay/{inventory_and_modes,squad_and_tactical,mod_pack}.{hpp,cpp}` — `PlayerInventory` with ammo pooling, timed armor plates & medkits, live `AttachmentKind` stat stacking, `WorldLootRegistry`, `GameModeController` (`Domination` & `Extraction`), `SquadCoordinator` (BVH-raycasted 3D squad pings), `TacticalUtilitySystem` (LOS-blocking smoke clouds, BVH-occluded flashbangs, near-miss suppression), and data-driven JSON `ModPackLoader` (`--mod`) with deterministic FNV-1a manifest hashing.
- `src/adapters/ecosystem_bridges.{hpp,cpp}` — drop-in ecosystem adapters: `CalibratedBallisticsAdapter` (material-simulator calibrated De Marre / Recht-Ipson / ceramic dwell penetration & ricochet) and `BodySimRigAdapter` (20-joint humanoid rig -> 12 hitboxes + procedural bone matrix sync into `fs::Skeleton`).
- `src/render/{combat_vfx,combat_hud,pe_shooter_scene}.{hpp,cpp}`, `src/app/shooter_sandbox_main.cpp`, & `src/app/shooter_web_main.cpp` + `web/{index.html,sw.js}` — hybrid GPU `fs::SkinnedMesh` targets, instanced decals/particles/tracers, dynamic muzzle/explosion `PointLight`, 3D objective rings / extraction beacons / floating loot crates, 3D spatial combat audio, rebindable `fs::input::ActionMap` (`pe_input`), dark-olive **Tactical Survival MMO HUD** (360-deg compass, minimap radar, squad frame, 6-slot quick-access hotbar, tabbed combat/system log, weapon/caliber telemetry, flash/suppression VFX, and toggleable `Tab`/`I` grid inventory & stash modal) in both **`sh_sandbox`** and GitHub Pages WebAssembly (`https://progressiveengine-org.github.io/shooter/`).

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

### Running Dedicated Server (`sh_server`), Multi-Process MMO Cluster, & Clients

```bash
# Terminal 1: launch headless authoritative UDP + WebSocket crossplay server
./build/sh_server --port 27015 --ws-port 27016 --bots 3 --aoi 120

# Or launch a 2-cell distributed MMO cluster over UDP sockets:
./build/sh_router --client-port 27015 --cluster-port 28000 --loopback
./build/sh_cell_node --cell-id 0 --router 127.0.0.1:28000 --min-x -100 --max-x 0 --loopback
./build/sh_cell_node --cell-id 1 --router 127.0.0.1:28000 --min-x 0 --max-x 100 --loopback

# Terminal 2: connect native SDL3 + GLES3 client with 3D spatial audio (UDP)
./build/sh_sandbox --connect 127.0.0.1:27015

# Or run standalone local loopback mode (4-story Parkhaus GLB, Extraction, or custom GLB):
./build/sh_sandbox --parkhaus --mode domination
./build/sh_sandbox --parkhaus --mode extraction
./build/sh_sandbox --glb /path/to/building.glb

# Browser WebAssembly build (live deployment: https://progressiveengine-org.github.io/shooter/):
emcmake cmake -S . -B build-web -G Ninja -DSH_TESTS=OFF -DSH_SANDBOX=OFF
cmake --build build-web -j4
# Open ?map=parkhaus&mode=extraction or ?connect=ws://127.0.0.1:27016
```

Controls: `WASD` move, `Shift` sprint, `Ctrl` crouch, `Space` jump, click window to lock mouse, `LMB` fire, `RMB` ADS, `R` reload, `G` throw grenade, `B` fire mode, `1`/`2` switch weapon, `E` pick up loot, `F` cycle weapon attachments, `4` insert armor plate, `5` use medkit, `Z` 3D squad ping, `X` deploy smoke, `C` flashbang, `Tab`/`I` grid inventory & stash, `M` switch Domination/Extraction mode, `P` cycle emulated RTT (`0 / 50 / 150 ms` in loopback mode), `H` toggle live + rewound server hitbox overlay, `T` spawn A-Life Raider squad, `L` toggle A-Life simulation, `Esc` close inventory / release pointer / quit.
