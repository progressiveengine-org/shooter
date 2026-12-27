# Shooter

C++26 shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose & Ecosystem Separation

`shooter` develops clean-room (`AGPL-3.0-only`) combat, spatial, and networking foundations for future fun and online/MMO-scale shooter games without duplicating work across sibling repositories:

- **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** — core 3D runtime, C++26 foundation, and additive opt-in upgrades (3D spatial audio + RIFF/WAVE decoder + Combat Audio 2.0 `acoustics_env`, binary WebSocket frames, `pe_sdl`, hybrid GPU `SkinnedMesh` + `AnimationMixer`, `pe_core` graduated generic `ReplayTimeline` / `VisualPacker` / `ReplayPlayback` from DriveSim, `pe_spatial` BVH3D + 3D multi-floor `NavMesh3D` + `analyzeBuildingFloors` + `PortalCuller` + `LodChunkStreamer` + `CoverProbe` + `VerticalTraversalGraph` ladders/ziplines, `pe_engine` `DayNightSky` + `BeamSpotlightRig` + `DynamicWeather` + `SurfaceWetnessSystem` / micro-relief normal patch + `PostFxController` / `LightingGiPipeline` + `BeamArcPool` / `ShockwaveRingPool` procedural VFX + generic `DebugDrawer`, `pe_net` BitStream/UDP, and rebindable `ActionMap`).
- **[DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)** — vehicles, road networks, large-world streaming, and interior-modeled `.glb` buildings (e.g. multi-story parking structures tagged with `FS_COLLIDER` / `FS_DRIVABLE`).
- **[Body Simulator](https://github.com/progressiveengine-org/body-simulator)** — living character embodiment (FPS/TPS locomotion, running, falling, death, first-person viewmodel, IK/grips, trauma physiology, baseline agent AI). Connected via `ICharacterProxy` and `BodySimRigAdapter`.
- **[Material Simulator](https://github.com/progressiveengine-org/material-simulator)** — universal material registry (`pe_materials`), exterior/terminal ballistics, armor penetration, spallation, and structural fracture (`pe_physics_mat`). Connected via `IImpactBallistics`, `MaterialSurfaceId`, and `CalibratedBallisticsAdapter`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) for the full clean-room technical specification and milestone roadmap.

## Implemented Core Modules (Steps 1-16)

- `src/core/shooter_types.hpp` — shared Y-up double-precision math, collision layers, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `IImpactBallistics`, and `ICharacterProxy` contracts.
- `src/spatial/bvh3d.{hpp,cpp}` & `src/spatial/parkhaus_glb.{hpp,cpp}` — allocation-free 3D binned-SAH BVH with layer masks, `raycast`, `raycastAll`, `anyHit`, analytic `sweepSphere`, `overlapAabb`, Progressive Engine `BufferGeometry` / `gltf::Model` (`FS_COLLIDER`/`FS_DRIVABLE`) ingestion (graduated to `pe_spatial`), a UV-mapped 4-story Parkhaus glTF 2.0 `.glb` arena, plus real DriveSim **Baunatal ZOB interior Parkhaus** (`assets/models/bz_zob_parkhaus_interior.glb`) auto-probed via `fs::spatial::analyzeBuildingFloors(...)`.
- `src/weapons/weapon_core.{hpp,cpp}` — deterministic fixed-tick weapon state machine with 7 presets: default **Bolt-Action 7.62x54R** (`presetBoltRifle762`, manual `BoltCycling`, condition wear & `Jammed`/`ClearingJam`, breath-hold sight sway), Carbine 5.56, Pistol 9mm, DMR 7.62, **Shotgun 12G** (8-pellet deterministic buckshot cone + pump cycling), **SMG 9mm** (900 RPM), and **40mm HE Impact Grenade Launcher** (`detonate_on_impact`).
- `src/combat/ballistics_and_grenades.{hpp,cpp}` — SoA ballistic `ProjectilePool` (drag, gravity, multi-wall penetration, ricochet via `IImpactBallistics`) and 3D bouncing `GrenadeSim` with BVH cover-occluded blast damage.
- `src/net/{bitstream,hitbox_history,sim_loopback,client_interp}.{hpp,cpp}` — compact binary bitstream (~29.5 B/entity full snapshots, graduated to `pe_net`), walkable slope & step-up kinematics, 12-capsule humanoid proxy & circular `HitboxHistory`, headless 60 Hz `AuthoritativeCellWorld` with RTT Lag Compensation and AoI filtering, `LoopbackNetChannel`, `PredictedClient`, and buffered `SnapshotInterpolator`.
- `src/net/{udp_transport,net_protocol,dedicated_server,ws_bridge}.{hpp,cpp}` & `src/app/shooter_server_main.cpp` — non-blocking IPv4 UDP transport (graduated to `pe_net`), RFC 6455 binary WebSocket crossplay bridge (`--ws-port`) + `WsShooterClient`, delta-compressed binary snapshots (~9 B/unchanged entity), combat event replication, live headless **`sh_server`**, and `UdpShooterClient`.
- `src/net/{cell_cluster,mmo_cluster_net,cluster_dashboard,match_replay}.{hpp,cpp}`, `src/app/{shooter_base_router_main,shooter_cell_node_main}.cpp`, & `deploy/` — clean-room multi-cell MMO spatial sharding (`CellClusterCoordinator`), multi-process socket-connected **`sh_router`** (`BaseAppRouter` with UDP, `--ws-port` WebSocket crossplay, cross-cell `WorldSyncEvent` replication for crates/barrels/doors/breakers/squad-invites/trades/rally beacons/respawns and team-isolated `ChatMessage` (`ALL/SQUAD/TRADE`) across UDP+WS clients, `--dashboard-port` live HTML5 Canvas2D ClusterOps web dashboard + `/api/state` JSON, 2D `2x2` X+Z boundary rebalancing, and atomic `PlayerStashStore`) + **`sh_cell_node`** (`CellAppNode`) cluster, production Docker + Caddy WSS deploy bundle (`deploy/`), and binary `MatchReplayRecorder` / `MatchReplayPlayer`.
- `src/ai/tactical_ai_alife.{hpp,cpp}` — BVH-aware `TacticalCombatBrain` (`Patrol`/`SeekCover`/`PeekAndFire`/`Suppress`/`ReloadInCover`/`Flank` + multi-floor cover/LOS + cover-flushing grenades + `pe_spatial::CoverProbe` tactical corner/window cover-peek), **Squad Tactics AI 2.0** (`SquadTacticsCoordinator` + `SquadBlackboard` coordinating `Suppressor`/`Flanker`/`Sniper` roles, cover suppression pressure, 3D sniper scope glint, and light/sound/blackout hunting with bot flashlights & radio callouts), and persistent offline/online `ALifeWorldSimulator` with faction skirmishes and hysteresis materialization.
- `src/gameplay/{inventory_and_modes,squad_and_tactical,mod_pack,safe_zone_and_world,economy_and_gunsmith,respawn_and_stealth,quests_and_factions,dev_sandbox_and_anim,interactive_world,map_editor_and_gunsmith,tactical_movement,security_and_events,gadgets_and_recon,hideout_craft_market,squad_ai_and_contracts,cover_and_aperture,optics_and_ballistics2,vertical_and_breach,online_raid_ux,mobs_and_lairs}.{hpp,cpp}` — `PlayerInventory`, `WorldLootRegistry`, `GameModeController`, `SquadCoordinator`, `TacticalUtilitySystem`, JSON `ModPackLoader`, `WorldCombatDirector`, `TraderService` + `WarehouseRegistry` + `WorldCrateRegistry` + `ParcelMailBox` + `GunsmithService` + `AmmoType` (`FMJ/AP/HP/Tracer/Subsonic`) & optic zeroing, `RespawnSystem`, `QuestJournal` + `FactionReputationTracker` + 3D Safe-Zone NPCs, **Developer Sandbox Mode**, **Interactive Living Environment**, **3D Gunsmith Inspect Workbench**, **Scene Editor 2.0** (18 brushes including `WINDOW COVER`, `LADDER`, `ZIPLINE`, and Mob/Lair spawners + Export/Import JSON + Drag & Drop `.glb`), **Hardcore Tactical Movement**, **Security & Raid World Events**, **Tactical Gadgets & Recon**, **Hideout, Crafting & Flea Market** (incl. `Psy-Blocker`, `Anti-Shock`, and `Elite AP-Tungsten` crafts), **Allied AI Squadmate & Contracts**, **Tactical Cover & Window Aperture Shooting**, **Optics 2.0**, **Verticality & Breaching**, **Online Raid UX** (5 modes incl. `LAIR PURGE`, sorted Scoreboard, 3D Radio Pings), and **Unique-Ability Mobs, Boss Phases & Dynamic Lairs** (`MobsAndLairsSystem`: 7 distinct archetypes `PHANTOM`, `KINETIC`, `PSY-WEAVER`, `VOLT-PACK`, `ACID-HUSK`, `AEGIS-BREACHER`, and 3-phase `GRAV-BEHEMOTH` boss; destructible anomalous lairs; optical Codex scanning & Bestiary tab; mob trophies; and live A-Life Faction-vs-Mob wars).
- `src/adapters/ecosystem_bridges.{hpp,cpp}` — drop-in ecosystem adapters (`CalibratedBallisticsAdapter`, `BodySimRigAdapter` + `WeaponMountSlot` 20-joint skeleton bridge, `queryEcosystemLinkStatus()`) plus optional CMake sibling discovery hooks (`-DSH_WITH_BODY_SIM=ON`, `-DSH_WITH_MATERIAL_SIM=ON`).
- `src/render/{combat_vfx,combat_hud,weapon_viewmodel,third_person_rig,mob_3d_renderer,pe_shooter_scene}.{hpp,cpp}`, `tools/bake_icons.cpp`, `assets/`, `src/app/shooter_sandbox_main.cpp`, & `src/app/shooter_web_main.cpp` + `web/{index.html,sw.js}` — CC0 Poly Haven PBR textures/models + real DriveSim Baunatal ZOB Parkhaus GLB + Drag & Drop custom `.glb` buildings, 16 GPU-baked `128x128` studio PNG icons, `PostFxController` (`F4`: `CLASSIC / GI+BLOOM / ULTRA+FXAA`), `SurfaceWetnessSystem`, `LodChunkStreamer`, Combat Audio 2.0, **3D Killcam & Replay Viewer (`F10`)** powered by `pe_core`'s graduated `fs::replay::ReplayTimeline` / `ReplayPlayback` (scrubbing, slow-mo `0.25x..4x`, event markers, `Follow / 1P / FreeCam`), 6 selectable 3D first-person weapon rigs, **3D Gunsmith (`F2`)**, **Scene Editor 2.0 (`F3`)**, **Third-Person Operator Rig (`F5`)**, **Developer Sandbox Panel (`F1`)**, `DayNightSky` + `DynamicWeather` (`F6`) + **Gas Mask (`F7`)** + **Raid Events (`F8`)** + **Thermal (`F9`)** + **Raid Contract / Killhouse (`F11`)** + **Commo-Rose (`/`)**, and 7-tab clickable `5x4` Grid Modal (`BACKPACK / STASH / TRADER / MAIL / QUESTS / HIDEOUT / CRAFT-MKT`) with `localStorage` Fighter Profile persistence and Room Browser in both **`sh_sandbox`** and GitHub Pages WebAssembly (`https://progressiveengine-org.github.io/shooter/`).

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

# Or run standalone local loopback mode (Baunatal ZOB Parkhaus GLB, 4-story Parkhaus, Extraction, or custom GLB):
./build/sh_sandbox --baunatal --mode extraction
./build/sh_sandbox --parkhaus --mode domination
./build/sh_sandbox --glb /path/to/building.glb

# Browser WebAssembly build (live deployment: https://progressiveengine-org.github.io/shooter/):
emcmake cmake -S . -B build-web -G Ninja -DSH_TESTS=OFF -DSH_SANDBOX=OFF
cmake --build build-web -j4
# Open ?map=baunatal&mode=extraction, ?map=parkhaus&time=night, or ?connect=ws://127.0.0.1:27016
# Concept Art Archive on GitHub Pages: https://progressiveengine-org.github.io/shooter/concepts/ (Hannah: ?char=hannah, Kira: ?char=kira)
# Original Masters Releases:
# - Hannah (39 files, 291.7 MiB): https://github.com/progressiveengine-org/shooter/releases/tag/concepts-hannah-v1
# - Kira (24 files, 462.2 MiB): https://github.com/progressiveengine-org/shooter/releases/tag/concepts-kira-v1
```

Controls: `WASD` move, `Q`/`E` (hold) Lean Left/Right, `Shift` sprint / hold breath (ADS), `Ctrl` crouch (`Shift+Ctrl` Sprint-Slide, double-`Ctrl` or `.` Prone), `Alt`/`;` Mount Weapon/Bipod (`-65%` recoil & sway) / hold `Alt+LMB` in cover for head-sheltered Blind-Fire, `,` Check Mag, `Space` jump / vault fence / dismount ladder or zipline / respawn, click window to lock mouse, `LMB` fire (or Use/Equip/Buy/Upgrade/Craft in Modal), `RMB` ADS + Context Auto-Peek & Brace over window sills/corners (Mouse Wheel in ADS = LPVO `1x-6x` zoom, `T` in ADS = 45-deg Canted Sight), `U` Optiwand Snake Cam (under door / around corner), `Shift+E` Door Kick Breach, `E` (tap) interact / climb ladder / ride zipline, `R` reload / clear jam, `G` throw grenade, `B` fire mode, `1`/`2`/`3`/`6`/`7`/`8` Bolt 7.62 / Carbine 5.56 / Pistol 9mm / Shotgun 12G / SMG 9mm / 40mm HE Launcher, `9` Binoculars Rangefinder (`2x/4x/8x`), `0` FPV Recon Drone, `-` Laser Tripwire Mine, `=` Plant/Detonate Remote C4, `F` pick up floor weapon / cycle attachments, `F1` / `` ` `` Developer Sandbox, `F2` 3D Gunsmith, `F3` Scene Editor 2.0 (18 brushes incl. `WINDOW COVER`, `LADDER`, `ZIPLINE`, and Mob/Lair spawners, Export/Import JSON + Drag & Drop `.glb`), `F4` Post-FX (`CLASSIC/GI+BLOOM/ULTRA+FXAA`), `F5` Third-Person camera, `F6` Weather, `F7` Gas Mask, `F8` Raid Event (Airdrop / Boss), `F9` Thermal Vision, `F10` 3D Replay & Killcam Viewer (`Space` play/pause, `[`/`]` scrub, `V` cam, `B` speed), `F11` Multi-Stage Raid Contract (`Shift+F11` Killhouse Trial), `F12` (native) / `'` (browser) Squad Lobby & Scoreboard (incl. `LAIR PURGE`), `/` or `\` Commo-Rose Squad Orders (`1-6` incl. `BREACH & FLASH` for `ALPHA-2`), `J` Laser Sight, `Y` ammo type (`FMJ/AP/HP/TRACER/SUBSONIC`), `[`/`]` optic zeroing, `O` Day/Night, `K` flashlight, `N` NVG, `V` Squad Rally Beacon, `4` plate, `5` medkit, `Z` squad ping, `X` smoke, `C` flashbang, `Tab`/`I` 8-tab modal (`BACKPACK/STASH/TRADER/MAIL/QUESTS/HIDEOUT/CRAFT-MKT/BESTIARY`), `M` mode, `P` RTT, `H` hitboxes/NavMesh/Cover rays, `T`/`L` A-Life, `Esc` close / quit.
