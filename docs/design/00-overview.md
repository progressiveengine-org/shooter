<!-- SPDX-License-Identifier: AGPL-3.0-only -->

# Project Overview

`shooter` is a massively multiplayer **third-person shooter (with optional first-person play)** set in the open
Baunatal - Kassel corridor (~2030), built on **Progressive Engine**. A player enters the Zone as a hunter, mechanic,
and scavenger, and leaves it as an explorer of the anomalous tech-biomes that radiate from a physical rift in the earth
and reshape physics, time, and terrain.

The core idea of the project: **the world is dangerous not only because of enemies, but
because of physics**. Anomalous zones change gravity, carry electricity through the air,
spread toxic mist, and send out seismic waves, while the Temporal Anomaly rolls eras backward.
Building and repair here are not decoration on a base -- they are a way to move and a way to survive.

## 1. The project in one sentence

> An open Baunatal - Kassel valley corridor with a safe commune hub in the southwest, natural forest hunting, anomalous
> tech-biomes radiating from the Waldau Rift, and a Temporal Anomaly in central Kassel, where a solo player finds a
> trail, a squad finds a score, and a clan finds a raid into the Deep Rift.

## 2. The ~2030 Era and the Dual Catastrophe

Brief background (full details in [Lore, Factions and Vehicles](07-lore-factions-and-vehicles.md)):

- **First catastrophe (university):** in Kassel (Hollaendischer Platz), antimatter stabilization experiments produce
  the **First Artifact**; when it is later destroyed, its dispersed matter forms the **Arcane / Magic Biome** and emits
  a powerful arcane wave.
- **Second catastrophe (industrial zone):** an order for a military micro-antimatter bomb and the
  precision machine tools to build it (Bettenhausen / Waldau) ends when the arcane wave disrupts its magnetic containment.
  The test detonation tears open the ground in Waldau, creating the **Physical Rift Chasm** and all anomalous biomes.
- **Interference at the NW border of the Electric sector** creates the **Temporal Anomaly** spreading into central Kassel.

## 3. Place among the sibling projects

`shooter` lives next to three other studio projects and deliberately does **not** repeat
them. The borders are drawn by what is simulated in depth.

| Project | What it simulates deeply | What `shooter` takes | What `shooter` does not do |
|---|---|---|---|
| DriveSim | Vehicle physics, grip, suspension, road surface; photogrammetry-based city map | Transport as a tactical tool: ziplines, cargo lifts, extraction elevator, 25+ year old vehicles; post-apocalyptic transformation layer over the DriveSim base map | Does not simulate cars, tires, gearboxes, or road surfaces |
| body-simulator | Body model, anatomy, trauma, medicine | Applied hitboxes, damage zones, the "wounded" state and its effect on pacing | Does not build a full anatomical model or hour-by-hour medicine |
| material-simulator | Material behavior at sample and fracture level | Material as a gameplay tag: ricochet off basalt, penetration of thin steel | Does not compute stress, metal fatigue, or micro-fracture in real time |

The rule is simple: if a mechanic needs hour-by-hour domain simulation, it belongs to a
sibling project. `shooter` stays about **tactics, movement, and decisions under pressure**.

## 4. Design pillars

| Pillar | Essence | What it gives the player |
|---|---|---|
| Open Baunatal - Kassel corridor (~2030) | Conceptual prototype at ~1:4..1:6 scale with an expanded boundary giving Natural Biome ~65% | One continuous world that grows through `CellCluster` instead of "levels" |
| Baunatal hub and Checkpoint | Compact repopulated core (Altenbauna / ZOB) under city truce; free Zone rules past the Checkpoint | A return point where risk turns into progress |
| Baunatal Allied Factory | Communal/open facility at the east edge of Baunatal: craft personally or trade/commission/borrow from masters | Robots, drones, exo-armor, special weapons, and expedition gear |
| Seasonal hunting and natural biome (~65%) | Habichtswald / Baunsberg and overgrown Kassel parks with four seasons and fauna | A calm, honest resource loop; wildlife in progress (Step 18) |
| Anomalous tech-biomes and the Rift | Waldau (Rift), Bettenhausen (metal), Kraftwerk Kassel (electric), southern runoff (acid), campus (arcane), quarry (stone), Cryo Zone (extreme cold `~-75 C`) | A difficulty ladder, artifacts, and anomalous components |
| Temporal Anomaly (~1910) | NW border of Electric into Kassel Center: `-120 years` rollback and deeper, item era-age filter | Alternate-fantasy history layer and unique finds |
| Robots, two heavy walking mechs, Techno-Extremists, and 25+ yr vehicles | Automatons, drones, two large walking mechs built by the Union for the Deep Rift, recycling of modern scrap, and pre-catastrophe vehicles older than 25 years | Air/ground threats, spare-part economy, tactical mobility |
| Room for every pace | Solo players, squads of 2-4, clans of 6-8+, location specialists, territory wars | One world, many goal horizons |

### 4.1. The world as one continuous corridor

The outer **Perimeter Wall** is physically reachable and built by outside authorities, while the interior is the
compressed **Baunatal <-> Kassel** corridor designed to be **expandable**: the current prototype plays as a single
map, but the `CellCluster` architecture allows neighboring cells to be added without rebuilding navigation, lighting,
or spawn logic. The world map is built directly on the evolving `DriveSim` city map (modeled from custom
photogrammetry) and continuously improved alongside it: `shooter` applies a **post-apocalyptic transformation layer**
on top of the DriveSim base map. See [World Geography](01-world-geography.md) for details.

### 4.2. Baunatal as the place where meaning assembles

Baunatal (Altenbauna / ZOB) stands at the southwestern end and remains a safe truce zone inside the city. All services
meet here: stash, mail, traders, gunsmith, crafting, plus the **Allied Factory** on the east edge where any player can
craft personally or trade, commission, or borrow from local masters. Cross the **Checkpoint** and you are on your own.

### 4.3. Hunting as a separate, honest loop

Natural fauna from Habichtswald / Baunsberg and abandoned Kassel parks is not decoration. It is a way to gather
resources without raiding an anomaly: quieter, slower, but predictable. Seasons change the rules: in winter you see
tracks and heat silhouettes, in summer dense foliage hides both the animal and the hunter. See
[Biomes and Seasons](02-biomes-and-seasons.md) and [Wildlife and Bestiary](04-wildlife-and-bestiary.md).

### 4.4. Anomaly as a source of progress

Anomalous zones radiate from the Waldau Rift and give what the valley does not: artifacts, rare alloys, anomalous
components, relics and materials of past eras in the Temporal Anomaly, and supercooled alloys and cryo components in
the **Extreme Cold / Cryo Zone (`~-75 C`)**. Each zone demands its own gear and its own answer to its physics.

### 4.5. Building as an answer to physics

A bridge over the acid runoff, a deck over a gravity shear, a Faraday canopy against arc discharges, a zip-tower to
the upper quarry tier, fortified clan bases beyond the Checkpoint: these are traversal and territory tools, not
"a base for the sake of a base". See [Building and Anomalous Physics](05-building-and-anomalous-physics.md).

### 4.6. Threat from above and from the ground

Flying anomalous sky hunters and mountain raptors force the player to look up. Robots, drones, and Kassel AI bandit
gangs cover ground and vertical niches: patrols, turrets, ambushes in abandoned apartments -- slow or stealthy, yet
tireless.

### 4.7. Four paces in one world

A solo newcomer, a veteran specialist of one location, a small squad, and a clan must not be playing different games.
They play one game, at different distances from the Checkpoint and Baunatal. See [Progression and Clans](06-progression-and-clans.md).

## 5. World anatomy at a glance

```
        OUTER PERIMETER WALL (physically reachable world border)
  +--------------------------------------------------------------+
  |  Habichtswald / Baunsberg (W/NW)   |  Quarry (N)              |
  |  huge Natural Forest biome (~65%)  |  Stone Biome, tiers      |
  +------------------------------------+--------------------------+
  |  Kraftwerk Kassel (Electric) |  Kassel Center: Temporal     |
  |  atmospheric power harvest   |  Anomaly (-120 yr -> ~1910)  |
  +------------------------------+------------------------------+
  |  Hollaendischer Platz Campus  |  Waldau (Rift) /             |
  |  Arcane / Magic (First Art.) |  Bettenhausen (Metallic)     |
  +------------------------------+------------------------------+
  |  Unobstructed Corridor (no biomes) |  Southern runoff (Acid)  |
  |  + Cryo Zone ~-75 C on the outskirts |  + Cryo Zone ~-75 C    |
  +------------------------------------+--------------------------+
  |  Allied Factory      |  BAUNATAL (Altenbauna / ZOB)         |
  |  (east edge)         |  city truce  ||  Checkpoint -> Zone  |
  +----------------------+---------------------------------------+
        NATURAL BIOME (~65% of world area, including forest and outskirts)
```

## 6. Wiki navigation

| Article | About |
|---|---|
| [World Geography](01-world-geography.md) | Baunatal - Kassel corridor, `CellCluster`, hub, factory, Checkpoint, Temporal Anomaly, perimeter wall |
| [Biomes and Seasons](02-biomes-and-seasons.md) | Natural biome (~65%), four seasons, tech-biomes, Cryo Zone (`~-75 C`), Temporal Anomaly, and Techno-Extremists |
| [Deep Rift Chasm](03-deep-rift-chasm.md) | The Waldau physical chasm, descents, and raid lairs for teams of 6-8+ |
| [Wildlife and Bestiary](04-wildlife-and-bestiary.md) | Natural fauna, anomalous mobs, AI bandit gangs, robots, and airborne threats |
| [Building and Anomalous Physics](05-building-and-anomalous-physics.md) | Building as a means of movement and survival |
| [Progression and Clans](06-progression-and-clans.md) | Four playstyles, Zone Union, AI bandit gangs, and clan bases |
| [Lore, Factions and Vehicles](07-lore-factions-and-vehicles.md) | ~2030 era, Dual Catastrophe, isolation, factions, 25+ yr vehicles, and recycling |
| [Key Characters](08-key-characters.md) | 12 key NPCs of Baunatal and the Zone, their roles, nicknames, and story hooks |
| [Chronology, Power Grid and Arsenal](09-chronology-grid-and-arsenal.md) | Exact Catastrophe date (Feb 15, 2027), 2027-2030 chronology, demographics, OSM grid, and arsenal |

## 7. What is playable already, and what is being designed

| Layer | State | Comment |
|---|---|---|
| World map `map=world` | Implemented (Step 17) | One map instead of test scenes |
| Season toggle via `Home` | Implemented (Step 17) | Fast check of seasonal rules |
| Physical chasm at `Y = -14 m` | Implemented in prototype | Base for a future multi-tier complex |
| Anomalous mobs (8 types + lair) | Implemented (Step 16) | 6 of 8 have a Blender 3D sculpt |
| Natural fauna and hunting | In progress (Step 18) | Forest and valley hunting, wildlife creeping into Kassel parks |
| Lore, factions, 25+ yr vehicles | Concept | See [Lore, Factions and Vehicles](07-lore-factions-and-vehicles.md) |
| Building and anomalous physics | Concept | See [Building and Anomalous Physics](05-building-and-anomalous-physics.md) |
| Progression, clans, territory | Concept | See [Progression and Clans](06-progression-and-clans.md) |

## 8. Principles we do not break

- **Readability first, spectacle second.** Any anomaly must be understandable one second
  before it kills you.
- **No punishment for exploring.** Death costs time and cargo, but never erases account
  progress.
- **Baunatal truce is sacred.** No player aggression inside the repopulated city; past the Checkpoint, Zone rules apply.
- **One world, different distances.** Content is not locked behind a level -- it is locked behind preparation and gear.
- **Building pays off through traversal.** If a structure does not help you get through or hold ground, it is not needed.

## 9. Open questions

- How far can the corridor grow beyond Baunatal and Kassel without losing readability?
- Do we need a separate layer of "seasonal events" on top of the base four seasons?
- Where is the line between "hard" and "impossible without a squad" in the Deep Rift?
- How do we balance Temporal Anomaly rollback depth so ~1910 does not reject solo players too early?

Answers to these questions are recorded as development steps are completed.
