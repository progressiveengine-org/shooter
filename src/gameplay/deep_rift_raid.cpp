// SPDX-License-Identifier: AGPL-3.0-only
#include "gameplay/deep_rift_raid.hpp"

#include <utility>

namespace shooter::gameplay {

namespace {

constexpr double kPi = 3.14159265358979323846;

}  // namespace

DungeonDefinition makeWaldauDeepRiftRaidDungeon() {
  DungeonDefinition def{};
  def.dungeon_id = "waldau_deep_rift";
  def.title = "WALDAU DEEP RIFT";
  def.description =
      "Flagship 5-floor vertical co-op raid descending through the Collapsed Granite Adit, "
      "Marshak Vitrified Galleries, Flooded Acid & 0.62g Low-G Shaft, -75 C Cryo Pocket, "
      "and the Shattered Equatorial Tungsten Belt Arena of RIFT-LEVIATHAN.";
  def.recommended_squad = 4u;

  // =========================================================================
  // FLOOR 1: Collapsed Granite Adit (Chasm + Ledges + Kinetic & Factory Bots)
  // =========================================================================
  {
    FloorLayout f1{};
    f1.floor_number = 1u;
    f1.name = "GRANITE ADIT";
    f1.subtitle = "Span the granite chasm with Timber Bridge, repel bots & Kinetics";
    f1.primary_theme = DungeonRoomTheme::GraniteAdit;
    f1.floor_y_m = 0.0;
    f1.ceiling_height_m = 5.8;
    f1.ambient_temp_c = 10.0;
    f1.gravity_scale = 1.0;
    f1.radar_jammed_by_depth = true;
    f1.fog_color_hex = 0x171d24u;
    f1.fog_density = 0.015;
    f1.spawn_pos = Vec3{0.0, 0.0, 15.5};
    f1.spawn_yaw_rad = 0.0;

    RoomNode r101{};
    r101.room_id = 101u;
    r101.name = "ADIT ENTRY LEDGE";
    r101.theme = DungeonRoomTheme::GraniteAdit;
    r101.center = Vec3{0.0, 0.0, 12.0};
    r101.half_extents = Vec3{11.0, 2.9, 8.0};
    r101.connected_rooms = {102u};
    r101.ledges = {
        {Vec3{-7.8, 1.35, 11.2}, Vec3{2.4, 0.18, 2.6}, "WEST OVERWATCH LEDGE"},
        {Vec3{7.8, 1.35, 11.2}, Vec3{2.4, 0.18, 2.6}, "EAST OVERWATCH LEDGE"},
    };
    r101.props = {
        {render::DungeonPropKind::RockFace01, {-9.4, 0.0, 14.2}, 0.45, 1.15},
        {render::DungeonPropKind::RockFace02, {9.4, 0.0, 14.0}, -0.50, 1.18},
        {render::DungeonPropKind::FloodLights, {-5.2, 0.0, 10.4}, 0.45, 1.0},
        {render::DungeonPropKind::PortableGenerator, {-6.6, 0.0, 11.2}, 0.30, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {3.6, 0.0, 6.2}, 0.16, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {-3.8, 0.0, 6.0}, -0.14, 1.0},
        {render::DungeonPropKind::WornMetalRack, {-8.8, 0.0, 16.5}, 1.57, 1.0},
        {render::DungeonPropKind::Barrel01, {6.8, 0.0, 9.8}, 0.0, 1.0},
        {render::DungeonPropKind::PropaneTank, {6.0, 0.0, 10.2}, 0.42, 1.0},
        {render::DungeonPropKind::AmmoBox, {5.5, 0.0, 11.6}, 0.20, 1.0},
        {render::DungeonPropKind::WoodenLadder, {-5.4, 0.0, 12.2}, 1.57, 0.72},
        {render::DungeonPropKind::IndustrialCagedSconce, {9.8, 2.8, 9.5}, -1.57, 1.0},
    };
    f1.rooms.push_back(std::move(r101));

    RoomNode r102{};
    r102.room_id = 102u;
    r102.name = "COLLAPSED GRANITE FAULT CHASM";
    r102.theme = DungeonRoomTheme::GraniteAdit;
    r102.center = Vec3{0.0, 0.0, -6.0};
    r102.half_extents = Vec3{11.5, 2.9, 10.0};
    r102.has_catwalk_grating = true;
    r102.connected_rooms = {101u, 103u};
    r102.ledges = {
        {Vec3{-8.2, 1.55, -8.5}, Vec3{2.2, 0.18, 3.0}, "COLLAPSED GRANITE SHELF W"},
        {Vec3{8.2, 1.55, -8.5}, Vec3{2.2, 0.18, 3.0}, "COLLAPSED GRANITE SHELF E"},
    };
    r102.props = {
        {render::DungeonPropKind::Boulder01, {-8.6, 0.0, -2.6}, 0.70, 1.15},
        {render::DungeonPropKind::Rock07, {8.8, 0.0, -2.4}, -0.60, 1.10},
        {render::DungeonPropKind::Rock09, {-9.0, 0.0, -12.2}, 0.35, 1.05},
        {render::DungeonPropKind::OverheadCrane, {0.0, 0.5, -7.5}, 0.0, 0.85},
        {render::DungeonPropKind::ModularAirductRectangular01, {0.0, 4.6, -7.5}, 0.0, 1.0},
        {render::DungeonPropKind::UtilityBox01, {-9.4, 0.0, -13.2}, 1.57, 1.0},
        {render::DungeonPropKind::PowerBox01, {10.2, 1.2, -13.2}, -1.57, 1.0},
        {render::DungeonPropKind::ModularElectricCables, {10.0, 1.3, -11.4}, -1.57, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-3.5, 0.0, -11.8}, 0.18, 1.0},
        {render::DungeonPropKind::Barrel02, {6.4, 0.0, -12.6}, 0.0, 1.0},
    };
    f1.rooms.push_back(std::move(r102));

    RoomNode r103{};
    r103.room_id = 103u;
    r103.name = "ADIT SERVICE LIFT ANTECHAMBER";
    r103.theme = DungeonRoomTheme::IndustrialSubstation;
    r103.center = Vec3{0.0, 0.0, -24.0};
    r103.half_extents = Vec3{9.5, 2.9, 8.0};
    r103.connected_rooms = {102u};
    r103.props = {
        {render::DungeonPropKind::ModularChainlinkFence, {-6.0, 0.0, -24.0}, 1.57, 1.0},
        {render::DungeonPropKind::WornMetalRack, {7.2, 0.0, -23.0}, -1.57, 1.0},
        {render::DungeonPropKind::FloodLights, {5.4, 0.0, -28.5}, -2.4, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, 4.8, -24.0}, 0.0, 1.0},
        {render::DungeonPropKind::MedicalBox, {5.2, 0.0, -25.2}, -0.30, 1.0},
        {render::DungeonPropKind::MetalJerrycan, {-6.2, 0.0, -27.2}, 0.40, 1.0},
    };
    f1.rooms.push_back(std::move(r103));

    f1.hazards.push_back(DungeonHazardZone{
        1101u, DungeonHazardKind::Chasm, "COLLAPSED GRANITE CHASM",
        Vec3{0.0, 0.0, 0.5}, Vec3{10.0, 2.2, 2.4}, 34.0, 10.0, 3.0, 0.0, 1.0, false, false, true});

    f1.switches.push_back(PowerSwitch{
        2101u, "ADIT SHAFT BREAKER", Vec3{8.4, 0.0, -13.2}, 3.2, false, 3101u, 4101u});
    f1.airlocks.push_back(AirlockDoor{
        3101u, "ADIT BLAST AIRLOCK", Vec3{0.0, 0.0, -16.0}, Vec3{3.0, 2.0, 0.4},
        0.0, true, 2101u, false, 4.0, 0.0, 0.0, false});
    f1.checkpoints.push_back(SquadCheckpoint{
        5101u, "ADIT ENTRY STAGING", Vec3{0.0, 0.0, 16.5}, 4.5, true, false, 16.0});
    f1.loot_caches.push_back(LootCache{
        6101u, "UNION EXPEDITION CRATE", Vec3{4.8, 0.0, 11.2}, 2.8, false, false,
        350u, 8u, 4u, ""});
    f1.transitions.push_back(VerticalTransition{
        4101u, "SHAFT LIFT TO FLOOR 2 (MARSHAK GALLERIES)", DungeonTransitionKind::Lift,
        1u, 2u, Vec3{0.0, 0.0, -28.5}, 3.6, false, 2101u, false});

    EncounterWave w1{};
    w1.wave_id = 7101u;
    w1.title = "COLLAPSED ADIT AMBUSH";
    w1.trigger_center = Vec3{0.0, 0.0, 10.0};
    w1.trigger_radius_m = 14.0;
    w1.spawns = {
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-3.4, 0.0, -5.8}, kPi, 210.0f, false, "CORRUPTED BOT-01"},
        {false, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{3.6, 0.0, -6.5}, kPi, 155.0f, false, "KINETIC STALKER-A"},
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-4.6, 0.0, -12.4}, kPi, 210.0f, false, "CORRUPTED BOT-02"},
        {false, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{4.2, 0.0, -13.0}, kPi, 155.0f, false, "KINETIC STALKER-B"},
    };
    f1.waves.push_back(std::move(w1));
    def.floors.push_back(std::move(f1));
  }

  // =========================================================================
  // FLOOR 2: Marshak Vitrified Galleries (Plasma Arcs, Slag Golem, Safe Room)
  // =========================================================================
  {
    FloorLayout f2{};
    f2.floor_number = 2u;
    f2.name = "MARSHAK GALLERIES";
    f2.subtitle = "Ground plasma arcs with Pylons, defeat SLAG GOLEM, reach Safe Room #1";
    f2.primary_theme = DungeonRoomTheme::VitrifiedGallery;
    f2.floor_y_m = -22.0;
    f2.ceiling_height_m = 6.2;
    f2.ambient_temp_c = 24.0;
    f2.gravity_scale = 1.0;
    f2.radar_jammed_by_depth = true;
    f2.fog_color_hex = 0x191526u;
    f2.fog_density = 0.015;
    f2.spawn_pos = Vec3{0.0, -22.0, 20.5};
    f2.spawn_yaw_rad = 0.0;

    RoomNode r201{};
    r201.room_id = 201u;
    r201.name = "SCORCHED GLASS VESTIBULE";
    r201.theme = DungeonRoomTheme::VitrifiedGallery;
    r201.center = Vec3{0.0, -22.0, 16.0};
    r201.half_extents = Vec3{11.5, 3.1, 8.0};
    r201.connected_rooms = {202u};
    r201.props = {
        {render::DungeonPropKind::MoonRock01, {-9.2, -22.0, 16.5}, 0.45, 1.35},
        {render::DungeonPropKind::MoonRock02, {9.2, -22.0, 15.8}, -0.55, 1.35},
        {render::DungeonPropKind::RockFace02, {-9.6, -22.0, 10.5}, 0.30, 1.10},
        {render::DungeonPropKind::FloodLights, {-5.0, -22.0, 14.5}, 0.55, 1.0},
        {render::DungeonPropKind::PowerBox01, {10.1, -20.8, 13.5}, -1.57, 1.0},
        {render::DungeonPropKind::ModularElectricCables, {9.9, -20.7, 15.2}, -1.57, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {-3.8, -22.0, 10.4}, -0.18, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {3.8, -22.0, 10.4}, 0.18, 1.0},
        {render::DungeonPropKind::Barrel03, {6.8, -22.0, 13.8}, 0.0, 1.0},
        {render::DungeonPropKind::IndustrialCagedSconce, {-10.0, -19.2, 13.0}, 1.57, 1.0},
    };
    f2.rooms.push_back(std::move(r201));

    RoomNode r202{};
    r202.room_id = 202u;
    r202.name = "MARSHAK PLASMA-ARC GALLERY";
    r202.theme = DungeonRoomTheme::VitrifiedGallery;
    r202.center = Vec3{0.0, -22.0, -4.0};
    r202.half_extents = Vec3{12.5, 3.1, 12.0};
    r202.has_catwalk_grating = true;
    r202.connected_rooms = {201u, 203u};
    r202.props = {
        {render::DungeonPropKind::MoonRock03, {-10.2, -22.0, 1.5}, 0.60, 1.45},
        {render::DungeonPropKind::MoonRock04, {10.2, -22.0, -5.5}, -0.45, 1.45},
        {render::DungeonPropKind::OverheadCrane, {0.0, -21.2, -4.5}, 0.0, 0.90},
        {render::DungeonPropKind::ModularPipes, {-10.8, -22.0, -9.0}, 1.57, 1.0},
        {render::DungeonPropKind::UtilityBox02, {-10.6, -22.0, -13.0}, 1.57, 1.0},
        {render::DungeonPropKind::PowerBox01, {11.0, -20.8, -13.0}, -1.57, 1.0},
        {render::DungeonPropKind::ModularElectricCables, {10.8, -20.7, -11.2}, -1.57, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-4.4, -22.0, -1.2}, 0.22, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {4.4, -22.0, -1.2}, -0.22, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -16.8, -4.0}, 0.0, 1.0},
        {render::DungeonPropKind::Barrel01, {7.6, -22.0, -11.5}, 0.0, 1.0},
    };
    f2.rooms.push_back(std::move(r202));

    RoomNode r203{};
    r203.room_id = 203u;
    r203.name = "SQUAD SAFE ROOM #1 & SHAFT LIFT";
    r203.theme = DungeonRoomTheme::SafeRoom;
    r203.center = Vec3{0.0, -22.0, -24.0};
    r203.half_extents = Vec3{10.0, 3.1, 8.0};
    r203.is_safe_room = true;
    r203.connected_rooms = {202u};
    r203.props = {
        {render::DungeonPropKind::BarrelStove, {-4.8, -22.0, -23.5}, 0.35, 1.0},
        {render::DungeonPropKind::FloodLights, {5.4, -22.0, -28.0}, -2.35, 1.0},
        {render::DungeonPropKind::WornMetalRack, {-8.2, -22.0, -23.5}, 1.57, 1.0},
        {render::DungeonPropKind::MedicalBox, {-6.4, -22.0, -22.4}, 0.25, 1.0},
        {render::DungeonPropKind::AmmoBox, {-6.2, -22.0, -24.4}, -0.20, 1.0},
        {render::DungeonPropKind::VintageRadioTransceiver, {-7.6, -21.1, -24.0}, 1.57, 1.0},
        {render::DungeonPropKind::PortableGenerator, {7.2, -22.0, -22.5}, -0.40, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, -16.8, -24.0}, 0.0, 1.0},
    };
    f2.rooms.push_back(std::move(r203));

    f2.hazards.push_back(DungeonHazardZone{
        2101u, DungeonHazardKind::ElectricArc, "MARSHAK PLASMA CONDUIT A",
        Vec3{0.0, -22.0, 1.5}, Vec3{7.5, 2.8, 4.2}, 24.0, 24.0, 2.0, 1.3, 1.0, false, false, true});
    f2.hazards.push_back(DungeonHazardZone{
        2102u, DungeonHazardKind::ElectricArc, "MARSHAK PLASMA CONDUIT B",
        Vec3{0.0, -22.0, -9.5}, Vec3{7.5, 2.8, 4.2}, 26.0, 26.0, 1.8, 0.9, 1.0, false, false, true});

    f2.switches.push_back(PowerSwitch{
        2201u, "GALLERY BULKHEAD POWER SWITCH", Vec3{9.5, -22.0, -13.0}, 3.4, false, 3201u, 4201u});
    f2.airlocks.push_back(AirlockDoor{
        3201u, "SAFE ROOM BLAST BULKHEAD", Vec3{0.0, -22.0, -16.0}, Vec3{3.0, 2.0, 0.4},
        0.0, true, 2201u, false, 4.0, 0.0, 0.0, false});
    f2.checkpoints.push_back(SquadCheckpoint{
        5201u, "MARSHAK SQUAD SAFE ROOM #1", Vec3{-4.8, -22.0, -23.5}, 5.0, false, true, 26.0});
    f2.loot_caches.push_back(LootCache{
        6201u, "SAFE ROOM MUNITIONS CACHE", Vec3{5.2, -22.0, -23.0}, 2.8, false, false,
        450u, 10u, 6u, ""});
    f2.transitions.push_back(VerticalTransition{
        4201u, "LIFT TO FLOOR 3 (ACID COLLECTOR & LOW-G SHAFT)", DungeonTransitionKind::Lift,
        2u, 3u, Vec3{0.0, -22.0, -29.0}, 3.6, false, 2201u, true});

    EncounterWave w2{};
    w2.wave_id = 7201u;
    w2.title = "MARSHAK VITRIFIED GUARD & SLAG GOLEM";
    w2.trigger_center = Vec3{0.0, -22.0, 14.0};
    w2.trigger_radius_m = 16.0;
    w2.spawns = {
        {true, MobKind::GravBehemoth, render::HeroEntityKind::SlagGolem,
         Vec3{0.0, -22.0, -10.5}, kPi, 760.0f, true, "SLAG GOLEM"},
        {false, MobKind::VoltPack, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-4.5, -22.0, -3.5}, kPi, 135.0f, false, "VOLT-HOUND ALPHA"},
        {false, MobKind::VoltPack, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{4.6, -22.0, -4.0}, kPi, 135.0f, false, "VOLT-HOUND BETA"},
        {false, MobKind::AegisBreacher, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-3.4, -22.0, -7.8}, kPi, 240.0f, false, "AEGIS BREACHER"},
    };
    f2.waves.push_back(std::move(w2));
    def.floors.push_back(std::move(f2));
  }

  // =========================================================================
  // FLOOR 3: Flooded Acid Collector & 0.62g Low-G Shaft + Hidden Blueprint Vault
  // =========================================================================
  {
    FloorLayout f3{};
    f3.floor_number = 3u;
    f3.name = "ACID & 0.62G SHAFT";
    f3.subtitle = "Equip Gas Mask (F7), bridge Acid Vats, traverse 0.62g platforms, find Vault";
    f3.primary_theme = DungeonRoomTheme::AcidCollector;
    f3.floor_y_m = -44.0;
    f3.ceiling_height_m = 7.4;
    f3.ambient_temp_c = 15.0;
    f3.gravity_scale = 0.62;
    f3.radar_jammed_by_depth = true;
    f3.fog_color_hex = 0x122219u;
    f3.fog_density = 0.017;
    f3.spawn_pos = Vec3{0.0, -44.0, 20.5};
    f3.spawn_yaw_rad = 0.0;

    RoomNode r301{};
    r301.room_id = 301u;
    r301.name = "TOXIC COLLECTOR BASIN";
    r301.theme = DungeonRoomTheme::AcidCollector;
    r301.center = Vec3{0.0, -44.0, 14.0};
    r301.half_extents = Vec3{12.0, 3.7, 10.0};
    r301.connected_rooms = {302u};
    r301.props = {
        {render::DungeonPropKind::ModularIndustrialPipes01, {-10.0, -44.0, 16.0}, 1.57, 1.15},
        {render::DungeonPropKind::ModularPipes, {10.2, -44.0, 15.5}, -1.57, 1.05},
        {render::DungeonPropKind::ModularAirductCircular01, {0.0, -38.4, 14.0}, 0.0, 1.05},
        {render::DungeonPropKind::FloodLights, {-5.6, -44.0, 15.8}, 0.45, 1.0},
        {render::DungeonPropKind::Barrel02, {7.2, -44.0, 16.5}, 0.0, 1.0},
        {render::DungeonPropKind::PropaneTank, {6.2, -44.0, 17.0}, 0.38, 1.0},
        {render::DungeonPropKind::OldGasMask, {-3.5, -44.0, 16.8}, 0.25, 1.0},
        {render::DungeonPropKind::MetalJerrycan, {5.0, -44.0, 17.2}, -0.30, 1.0},
    };
    f3.rooms.push_back(std::move(r301));

    RoomNode r302{};
    r302.room_id = 302u;
    r302.name = "0.62G VERTICAL PLATFORMING SHAFT";
    r302.theme = DungeonRoomTheme::AcidCollector;
    r302.center = Vec3{0.0, -44.0, -8.0};
    r302.half_extents = Vec3{12.5, 3.7, 12.0};
    r302.has_catwalk_grating = true;
    r302.connected_rooms = {301u, 303u};
    r302.ledges = {
        {Vec3{-6.2, -42.4, -0.5}, Vec3{2.4, 0.20, 2.4}, "LOW-G PAD ALPHA (+1.6M)"},
        {Vec3{6.2, -41.1, -4.5}, Vec3{2.4, 0.20, 2.4}, "LOW-G PAD BETA (+2.9M)"},
        {Vec3{0.0, -39.9, -9.2}, Vec3{2.8, 0.20, 2.4}, "LOW-G CATWALK APEX (+4.1M)"},
        {Vec3{8.6, -41.4, -8.0}, Vec3{2.2, 0.20, 2.6}, "EAST VAULT ACCESS LEDGE"},
    };
    r302.props = {
        {render::DungeonPropKind::ModularIndustrialPipes01, {-10.6, -44.0, -6.0}, 1.57, 1.2},
        {render::DungeonPropKind::OverheadCrane, {0.0, -42.0, -8.5}, 0.0, 0.92},
        {render::DungeonPropKind::PowerBox01, {-10.8, -42.8, -16.5}, 1.57, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-3.8, -44.0, -13.5}, 0.15, 1.0},
        {render::DungeonPropKind::Barrel01, {7.4, -44.0, -14.2}, 0.0, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -37.8, -8.0}, 0.0, 1.0},
    };
    f3.rooms.push_back(std::move(r302));

    // Hidden Blueprint Vault tucked behind the East portal of the Low-G Shaft!
    RoomNode r303{};
    r303.room_id = 303u;
    r303.name = "HIDDEN BLUEPRINT VAULT";
    r303.theme = DungeonRoomTheme::IndustrialSubstation;
    r303.center = Vec3{17.5, -44.0, -8.0};
    r303.half_extents = Vec3{5.5, 3.7, 6.0};
    r303.connected_rooms = {302u};
    r303.props = {
        {render::DungeonPropKind::ModularChainlinkFence, {14.2, -44.0, -4.5}, 0.0, 0.9},
        {render::DungeonPropKind::WornMetalRack, {20.6, -44.0, -11.2}, -1.57, 1.0},
        {render::DungeonPropKind::PowerBox01, {21.2, -42.8, -5.0}, -1.57, 1.0},
        {render::DungeonPropKind::VintagePocketWatch, {18.6, -43.1, -6.8}, 0.2, 1.0},
        {render::DungeonPropKind::MetalDetector, {17.2, -44.0, -10.5}, 0.45, 1.0},
        {render::DungeonPropKind::MedicalBox, {19.5, -44.0, -10.0}, -0.35, 1.0},
    };
    f3.rooms.push_back(std::move(r303));

    f3.hazards.push_back(DungeonHazardZone{
        3101u, DungeonHazardKind::AcidVat, "TOXIC ACID COLLECTOR VAT A",
        Vec3{0.0, -44.0, 10.5}, Vec3{10.2, 1.8, 2.5}, 24.0, 15.0, 3.0, 0.0, 1.0, false, true, true});
    f3.hazards.push_back(DungeonHazardZone{
        3102u, DungeonHazardKind::AcidVat, "CORROSIVE SUMP TRENCH B",
        Vec3{0.0, -44.0, -4.5}, Vec3{10.5, 1.8, 2.6}, 26.0, 15.0, 3.0, 0.0, 1.0, false, true, true});

    f3.switches.push_back(PowerSwitch{
        2301u, "LOW-G SHAFT DROP BREAKER", Vec3{-9.6, -44.0, -16.5}, 3.4, false, 0u, 4301u});
    f3.loot_caches.push_back(LootCache{
        6301u, "HIDDEN BLUEPRINT VAULT CHEST", Vec3{19.0, -44.0, -8.0}, 3.0, false, true,
        950u, 12u, 8u, "WALDAU MARSHAK COIL MK-III"});
    f3.transitions.push_back(VerticalTransition{
        4301u, "LOW-G DROP SHAFT TO FLOOR 4 (CRYO POCKET)", DungeonTransitionKind::LowGShaft,
        3u, 4u, Vec3{0.0, -44.0, -17.8}, 3.8, false, 2301u, false});

    EncounterWave w3{};
    w3.wave_id = 7301u;
    w3.title = "ACID COLLECTOR LOW-G SWARM";
    w3.trigger_center = Vec3{0.0, -44.0, 14.0};
    w3.trigger_radius_m = 16.0;
    w3.spawns = {
        {false, MobKind::GravBehemoth, render::HeroEntityKind::SlagGolem,
         Vec3{0.0, -44.0, -13.5}, kPi, 580.0f, false, "GRAV-BEHEMOTH ALPHA"},
        {false, MobKind::PsyWeaver, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-4.8, -44.0, -9.8}, kPi, 175.0f, false, "PSY-WEAVER"},
        {false, MobKind::AcidHusk, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{4.6, -44.0, -9.2}, kPi, 190.0f, false, "ACID-HUSK A"},
        {false, MobKind::AcidHusk, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-3.4, -44.0, 2.2}, kPi, 190.0f, false, "ACID-HUSK B"},
    };
    f3.waves.push_back(std::move(w3));
    def.floors.push_back(std::move(f3));
  }

  // =========================================================================
  // FLOOR 4: Subterranean -75 C Cryo Pocket & Hold-The-Line Blast Airlock
  // =========================================================================
  {
    FloorLayout f4{};
    f4.floor_number = 4u;
    f4.name = "CRYO POCKET -75C";
    f4.subtitle = "Survive -75 C with Barrel Stoves, bridge Thin Ice, hold Blast Airlock breach";
    f4.primary_theme = DungeonRoomTheme::CryoPocket;
    f4.floor_y_m = -68.0;
    f4.ceiling_height_m = 6.0;
    f4.ambient_temp_c = -8.0;
    f4.gravity_scale = 1.0;
    f4.radar_jammed_by_depth = true;
    f4.fog_color_hex = 0x102535u;
    f4.fog_density = 0.017;
    f4.spawn_pos = Vec3{0.0, -68.0, 16.5};
    f4.spawn_yaw_rad = 0.0;

    RoomNode r401{};
    r401.room_id = 401u;
    r401.name = "FROSTED ENTRY VESTIBULE";
    r401.theme = DungeonRoomTheme::CryoPocket;
    r401.center = Vec3{0.0, -68.0, 16.0};
    r401.half_extents = Vec3{11.0, 3.0, 7.0};
    r401.connected_rooms = {402u};
    r401.props = {
        {render::DungeonPropKind::RockFace01, {-9.2, -68.0, 16.5}, 0.50, 1.15},
        {render::DungeonPropKind::FloodLights, {-5.2, -68.0, 14.5}, 0.45, 1.0},
        {render::DungeonPropKind::WoodenLadder, {-8.6, -68.0, 19.5}, 0.0, 0.85},
        {render::DungeonPropKind::OldGasMask, {-3.4, -68.0, 15.8}, 0.20, 1.0},
        {render::DungeonPropKind::AmmoBox, {5.5, -68.0, 16.5}, -0.25, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {3.8, -68.0, 11.2}, 0.16, 1.0},
    };
    f4.rooms.push_back(std::move(r401));

    RoomNode r402{};
    r402.room_id = 402u;
    r402.name = "-75 C SUBTERRANEAN CRYO POCKET";
    r402.theme = DungeonRoomTheme::CryoPocket;
    r402.center = Vec3{0.0, -68.0, -4.0};
    r402.half_extents = Vec3{12.5, 3.0, 13.0};
    r402.connected_rooms = {401u, 403u};
    r402.props = {
        {render::DungeonPropKind::Mountainside, {-10.2, -68.0, -7.5}, 0.65, 0.58},
        {render::DungeonPropKind::RockFace02, {10.0, -68.0, -6.5}, -0.58, 1.18},
        {render::DungeonPropKind::Boulder01, {-8.8, -68.0, 4.5}, 0.40, 1.15},
        {render::DungeonPropKind::FloodLights, {5.8, -68.0, -14.2}, -2.4, 1.0},
        {render::DungeonPropKind::HangingIndustrialLamp, {0.0, -63.0, -4.0}, 0.0, 1.0},
        {render::DungeonPropKind::ModularPipes, {-10.8, -68.0, -12.5}, 1.57, 1.0},
        {render::DungeonPropKind::PowerBox01, {10.8, -66.8, -14.2}, -1.57, 1.0},
        {render::DungeonPropKind::Barrel02, {-6.8, -68.0, -13.5}, 0.0, 1.0},
        {render::DungeonPropKind::PropaneTank, {-5.8, -68.0, -14.0}, 0.35, 1.0},
    };
    f4.rooms.push_back(std::move(r402));

    RoomNode r403{};
    r403.room_id = 403u;
    r403.name = "PRE-ARENA STAGING SAFE ROOM";
    r403.theme = DungeonRoomTheme::SafeRoom;
    r403.center = Vec3{0.0, -68.0, -25.0};
    r403.half_extents = Vec3{9.5, 3.0, 8.0};
    r403.is_safe_room = true;
    r403.connected_rooms = {402u};
    r403.props = {
        {render::DungeonPropKind::BarrelStove, {-4.5, -68.0, -24.5}, 0.25, 1.0},
        {render::DungeonPropKind::FloodLights, {5.0, -68.0, -28.5}, -2.3, 1.0},
        {render::DungeonPropKind::MedicalBox, {-6.0, -68.0, -23.5}, 0.20, 1.0},
        {render::DungeonPropKind::WornMetalRack, {7.4, -68.0, -24.0}, -1.57, 1.0},
        {render::DungeonPropKind::CagedHangingLight, {0.0, -63.0, -25.0}, 0.0, 1.0},
    };
    f4.rooms.push_back(std::move(r403));

    f4.hazards.push_back(DungeonHazardZone{
        4101u, DungeonHazardKind::CryoPocket, "-75 C DEEP CRYO POCKET",
        Vec3{0.0, -68.0, -4.0}, Vec3{12.0, 2.9, 12.2}, 11.0, -75.0, 3.0, 0.0, 1.0, false, false, true});
    f4.hazards.push_back(DungeonHazardZone{
        4102u, DungeonHazardKind::ThinIce, "CRACKING CRYO ICE BRIDGE",
        Vec3{0.0, -68.0, 2.0}, Vec3{9.8, 1.3, 2.4}, 26.0, -75.0, 3.0, 0.0, 1.0, false, false, true});

    f4.switches.push_back(PowerSwitch{
        2401u, "FROZEN AIRLOCK OVERRIDE SWITCH", Vec3{8.8, -68.0, -14.2}, 3.4, false, 3401u, 4401u});
    f4.airlocks.push_back(AirlockDoor{
        3401u, "DEEP RIFT BLAST AIRLOCK", Vec3{0.0, -68.0, -17.0}, Vec3{3.2, 2.1, 0.45},
        0.0, true, 2401u, true, 6.0, 0.0, 0.0, false});
    f4.checkpoints.push_back(SquadCheckpoint{
        5401u, "PRE-ARENA STAGING SAFE ROOM", Vec3{-4.5, -68.0, -24.5}, 4.8, false, true, 28.0});
    f4.loot_caches.push_back(LootCache{
        6401u, "CRYO EXPEDITION STASH", Vec3{4.8, -68.0, 14.5}, 2.8, false, false,
        480u, 10u, 6u, ""});
    f4.transitions.push_back(VerticalTransition{
        4401u, "HEAVY LIFT TO FLOOR 5 (TUNGSTEN ARENA)", DungeonTransitionKind::Lift,
        4u, 5u, Vec3{0.0, -68.0, -29.8}, 3.8, false, 2401u, false});

    EncounterWave w4a{};
    w4a.wave_id = 7401u;
    w4a.title = "CRYO POCKET PREDATORS";
    w4a.trigger_center = Vec3{0.0, -68.0, 14.0};
    w4a.trigger_radius_m = 16.0;
    w4a.spawns = {
        {true, MobKind::Phantom, render::HeroEntityKind::Yeti,
         Vec3{-3.8, -68.0, -5.5}, kPi, 340.0f, false, "ALPHA CRYO YETI"},
        {true, MobKind::Phantom, render::HeroEntityKind::PolarBear,
         Vec3{4.2, -68.0, -5.0}, kPi, 310.0f, false, "SUBTERRANEAN POLAR BEAR"},
        {false, MobKind::Phantom, render::HeroEntityKind::Yeti,
         Vec3{0.2, -68.0, -11.5}, kPi, 180.0f, false, "CRYO PHANTOM STALKER"},
    };
    f4.waves.push_back(std::move(w4a));

    // Hold-the-line ambush wave that spawns as soon as squad starts breaching Airlock 3401!
    EncounterWave w4b{};
    w4b.wave_id = 7402u;
    w4b.title = "BLAST AIRLOCK BREACH AMBUSH";
    w4b.trigger_center = Vec3{0.0, -68.0, -15.0};
    w4b.trigger_radius_m = 2.0;
    w4b.trigger_on_breach_door_id = 3401u;
    w4b.spawns = {
        {true, MobKind::Phantom, render::HeroEntityKind::Yeti,
         Vec3{-5.2, -68.0, -9.0}, kPi, 320.0f, false, "BREACH YETI"},
        {false, MobKind::Phantom, render::HeroEntityKind::Yeti,
         Vec3{5.0, -68.0, -9.5}, kPi, 175.0f, false, "PHASE PHANTOM"},
    };
    f4.waves.push_back(std::move(w4b));
    def.floors.push_back(std::move(f4));
  }

  // =========================================================================
  // FLOOR 5: Shattered Tungsten Belt Arena (3-Phase Raid Boss RIFT-LEVIATHAN)
  // =========================================================================
  {
    FloorLayout f5{};
    f5.floor_number = 5u;
    f5.name = "TUNGSTEN ARENA";
    f5.subtitle = "Use Tungsten Belt cover, build Pylons in Phase 2, slay RIFT-LEVIATHAN";
    f5.primary_theme = DungeonRoomTheme::TungstenArena;
    f5.floor_y_m = -96.0;
    f5.ceiling_height_m = 11.0;
    f5.ambient_temp_c = 32.0;
    f5.gravity_scale = 0.85;
    f5.radar_jammed_by_depth = true;
    f5.fog_color_hex = 0x1c1728u;
    f5.fog_density = 0.010;
    f5.spawn_pos = Vec3{0.0, -96.0, 21.5};
    f5.spawn_yaw_rad = 0.0;

    RoomNode r501{};
    r501.room_id = 501u;
    r501.name = "BREACH STAGING GALLERY";
    r501.theme = DungeonRoomTheme::IndustrialSubstation;
    r501.center = Vec3{0.0, -96.0, 26.0};
    r501.half_extents = Vec3{11.0, 4.0, 7.0};
    r501.connected_rooms = {502u};
    r501.props = {
        {render::DungeonPropKind::FloodLights, {-5.6, -96.0, 24.5}, 0.45, 1.05},
        {render::DungeonPropKind::PortableGenerator, {-7.2, -96.0, 25.5}, 0.25, 1.0},
        {render::DungeonPropKind::AmmoBox, {4.4, -96.0, 26.5}, 0.20, 1.0},
        {render::DungeonPropKind::MedicalBox, {4.8, -96.0, 27.6}, -0.30, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier, {-3.8, -96.0, 21.0}, -0.18, 1.0},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {3.8, -96.0, 21.0}, 0.18, 1.0},
        {render::DungeonPropKind::WornMetalRack, {-9.0, -96.0, 28.0}, 1.57, 1.0},
    };
    f5.rooms.push_back(std::move(r501));

    RoomNode r502{};
    r502.room_id = 502u;
    r502.name = "SHATTERED EQUATORIAL TUNGSTEN BELT ARENA";
    r502.theme = DungeonRoomTheme::TungstenArena;
    r502.center = Vec3{0.0, -96.0, -2.0};
    r502.half_extents = Vec3{22.0, 5.5, 21.0};
    r502.connected_rooms = {501u};
    r502.props = {
        {render::DungeonPropKind::RockFace01, {-19.5, -96.0, 6.0}, 0.55, 1.65},
        {render::DungeonPropKind::RockFace02, {19.5, -96.0, 6.0}, -0.55, 1.65},
        {render::DungeonPropKind::MoonRock05, {-18.5, -96.0, -10.5}, 0.40, 1.75},
        {render::DungeonPropKind::MoonRock06, {18.5, -96.0, -10.5}, -0.45, 1.75},
        {render::DungeonPropKind::MoonRock07, {0.0, -96.0, -20.0}, 0.15, 1.65},
        {render::DungeonPropKind::Boulder01, {-14.0, -96.0, 14.0}, 0.70, 1.35},
        {render::DungeonPropKind::Boulder01, {14.0, -96.0, 14.0}, -0.70, 1.35},
        {render::DungeonPropKind::FloodLights, {-12.0, -96.0, 16.5}, 0.55, 1.15},
        {render::DungeonPropKind::FloodLights, {12.0, -96.0, 16.5}, -0.55, 1.15},
        {render::DungeonPropKind::OverheadCrane, {0.0, -89.8, -14.0}, 0.0, 1.25},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {-6.0, -96.0, 12.0}, 0.25, 1.1},
        {render::DungeonPropKind::ConcreteRoadBarrier02, {6.0, -96.0, 12.0}, -0.25, 1.1},
        {render::DungeonPropKind::Barrel03, {-14.5, -96.0, -2.0}, 0.0, 1.0},
        {render::DungeonPropKind::Barrel03, {14.5, -96.0, -2.0}, 0.0, 1.0},
    };
    f5.rooms.push_back(std::move(r502));

    // Twin Baunatal Union heavy walking mechs deployed into the Deep Rift breach,
    // framed cleanly left & right in front of the outer monoliths facing RIFT-LEVIATHAN!
    f5.allies = {
        {render::HeroEntityKind::UnionMech, Vec3{-6.8, -96.0, 13.4}, -0.34, 1.02,
         "UNION MECH EISENFAUST-1"},
        {render::HeroEntityKind::UnionMech, Vec3{6.8, -96.0, 13.4}, 0.34, 1.02,
         "UNION MECH EISENFAUST-2"},
    };

    // Dormant arena plasma conduits that ignite automatically when RIFT-LEVIATHAN enters Phase 2!
    f5.hazards.push_back(DungeonHazardZone{
        5101u, DungeonHazardKind::ElectricArc, "ARENA PLASMA CONDUIT WEST",
        Vec3{-11.5, -96.0, -2.0}, Vec3{5.5, 4.0, 5.5}, 24.0, 32.0, 2.4, 0.0, 1.0, false, false, false});
    f5.hazards.push_back(DungeonHazardZone{
        5102u, DungeonHazardKind::ElectricArc, "ARENA PLASMA CONDUIT EAST",
        Vec3{11.5, -96.0, -2.0}, Vec3{5.5, 4.0, 5.5}, 24.0, 32.0, 2.4, 0.0, 1.0, false, false, false});
    f5.hazards.push_back(DungeonHazardZone{
        5103u, DungeonHazardKind::SeismicVent, "EQUATORIAL FRACTURE VENT",
        Vec3{0.0, -96.0, -2.0}, Vec3{3.6, 1.5, 3.6}, 18.0, 38.0, 7.5, 0.0, 1.0, false, false, true});

    f5.checkpoints.push_back(SquadCheckpoint{
        5501u, "RAID BREACH RALLY POINT", Vec3{0.0, -96.0, 30.2}, 4.5, true, false, 22.0});
    f5.loot_caches.push_back(LootCache{
        6501u, "HEAVY SIEGE SUPPLY CRATE", Vec3{5.8, -96.0, 25.5}, 2.8, false, false,
        400u, 14u, 8u, ""});
    f5.transitions.push_back(VerticalTransition{
        4501u, "DEEP RIFT SURFACE EXTRACTION LIFT", DungeonTransitionKind::ExtractionLift,
        5u, 0u, Vec3{0.0, -96.0, -19.8}, 4.2, false, 0u, true});

    EncounterWave w5{};
    w5.wave_id = 7501u;
    w5.title = "RIFT-LEVIATHAN AWAKENS";
    w5.trigger_center = Vec3{0.0, -96.0, 20.0};
    w5.trigger_radius_m = 28.0;
    w5.spawns = {
        {true, MobKind::GravBehemoth, render::HeroEntityKind::RiftLeviathan,
         Vec3{0.0, -96.0, -4.5}, kPi, 2400.0f, true, "RIFT-LEVIATHAN"},
        {true, MobKind::Kinetic, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{-8.4, -96.0, 3.6}, kPi, 180.0f, false, "RIFT SENTINEL-W"},
        {false, MobKind::VoltPack, render::HeroEntityKind::CorruptedFactoryBot,
         Vec3{8.4, -96.0, 3.6}, kPi, 140.0f, false, "RIFT HOUND-E"},
    };
    f5.waves.push_back(std::move(w5));
    def.floors.push_back(std::move(f5));
  }

  return def;
}

}  // namespace shooter::gameplay
