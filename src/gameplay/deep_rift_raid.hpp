// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "gameplay/dungeon_system.hpp"

namespace shooter::gameplay {

/**
 * Builds the Step-20 Flagship 5-Floor Vertical Co-op Raid Dungeon:
 * "Waldau Deep Rift"
 *
 * - Floor 1: Collapsed Granite Adit (ledges, chasm requiring TimberBridge,
 *            KINETIC and CorruptedFactoryBot ambushes).
 * - Floor 2: Marshak Vitrified Galleries (scorched glass-granite halls,
 *            periodic plasma-electric arcs requiring GroundingPylon, VOLT-PACK
 *            and AEGIS-BREACHER packs, mini-boss SlagGolem, power-switch
 *            bulkhead puzzle, first Squad Safe Room with BarrelStove checkpoint).
 * - Floor 3: Flooded Acid Collector & Low-G Shaft (toxic fog/acid vats requiring
 *            Gas Mask + TimberBridge, 0.62g stepped vertical platforming ledges,
 *            GRAV-BEHEMOTH / PSY-WEAVER / ACID-HUSK waves, hidden blueprint vault).
 * - Floor 4: Subterranean Cryo Pocket & Blast Airlock (-75 C hypothermia, suit
 *            battery drain, cracking ThinIce bridge, PolarBear / Yeti / Phantom
 *            ambushes, hold-the-line blast airlock breach while repairing switch).
 * - Floor 5: Shattered Tungsten Belt Arena (colossal chamber centered on the
 *            fractured scorched equatorial tungsten belt as cover, twin allied
 *            Union Mechs at the breach, 3-phase Raid Boss RIFT-LEVIATHAN with
 *            mid-fight seismic waves & plasma arcs, raid trophy drops, and
 *            Surface Extraction Lift).
 */
[[nodiscard]] DungeonDefinition makeWaldauDeepRiftRaidDungeon();

}  // namespace shooter::gameplay
