<!-- SPDX-License-Identifier: AGPL-3.0-only -->

# Biomes and Seasons

The world of `shooter` is divided into a **Natural Biome** (~65% of the expanded playable boundary, including
Habichtswald / Baunsberg and overgrown Kassel parks), **anomalous tech-biomes** radiating from the Waldau Rift,
the special **Temporal Anomaly** in the northwest, and the **Cryo Zone (Extreme Cold Biome, `~-75 C`)**. The Natural
Biome follows a calendar of four seasons; anomalous zones break that calendar -- even melting snow inside a heated
anomaly.

## 1. The Natural Biome (~65% of the world)

The natural part of the world is "normal" nature: huge Habichtswald / Baunsberg forests, meadows, wetlands, and
abandoned Kassel parks. Fauna lives here, newcomers learn stealth hunting here, and most base materials are gathered
here.

### 1.1. Terrains

| Terrain | Relief | Cover | Hunting | Features |
|---|---|---|---|---|
| Meadows | Gentle slopes, tall grass | Grass, bushes, lone trees | Small and mid game, herd pastures | Best visibility, worst stealth |
| Pine Forest | Rolling hills with clearings | Frequent trunks, medium underbrush | Core game territory | Good visibility-cover balance |
| Deep Woods / Habichtswald | Broken terrain, windfall | Dense underbrush, deadwood | Large game, predators | Quiet, dark, easy to lose bearings |
| Wetlands / Kassel Parks | Flat with water and ruins | Reeds, hummocks, mist, walls | Waterfowl, forest wildlife creeping in | Slows movement, masks sound |

Terrains are not isolated: transition belts form at their seams (forest edges, marshy woodland lowlands, overgrown
parks near Bettenhausen), and that is where wildlife from Habichtswald increasingly roams.

### 1.2. Four seasons

Seasons change not only the scenery, but the rules of play. In the prototype a season toggle on `Home` is a debugging
and verification tool rather than the final UI.

| Season | Foliage | Snow cover | Stealth density | Thermal contrast | What changes in play |
|---|---|---|---|---|---|
| Spring | Young, sparse | None, mud and creeks | Low | Medium | Game is active, tracks read well |
| Summer | Dense, full | None | **High** | Low | Grass and foliage hide both animal and hunter |
| Autumn | Thinning, falling | None | Medium | Medium | Falling leaves expose movement, good audibility |
| Winter | None | **Full** | **Low** | **Very high** | Snow tracks, bright heat silhouettes |

#### How seasons interact with anomalies

- **Snow melts inside heated and anomalous zones.** The "winter / anomaly" boundary shows as a wet dark contour -- a cue that physics is changing.
- **In winter stealth drops, information rises.** Thermal optics and binoculars give a massive advantage, yet cover shrinks.
- **In summer it reverses.** Dense foliage is a hunter\'s best friend and a shooter\'s worst enemy.
- **Wetlands and runoff do not freeze completely.** Thin ice remains a distinct hazard.

## 2. Anomalous zones, the Temporal Anomaly, and the Cryo Zone

Each anomalous zone is a "shard of the Rift" grown into specific infrastructure or terrain. **The Acid Biome is
relocated to the southern industrial runoff below the Rift**, so the **Unobstructed Corridor** from Baunatal and the
Allied Factory to the **Electric Biome (Kraftwerk Kassel)** stays direct and completely free of other anomalous
biomes.

```
                              RIFT (Waldau)
                                    |
      +-----------+------------+----+------+---------------+------------+
      |           |            |           |               |            |
   ELECTRIC     METALLIC     STONE      ARCANE          ACID          CRYO
  Kraftwerk   Bettenhausen  Baunsberg  Hollaendischer  southern runoff ~-75 C
  Kassel      (machine tools) (quarry)  Platz (campus)  below the Rift (cold)
      |
  TEMPORAL ANOMALY (NW border -> Kassel Center: -120 yr -> ~1910)
```

### 2.1. Electric zone -- Kraftwerk Kassel and Techno-Extremists

**Where:** northwest of the industrial zone, at the end of the Unobstructed Corridor.
**Physics:** air conducts. Arcs strike between pylons, metal is live, and electronics glitch.

| Element | Behavior | Player response |
|---|---|---|
| Arc discharges between pylons | Periodic, telegraphed by rising hum | Do not cross lines; move in pauses |
| Shootable EMP transformers | Switch off a grid section for a while | Plan routes around shutdowns |
| HUD interference | Distorts UI near live nodes | Keep distance, rely on sound |
| Grounded shelters | Safe, shielded | Build/use as islands |

**On the border:** **Techno-Extremists** harvest atmospheric electricity with capacitor farms and improvised grids,
trying to re-power Kassel without the old power plant. They are hostile to outsiders in their energy belt, while
their grids are a prime source of capacitors and schematics.
**Inhabitants:** `VOLT-PACK`, Techno-Extremist patrols.
**Loot:** conductors, capacitors, electric anomalous components.

### 2.2. Metallic zone -- Bettenhausen

**Where:** precision machine-tool halls in Bettenhausen.
**Physics:** metal acts as both armor and sound amplifier.

| Element | Behavior | Player response |
|---|---|---|
| Thin steel | Penetrated by armor-piercing rounds | Know which sheet the target stands behind |
| Thick steel | Stops small arms | Flank or bring heavy weapons |
| Resonant steel floors | Footsteps carry far | Move slowly or loudly and fast |
| Automatons and turrets | Guard tight passages | Silence, bypass, break |

**Inhabitants:** `AEGIS-BREACHER` -- heavy mob breaking cover; industrial robots.
**Loot:** alloys, armor plates, precision machine-tool parts.

### 2.3. Stone zone -- Baunsberg Quarry

**Where:** worked rocky slope of Baunsberg behind the city.
**Physics:** stone crumbles, ricochets, and transmits shock.

| Element | Behavior | Player response |
|---|---|---|
| Multi-tier cliffs | Top, middle, bottom | Vertical combat, height control |
| Basalt walls | Produce ricochets | Deliberate bank shots |
| Ladders and ziplines | Fast tier transitions | Prepare routes ahead |
| Seismic waves | Knock down and break structures | Avoid edges, hold anchors |

**Inhabitants:** `GRAV-BEHEMOTH`, `KINETIC`, mountain raptors.
**Loot:** stone, ore, gravity cores.

### 2.4. Arcane / magic zone -- Hollaendischer Platz Campus

**Where:** open university campus in Kassel.
**Origin:** the destroyed First Artifact dispersed here, forming the biome.
**Physics:** local gravity `0.62g`; space "breathes" through rune portals.

| Element | Behavior | Player response |
|---|---|---|
| Low gravity `0.62g` | Long jumps, slow falls | Recalculate trajectories or fall hard |
| Floating stone terraces | Platforms at varied heights | Parkour as primary combat |
| Rune portals | Move between anchor points | Memorize pairs, use for escape |
| Psy-haste | Risk/reward: faster, more visible | Decide on the fly whether to surge |

**Inhabitants:** `PSY-WEAVER` (pulls tether lines), `KINETIC`.
**Loot:** rune shards, artifacts, anomalous catalysts.

### 2.5. Acid zone -- Southern Industrial Runoff

**Where:** lowland with basins and channels in the southern industrial runoff below the Rift (clear of the
Baunatal -> Kraftwerk Kassel road).
**Physics:** toxic mist creeps along the ground; organics corrode.

| Element | Behavior | Player response |
|---|---|---|
| Toxic mist | Demands a respirator, pushes to high ground | Stay high, watch filter life |
| Explosive spore pods | Detonate when hit | Do not blind-fire; turn into mines |
| Acid pools | Slow and burn | Detour, build decks |
| Gear corrosion | Gradual armor decay | Plan short outings |

**Inhabitants:** `ACID-HUSK`, `PHANTOM`.
**Loot:** acid glands, reagents, filters.

### 2.6. Temporal Anomaly -- NW Electric Border to Kassel Center

**Where:** spreading northwest from the Electric Biome border into central Kassel.
**Nature:** formed at the interference of the destroyed First Artifact\'s arcane wave and the Rift shockwave.
**Rules:**
- **Immediate `-120 years` rollback** upon crossing the border: the world snaps to **~1910**, and pushing deeper into
  central Kassel rolls back even further.
- **Alternate-fantasy world:** not merely Earth\'s past, but a different fantasy layer of reality with its own
  architecture, technologies, and threats.
- **Era-age item filter:** gear and objects incompatible with the depth\'s era are filtered out (deactivated or blocked
  when entering that layer).

| Element | Behavior | Player response |
|---|---|---|
| `-120 years` border shift | Abrupt transition of scenery and rules to ~1910 | Pack era-compatible gear beforehand |
| Deeper rollback toward center | Stronger shift to earlier eras | Pace incursions, mark return routes |
| Era-age item filter | Rejects out-of-era equipment | Check item age before pushing layers |
| Alternate-fantasy threats | Non-standard enemies and locations | Learn local rules and hunt rare finds |

**Loot:** relics of bygone eras, rare materials of alternate history, temporal catalysts.

### 2.7. Cryo Zone -- Extreme Cold Biome (`~-75 C`)

**Where:** placed on the northeast side (beyond the Hollaendischer Platz University Campus / Bettenhausen) so its edge
**lightly grazes the Fulda river**, creating patches of **thick load-bearing ice** mixed with **thin, treacherous
cracking ice** on the river surface. Around the perimeter lies a **ring of bogs / marshes** formed by freeze-thaw
saturation, slowing vehicles and adding treacherous footing on approach.
**Physics:** anomalous deep-freeze where temperatures drop near `-75 C`, reversing the seasonal boundary into
perpetual lethal frost.

| Element | Behavior | Player response |
|---|---|---|
| Extreme low temperature `~-75 C` | Rapid hypothermia without heated suits and heated shelters | Pack thermal suits, heat packs, and shelter reserves |
| Battery drain | Batteries and power cells lose charge rapidly in deep cold | Ration power, keep spare cells warm |
| Stiffening firearm lubricant | Actions and slides turn sluggish, lowering fire rate | Heated lubricants, weapon rotation, warm-up |
| Amplified FLIR contrast | Heat silhouettes pop brightly against `~-75 C` background | Leverage thermals, remember your own thermal signature |
| Fulda river ice mix | Edge grazes the Fulda: thick load-bearing ice alternates with thin cracking ice | Probe ice thickness, stick to proven crossings, keep 25+ yr vehicles off thin ice |
| Perimeter bog / marsh ring | Freeze-thaw saturation rings the zone with mud, bogs, and treacherous footing | Slow down on approach, build decks, choose dry ridges |

**Inhabitants:** **polar bears** and **yetis / snow-beings** adapted to extreme sub-zero conditions.
**Loot:** cryo components, supercooled alloys, stable thermal cells.

### 2.8. Summary table of anomalous zones

| Zone | Physics / Rules | Key threat | Signature mob / Faction | Required preparation |
|---|---|---|---|---|
| Electric (Kraftwerk Kassel) | Arcs, conductivity | Discharge, HUD glitch, Techno-Extremists | `VOLT-PACK`, Techno-Extremists | Shielding, grid pauses |
| Metallic (Bettenhausen) | Armor and resonance | Penetration, turrets | `AEGIS-BREACHER` | Armor-piercing, sheet reading |
| Stone (Quarry) | Multi-tier, ricochet | Seismic, falls | `GRAV-BEHEMOTH`, `KINETIC` | Ropes, zips, anchors |
| Arcane (Hollaendischer Platz) | `0.62g`, portals | Falls, tether lock | `PSY-WEAVER`, `KINETIC` | Trajectories, line-of-sight cover |
| Acid (Southern runoff) | Mist, corrosion | Poison, pods | `ACID-HUSK`, `PHANTOM` | Respirator, filters, decks |
| Cryo Zone (Extreme Cold) | `~-75 C`, ice, batteries | Hypothermia, stiff lubricants, ice | Cryo threats (planned) | Thermal suits, heating, spare batteries |
| Temporal Anomaly (Kassel Center) | `-120 years` -> ~1910 and deeper | Era filter, alien reality | Alternate-fantasy threats | Era-age item compatibility |

## 3. What works already in Step 17

| Feature | State | How to verify |
|---|---|---|
| One world map `map=world` | Implemented | Launch on world map instead of test scenes |
| Season toggle via `Home` | Implemented | Pressing `Home` cycles seasons live |
| Natural terrains (4 types) | Implemented | Meadows, pine forest, deep woods, wetlands |
| Anomalous zones | Implemented | Each zone with own physics and mobs |
| Snow and anomaly melting | Implemented | In winter, zone borders show a melted contour |
| Seasonal stealth rules | In progress | Balancing cover density and thermal contrast |

> Debug season toggling on `Home` is temporary. In the final game seasons will be a server cycle, not a button.

## 4. Expansion plans

- **Temporal Anomaly.** Multi-layer urban transition in central Kassel with an era-age item filter and ~1910+
  alternate history.
- **Techno-Extremists at Kraftwerk Kassel.** Atmospheric electricity farms, patrols, and power grid sabotage.
- **Seasonal events.** Short windows atop the four seasons: Habichtswald herd migrations, storms, floods.
- **Cryo Zone (`~-75 C`).** Extreme cold biome with heated shelters, battery drain, stiff firearm lubricants,
  amplified FLIR contrast, and tactical ice/frozen vehicles.
- **Transition biomes.** Seams between natural forest and anomalies, plus zones where forest wildlife creeps into
  abandoned Kassel parks.

## 5. Open questions

- How strong should the seasonal shift feel without frustrating players?
- How do we clearly teach the era-age item filter inside the Temporal Anomaly?
- How often should Habichtswald wildlife, AI bandit gangs, and Techno-Extremists collide in Kassel parks?
