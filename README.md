# Shooter

C++26 shooter game mechanics laboratory and MMO-scale gameplay/networking incubator built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose & Ecosystem Separation

`shooter` develops clean-room (`AGPL-3.0-only`) combat, spatial, and networking foundations for future fun and online/MMO-scale shooter games without duplicating work across sibling repositories:

- **[Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)** — core 3D runtime, C++26 foundation, and additive opt-in upgrades (`pe_spatial`, `pe_net`, 3D `pe_audio`, hybrid `SkinnedMesh`).
- **[DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)** — vehicles, road networks, large-world streaming, and interior-modeled `.glb` buildings (e.g. multi-story parking structures tagged with `FS_COLLIDER` / `FS_DRIVABLE`).
- **[Body Simulator](https://github.com/progressiveengine-org/body-simulator)** — living character embodiment (FPS/TPS locomotion, running, falling, death, first-person viewmodel, IK/grips, trauma physiology, baseline agent AI). Connected via `ICharacterProxy`.
- **[Material Simulator](https://github.com/progressiveengine-org/material-simulator)** — universal material registry (`pe_materials`), exterior/terminal ballistics, armor penetration, spallation, and structural fracture (`pe_physics_mat`). Connected via `IImpactBallistics` and `MaterialSurfaceId`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md) for the full clean-room technical specification and milestone roadmap.

## Step-1 Core Modules

- `src/core/shooter_types.hpp` — shared Y-up double-precision math, collision layers, `MaterialSurfaceId`, `HitZone`, `InputCmd`, `IImpactBallistics`, and `ICharacterProxy` contracts.
- `src/spatial/bvh3d.{hpp,cpp}` — allocation-free 3D binned-SAH BVH with layer masks, `raycast`, `raycastAll`, `anyHit`, analytic `sweepSphere`, `overlapAabb`, and direct Progressive Engine `BufferGeometry` / `gltf::Model` (`FS_COLLIDER`/`FS_DRIVABLE`) ingestion.
- `src/weapons/weapon_core.{hpp,cpp}` — deterministic fixed-tick weapon state machine (carbine, pistol, DMR), fire modes (`Semi`/`Burst`/`Auto`), `+1` chambered tactical vs empty reloads, ADS, and recoil/spread impulses.
- `src/combat/ballistics_and_grenades.{hpp,cpp}` — SoA ballistic `ProjectilePool` (drag, gravity, multi-wall penetration, ricochet via `IImpactBallistics`) and 3D bouncing `GrenadeSim` with BVH cover-occluded blast damage.
- `src/net/{bitstream,hitbox_history,sim_loopback}.{hpp,cpp}` — compact binary bitstream (~29.5 B/entity snapshots), 12-capsule humanoid proxy & circular `HitboxHistory`, headless 60 Hz `AuthoritativeCellWorld` with RTT Lag Compensation and AoI filtering, `LoopbackNetChannel` (latency/jitter/loss), and `PredictedClient` (prediction + reconciliation).
- `src/render/pe_shooter_scene.{hpp,cpp}` & `src/app/shooter_sandbox_main.cpp` — multi-story 3D range arena bridging BVH + Progressive Engine scene graph, optional `--glb <path.glb>` level loading, and interactive SDL3 + GLES3 `sh_sandbox`.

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

### Running the Interactive 3D Shooting Range (`sh_sandbox`, requires SDL3)

```bash
./build/sh_sandbox
# Optionally load any interior-modeled glTF/GLB building directly into the arena & 3D BVH:
./build/sh_sandbox --glb /path/to/building.glb
```

Controls: `WASD` move, `Shift` sprint, `Ctrl` crouch, `Space` jump, click window to lock mouse, `LMB` fire, `RMB` ADS, `R` reload, `G` throw grenade, `B` fire mode, `1`/`2` switch weapon, `P` cycle emulated RTT (`0 / 50 / 150 ms`), `H` toggle live + rewound server hitbox overlay, `Esc` release pointer / quit.
