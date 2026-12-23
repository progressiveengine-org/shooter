# Shooter

C++26 shooter game mechanics laboratory and engine prototyping repository built on [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine).

## Purpose

`shooter` is an incubator and testbed for core gameplay, physics, networking, and rendering mechanics required to build fun, scalable shooter games (up to online / MMO-scale shooters) on top of Progressive Engine, while co-evolving the engine cleanly without breaking sibling projects:

- [Progressive Engine](https://github.com/progressiveengine-org/progressive-engine)
- [DriveSim](https://github.com/drivesim-org/driving-simulator.cpp)
- [Body Simulator](https://github.com/progressiveengine-org/body-simulator)
- [Material Simulator](https://github.com/progressiveengine-org/material-simulator)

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
cmake -B build -G Ninja -DSH_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```
