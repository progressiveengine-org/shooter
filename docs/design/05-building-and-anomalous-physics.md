<!-- SPDX-License-Identifier: AGPL-3.0-only -->

# Building and Anomalous Physics

In `shooter`, building is not about a cozy base. It is a **traversal and survival tool** in a world
where physics itself works against the player. If a bridge is not needed to cross, nobody builds the bridge.

> Status: **concept**. Below is the agreed direction and open questions. Section 6 is intentionally left open for expansion.

## 1. Why build

Three jobs, all about traversal rather than decoration:

1. **Cross where none can cross.** Acid runoff, gravity shear, wide fractures.
2. **Shelter where no cover exists.** Arc discharges, tether lines, open firing lanes.
3. **Climb and descend where no path exists.** Sheer quarry walls, Rift tiers.

From this comes the main balance rule: **a structure pays for itself only through traversal**. If it does not expand
reachable ground, it is not needed.

## 2. Bridges, decks, and crossings

The first class is horizontal -- answering acid, gravity, and chasms.

| Structure | Against | How it works | Limitation |
|---|---|---|---|
| Acid basin bridge | Acid pools, corrosion | Elevates path above ground | Vulnerable to spore pods |
| Gravity shear deck | Local gravity | Provides "normal" footing | Needs edge anchors |
| Wide fracture crossing | Rift, cliffs | Connects two rims | Long build, highly visible |
| Rift descent ramp | Sheer walls | Controlled descent angle | Slow entry for squads |

### 2.1. Why it is not "just a bridge"

The acid runoff punishes haste: rushed decks corrode and collapse under a second person. Bridges carry a **durability
pool** clearly shown to the player, so temporary construction is an honest choice.

Gravity shear is trickier: unanchored decks start drifting. Hence **deck + anchor** is the first building combo.

## 3. Shelters, screens, and anomaly defense

The second class is vertical and defensive -- answering electricity and arcane threats.

| Structure | Against | How it works | Limitation |
|---|---|---|---|
| Grounded barrier | Arc discharges | Routes current to earth | Does not shield from above |
| Faraday canopy | Electricity, HUD glitch | Shields an interior zone | Heavy, slow to place |
| Line-of-sight screen | `PSY-WEAVER`, tethers | Breaks sightlines | No direct damage block |
| Smoke/optical curtain | Aimed fire, tethers | Breaks visibility | Consumable, short-lived |

### 3.1. Electricity

Arcs follow the path of least resistance. The player\'s job is to **offer a better path than their own body**. A
grounded barrier sits between player and pylon and absorbs the discharge.

A Faraday canopy blocks the field instead of routing it -- pricier, slower, ideal where arcs never stop.

### 3.2. Arcane and tether lines

`PSY-WEAVER` locks targets while sightlines hold. Defense is therefore **breaking line of sight**, not thicker armor.

Principle: **geometry beats thickness against anomalies.**

## 4. Vertical: scaffolds, anchors, zip-towers

The third class serves the quarry and the Rift.

| Structure | Where | How it works | Limitation |
|---|---|---|---|
| Scaffolds | Sheer walls | Step-by-step climb | Slow, visible from afar |
| Anchor pylon | Cliffs, rim edges | Tie-off for ropes and decks | Needs solid rock |
| Zip-tower | Upper tiers | Starts a zipline | Vulnerable, draws attention |
| Descent scaffold | Rift | Controlled squad route down | Slow build, needs engineer |

### 4.1. Quarry

The Baunsberg quarry is the vertical tutorial. The upper tier gives sightlines, if you can reach it. Player engineers
place a **zip-tower** on top and turn height into a whole-squad route.

### 4.2. Rift

In the Rift, building turns team-oriented: a descent scaffold is **infrastructure**, not a personal gadget. A clan
that invests once raids faster and cheaper. See [Deep Rift Chasm](03-deep-rift-chasm.md).

## 5. Beacons, outposts, fortifications

The fourth class is long-term influence, answering the endgame and territory play beyond the Checkpoint.

| Structure | Role | What it gives | Risk |
|---|---|---|---|
| Stabilizer beacon | Local physics | Dampens anomaly swings in radius | Conspicuous, attracts mobs |
| Clan outpost (past Checkpoint) | Deep-zone base | Stash, repair, return point | Needs defense and supply |
| Baunatal perimeter works | Hub defense | Service security | Must not turn the hub into a siege fort |
| Field repair post | Raid support | Restores gear | Limited supplies |

### 5.1. Stabilizer beacon

The main answer to "living" anomalies: it does not erase danger, it makes it **predictable** in radius. That opens
usable ground where none existed.

### 5.2. Clan outpost

An outpost is a claim on territory beyond the Checkpoint. It extends Baunatal economics into the open Zone and forms
the backbone of clan territory wars.

### 5.3. Baunatal defense

Careful: Baunatal must stay a **safe truce hub**, not a besieged castle. Defenses serve atmosphere and service safety,
not hub PvP sieges.

## 6. Author notes for expansion

> Intentionally left open for extending mechanics details.

### 6.1. Building economy

- What resources are required: base materials from forest and scrap recycling plus anomalous components?
- Do beacons consume stability charge, or run indefinitely?
- How is repair handled after mob attacks?

### 6.2. UX and feel

- Free placement or grid snapping?
- Ghost preview with slope/support validation?
- Placement time short enough to stay tactical, not tedious?

### 6.3. Limits and anti-exploit

- Object limits per player and per clan?
- Prevent sealing lair entrances to trivialize raids?
- Penalty for placing structures flush against Baunatal?

### 6.4. Interaction with anomalies

- Can seismic waves break structures, and how reversible is damage?
- How fast does acid corrode wood, metal, and composite?
- Can a Faraday canopy draw power from the anomaly itself?

### 6.5. Squad roles

- Separate engineer progression branch (see [Progression and Clans](06-progression-and-clans.md))?
- Blueprints as a distinct Rift loot class?
- Faster building for engineers?

## 7. State and plans

| Element | State | Comment |
|---|---|---|
| Building concept | Concept | Agreed direction |
| Bridges and decks | Concept | Acid, gravity, chasms |
| Screens and barriers | Concept | Electricity, arcane |
| Vertical scaffolds | Concept | Quarry, Rift |
| Beacons and outposts | Concept | Long game, clans, territory |
| Placement prototype | Not started | Needs support and slope rules |

## 8. Open questions

- Free placement or modular kit blocks?
- Should structures decay over time, or accumulate across the world?
- Who owns a clan outpost when interests clash?
- How much visual polish matters for temporary structures?
