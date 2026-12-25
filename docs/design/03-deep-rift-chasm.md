<!-- SPDX-License-Identifier: AGPL-3.0-only -->

# Deep Rift Chasm

The **Rift** is not a portal and not a loading scene. It is a real crack in the earth in **Waldau** (Kassel
industrial zone) that players can physically descend into -- and must climb back out of.

> In the Step 17 prototype the Rift floor lies at `Y = -14 m`. That is already playable depth with its own terrain,
> not visual scenery. Next it opens into a massive multi-tier underground complex.

## 1. Origin and nature of the Rift

The Rift appeared around ~2030 after the military ordered a test of an **antimatter micro-bomb** built on Bettenhausen
precision machine tools and staged in Waldau. At detonation, the **arcane wave from the destroyed First Artifact**
disrupted its magnetic containment. The blast tore the ground open in Kassel\'s industrial zone, creating the Rift
and seeding all anomalous biomes.

| Property | Value | Comment |
|---|---|---|
| Type | Physical crack in the earth | Not a teleport, not an instance |
| Location | Waldau, Kassel industrial zone | Epicenter of the test detonation |
| Cause | Arcane wave disrupting antimatter magnetic containment | Bettenhausen machine tools + First Artifact |
| Prototype depth | `Y = -14 m` | Playable level |
| Planned structure | Multi-tier underground complex | Multiple horizons, unique biomes |
| Role | Endgame zone | Raids of 6-8+ players |
| Entry | Descents from Waldau edge | Ramps, ladders, ziplines |
| Exit | Emergency lift-portal | Safety valve against getting stuck below |

## 2. Descent: choosing a path

Descending into the Rift is a raid\'s first tactical decision. Each route trades speed, noise, and risk.

| Path | Speed | Noise | Risk | Best for |
|---|---|---|---|---|
| Stone ramps | Medium | Low | Medium | Main squad route |
| Rock ladders | Slow | Low | High (falls) | Careful solo scouts |
| Tactical ziplines | Fast | Medium | Medium | Quick insertions |
| Player-built scaffolds | Customizable | High while building | Low once built | Clans with engineers |
| Emergency lift-portal | Instant | Loud | Low | Exit only, not entry |
| Low-gravity jump | Fast | Low | Very high | Arcane zone, experts only |

### 2.1. Stone ramps

The most honest path: wide sloped shelves winding down in serpentines. Slow but predictable, and wide enough to bring
heavy gear.

### 2.2. Rock ladders

Vertical runs with sparse rungs. They demand focus and punish haste, yet allow quiet descent outside main sightlines.

### 2.3. Tactical ziplines

Taut cables between tiers. Fast insertions, but visible: whoever holds the top sees everyone coming down.

### 2.4. Player-built scaffolds and anchors

Future Rift construction: scaffold chains, anchor pylons, decks. A clan can claim a route and prepare it for regular
raids. See [Building and Anomalous Physics](05-building-and-anomalous-physics.md).

### 2.5. Emergency lift-portal

A safety exit. It is not for entry -- it is for those who completed the job or lost their squad.
Design rule: **every raid must have a way back up, even if it is loud and obvious.**

## 3. What lies inside

The Rift is not one arena but a stack of horizons. In the prototype it is one level; in the plan it is layered with
distinct rules.

| Horizon | Depth (plan) | Rules | Inhabitants |
|---|---|---|---|
| Upper ledge | 0..-14 m | Normal gravity, sightlines | Sky hunters, patrols |
| Middle tiers | -14..-40 m | Radiation pockets | `PHANTOM`, `AEGIS-BREACHER` |
| Lower halls | -40..-70 m | Local low gravity | `GRAV-BEHEMOTH OVERLORD` |
| Deep nests | below -70 m | Mixed rules | `PSY-ARCHON COVEN`, `VOLT-STORM ALPHA DEN` |

### 3.1. Radiation pockets

Local radiation spots detectable by a counter and HUD glow. They divide rooms into safe spots and temporarily safe
windows.

### 3.2. Local low gravity

Gravity drops below surface values, so jumps stretch further and falls slow down (making them trickier). Some halls
almost float, turning combat into three-axis duels.

### 3.3. Anomalous nests

Points where rules from different zones blend: electricity in a stone hall, acid under low gravity. These yield the
best artifacts and the worst deaths.

## 4. Raid lairs (6-8+ players)

Endgame Rift content targets a **large coordinated group or clan**. It is not a "tough solo boss", but a role fight:
tank, control, damage, support, engineer.

| Lair | Boss | Combat style | Requirements | Reward |
|---|---|---|---|---|
| Gravity halls | `GRAV-BEHEMOTH OVERLORD` | Heavy, slow, breaks structures | Edge control, anchors, damage split | Gravity cores, heavy plates |
| Arcane sanctuary | `PSY-ARCHON COVEN` | Multiple targets, tether lines, portals | Line-of-sight blocks, mobility | Rune shards, catalysts |
| Electric lair | `VOLT-STORM ALPHA DEN` | Pack boss, arcs, grid blackouts | Shielding, timings, transformer routing | Capacitors, conductors, blueprints |

### 4.1. Gravity hall

Low gravity and collapsing shelves. The boss deals area blows, forcing the raid to move as one mechanism: laggers
fall, frontliners eat hits. Anchor pylons holding decks are priceless here.

### 4.2. Arcane sanctuary

Halls with rune portals and floating terraces. Bosses lock targets via tether lines: line of sight cuts both ways.
Raids break sightlines with screens and cover while portals turn retreat into a skill.

### 4.3. Electric lair

Multi-chamber pack boss den. Arcs in the air, wall transformers, tight corridors. Raids learn to use the grid: kill a
node, open a window.

### 4.4. The Union's Two Heavy Walking Mechs and the Apex Floor Monster

By ~2030, the Union has built **two large walking mechs** planned for deployment into the Deep Rift Chasm to subdue a
**rampaging apex Rift monster** that terrorizes explorers trying to study the Rift floor -- where environmental
conditions alone are already nearly unsurvivable. The mechs anchor the climactic raid assault, holding back the
boss's surges and clearing a corridor for squads and researchers.

## 5. Rewards and meaning

| Category | Drops | Goes to |
|---|---|---|
| Endgame gear | Top-tier weapons and armor | Direct use |
| Anomalous cores | Crafting components | Gunsmith, hideout bench, Allied Factory |
| Trophies | Unique proof items | Stash, clan showcase |
| Blueprints | Structure and module schematics | Building, clan infrastructure |
| Economy | Rare materials for sale | Baunatal traders |

The Rift is where **progress becomes visible**: a trophy in a clan hall proves the group cleared a specific lair.

## 6. Safety rules

- **There is always one exit.** Emergency lift-portal cannot be blocked by events.
- **Death in the Rift costs more than above.** Cargo is lost, account progress never is.
- **No "squad-only walls" at the entrance.** Solos can enter; difficulty scales with depth, not the threshold.
- **The Rift is visible outside.** Players always know where they are and how deep they went.
- **Radiation and gravity are readable.** Counter, sound, visual contour -- at least two warning channels per threat.

## 7. State and plans

| Element | State | Comment |
|---|---|---|
| Physical Rift to `Y = -14 m` | Implemented (Step 17) | Playable depth |
| Stone ramps and ladders | Implemented | Main descents |
| Tactical ziplines | Implemented | Fast insertion |
| Emergency lift-portal | Implemented | Safety exit |
| Multi-tier complex | Concept | Middle tiers, lower halls |
| Raid lairs (3 bosses) | Concept | `GRAV-BEHEMOTH OVERLORD`, `PSY-ARCHON COVEN`, `VOLT-STORM ALPHA DEN` |
| Union's two heavy walking mechs | Concept (~2030) | Planned deployment into the Deep Rift against the apex floor monster |
| In-Rift building | Concept | See [Building and Anomalous Physics](05-building-and-anomalous-physics.md) |
| Radiation pockets | Concept | Counter and threshold rules needed |

## 8. Open questions

- How many tiers make descent feel like an expedition rather than stairs?
- Should the Rift be shared by all or split into wings for different clans?
- How do we keep clans returning to the same lair without grinding?
- Does the Rift need its own seasonal state (e.g. anomaly tide)?
