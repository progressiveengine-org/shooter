// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "gameplay/dungeon_system.hpp"

namespace shooter::gameplay {

/**
 * Step 21 Second Multi-Level Playable 3-Floor Dungeon:
 * "Underground Cryo Vault & Industrial Tunnels"
 *
 *   Floor 1 (Y =   0 m): Industrial Sub-Station
 *     - Transformer bays, dual high-voltage ElectricArc busbar galleries
 *       countered by GroundingPylons, CorruptedFactoryBot & VoltPack patrols,
 *       busbar breaker switch, blast bulkhead, and service lift.
 *   Floor 2 (Y = -20 m): Flooded Pipe Maze
 *     - Branching subterranean industrial pipe tunnels, dual flooded AcidVat
 *       coolant trenches requiring Gas Mask & TimberBridges, CorruptedFactoryBot,
 *       AcidHusk & Phantom ambushes, West Squad Safe Room checkpoint with
 *       built-in BarrelStove, valve switches, and cryo shaft lift.
 *   Floor 3 (Y = -42 m): Frozen Cryo Vault
 *     - -75 C sub-zero subterranean specimen vault with cracking ThinIce
 *       catwalks requiring TimberBridge and BarrelStove heating, Yeti, PolarBear,
 *       CorruptedFactoryBot & mini-boss CRYO WARDEN YETI, hold-the-line Vault
 *       Airlock breach puzzle guarding the Rare Artifact Vault (SUBZERO MAGNETIC
 *       CORE), and Surface Extraction Lift.
 */
[[nodiscard]] DungeonDefinition makeCryoVaultDungeon();

}  // namespace shooter::gameplay
