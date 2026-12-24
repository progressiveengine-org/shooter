# Shooter

C++26 shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose & Ecosystem Separation

`shooter` develops clean-room (`AGPL-3.0-only`) combat, spatial, and networking foundations for future fun and online/MMO-scale shooter games without duplicating work across sibling repositories:

- **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** — core 3D runtime, C++26 foundation, and additive opt-in upgrades (3D spatial audio + RIFF/WAVE decoder, binary WebSocket frames, `pe_sdl`, hybrid GPU `SkinnedMesh` + `AnimationMixer`, `pe_spatial` BVH3D + 3D multi-floor `NavMesh3D`, `pe_engine` `DayNightSky` + `BeamSpotlightRig` graduated from DriveSim, `pe_net` BitStream/UDP, and rebindable `ActionMap`).
- **[DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)** — vehicles, road networks, large-world streaming, and interior-modeled `.glb` buildings (e.g. multi-story parking structures tagged with `FS_COLLIDER` / `FS_DRIVABLE`).
- **[Body Simulator](https://github.com/progressiveengine-org/body-simulator)** — living character embodiment (FPS/TPS locomotion, running, falling, death, first-person viewmodel, IK/grips, trauma physiology, baseline agent AI). Connected via `ICharacterProxy` and `BodySimRigAdapter`.
- **[Material Simulator](https://github.com/progressiveengine-org/material-simulator)** — universal material registry (`pe_materials`), exterior/terminal ballistics, armor penetration, spallation, and structural fracture (`pe_physics_mat`). Connected via `IImpactBallistics`, `MaterialSurfaceId`, and `CalibratedBallisticsAdapter`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) for the full clean-room technical specification and milestone roadmap.

## Implemented Core Modules (Steps 1-8)

- `src/core/shooter_types.hpp` — shared Y-up double-precision math, collision layers, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `IImpactBallistics`, and `ICharacterProxy` contracts.
- `src/spatial/bvh3d.{hpp,cpp}` & `src/spatial/parkhaus_glb.{hpp,cpp}` — allocation-free 3D binned-SAH BVH with layer masks, `raycast`, `raycastAll`, `anyHit`, analytic `sweepSphere`, `overlapAabb`, Progressive Engine `BufferGeometry` / `gltf::Model` (`FS_COLLIDER`/`FS_DRIVABLE`) ingestion (graduated to `pe_spatial`), plus a UV-mapped, interior-lit 4-story DriveSim-compatible Parkhaus glTF 2.0 `.glb` arena (`EG`, `OG1`, `OG2`, `Roof`, 3 walkable ramps, concrete pillars, glass stairwells, steel ramp rails).
- `src/weapons/weapon_core.{hpp,cpp}` — deterministic fixed-tick weapon state machine including default **Bolt-Action 7.62x54R** (`presetBoltRifle762`, manual `BoltCycling`, condition wear & `Jammed`/`ClearingJam` mechanics, breath-hold sight sway), Carbine 5.56, Pistol 9mm, and DMR 7.62.
- `src/combat/ballistics_and_grenades.{hpp,cpp}` — SoA ballistic `ProjectilePool` (drag, gravity, multi-wall penetration, ricochet via `IImpactBallistics`) and 3D bouncing `GrenadeSim` with BVH cover-occluded blast damage.
- `src/net/{bitstream,hitbox_history,sim_loopback,client_interp}.{hpp,cpp}` — compact binary bitstream (~29.5 B/entity full snapshots, graduated to `pe_net`), walkable slope & step-up kinematics, 12-capsule humanoid proxy & circular `HitboxHistory`, headless 60 Hz `AuthoritativeCellWorld` with RTT Lag Compensation and AoI filtering, `LoopbackNetChannel`, `PredictedClient`, and buffered `SnapshotInterpolator`.
- `src/net/{udp_transport,net_protocol,dedicated_server,ws_bridge}.{hpp,cpp}` & `src/app/shooter_server_main.cpp` — non-blocking IPv4 UDP transport (graduated to `pe_net`), RFC 6455 binary WebSocket crossplay bridge (`--ws-port`) + `WsShooterClient`, delta-compressed binary snapshots (~9 B/unchanged entity), combat event replication, live headless **`sh_server`**, and `UdpShooterClient`.
- `src/net/{cell_cluster,mmo_cluster_net,cluster_dashboard,match_replay}.{hpp,cpp}`, `src/app/{shooter_base_router_main,shooter_cell_node_main}.cpp`, & `deploy/` — clean-room multi-cell MMO spatial sharding (`CellClusterCoordinator`), multi-process socket-connected **`sh_router`** (`BaseAppRouter` with UDP, `--ws-port` WebSocket crossplay, `--dashboard-port` live HTML5 Canvas2D ClusterOps web dashboard + `/api/state` JSON, 2D `2x2` X+Z boundary rebalancing, and atomic `PlayerStashStore`) + **`sh_cell_node`** (`CellAppNode`) cluster, production Docker + Caddy WSS deploy bundle (`deploy/`), and binary `MatchReplayRecorder` / `MatchReplayPlayer`.
- `src/ai/tactical_ai_alife.{hpp,cpp}` — BVH-aware `TacticalCombatBrain` (`Patrol`/`SeekCover`/`PeekAndFire`/`Suppress`/`ReloadInCover`/`Flank` + multi-floor cover/LOS + cover-flushing grenades) and persistent offline/online `ALifeWorldSimulator` with faction skirmishes and hysteresis materialization.
- `src/gameplay/{inventory_and_modes,squad_and_tactical,mod_pack,safe_zone_and_world,economy_and_gunsmith,respawn_and_stealth}.{hpp,cpp}` — `PlayerInventory`, `WorldLootRegistry`, `GameModeController` (`Domination` & `Extraction`), `SquadCoordinator` (3D pings), `TacticalUtilitySystem` (smoke clouds, flashbangs, near-miss suppression), JSON `ModPackLoader`, `WorldCombatDirector` (permanent spawn `SafeZoneVolume`, chain-reaction `ExplosiveBarrel`s, `BreakableGlassPanel`s, multi-floor `NavMesh3D`-guided & `StealthSensorModel`-aware `TacticalCombatBrain` bots), `TraderService` + `WarehouseRegistry` + `WorldCrateRegistry` + `ParcelMailBox` (P2P parcels, COD, postage, expiry, Gear Insurance returns) + `GunsmithService` (field cleaning, Safe Zone bench repair, attachment swaps) + `AmmoType` (`FMJ/AP/HP/Tracer`) & `50/100/200/300 m` optic zeroing, and `RespawnSystem` (Downed/Bleedout + ally revive, Safe Camp / Field Clinic / deployable Squad Rally Beacons, 3 s spawn grace).
- `src/adapters/ecosystem_bridges.{hpp,cpp}` — drop-in ecosystem adapters: `CalibratedBallisticsAdapter` and `BodySimRigAdapter`.
- `src/render/{combat_vfx,combat_hud,weapon_viewmodel,pe_shooter_scene}.{hpp,cpp}`, `tools/bake_icons.cpp`, `assets/`, `src/app/shooter_sandbox_main.cpp`, & `src/app/shooter_web_main.cpp` + `web/{index.html,sw.js}` — CC0 Poly Haven PBR concrete/asphalt/metal textures and 3D models (`bolt_action_rifle_7_62.glb` with articulated bolt/scope/trigger nodes, `barrel_explosive.glb`, `ammo_box.glb`, `medical_box.glb`, `old_gas_mask.glb`, `binoculars.glb`, `fish_knife.glb`), 16 GPU-baked `128x128` studio PNG inventory icons, first-person `WeaponViewmodelRig` with spinning brass shells & 4x MIL-DOT scope overlay (with live zeroing & ammo readouts), `DayNightSky` + `BeamSpotlightRig` flashlight + NVG phosphor overlay, 3D smoke/pings/safe-zone ring, interactive Multi-Beacon Respawn screen, and 4-tab clickable `5x4` Grid Modal (`BACKPACK` / `STASH` / `TRADER` / `MAIL` + Clean/Repair/Insure/Send Mail) in both **`sh_sandbox`** and GitHub Pages WebAssembly (`https://progressiveengine-org.github.io/shooter/`).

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

# Or launch a 2-cell distributed MMO cluster over UDP sockets + live ClusterOps dashboard:
./build/sh_router --client-port 27015 --cluster-port 28000 --ws-port 27016 --dashboard-port 8088 --loopback
./build/sh_cell_node --cell-id 0 --router 127.0.0.1:28000 --min-x -100 --max-x 0 --loopback
./build/sh_cell_node --cell-id 1 --router 127.0.0.1:28000 --min-x 0 --max-x 100 --loopback
# Open http://127.0.0.1:8088/ for live ClusterOps cell map, or see deploy/README.md for Docker + Caddy WSS.

# Terminal 2: connect native SDL3 + GLES3 client with 3D spatial audio (UDP)
./build/sh_sandbox --connect 127.0.0.1:27015

# Or run standalone local loopback mode (4-story Parkhaus GLB, Extraction, or custom GLB):
./build/sh_sandbox --parkhaus --mode domination
./build/sh_sandbox --parkhaus --mode extraction
./build/sh_sandbox --glb /path/to/building.glb

# Browser WebAssembly build (live deployment: https://progressiveengine-org.github.io/shooter/):
emcmake cmake -S . -B build-web -G Ninja -DSH_TESTS=OFF -DSH_SANDBOX=OFF
cmake --build build-web -j4
# Open ?map=parkhaus&mode=extraction&time=night or ?connect=ws://127.0.0.1:27016
```

Controls: `WASD` move, `Shift` sprint / hold breath (ADS), `Ctrl` crouch, `Space` jump / respawn, click window to lock mouse, `LMB` fire (or Use/Equip/Buy/Claim in Modal), `RMB` ADS (or Drop/Sell item), `R` reload / clear jam, `G` throw grenade, `B` fire mode, `1`/`2`/`3` Bolt 7.62 / Carbine 5.56 / Pistol 9mm (or select Respawn Beacon when KIA), `E` search crate / pick up loot, `F` cycle attachments, `Y` cycle ammo type (`FMJ/AP/HP/Tracer`), `[`/`]` or `PgUp`/`PgDn` optic zeroing (`50/100/200/300 m`), `O` cycle Day/Night (`Noon/Dusk/Night/Dawn`), `K` weapon flashlight, `N` NVG, `V` deploy Squad Rally Beacon, `4` armor plate, `5` medkit, `Z` 3D squad ping, `X` deploy smoke, `C` flashbang, `Tab`/`I` 4-tab modal (`BACKPACK/STASH/TRADER/MAIL` + Clean/Repair/Insure/Send), `M` switch Domination/Extraction mode, `P` cycle emulated RTT, `H` hitbox overlay, `T`/`L` A-Life controls, `Esc` close overlay / release pointer / quit.
