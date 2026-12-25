<!-- SPDX-License-Identifier: AGPL-3.0-only -->

# World Geography

The world of `shooter` is the **Baunatal - Kassel valley corridor** (~2030 conceptual prototype compressed at ~1:4..1:6)
within a physically reachable **Outer Perimeter Wall**. The expanded playable boundary gives the **Natural Biome about
65% of world area**: the vast Habichtswald / Baunsberg forest, valley meadows, wetlands, and overgrown Kassel parks.

> The prototype today plays as a single map (`map=world`, Step 17), but it is designed to
> grow into a large multi-cell MMO map. The base world map is built directly on the evolving
> `DriveSim` city map (modeled from custom photogrammetry) and continuously improved alongside
> it, while `shooter` applies a **post-apocalyptic transformation layer** on top.
> Below is both what already stands on the map and how the Baunatal - Kassel corridor is laid out.

## 1. The shape of the world and main route

The corridor stretches from **southwestern Baunatal** through an open corridor to the **Kassel industrial zone
(Waldau / Bettenhausen)**, from which the Electric Biome and the **Temporal Anomaly** spread northwest, the
**Arcane Campus** lies west, and the **Quarry** and huge Habichtswald / Baunsberg forests rise to the north and
northwest.

1. **Southwest -- Baunatal hub (Altenbauna / ZOB).** Compact repopulated residential core, multi-story ZOB parking,
   and half-abandoned outskirts (where hidden bandits lurk). Safe truce zone inside the city; crossing the
   **Checkpoint (KPP)** into the open Zone means you are on your own.
2. **East edge of Baunatal -- Baunatal Allied Factory.** A communal/open facility where any player can craft
   personally or trade, commission, or borrow from local masters producing robots, drones, exo-armor, special weapons,
   and expedition gear.
3. **Unobstructed Corridor.** The direct path from Baunatal and the Factory to the **Electric Biome (Kraftwerk Kassel)**
   is intentionally free of other anomalous biomes.
4. **Kassel industrial zone (Waldau / Bettenhausen).** Epicenter of the **Physical Rift Chasm** (Waldau) and the
   **Metallic Biome** (Bettenhausen precision machine-tool halls).
5. **Kassel City Center & NW Electric Border.** The **Temporal Anomaly** spreads northwest from the Electric border
   into central Kassel: `-120 years` immediately upon entry (~1910) and rolling back further the deeper you go.
6. **University Campus (Hollaendischer Platz).** **Arcane / Magic Biome** -- origin of the destroyed First Artifact's
   dispersion.
7. **Habichtswald / Baunsberg (W/NW).** Huge **Natural Forest Biome** and **Stone Quarry Biome** on the rocky slopes.
8. **Outer Perimeter Wall (Option B confirmed, ~25x23 km real-world prototype).** Runs along the **Eder river**
   (South), the full **Habichtswald forest** (West), the old **Calden airfield** (North), and the outer **Sohrewald
   buffer ~5-7 km east of the Waldau Rift** (East), keeping **Hann. Muenden, Fritzlar, Melsungen, Wolfhagen, and
   Goettingen (~38 km NE)** outside. Beyond the Wall stretches an **outer fear belt** (out to ~30-35 km radius)
   where virtually nobody lives because outsiders are terrified to even approach the Zone border.
9. **Cryo Zone / Extreme Cold Biome (`~-75 C`).** Placed on the northeast side (beyond the Hollaendischer Platz
   University Campus / Bettenhausen) so its edge **lightly grazes the Fulda river**, creating patches of **thick
   load-bearing ice** mixed with **thin, treacherous cracking ice** on the river surface. Around the Cryo Zone
   perimeter lies a **ring of bogs / marshes** formed by freeze-thaw saturation, slowing vehicles and adding
   treacherous footing on approach. Temperatures plummet near `-75 C`, demanding heated suits and shelters, draining
   batteries, stiffening firearm lubricants, amplifying FLIR contrast, and turning frozen vehicles and ice hazards
   into distinct tactical gameplay.

There is no coastline: water comes from wetlands, Habichtswald streams, industrial channels, and the southern
industrial runoff below the Rift. This is deliberate -- the map reads as an inland \"world inside a sealed frame\".

## 2. Scaling through `CellCluster`

The world is assembled from **clusters of cells**. Each cell is a self-sufficient piece of
landscape with its own logic: terrain, vegetation, point of interest, spawn set, season and era binding. A cluster
groups several cells and keeps them loaded together.

| Layer | Unit | What it defines |
|---|---|---|
| Base geometry | `DriveSim` (photogrammetry) | Real street-block framework and urban layout |
| Cell | `cell` | Terrain, biome, point of interest, spawn zones |
| Cluster | `CellCluster` | A group of neighboring cells loaded as one whole |
| Region | group of clusters | Large zone: Baunatal, unobstructed corridor, Kassel industrial zone, anomaly centers |
| World | all regions | One map `map=world` up to the Outer Perimeter Wall + `shooter` post-apocalyptic layer |

What this gives in practice:

- **Seamless expansion.** New corridor sections are added as new cells, not as a
  separate scene with a loading screen.
- **Predictable performance.** Only what is near the player plus a buffer of neighboring
  cells is active.
- **The same rules for every zone.** Lighting, seasons, navigation, and collision are
  described identically, so an anomalous zone or the Temporal Anomaly does not need a separate engine.
- **MMO scale.** Clans and squads see one world; server logic relies on cluster boundaries,
  not on "rooms".

> Important: the cell architecture is permission to grow, not a promise of specific sizes.
> The area of the world grows as content appears.

## 3. Baunatal as the main safe hub and Checkpoint

**Baunatal (Altenbauna / ZOB)** is a compact repopulated residential core on the southwest end of the corridor,
surrounded by half-abandoned outskirts where AI bandit gangs hide in abandoned apartments. Inside the city a
**truce** holds: player aggression is prohibited.

| Service | Where in Baunatal | Why the player needs it |
|---|---|---|
| Stash | Altenbauna residential core | Store trophies, unload before a trip |
| Mail -- Zone Post | Altenbauna / ZOB node | Streamlined parcel transfer (drop off at one point, arrives at the target point); live physical NPC couriers are an optional future enhancement |
| Traders and Tafel | Central square / converted shop | Sell trophies, buy fuel and consumables; the Tafel continues distributing food and essential gear to families and newcomers in need |
| Gunsmith | Converted shop / gallery | Assemble and tune weapons |
| Crafting and Allied Factory | East edge of the city + converted shops | Personal craft, salvage sorting, or commission/borrow from masters (robots, drones, exo-armor, weapons) |
| Rathaus (Town Hall, Marktplatz 14) and ZOB parking | Former town hall (Marktplatz 14) and multi-story ZOB parking | Birthplace of the Union on Day One after evacuation outside its entrance; open Union council (weighted direct democracy); garage and expedition dispatch hub for 25+ year old vehicles |
| Baunatal Mesh & Radio (BaunaMesh / DARC) | DARC Amateur Radio HQ at Lindenallee 4 + rooftops and relays | Local comms, trade boards, maps, expedition telemetry, and Zone-wide community radio; outside-world radio jammers line the Perimeter Wall |
| Multilingual cultural quarters | Residential neighborhoods by cultural/linguistic community | German, Russophone (including Ukrainian and Kazakh communities), Turkish, Polish, and others; equal rights for all |
| Repurposed schools & civic landmarks | Theodor-Heuss-Schule (Stadtpark), Baunsbergschule (forest edge), Erich-Kaestner-Schule, Edeka/Aldi, Parkhaus ZOB | Applied Science Campus, libraries, Mesh core; social/family/matchmaking center; clinic/maternity; isolated bio-lab; warehouses & Tafel; 25+ yr vehicle hub |
| Medical network, Praxen, morgue & cryo bio-bank | Erich-Kaestner-Schule + neighborhood Praxen in Baunatal and Grossenritte + Morgue/Pathology near clinic/cemetery road | Local surgery and cause-of-death pathology; viable donor organs and blood shipped for cryo-preservation in the `~-75 C` Cryo Zone |
| Water, baths, greenhouses & farmlands | Hochbehaelter Baunsberg gravity reservoir, AquaPark, Parkstadion, Kirchbauna & Grossenritte fields | Gravity-fed water, solar hot-water baths/laundry, year-round greenhouses inside Parkstadion, main communal farmland |
| Three-tier energy grid | Daytime rooftop PV + solar water heaters -> nighttime recycled EV battery mega-banks -> 17 real regional wind turbines (winter/industrial reserve) | Habichtswald safe forest cluster, Sohrewald inside Acid Biome, Niestetal at Cryo Zone marsh edge |
| Hunting contracts and orders | Board by the Checkpoint | Legal income for newcomers and squads |

**BaunaMesh local network and community radio.** After the outside world cut the Zone off from the global internet and
telecom backbones, Baunatal's young engineers deployed an autonomous **`BaunaMesh`** network anchored at the real **DARC
Amateur Radio HQ (Lindenallee 4)**. It powers local communications, trade boards, maps, expedition telemetry, and
**Zone-wide community radio broadcasting** (weather/anomaly alerts, SOS channels, multilingual broadcasts). Along the
Outer Perimeter Wall, **outside-world radio jammers** make external radio contact impossible -- the outside world isolates
the Zone by every available means. Signal degrades near Electric EMP fields, deep in the Rift, and cannot cross into the
Temporal Anomaly; players can deploy and repair relay nodes to expand coverage.

**Self-taught applied disciplines and medical network (`body-simulator`).** Cut off from external universities and the
internet, local enthusiasts independently mastered applied disciplines (medicine, surgery, engineering, chemistry,
agronomy, radio) from physical book archives and hands-on practice. Baunatal's medical network combines the repurposed
school clinic at **Erich-Kaestner-Schule**, real neighborhood medical practices (**Praxen**) in Baunatal and
**Grossenritte**, and a dedicated **Morgue / Pathology unit** (near the main clinic / cemetery road) that determines cause
of death. Viable donor organs and blood from the deceased are transported and **cryo-preserved in the `~-75 C` Cryo
Zone** so surgeons can repair and save critically wounded living survivors.

**Water, greenhouses, baths, and farmlands.** Gravity-fed water comes from the real **Hochbehaelter Baunsberg**
reservoir; solar hot-water baths and laundry operate at **AquaPark**; year-round greenhouses sit inside **Parkstadion**;
and main communal farmlands span the real southern and western fields of **Kirchbauna and Grossenritte**. Former schools
and shops fill specific roles: **Theodor-Heuss-Schule** hosts the Applied Science Campus plus Social/Family/Matchmaking
Center; **Baunsbergschule** at the forest edge serves as the isolated bio-lab; **Edeka/Aldi** buildings serve as
communal warehouses and the **Tafel**; **Parkhaus ZOB** is the 25+ yr vehicle hub.

**Multilingual cultural quarters and equal rights.** Baunatal naturally organized into cultural/linguistic residential
quarters of the young people who stayed during evacuation: German, Russophone (including Ukrainian and Kazakh
communities), Turkish, Polish, and others. Families form predominantly within each community, while inter-community
families occur proportionally to cultural proximity (neighboring cultures more often than distant ones; the city is not
framed as uniformly blended). Under the Union's weighted direct democracy, every resident has equal rights and equal
opportunity by default regardless of origin, and municipal governance plus `BaunaMesh` operate natively in all resident
languages.

**Repurposed schools under family and community education.** Basic upbringing and schooling are normally handled within
families and neighborhood communities, freeing the large former public school buildings for four key communal roles:
1. **Union Applied Science Campus, Libraries & Mesh Core** -- central **Theodor-Heuss-Schule** complex near Stadtpark
   (physics, chemistry, electronics labs, apprenticeship workshops, physical book archives, plus the Social/Family/
   Matchmaking Center); isolated bio-research / cryo containment sits separately at the forest edge in **Baunsbergschule**.
2. **Social Support, Family Counseling & Community Matchmaking Center** -- where families gather to share gardening,
   household, and parenting practices, with strong community matchmaking helping solo residents find partners, and
   **online players can even form families with NPC residents** of Baunatal.
3. **Family Clinic, Maternity Ward & Medicine Lab** (**Erich-Kaestner-Schule** plus Praxen) and **Indoor Winter Gyms /
   Assembly Halls**.
4. **Year-Round Greenhouses** inside **Parkstadion** for fresh produce and seedlings.

**Three-tier energy grid and 17 real wind turbines.** Power operates in three tiers: daytime rooftop solar PV plus solar
water heaters; nighttime **mega-battery banks** built from recycled EV packs of abandoned modern cars; and winter/
industrial reserve from **17 real regional wind turbines** inside the Perimeter Wall -- the Habichtswald safe forest
cluster, Sohrewald inside the Acid Biome, and Niestetal at the edge of the Cryo Zone marshes -- providing real winter
maintenance and defense quests for players.

Adapted civic buildings in Baunatal: the **Rathaus (Marktplatz 14)** -- where on the very first day after evacuation the most idealistic, politically engaged young people gathered right outside the entrance and began openly debating how to organize remaining residents, safeguard food, solar power, and the Factory, and govern fairly, giving birth on those steps to the Union and its open weighted direct democracy (now Union HQ and open council); the **Tafel
(Community Food & Aid Bank)** continues distributing food and essential gear to families and newcomers in need;
**converted shops and galleries** became communal warehouses, salvage sorting halls, and workshops; and the **ZOB
parking structure** acts as the garage and expedition dispatch hub for 25+ year old vehicles. In gameplay, the
**Zone Post** may start as a streamlined parcel transfer (drop off at one point, arrives at the target point,
including routes toward uncontrolled Kassel), while live physical NPC couriers are planned as an optional future
enhancement.

The **Checkpoint (KPP)** divides the world into two social zones: inside Baunatal you have truce and safety; past the
Checkpoint you are on your own under Zone rules.

Baunatal holds the rhythm of the game: **exit past Checkpoint -> loot -> return -> progress**. The farther the player
goes (from forests and the corridor into the Kassel industrial zone, the Rift, and the Temporal Anomaly), the more
valuable the return and the more painful the loss of cargo.

From a design point of view Baunatal plays three roles:

- **Tutorial.** The first contracts lead into the natural forest and near corridor without anomalies.
- **Economic.** Trade, modern vehicle recycling, crafting, and Allied Factory production meet here.
- **Social.** Clans and squads gather here before raids past the Checkpoint and split loot afterwards.

## 4. Sites of the corridor and Kassel

Each site gives its own niche, physics, and threat type.

| Location | Sector | Niche | Anomaly / Feature |
|---|---|---|---|
| Baunatal (Altenbauna / ZOB) | SW | Hub, residential core, truce | Safe zone inside city; half-abandoned bandit outskirts |
| Allied Factory | East edge of Baunatal | Communal workshops, masters, crafting, trade | Robots, drones, exo-armor, special weapons, expedition gear |
| Unobstructed Corridor | Between Baunatal and Kraftwerk | Transit zone, 25+ yr vehicles, ambushes | Completely free of anomalous biomes |
| Kraftwerk Kassel | NW of industrial zone | Vertical combat among pylons and transformers | Electric; Techno-Extremists on the border |
| Waldau Industrial Zone | South Kassel | Descents, endgame, raid lairs | Physical Rift Chasm |
| Bettenhausen | East of industrial zone | Precision machine-tool halls, tight corridors | Metallic |
| Kassel City Center | NW / city center | Urban historic transition, stealth and finds | Temporal Anomaly (`-120 years` -> ~1910 and deeper) |
| Hollaendischer Platz Campus | West Kassel | Parkour in low gravity, rune portals | Arcane / magical (First Artifact origin) |
| Southern Industrial Runoff | South below the Rift | Stealth in toxic mist | Acid (relocated here, never blocking the road to Electric) |
| Cryo Zone (Extreme Cold) | NE beyond Campus / Bettenhausen, edge grazing Fulda river + bog ring | Heating, load-bearing vs thin cracking ice, perimeter bogs | Cryo (`~-75 C`): battery drain, stiff lubricants, FLIR, frozen vehicles |
| Quarry (Baunsberg) | North | Multi-tier cliffs, sniper positions | Stone |
| Habichtswald / Baunsberg | W / NW | Huge forest, seasonal hunting, fauna | Natural Forest Biome (~65% of world) |
| Outer Perimeter Wall (Option B) | World border (~25x23 km) | Physically reachable wall (Eder / Habichtswald / Calden / Sohrewald) | Built by outside authorities; ~30-35 km outer fear belt beyond |

### 4.1. Quarry and Habichtswald / Baunsberg

The quarry is cut into the rocky slopes of Baunsberg: upper ledges, middle shelves, and a lower horizon with water.
Transitions between tiers are ladders, ziplines, and player-built scaffolds. Next to it spreads the huge
**Habichtswald** -- the main body of the natural biome, from which wildlife creeps into abandoned Kassel parks.

### 4.2. Kraftwerk Kassel (Electric zone) and Techno-Extremists

The power plant occupies a district northwest of the industrial zone: transmission pylons, transformer pads, and
distribution nodes. Arcs strike through the air between pylons; shootable EMP transformers switch sections of the grid
off. The **Unobstructed Corridor** from Baunatal and the Factory leads straight here without crossing acid or other
biomes. On the Electric Biome border operate **Techno-Extremists** harvesting atmospheric electricity to re-power
Kassel without the old power plant.

### 4.3. Bettenhausen and the Waldau Rift

**Bettenhausen** is dense industrial geometry around precision machine-tool halls: overhead cranes, smelting lines,
thick and thin steel sheets. Those machine tools built parts for the military program, and next door in **Waldau**
the test detonation of a micro-antimatter bomb tore the earth open when the arcane wave from the destroyed First
Artifact disrupted its magnetic containment. Details are in [Deep Rift Chasm](03-deep-rift-chasm.md).

### 4.4. Hollaendischer Platz Campus (Arcane zone)

The campus is where the First Artifact was born and later destroyed: low gravity at `0.62g`, floating stone terraces,
rune portals, and psy-haste. Movement feels like parkour with long jumps, and combat unfolds in three dimensions.

### 4.5. Kassel City Center -- Temporal Anomaly

At the northwest border of the Electric Biome, where the arcane wave interfered with the Rift shockwave, time rolls
backward. Entering the anomaly immediately applies a `-120 years` shift (~1910), and the deeper you push into central
Kassel, the further back the timeline moves. Inside, the world becomes **alternate-fantasy**, and gear passes an
**era-age item filter**.

### 4.6. Southern Industrial Runoff (Acid) and Outer Perimeter Wall

The Acid Biome is relocated to the southern industrial runoff below the Rift: toxic mist creeps across the lowland
basins and explosive spore pods turn it into a minefield. At the edge of the playable world rises the **Outer
Perimeter Wall** (Option B, ~25x23 km): along the **Eder river** to the south, the full **Habichtswald forest** to the
west, the old **Calden airfield** to the north, and the outer **Sohrewald buffer** ~5-7 km east of the Waldau Rift,
keeping Hann. Muenden, Fritzlar, Melsungen, Wolfhagen, and Goettingen (~38 km NE) outside. Beyond the Wall lies an
**outer fear belt** out to ~30-35 km where virtually nobody lives, as outsiders are terrified to even approach the
Zone border.

## 5. The Rift as the center of the map

The physical Rift in Waldau is a crack in the earth, not a "portal". In the prototype its floor lies at `Y = -14 m`;
later it opens into a multi-tier underground complex. Details are in [Deep Rift Chasm](03-deep-rift-chasm.md).

## 6. The corridor map in ASCII

```
                     N (Habichtswald / Baunsberg, ~65% natural biome)
          +===============================================================+
          |                  OUTER PERIMETER WALL                         |
          +---------------------------------------------------------------+
          |  Habichtswald (W/NW)     |  Baunsberg Quarry (N)             |
          |  forest, fauna, hunting  |  [Q1..Q3] stone, zips             |
          +--------------------------+------------------------------------+
          |  Kraftwerk Kassel   |   Temporal    |  Campus               |
          |  [E] Electric,      |   Anomaly     |  [A] Hollaendischer    |
          |  Techno-Extremists  |   -120y (~1910)|  Platz (Arcane/Magic)|
          +---------------------+---------------+-----------------------+
          |  Bettenhausen       |  Waldau: RIFT (Y = -14 m)             |
          |  [M] Metallic halls |  epicenter of test detonation         |
          +---------------------+---------------------------------------+
          |  UNOBSTRUCTED CORRIDOR (no biomes)  |  Southern runoff [Acid]|
          |  direct road to Kraftwerk Kassel    |  below the Rift        |
          +-------------------------------------+------------------------+
          |  Allied Factory      |  BAUNATAL (Altenbauna / ZOB)         |
          |  (east edge)         |  truce  ||  Checkpoint  -> Open Zone   |
          +----------------------+---------------------------------------+
```

Legend: `[E]` electric zone, `[M]` metallic, `[Q1..Q3]` quarry tiers (stone zone), `[A]`
arcane zone, `[Acid]` acid runoff.

## 7. Zoning for different paces of play

| Niche | Locations | What to do | Risk | Reward |
|---|---|---|---|---|
| Newcomer solo | Habichtswald, Baunatal outskirts, Checkpoint contracts | Simple hunting, scrap recycling, first trophies | Low | Basic gear, fuel, money |
| Veteran solo | One chosen biome: quarry, campus, runoff, or Temporal Anomaly | Mastery of one location, rare resources and era relics | Medium | Anomalous components, artifacts |
| Small squad 2-4 | Kraftwerk Kassel, Bettenhausen, Unobstructed Corridor, anomaly edges | Clearing, artifact extraction, fighting Techno-Extremists and bandits | High | Rare alloys, blueprints, electronics |
| Clan 6-8+ | Waldau Rift, clan bases past Checkpoint, territory wars | Bosses, infrastructure, raids, zone control | Very high | Endgame loot, trophies, influence |
| Location specialist | Any zone studied in detail | Knowledge of timings, rollback depths, and covers | By choice | Economic advantage, guiding |

### 7.1. How the niches stay out of each other's way

- **Geography separates the flows.** The Natural Biome (~65%) wraps around hubs and corridors, so newcomers meet anomalies only on purpose.
- **The Unobstructed Corridor protects early routes.** A direct road leads to Kraftwerk Kassel without acid or other anomalies.
- **Resources do not fully overlap.** Forests and modern scrap recycling feed base crafting; anomalies and the Temporal Anomaly feed top-tier gear.
- **The Checkpoint separates rules.** Truce inside Baunatal, open competition and clan wars beyond the Checkpoint.

## 8. State and plans

| Element | State | Note |
|---|---|---|
| One world map `map=world` | Implemented (Step 17) | Base for expansion; built on the DriveSim photogrammetry map + post-apocalyptic layer |
| Baunatal and services | Implemented | Stash, streamlined Zone Post, traders, gunsmith, crafting |
| Allied Factory and Checkpoint | Concept / expansion | Locations, robots/walking mechs, and truce logic |
| Kassel industrial belt and biomes | Implemented in prototype | Electric, metallic, arcane, acid (runoff), stone; Cryo Zone (`~-75 C`) planned |
| Temporal Anomaly (~1910) | Concept | `-120 years` rollback, alternate-fantasy world |
| Outer Perimeter Wall | Concept | Physically reachable world border |
| Expansion through `CellCluster` | In progress | New corridor and forest cells |

## 9. Open questions

- How can we make the transition from "modern ~2030" to "alternate ~1910" readable without lecture prompts?
- Do we need underground transitions between clusters, or are surface passes and corridors enough?
- How many quarry tiers can performance carry without losing readability?
