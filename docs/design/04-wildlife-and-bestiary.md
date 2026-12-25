<!-- SPDX-License-Identifier: AGPL-3.0-only -->

# Wildlife and Bestiary

`shooter` has independent layers of threat. First is **natural fauna**: animals and birds living by their own rules,
oblivious to anomalies. Second is **anomalous mobs**: creatures born of the Rift. Third are **human and AI factions**:
Kassel AI bandit gangs, Techno-Extremists on the Electric Biome border, and industrial robots.

The split matters: hunting is about patience and tracking, fighting anomalies is about preparation and physics, and
fighting in abandoned Kassel apartments is about tactics and improvisation.

## 1. Natural fauna (in progress: Step 18)

The Natural Biome (~65% of the expanded boundary) -- the vast Habichtswald / Baunsberg forest, valley, and overgrown
Kassel parks -- gets its own hunting loop. It is the first peaceful income for newcomers without anomaly raids. Forest
wildlife creeps from Habichtswald into abandoned Kassel parks, coexisting alongside AI bandit gangs, Techno-Extremists,
industrial robots, and anomalous mobs.

### 1.1. Game and stealth hunting

| Animal | Behavior | How to hunt | What it yields |
|---|---|---|---|
| Roe Deer | Cautious, fast, stays near edges | Upwind approach, one clean shot | Meat, hide, trophy antlers |
| Wild Ram | Climbs steep slopes, charges when cornered | Drive into a choke, shoot on the climb | Meat, hide, horns, bone |
| Capercaillie | Bursts and glides between clearings | Spot on the ground, shoot before takeoff | Feathers, meat, rare trophies |

The capercaillie is special: it **bursts into flight between clearings**, turning hunting into a short chase and
reaction test. It is the fastest game in the natural biome.

### 1.2. Predators and hazards

| Animal | Where | Behavior | How to react |
|---|---|---|---|
| Feral Dogs | Baunatal edges, Kassel parks and outskirts | Pack encircles, bites, disengages | Never let them flank, kill the alpha |
| Wolves | Habichtswald, woods and deep woods | Pack hunters, flank wide | Hold heading, back to a wall |
| Wild Boars | Underbrush, wetlands, overgrown parks | Rush-charge, lethal up close | Keep distance, shoot on approach |
| Brown Bears | Deep Habichtswald woods | Apex heavy predator, rare but deadly | Range, heavy caliber, disengage |
| Polar Bears | Cryo Zone (`~-75 C`), Fulda river edge and bog ring | Massive polar predator adapted to sub-zero conditions | Thermal suit and heavy weapons, keep distance |
| Yetis / Snow-beings | Cryo Zone (`~-75 C`) | Large cold-adapted primates, cautious and group-oriented | Range, sound, thermal optics (high FLIR contrast) |
| Forest Spiders | Ravines and deadfall | Ambush and venom | Check low angles, avoid tight gaps |

**Cryo Zone fauna and Union science.** The Extreme Cold zone (`~-75 C`) is inhabited by **polar bears** and **yetis /
snow-beings** adapted to extreme sub-zero conditions. Enthusiast scientists of the Baunatal Union (who maintain a
dedicated Research Campus) study the Cryo Zone yetis, hypothesizing them to be a closely related primate species
genetically compatible with humans, though experimental testing established that yeti cognitive and conscious
capabilities fall far short of human cognition. Reflecting the community's open, unbureaucratic attitude without
outside-world taboos, one Union scientist carried out a bold biological experiment producing viable hybrid offspring --
**a pair of plot-significant human twins** who grow up as full human members of the community, carrying subtle physical
traits from that lineage (such as noticeably thicker, coarser hair and heightened cold resilience). The Baunatal
community treats the scientist calmly and positively: he both conducted a bold scientific experiment and brought new
children into a community that prizes every new life.

Each predator teaches a lesson:

- **Dogs** teach control of tight space near town and ruins.
- **Wolves** teach that flanks matter more than fronts.
- **Boars** teach that close range against wildlife is rarely wise.
- **Bears** teach that some corners of Habichtswald are not worth fighting in.
- **Spiders** teach that danger can sit below eye level.

### 1.3. The hunting loop

```
  Scout      ->  Stealth    ->  Harvest    ->  Dress      ->  Return     ->  Sell/Craft
     |             |              |            |              |
  binocular     suppressor   1 clean shot    trophy       Baunatal
   tracks        wind           noise        meat         traders
   marks        cover           blood        hide         factory
```

1. **Scout.** Binoculars, tracks, scat, beds. Winter shows long track lines; summer hides almost everything.
2. **Stealth.** Move upwind, use terrain, suppress the rifle.
3. **Harvest.** One clean shot beats a burst that scares everything nearby.
4. **Dress.** Trophy, meat, hide. Heavy trophies slow you down -- an intentional tradeoff.
5. **Return.** The walk back is part of the hunt; cargo makes it riskier.
6. **Sell and craft.** Baunatal and the Allied Factory turn trophies into gear.

> Principle: **hunting must not require anomalous gear**. It is the entry to the economy, not the ceiling.

## 2. Anomalous mobs (implemented, Step 16)

Eight entities tied to the Rift and its tech-biomes. Six of eight already have Blender 3D sculpts, making them
recognizable creatures rather than placeholder capsules.

| Mob | Zone | Role | Behavior | Weakness |
|---|---|---|---|---|
| `ACID-HUSK` | Acid (southern runoff) | Trooper | Spits acid, swells before exploding | Fire, range, high ground |
| `VOLT-PACK` | Electric (Kraftwerk) | Pack | Moves in groups, bound to arcs | Shielding, chain break |
| `PSY-WEAVER` | Arcane (Hollaendischer Platz) | Control | Weaves tether lines, locks targets | Line-of-sight breaks, cover |
| `KINETIC` | Stone / arcane | Striker | Shockwave blows, knocks down | Do not stand in impact lanes |
| `GRAV-BEHEMOTH` | Stone (Baunsberg) | Heavyweight | Slow, breaks structures, crushes | Anchors, cliffs, damage split |
| `PHANTOM` | Acid / Rift | Stealth | Fades out, strikes from mist | Light, sound, tight chokes |
| `AEGIS-BREACHER` | Metallic (Bettenhausen) | Assault | Breaks cover, pushes straight | Flanks, traps, heavy weapons |
| `ANOMALY LAIR` | All zones | Source | Spawns and escalates pressure | Clearing and destroying |

### 2.1. Behavior logic

- **Packs.** `VOLT-PACK` and `AEGIS-BREACHER` fight in groups: they bait singles and swarm squads.
- **Zone-bound.** Mobs stay close to their anomaly, letting players predict encounter zones.
- **Structure hate.** `GRAV-BEHEMOTH` and `AEGIS-BREACHER` deliberately smash cover -- building is no permanent immunity.
- **Lair link.** `ANOMALY LAIR` feeds the zone; while it lives, pressure never drops.

### 2.2. Six sculpts out of eight

| Mob | Blender 3D sculpt | Comment |
|---|---|---|
| `ACID-HUSK` | Yes | Clear silhouette with visible acid sac |
| `VOLT-PACK` | Yes | Compact pack silhouette |
| `PSY-WEAVER` | Yes | Thin limbs, weaving stance |
| `KINETIC` | Yes | Heavy striking frame |
| `GRAV-BEHEMOTH` | Yes | Massive gravity bulk |
| `PHANTOM` | Yes | Blurred, partial silhouette |
| `AEGIS-BREACHER` | No | In progress |
| `ANOMALY LAIR` | No | An object, not a creature |

## 3. AI bandit gangs, Techno-Extremists, robots, and air threats

The third and fourth threat lines are organized AI factions, machines, and the sky. They fill niches animals lack:
**constant patrol**, **ruin ambushes**, and **strikes from above**.

### 3.1. AI bandit gangs and Techno-Extremists

| Faction | Where | Behavior | Player response |
|---|---|---|---|
| Kassel AI bandit gangs | Hiding in abandoned apartments in Baunatal outskirts; roaming free in lawless Kassel | Group ambushes in blocks and parks, route interdiction | Flush cover, use noise and traps |
| Techno-Extremists | Electric Biome border (Kraftwerk Kassel) | Harvest atmospheric electricity to re-power Kassel without the old plant | Break capacitor farms, flank fields, jam |

### 3.2. Industrial robots and the Union's two heavy walking mechs

| Type | Where | Behavior | Player response |
|---|---|---|---|
| Guard spider-bot | Bettenhausen, Allied Factory perimeter | Patrols routes, scans | Avoid sightlines, disrupt |
| Patrol automaton | Halls, corridors | Loops on ring patrols, reacts to noise | Traps, timed bypass |
| Hunter drone | Open zones, Unobstructed Corridor | Tracks and pursues tirelessly | Shoot down, break line of sight |
| Union heavy walking mech (2 units by ~2030) | Allied Factory -> preparing for Deep Rift descent | Hold back the apex floor monster and clear paths for researchers | Do not provoke; support during raids |

Robots create the feeling that infrastructure is still alive: Bettenhausen is not empty, it **runs**, and the player
is an intruder. Meanwhile, Union factory robots take over routine production work and assist field expeditions, while
**two large walking mechs** built by the Union by ~2030 are planned for deployment into the Deep Rift Chasm to subdue
a rampaging apex monster terrorizing explorers studying the Rift floor.

### 3.3. Airborne threats

| Type | Where | Behavior | Player response |
|---|---|---|---|
| Anomalous sky hunter | Rift, anomaly zones | Circles, dives, vanishes | Look up, fire during dives |
| Mountain raptors | Baunsberg Quarry, cliffs | Strikes from altitude, rides updrafts | Use cover, hit on approach |

Flying enemies make the **vertical axis lethal**. Players who only watch forward learn fast in the quarry.

## 4. How the layers combine

| Layer | Source | Style | Reward |
|---|---|---|---|
| Natural fauna | Habichtswald, valley, Kassel parks | Patience, stealth | Meat, hides, trophies, money |
| Anomalous mobs | Rift and tech-biomes | Preparation, physics | Artifacts, anomalous components |
| AI bandits and Techno-Extremists | Abandoned blocks, Kraftwerk border | Tactics, ambush, sabotage | Schematics, electronics, trophies |
| Robots | Bettenhausen infrastructure | Bypass, traps, silence | Parts, schematics, alloys |
| Airborne | Vertical and sky | Reaction, sky control | Rare components |

Rule: **every layer is soloable but better in a group**. A solo can bag a deer; a squad takes a lair or clears a
bandit block. The gap is scale, not access.

## 5. State

| Element | State | Comment |
|---|---|---|
| Anomalous mobs (8 types) | Implemented (Step 16) | Including `ANOMALY LAIR` |
| Blender 3D sculpts | 6 of 8 | `AEGIS-BREACHER` and lair in progress |
| Natural fauna | In progress (Step 18) | Roe deer, wild ram, capercaillie, predators; creeping into Kassel parks; Cryo Zone polar bears and yetis |
| Union Research Campus | Concept | Study of yetis (cognition below human) and human twins plotline |
| Hunt and dress loop | In progress (Step 18) | Trophies -> Baunatal |
| AI bandit gangs and Techno-Extremists | Concept | Kassel ambushes, atmospheric power harvest |
| Industrial robots | Concept | Bettenhausen, Allied Factory, routine production and expedition support |
| Union's two heavy walking mechs | Concept (~2030) | Against the Deep Rift apex monster |
| Airborne threats | Concept | Sky hunters and mountain raptors |

## 6. Open questions

- Should hunting include seasonal species available only at specific times?
- How do we keep wildlife, AI bandits, and robots coexisting naturally in Kassel parks?
- Do robots need repair and recharge zones open to players?
- How do we penalize blind firing into packs so chaos stays a choice?

Answers are recorded as development steps complete.
