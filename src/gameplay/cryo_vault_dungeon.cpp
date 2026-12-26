// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/cryo_vault_dungeon.hpp"

namespace shooter::gameplay {

DungeonDefinition makeCryoVaultDungeon() {
  DungeonDefinition def{};
  def.dungeon_id = "underground_cryo_vault";
  def.title = "CRYO VAULT";
  def.description =
      "Three-floor subterranean industrial and cryogenic dungeon linking a live "
      "high-voltage Sub-Station, a flooded chemical Pipe Maze, and a -75 C "
      "Frozen Cryo Vault guarding rare pre-collapse magnetic core artifacts.";
  def.recommended_squad = 4u;

  // =========================================================================
  // FLOOR 1 (Y = 0 m): INDUSTRIAL SUB-STATION
  // =========================================================================
  {
    FloorLayout f1{};
    f1.floor_number = 1u;
    f1.name = "INDUSTRIAL SUB-STATION";
    f1.subtitle = "Ground live busbar arcs, clear corrupted bots, and power the tunnel lift";
    f1.primary_theme = DungeonRoomTheme::IndustrialSubstation;
    f1.floor_y_m = 0.0;
    f1.ceiling_height_m = 5.8;
    f1.ambient_temp_c = 8.0;
    f1.gravity_scale = 1.0;
    f1.radar_jammed_by_depth = true;
    f1.fog_color_hex = 0x1b222au;
    f1.fog_density = 0.013;
    f1.spawn_pos = Vec3{0.0, 0.0, 14.5};
    f1.spawn_yaw_rad = 0.0;

    RoomNode r101{};
    r101.room_id = 101u;
    r101.name = "TRANSFORMER ENTRY BAY";
    r101.theme = DungeonRoomTheme::IndustrialSubstation;
    r101.center = Vec3{0.0, 0.0, 10.0};
    r101.half_extents = Vec3{11.0, 2.9, 8.0};
    r101.connected_rooms = {102u};
    r101.ledges = {
        {Vec3{-7.8, 1.05, 8.0}, Vec3{2.4, 0.18, 3.0}, "WEST SWITCHGEAR CATWALK"},
        {Vec3{7.8, 1.05, 8.0}, Vec3{2.4, 0.18, 3.0}, "EAST SWITCHGEAR CATWALK"},
    };
    r101.props = {
        {render::DungeonPropKind::PortableGenerator, {-7.2, 0.0, 13.8}, 0.35, 1.05},
        {render::DungeonPropKind::PowerBox01, {7.4, 0.0, 14.2}, -0.40, 1.10},
        {render::DungeonPropKind::FloodLights, {-5.2, 0.0, 11.4}, 0.45, 1.0},
        {render::DungeonPropKind::FloodLights, {5.2, 0.0, 11.4}, -0.45, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-3.4, 0.0, 6.2}, 0.14, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {3.4, 0.0, 6.2}, -0.14, 1.0},
        {render::DungeonPropKind::ModularElectricCables, {0.0, 0.0, 4.2}, 0.0, 1.15},
        {render::DungeonPropKind::OldMilitaryCrate, {-6.8, 0.0, 4.8}, 0.25, 1.0},
        {render::DungeonPropKind::UtilityBox01, {7.0, 0.0, 4.5}, -0.25, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, 4.7, 10.0}, 0.0, 1.0},
    };
    f1.rooms.push_back(std::move(r101));

    RoomNode r102{};
    r102.room_id = 102u;
    r102.name = "HIGH-VOLTAGE BUSBAR GALLERY";
    r102.theme = DungeonRoomTheme::IndustrialSubstation;
    r102.center = Vec3{0.0, 0.0, -8.0};
    r102.half_extents = Vec3{9.8, 2.9, 10.0};
    r102.connected_rooms = {101u, 103u};
    r102.props = {
        {render::DungeonPropKind::OverheadCrane, {0.0, 4.3, -8.0}, 0.0, 1.10},
        {render::DungeonPropKind::ModularChainlinkFence, {-7.8, 0.0, -4.0}, 1.57, 1.0},
        {render::DungeonPropKind::ModularChainlinkFence, {7.8, 0.0, -12.0}, 1.57, 1.0},
        {render::DungeonPropKind::UtilityBox02, {-7.2, 0.0, -13.4}, 0.40, 1.05},
        {render::DungeonPropKind::WornMetalRack, {7.2, 0.0, -5.2}, -0.35, 1.0},
        {render::DungeonPropKind::Barrel01, {-5.2, 0.0, -8.0}, 0.2, 1.0},
        {render::DungeonPropKind::Barrel02, {5.2, 0.0, -8.4}, -0.2, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, 4.7, -4.0}, 0.0, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, 4.7, -12.0}, 0.0, 1.0},
        {render::DungeonPropKind::IndustrialCagedSconce, {-8.8, 2.6, -8.0}, 1.57, 1.0},
        {render::DungeonPropKind::IndustrialCagedSconce, {8.8, 2.6, -8.0}, -1.57, 1.0},
    };
    f1.rooms.push_back(std::move(r102));

    RoomNode r103{};
    r103.room_id = 103u;
    r103.name = "TUNNEL LIFT SWITCHGEAR";
    r103.theme = DungeonRoomTheme::IndustrialSubstation;
    r103.center = Vec3{0.0, 0.0, -24.0};
    r103.half_extents = Vec3{9.5, 2.9, 6.0};
    r103.connected_rooms = {102u};
    r103.props = {
        {render::DungeonPropKind::PowerBox01, {6.6, 0.0, -24.0}, -1.57, 1.1},
        {render::DungeonPropKind::ModularAirductRectangular01, {-6.8, 3.6, -24.0}, 0.0, 1.05},
        {render::DungeonPropKind::AmmoBox, {-5.5, 0.0, -22.2}, 0.3, 1.0},
        {render::DungeonPropKind::MetalJerrycan, {-4.4, 0.0, -22.6}, -0.4, 1.0},
        {render::DungeonPropKind::VintageRadioTransceiver, {5.4, 0.0, -21.8}, -0.6, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, 4.7, -24.0}, 0.0, 1.0},
    };
    f1.rooms.push_back(std::move(r103));

    // Dual high-voltage ElectricArc busbar zones requiring GroundingPylons!
    f1.hazards.push_back(DungeonHazardZone{
        101u, DungeonHazardKind::ElectricArc, "BUSBAR ARC CONDUIT SOUTH",
        Vec3{0.0, 0.0, -4.5}, Vec3{5.8, 2.5, 2.8}, 22.0, 8.0, 2.3, 0.6, 1.0, false, false, true});
    f1.hazards.push_back(DungeonHazardZone{
        102u, DungeonHazardKind::ElectricArc, "BUSBAR ARC CONDUIT NORTH",
        Vec3{0.0, 0.0, -12.0}, Vec3{5.8, 2.5, 2.8}, 24.0, 8.0, 2.5, 1.4, 1.0, false, false, true});

    f1.airlocks.push_back(AirlockDoor{
        1201u, "SUBSTATION BLAST BULKHEAD", Vec3{0.0, 0.0, -18.0}, Vec3{2.4, 1.9, 0.36},
        0.0, true, 1101u, false, 4.0, 0.0, 0.0, false});

    f1.switches.push_back(PowerSwitch{
        1101u, "BUSBAR BULKHEAD BREAKER", Vec3{-6.8, 0.0, -14.5}, 3.2, false, 1201u, 0u});
    f1.switches.push_back(PowerSwitch{
        1102u, "TUNNEL LIFT POWER INTERLOCK", Vec3{6.2, 0.0, -24.0}, 3.2, false, 0u, 1301u});

    f1.loot_caches.push_back(LootCache{
        1501u, "SUBSTATION ENGINEER CRATE", Vec3{-6.5, 0.0, 4.8}, 2.9, false, false,
        420u, 6u, 4u, ""});

    // Pre-triggered patrol wave so Floor 1 immediately showcases bots behind live electric arcs!
    EncounterWave w1{};
    w1.wave_id = 1001u;
    w1.title = "SUBSTATION AUTOMATON PATROL";
    w1.trigger_center = Vec3{0.0, 0.0, -6.0};
    w1.trigger_radius_m = 14.0;
    w1.triggered = true;
    w1.spawns = {
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-3.6, 0.0, -7.2}, 0.0, 210.0f, false, "SUBSTATION BOT-01"},
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{3.6, 0.0, -9.8}, 0.0, 210.0f, false, "SUBSTATION BOT-02"},
        {false, MobKind::VoltPack, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{0.0, 0.0, -13.5}, 0.0, 155.0f, false, "BUSBAR VOLT HOUND"},
    };
    f1.waves.push_back(std::move(w1));

    f1.transitions.push_back(VerticalTransition{
        1301u, "FLOODED PIPE TUNNEL LIFT (F2)", DungeonTransitionKind::Lift,
        1u, 2u, Vec3{0.0, 0.0, -28.0}, 3.4, false, 1102u, false});

    def.floors.push_back(std::move(f1));
  }

  // =========================================================================
  // FLOOR 2 (Y = -20 m): FLOODED PIPE MAZE
  // =========================================================================
  {
    FloorLayout f2{};
    f2.floor_number = 2u;
    f2.name = "FLOODED PIPE MAZE";
    f2.subtitle = "Bridge flooded coolant channels, use the safe alcove, and open the cryo gate";
    f2.primary_theme = DungeonRoomTheme::PipeMaze;
    f2.floor_y_m = -20.0;
    f2.ceiling_height_m = 5.6;
    f2.ambient_temp_c = -4.0;
    f2.gravity_scale = 1.0;
    f2.radar_jammed_by_depth = true;
    f2.fog_color_hex = 0x132224u;
    f2.fog_density = 0.014;
    f2.spawn_pos = Vec3{0.0, -20.0, 17.5};
    f2.spawn_yaw_rad = 0.0;

    RoomNode r201{};
    r201.room_id = 201u;
    r201.name = "COOLANT INTAKE TUNNEL";
    r201.theme = DungeonRoomTheme::PipeMaze;
    r201.center = Vec3{0.0, -20.0, 14.0};
    r201.half_extents = Vec3{9.5, 2.8, 6.0};
    r201.connected_rooms = {202u};
    r201.props = {
        {render::DungeonPropKind::ModularIndustrialPipes01, {-7.6, -20.0, 14.0}, 1.57, 1.1},
        {render::DungeonPropKind::ModularPipes, {7.6, -20.0, 14.0}, -1.57, 1.1},
        {render::DungeonPropKind::ModularAirductCircular01, {0.0, -16.2, 14.0}, 0.0, 1.15},
        {render::DungeonPropKind::FloodLights, {-4.8, -20.0, 12.2}, 0.50, 1.0},
        {render::DungeonPropKind::MetalJerrycan, {4.6, -20.0, 12.4}, -0.35, 1.0},
        {render::DungeonPropKind::Barrel02, {5.8, -20.0, 13.0}, 0.25, 1.0},
        {render::DungeonPropKind::OldMilitaryCrate, {5.6, -20.0, 11.2}, -0.20, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, -15.4, 14.0}, 0.0, 1.0},
    };
    f2.rooms.push_back(std::move(r201));

    RoomNode r202{};
    r202.room_id = 202u;
    r202.name = "FLOODED COOLANT COLLECTOR";
    r202.theme = DungeonRoomTheme::PipeMaze;
    r202.center = Vec3{0.0, -20.0, -4.0};
    r202.half_extents = Vec3{11.0, 2.8, 12.0};
    r202.has_catwalk_grating = true;
    r202.connected_rooms = {201u, 203u, 204u};
    r202.ledges = {
        {Vec3{-7.8, -19.0, -3.5}, Vec3{2.4, 0.18, 3.2}, "WEST PIPE CATWALK"},
        {Vec3{7.8, -19.0, -3.5}, Vec3{2.4, 0.18, 3.2}, "EAST VALVE PLATFORM"},
    };
    r202.props = {
        {render::DungeonPropKind::ModularIndustrialPipes01, {-9.2, -20.0, 1.0}, 1.57, 1.15},
        {render::DungeonPropKind::ModularIndustrialPipes01, {9.2, -20.0, -8.5}, -1.57, 1.15},
        {render::DungeonPropKind::ModularPipes, {-9.2, -20.0, -9.5}, 1.57, 1.1},
        {render::DungeonPropKind::Barrel01, {-6.2, -20.0, 6.2}, 0.2, 1.0},
        {render::DungeonPropKind::Barrel03, {6.4, -20.0, 6.0}, -0.3, 1.0},
        {render::DungeonPropKind::PropaneTank, {7.4, -20.0, -13.0}, 0.15, 1.0},
        {render::DungeonPropKind::WoodenLadder, {-5.5, -20.0, -3.5}, 1.57, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -15.4, 2.5}, 0.0, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -15.4, -9.0}, 0.0, 1.0},
    };
    f2.rooms.push_back(std::move(r202));

    RoomNode r203{};
    r203.room_id = 203u;
    r203.name = "PIPE MAZE SAFE ALCOVE";
    r203.theme = DungeonRoomTheme::SafeRoom;
    r203.center = Vec3{-16.0, -20.0, -4.0};
    r203.half_extents = Vec3{5.0, 2.8, 5.5};
    r203.is_safe_room = true;
    r203.connected_rooms = {202u};
    r203.props = {
        {render::DungeonPropKind::BarrelStove, {-16.5, -20.0, -4.2}, 0.25, 1.05},
        {render::DungeonPropKind::MedicalBox, {-14.5, -20.0, -7.2}, 0.1, 1.0},
        {render::DungeonPropKind::VintageRadioTransceiver, {-18.2, -20.0, -2.5}, 1.2, 1.0},
        {render::DungeonPropKind::OldMilitaryCrate, {-18.0, -20.0, -6.5}, 0.4, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {-16.0, -15.6, -4.0}, 0.0, 1.0},
    };
    f2.rooms.push_back(std::move(r203));

    RoomNode r204{};
    r204.room_id = 204u;
    r204.name = "CRYO DESCENT LIFT CHAMBER";
    r204.theme = DungeonRoomTheme::PipeMaze;
    r204.center = Vec3{0.0, -20.0, -23.0};
    r204.half_extents = Vec3{9.5, 2.8, 7.0};
    r204.connected_rooms = {202u};
    r204.props = {
        {render::DungeonPropKind::PowerBox01, {-6.8, -20.0, -23.0}, 1.57, 1.1},
        {render::DungeonPropKind::ModularAirductRectangular01, {6.5, -16.4, -23.0}, 0.0, 1.1},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-3.5, -20.0, -20.5}, 0.1, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {3.5, -20.0, -20.5}, -0.1, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -15.4, -23.0}, 0.0, 1.0},
    };
    f2.rooms.push_back(std::move(r204));

    // Dual flooded corrosive coolant trenches requiring TimberBridge + Gas Mask!
    f2.hazards.push_back(DungeonHazardZone{
        201u, DungeonHazardKind::AcidVat, "FLOODED COOLANT TRENCH SOUTH",
        Vec3{0.0, -20.0, 2.5}, Vec3{9.2, 1.4, 2.2}, 22.0, -4.0, 2.0, 0.0, 1.0, false, true, true});
    f2.hazards.push_back(DungeonHazardZone{
        202u, DungeonHazardKind::AcidVat, "FLOODED COOLANT TRENCH NORTH",
        Vec3{0.0, -20.0, -9.0}, Vec3{9.2, 1.4, 2.2}, 24.0, -4.0, 2.0, 0.0, 1.0, false, true, true});

    f2.checkpoints.push_back(SquadCheckpoint{
        2401u, "PIPE MAZE SAFE ROOM", Vec3{-16.0, -20.0, -4.0}, 4.5, false, true, 22.0});

    f2.airlocks.push_back(AirlockDoor{
        2201u, "CRYO SHAFT PRESSURE GATE", Vec3{0.0, -20.0, -16.0}, Vec3{2.4, 1.9, 0.36},
        0.0, true, 2101u, false, 4.0, 0.0, 0.0, false});

    f2.switches.push_back(PowerSwitch{
        2101u, "EAST COOLANT VALVE OVERRIDE", Vec3{7.8, -20.0, -3.5}, 3.2, false, 2201u, 0u});
    f2.switches.push_back(PowerSwitch{
        2102u, "CRYO LIFT HYDRAULIC INTERLOCK", Vec3{-6.4, -20.0, -23.0}, 3.2, false, 0u, 2301u});

    f2.loot_caches.push_back(LootCache{
        2501u, "SAFE ALCOVE EXPEDITION STASH", Vec3{-17.6, -20.0, -6.2}, 2.9, false, false,
        520u, 8u, 5u, ""});

    EncounterWave w2a{};
    w2a.wave_id = 2001u;
    w2a.title = "PIPE MAZE COOLANT STALKERS";
    w2a.trigger_center = Vec3{0.0, -20.0, -3.5};
    w2a.trigger_radius_m = 14.0;
    w2a.triggered = true;
    w2a.spawns = {
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-3.8, -20.0, -3.5}, 0.0, 230.0f, false, "PIPE MAINTENANCE BOT"},
        {false, MobKind::AcidHusk, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{3.8, -20.0, -3.8}, 0.0, 185.0f, false, "COOLANT ACID-HUSK"},
        {false, MobKind::Phantom, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{0.0, -20.0, -13.0}, 0.0, 175.0f, false, "TUNNEL PHANTOM"},
    };
    f2.waves.push_back(std::move(w2a));

    EncounterWave w2b{};
    w2b.wave_id = 2002u;
    w2b.title = "CRYO LIFT SENTRY PACK";
    w2b.trigger_center = Vec3{0.0, -20.0, -22.5};
    w2b.trigger_radius_m = 9.0;
    w2b.triggered = false;
    w2b.spawns = {
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-3.0, -20.0, -24.5}, 0.0, 240.0f, false, "CRYO LIFT BOT-A"},
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{3.0, -20.0, -24.5}, 0.0, 240.0f, false, "CRYO LIFT BOT-B"},
    };
    f2.waves.push_back(std::move(w2b));

    f2.transitions.push_back(VerticalTransition{
        2301u, "FROZEN CRYO VAULT DESCENT LIFT (F3)", DungeonTransitionKind::Lift,
        2u, 3u, Vec3{0.0, -20.0, -28.0}, 3.4, false, 2102u, false});

    def.floors.push_back(std::move(f2));
  }

  // =========================================================================
  // FLOOR 3 (Y = -42 m): FROZEN CRYO VAULT (-75 C, THIN ICE, AIRLOCK & ARTIFACT)
  // =========================================================================
  {
    FloorLayout f3{};
    f3.floor_number = 3u;
    f3.name = "FROZEN CRYO VAULT";
    f3.subtitle = "Survive -75 C cold, bridge thin ice, breach the vault airlock, and extract the artifact";
    f3.primary_theme = DungeonRoomTheme::CryoVault;
    f3.floor_y_m = -42.0;
    f3.ceiling_height_m = 7.4;
    f3.ambient_temp_c = -75.0;
    f3.gravity_scale = 0.95;
    f3.radar_jammed_by_depth = true;
    f3.fog_color_hex = 0x1b344au;
    f3.fog_density = 0.010;
    f3.spawn_pos = Vec3{0.0, -42.0, 19.0};
    f3.spawn_yaw_rad = 0.0;

    RoomNode r301{};
    r301.room_id = 301u;
    r301.name = "CRYO STAGING ANTECHAMBER";
    r301.theme = DungeonRoomTheme::CryoVault;
    r301.center = Vec3{0.0, -42.0, 16.0};
    r301.half_extents = Vec3{9.5, 3.7, 6.0};
    r301.is_safe_room = true;
    r301.connected_rooms = {302u};
    r301.props = {
        {render::DungeonPropKind::BarrelStove, {-3.4, -42.0, 17.5}, 0.25, 1.05},
        {render::DungeonPropKind::PropaneTank, {-4.8, -42.0, 18.2}, 0.15, 1.0},
        {render::DungeonPropKind::FloodLights, {4.4, -42.0, 16.0}, -0.55, 1.0},
        {render::DungeonPropKind::MedicalBox, {3.8, -42.0, 18.4}, -0.2, 1.0},
        {render::DungeonPropKind::OldMilitaryCrate, {-6.2, -42.0, 14.5}, 0.35, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, -35.8, 16.0}, 0.0, 1.0},
    };
    f3.rooms.push_back(std::move(r301));

    RoomNode r302{};
    r302.room_id = 302u;
    r302.name = "MAIN CRYO SPECIMEN HALL";
    r302.theme = DungeonRoomTheme::CryoVault;
    r302.center = Vec3{0.0, -42.0, -2.0};
    r302.half_extents = Vec3{13.5, 3.7, 12.0};
    r302.connected_rooms = {301u, 303u};
    r302.props = {
        {render::DungeonPropKind::RockFace01, {-11.8, -42.0, 5.0}, 0.40, 1.15},
        {render::DungeonPropKind::RockFace02, {11.8, -42.0, 5.0}, -0.40, 1.15},
        {render::DungeonPropKind::Boulder01, {-9.4, -42.0, -2.0}, 0.60, 1.0},
        {render::DungeonPropKind::Boulder01, {9.4, -42.0, -2.0}, -0.60, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-4.2, -42.0, 1.0}, 0.20, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {4.2, -42.0, 1.0}, -0.20, 1.0},
        {render::DungeonPropKind::PowerBox01, {-10.8, -42.0, -9.5}, 1.57, 1.15},
        {render::DungeonPropKind::ModularIndustrialPipes01, {11.2, -42.0, -9.0}, -1.57, 1.1},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -35.6, 3.5}, 0.0, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -35.6, -7.5}, 0.0, 1.0},
    };
    f3.rooms.push_back(std::move(r302));

    RoomNode r303{};
    r303.room_id = 303u;
    r303.name = "RARE ARTIFACT VAULT";
    r303.theme = DungeonRoomTheme::CryoVault;
    r303.center = Vec3{0.0, -42.0, -22.0};
    r303.half_extents = Vec3{10.0, 3.7, 8.0};
    r303.connected_rooms = {302u};
    r303.props = {
        {render::DungeonPropKind::OldMilitaryCrate, {-4.2, -42.0, -20.5}, 0.3, 1.05},
        {render::DungeonPropKind::AmmoBox, {4.2, -42.0, -20.5}, -0.3, 1.05},
        {render::DungeonPropKind::MetalDetector, {-2.6, -42.0, -21.8}, 0.4, 1.0},
        {render::DungeonPropKind::VintagePocketWatch, {2.6, -42.0, -21.8}, -0.4, 1.2},
        {render::DungeonPropKind::PocketWatch, {0.0, -42.0, -20.0}, 0.0, 1.2},
        {render::DungeonPropKind::WornMetalRack, {-7.8, -42.0, -23.5}, 0.5, 1.0},
        {render::DungeonPropKind::WornMetalRack, {7.8, -42.0, -23.5}, -0.5, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, -35.6, -22.0}, 0.0, 1.0},
    };
    f3.rooms.push_back(std::move(r303));

    // -75 C Cryo Pocket + dual cracking ThinIce catwalk trenches requiring TimberBridge & BarrelStove!
    f3.hazards.push_back(DungeonHazardZone{
        301u, DungeonHazardKind::CryoPocket, "-75 C CRYO SPECIMEN CHAMBER",
        Vec3{0.0, -42.0, -4.0}, Vec3{13.0, 3.4, 15.0}, 9.5, -75.0, 2.0, 0.0, 1.0, false, false, true});
    f3.hazards.push_back(DungeonHazardZone{
        302u, DungeonHazardKind::ThinIce, "CRACKING THIN ICE TRENCH SOUTH",
        Vec3{0.0, -42.0, 5.2}, Vec3{9.2, 1.2, 2.0}, 26.0, -75.0, 2.0, 0.0, 1.0, false, false, true});
    f3.hazards.push_back(DungeonHazardZone{
        303u, DungeonHazardKind::ThinIce, "CRACKING THIN ICE TRENCH NORTH",
        Vec3{0.0, -42.0, -9.2}, Vec3{9.2, 1.2, 2.0}, 28.0, -75.0, 2.0, 0.0, 1.0, false, false, true});

    f3.checkpoints.push_back(SquadCheckpoint{
        3401u, "CRYO STAGING HEATER", Vec3{-4.0, -42.0, 17.5}, 3.6, true, true, 20.0});

    // Hold-the-line Vault Airlock puzzle protecting the Rare Artifact Vault!
    f3.airlocks.push_back(AirlockDoor{
        3201u, "RARE ARTIFACT VAULT AIRLOCK", Vec3{0.0, -42.0, -14.0}, Vec3{2.5, 2.0, 0.40},
        0.0, true, 3101u, true, 5.0, 0.0, 0.0, false});

    f3.switches.push_back(PowerSwitch{
        3101u, "CRYO VAULT SEAL OVERRIDE", Vec3{-10.2, -42.0, -9.5}, 3.4, false, 3201u, 0u});

    // Rare Artifact Vault centerpiece cache!
    f3.loot_caches.push_back(LootCache{
        3501u, "RARE ARTIFACT VAULT", Vec3{0.0, -42.0, -21.0}, 3.2, false, true,
        1600u, 8u, 6u, "SUBZERO MAGNETIC CORE"});

    // Main specimen hall encounter: CRYO WARDEN YETI mini-boss + PolarBear + CorruptedFactoryBot!
    EncounterWave w3a{};
    w3a.wave_id = 3001u;
    w3a.title = "CRYO VAULT WARDEN PACK";
    w3a.trigger_center = Vec3{0.0, -42.0, -2.0};
    w3a.trigger_radius_m = 16.0;
    w3a.triggered = true;
    w3a.spawns = {
        {true, MobKind::Kinetic, render::HeroEntityKind::Yeti,
         Vec3{0.0, -42.0, -4.5}, 0.0, 1250.0f, true, "CRYO WARDEN YETI"},
        {true, MobKind::Kinetic, render::HeroEntityKind::PolarBear,
         Vec3{-5.8, -42.0, -1.2}, 0.0, 340.0f, false, "VAULT ARCTIC BEAR"},
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{5.8, -42.0, -1.2}, 0.0, 265.0f, false, "CRYO LAB AUTOMATON"},
    };
    f3.waves.push_back(std::move(w3a));

    // Hold-the-line counterattack triggered when breaching the Rare Artifact Vault Airlock!
    EncounterWave w3b{};
    w3b.wave_id = 3002u;
    w3b.title = "VAULT AIRLOCK BREACH AMBUSH";
    w3b.trigger_center = Vec3{0.0, -42.0, -12.0};
    w3b.trigger_radius_m = 6.0;
    w3b.triggered = false;
    w3b.trigger_on_breach_door_id = 3201u;
    w3b.spawns = {
        {true, MobKind::Kinetic, render::HeroEntityKind::Yeti,
         Vec3{-4.2, -42.0, -11.0}, 0.0, 390.0f, false, "CRYO BREACH YETI"},
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{4.2, -42.0, -11.0}, 0.0, 260.0f, false, "VAULT SECURITY BOT"},
    };
    f3.waves.push_back(std::move(w3b));

    f3.transitions.push_back(VerticalTransition{
        3301u, "VAULT SURFACE EXTRACTION LIFT", DungeonTransitionKind::ExtractionLift,
        3u, 1u, Vec3{0.0, -42.0, -28.0}, 3.6, false, 0u, true});

    def.floors.push_back(std::move(f3));
  }

  return def;
}

}  // namespace shooter::gameplay
