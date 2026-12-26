// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shooter_types.hpp"
#include "spatial/bvh3d.hpp"

#ifndef SH_HAS_PROGRESSIVE_ENGINE
#define SH_HAS_PROGRESSIVE_ENGINE 0
#endif

#if SH_HAS_PROGRESSIVE_ENGINE
#include "adapters/ecosystem_bridges.hpp"
#include "audio/acoustics_env.h"
#include "audio/spatial3d.h"
#include "core/replay_timeline.h"
#include "engine/atmosphere.h"
#include "engine/biomes.h"
#include "engine/engine.h"
#include "engine/gltf.h"
#include "engine/skinning.h"
#include "engine/surface_fx.h"
#include "gameplay/biomes_and_seasons.hpp"
#include "gameplay/cover_and_aperture.hpp"
#include "gameplay/gadgets_and_recon.hpp"
#include "gameplay/interactive_world.hpp"
#include "gameplay/inventory_and_modes.hpp"
#include "gameplay/online_raid_ux.hpp"
#include "gameplay/optics_and_ballistics2.hpp"
#include "gameplay/quests_and_factions.hpp"
#include "gameplay/safe_zone_and_world.hpp"
#include "gameplay/security_and_events.hpp"
#include "gameplay/squad_ai_and_contracts.hpp"
#include "gameplay/squad_and_tactical.hpp"
#include "gameplay/vertical_and_breach.hpp"
#include "gameplay/mobs_and_lairs.hpp"
#include "ai/tactical_ai_alife.hpp"
#include "render/mob_3d_renderer.hpp"
#include "render/hero_entity_renderer.hpp"
#include "render/dungeon_prop_catalog.hpp"
#include "render/dungeon_3d_renderer.hpp"
#include "net/net_protocol.hpp"
#include "platform/audio.h"
#include "render/third_person_rig.hpp"
#include "spatial/lod_streamer.h"
#include "spatial/parkhaus_glb.hpp"

namespace fs {
using GroupPtr = std::shared_ptr<Group>;
using InstancedMeshPtr = std::shared_ptr<InstancedMesh>;
using LineSegmentsPtr = std::shared_ptr<LineSegments>;
}  // namespace fs

#include "render/biome_world_builder.hpp"
#include "render/combat_vfx.hpp"
#endif

namespace shooter {

#if SH_HAS_PROGRESSIVE_ENGINE
using ScenePtr = std::shared_ptr<fs::Scene>;
using CameraPtr = std::shared_ptr<fs::Camera>;
using GroupPtr = std::shared_ptr<fs::Group>;
using MeshPtr = std::shared_ptr<fs::Mesh>;
using LineSegmentsPtr = std::shared_ptr<fs::LineSegments>;
#endif

/**
 * Platform-independent metadata describing the multi-story shooting range arena
 * shared by the physics BVH and the 3D Progressive Engine scene graph.
 */
struct ArenaGeometrySpec {
  double arena_half_extent_m = 25.0;
  double upper_deck_y_m = 4.0;
  double ramp_width_m = 4.0;
  double range_lane_max_z_m = -52.5;
  std::size_t cover_column_count = 6;
  std::size_t bvh_triangle_count = 0;
  std::size_t pe_static_mesh_count = 0;
  bool glb_loaded = false;
  std::size_t glb_triangle_count = 0;
  Vec3 player_spawn_pos{0.0, 0.0, 18.0};
  Vec3 bot_patrol_20m_a{0.0, 0.0, -2.0};
  Vec3 bot_patrol_20m_b{2.4, 0.0, -2.0};
  Vec3 bot_patrol_40m_a{-1.8, 0.0, -22.0};
  Vec3 bot_patrol_40m_b{1.8, 0.0, -22.0};
  Vec3 bot_patrol_65m_a{-1.6, 0.0, -47.0};
  Vec3 bot_patrol_65m_b{1.6, 0.0, -47.0};
};

#if SH_HAS_PROGRESSIVE_ENGINE

/**
 * Procedural hybrid `fs::SkinnedMesh` humanoid rig for target bots:
 * 4-bone skeleton (`Pelvis -> Torso -> Head` + `RightArm`) with `skinIndex` /
 * `skinWeight` GPU skinning, a 2-keyframe looping walk-sway `AnimationClip`
 * driven by `fs::AnimationMixer`, and procedural torso flinch blending via
 * `skeleton->blendProceduralBone(1, flinchMat, flinchAlpha)` when damaged.
 */
struct SkinnedTargetRig {
  GroupPtr root_group;
  fs::SkinnedMeshPtr skinned_mesh;
  fs::SkeletonPtr skeleton;
  fs::AnimationMixer mixer;
  std::vector<fs::ObjectPtr> bones;

  double last_health = 100.0;
  double flinch_timer_s = 0.0;
  double flinch_strength = 0.0;
  double anim_time_s = 0.0;

  SkinnedTargetRig() : mixer({}) {}

  void triggerFlinch(double damage);
  void advance(double dt_s,
               float health,
               bool alive,
               const Vec3& world_pos,
               float yaw_rad);
};

/**
 * Live Progressive Engine 3D scene graph bound to `AuthoritativeCellWorld` and
 * `PredictedClient` for rendering the shooting range, patrol bots, grenades,
 * ballistic tracers, and optional live/rewound hitbox wireframes.
 */
struct ShooterPeScene {
  ScenePtr scene;
  CameraPtr camera;
  GroupPtr dynamic_group;
  LineSegmentsPtr tracer_lines;
  LineSegmentsPtr hitbox_lines;
  std::vector<MeshPtr> target_meshes;
  std::vector<SkinnedTargetRig> skinned_targets;
  std::vector<MeshPtr> grenade_meshes;
  std::vector<MeshPtr> zone_meshes;
  std::vector<MeshPtr> loot_meshes;
  std::vector<MeshPtr> smoke_meshes;
  std::vector<MeshPtr> ping_meshes;
  std::vector<MeshPtr> safe_zone_meshes;
  std::vector<GroupPtr> barrel_groups;
  std::vector<GroupPtr> loot_prop_groups;
  std::vector<GroupPtr> npc_groups;
  std::vector<GroupPtr> door_groups;
  std::vector<GroupPtr> breaker_groups;
  std::vector<GroupPtr> hazard_groups;
  std::vector<GroupPtr> camera_groups;
  std::vector<GroupPtr> turret_groups;
  GroupPtr airdrop_group;
  MeshPtr airdrop_smoke_mesh;
  GroupPtr drone_group;
  std::vector<GroupPtr> tripwire_groups;
  std::vector<GroupPtr> c4_groups;
  std::vector<GroupPtr> destructible_light_groups;
  std::vector<fs::LightPtr> destructible_point_lights;
  GroupPtr terminal_group;
  std::vector<GroupPtr> killhouse_groups;
  std::vector<GroupPtr> window_frame_groups;
  LineSegmentsPtr cover_debug_lines;
  // Step 15: Ladders, Ziplines, Scope Glint stars, Bot Flashlights, Optiwand Tags & 3D Radio Pings.
  std::vector<GroupPtr> ladder_groups;
  std::vector<GroupPtr> zipline_groups;
  std::vector<MeshPtr> scope_glint_meshes;
  std::vector<GroupPtr> bot_flashlight_groups;
  std::vector<MeshPtr> optiwand_marker_meshes;
  std::vector<GroupPtr> radio_ping_groups;
  // Step 16: Dedicated 3D Mob Rigs, Lairs, Ability Projectiles, Beams & Shockwaves.
  render::Mob3DRenderer mob_renderer;
  // Phase 2: Dedicated 3D Hero Boss, Cryo Elite & Union/Factory Robot Renderer.
  render::HeroEntity3DRenderer hero_renderer;
  // Phase 3: Poly Haven CC0 Subterranean / Industrial / Cave Dungeon-Only Prop Library (48 GLBs).
  render::DungeonPropLibrary dungeon_props;
  // Step 19: Multi-Level Subterranean Dungeon & Tactical Building 3D Renderer (zero dynamic fs::Light).
  render::Dungeon3DRenderer dungeon_renderer;
  GroupPtr expedition_staging_group;
  const fs::Scene* expedition_staging_scene_ptr = nullptr;
  std::size_t expedition_staging_prop_count = 0u;
  render::ThirdPersonCharacterRig allied_squadmate_rig;
  fs::env::SurfaceWetnessSystem wetness_system;
  fs::spatial::LodChunkStreamer lod_streamer;
  std::unordered_map<EntityId, render::ThirdPersonCharacterRig> remote_player_rigs;
  // Step 17: Biome Atmosphere Field & Open-World Visual Props.
  fs::env::BiomeAtmosphereField biome_atmosphere;
  BiomeWorldVisuals biome_visuals;
  bool biome_atmosphere_initialized = false;

  /// Shared geometries for dynamic target, grenade, objective, smoke, ping, and loot meshes.
  fs::GeometryPtr target_geometry;
  fs::GeometryPtr grenade_geometry;
  fs::GeometryPtr zone_ring_geometry;
  fs::GeometryPtr loot_crate_geometry;
  fs::GeometryPtr smoke_sphere_geometry;
  fs::GeometryPtr ping_beam_geometry;

  /// Optional Poly Haven CC0 textures (`concrete_floor`, `concrete_wall`, `rusty_metal`, `asphalt_road`).
  std::unordered_map<std::string, fs::TexturePtr> world_textures;
  /// Optional Poly Haven CC0 prop model templates (`barrel_explosive`, `ammo_box`, `medical_box`, `old_gas_mask`, `binoculars`).
  std::unordered_map<std::string, fs::gltf::Model> prop_models;

  /// Optional 20-joint humanoid rig bridge driving procedural `fs::Skeleton` matrices.
  adapters::BodySimRigAdapter rig_adapter;

  /// Short-lived rolling tracer segments for smooth visual trails.
  struct RecentTracer {
    Vec3 start{};
    Vec3 end{};
    double remaining_s = 0.0;
  };
  std::vector<RecentTracer> recent_tracers_;
  std::uint32_t last_synced_tick_ = 0xFFFFFFFFu;

  /// Clean-room combat VFX manager (decals, instanced particles, tracers, dynamic flash light).
  render::CombatVfxSystem vfx;

  /**
   * Synchronizes remote character targets (alive/damaged/dead color coding),
   * active grenade meshes, rolling tracer `LineSegments`, optional debug hitbox
   * wire-segments (live server capsules plus rewound lag-comp ghost capsules),
   * VFX state, and camera eye position, yaw/pitch orientation, and ADS FOV.
   */
  void syncFromWorld(const net::AuthoritativeCellWorld& world,
                     const net::PredictedClient& client,
                     bool show_debug_hitboxes,
                     double rewind_preview_s,
                     double dt_s = kFixedDt);

  /**
   * Synchronizes remote entities in networked UDP client mode using only
   * `PredictedClient` (no local authoritative world instance), updating
   * camera orientation/ADS FOV, target meshes, optional debug capsules, and VFX.
   */
  void syncFromRemoteEntities(const net::PredictedClient& client,
                              const spatial::Bvh3D* world_bvh,
                              bool show_debug_hitboxes,
                              double rewind_preview_s = 0.0,
                              double dt_s = kFixedDt);

  /**
   * Synchronizes 3D Domination capture rings, Extraction beacon columns, and
   * world loot drop crates into `dynamic_group` with team/status color coding.
   */
  void syncObjectivesAndLoot(const gameplay::GameModeController& modes,
                             const gameplay::WorldLootRegistry& loot,
                             double elapsed_s);

  /**
   * Registers a decoded Poly Haven texture (`concrete_floor`, `concrete_wall`,
   * `rusty_metal`, `asphalt_road`) and applies it cleanly to matching static scene meshes.
   */
  void registerWorldTexture(const std::string& key, const fs::Image& img, double repeat_u = 6.0, double repeat_v = 6.0);

  /** Native helper loading all Poly Haven CC0 textures from `<assets_dir>/textures/`. */
  void loadPolyHavenTexturesFromDir(const std::string& textures_dir);

  /** Registers a parsed Poly Haven prop `.glb` model (`barrel_explosive`, `ammo_box`, `medical_box`, `old_gas_mask`, `binoculars`). */
  bool registerPropGlbBytes(const std::string& key, const fs::Bytes& glb_bytes);

  /** Native helper loading Poly Haven prop `.glb` files from `<assets_dir>/models/`. */
  void loadPolyHavenPropsFromDir(const std::string& models_dir);

  /**
   * Synchronizes 3D expanding smoke clouds, 3D squad ping beams/markers,
   * permanent Safe Zone glowing perimeter rings, and explosive red barrels.
   */
  void syncStep7WorldEffects(const gameplay::WorldCombatDirector& director,
                             const gameplay::SquadCoordinator& squad,
                             const gameplay::TacticalUtilitySystem& tactical,
                             double elapsed_s);

  /** Synchronizes 3D Safe-Zone NPC characters (Trader, Courier, Commander) with role beacons. */
  void syncSafeZoneNpcs(const gameplay::SafeZoneNpcRegistry& npcs, double elapsed_s);

  /** Synchronizes 3D interactive doors, floor power breakers, and pulsing hazard zones. */
  void syncInteractiveWorld(const gameplay::InteractiveWorldSystem& iw, double elapsed_s);

  /** Synchronizes 3D panning security cameras (with light cones), auto turrets, and descending airdrop crate + smoke pillar. */
  void syncSecurityAndEvents(const gameplay::SecurityAndEventsSystem& sec, double elapsed_s);

  /** Synchronizes 3D FPV drone, laser tripwire mines, sticky C4 packs, and shootable ceiling lights. */
  void syncGadgetsAndLights(const gameplay::GadgetsAndReconSystem& gadgets,
                            double elapsed_s,
                            bool hide_drone_mesh = false);

  /** Synchronizes 3D Allied Squadmate (`ALPHA-2`), hackable security terminal, and Killhouse targets. */
  void syncSquadAndContracts(const gameplay::SquadAiAndContractsSystem& sc,
                             double elapsed_s,
                             double dt_s = kFixedDt);

  /** Synchronizes 3D concrete window frames (sill, jambs, lintel, and breakable glass pane). */
  void syncTacticalWindows(const std::vector<gameplay::TacticalWindowProp>& windows);

  /** Renders optional dev-mode cover aperture, brace ledge, and bore-block debug rays. */
  void syncCoverDebugLines(const gameplay::CoverApertureCombatState& cover,
                           const Vec3& eye_pos,
                           bool show_debug);

  /** Step 15: Synchronizes 3D steel ladders and catenary-sagged tactical ziplines. */
  void syncVerticalRig(const std::vector<gameplay::LadderProp>& ladders,
                       const std::vector<gameplay::ZiplineProp>& ziplines);

  /** Step 15: Synchronizes bright 3D sniper Scope Glint flares oriented toward the viewer. */
  void syncScopeGlints(const std::vector<gameplay::ScopeGlintSource>& glints,
                       const Vec3& viewer_eye,
                       double elapsed_s);

  /** Step 15: Synchronizes volumetric tactical flashlight cones on hunting bots in dark zones. */
  void syncBotFlashlights(const std::vector<ai::SquadBotDirective>& directives,
                          const std::vector<CharacterProxyState>& combatants);

  /** Step 15: Synchronizes Optiwand tagged 3D markers and 3D tactical radio ping beacons. */
  void syncOptiwandAndRadioPings(const std::vector<gameplay::OptiwandMarkedTarget>& tags,
                                 const std::vector<gameplay::TacticalRadioPing>& pings,
                                 double elapsed_s);

  /** Step 16: Registers an articulated `.glb` model for a `MobKind` (hot-swaps live rigs). */
  bool registerMobGlbBytes(gameplay::MobKind kind,
                           const fs::Bytes& glb_bytes,
                           std::string* why = nullptr);

  /** Step 16: Registers an articulated `.glb` model for destructible Anomaly Lairs (hot-swaps live nests). */
  bool registerLairGlbBytes(const fs::Bytes& glb_bytes,
                            std::string* why = nullptr);

  /** Step 16: Native helper loading any `.glb` mob/lair models present in `assets/models/mobs/`. */
  std::size_t loadMobModelsFromDir(const std::string& mobs_dir);

  /** Step 16: Synchronizes all 7 3D mob rigs, lairs, projectiles, acid pools, beams & shockwaves. */
  void syncMobsAndLairs(const gameplay::MobsAndLairsSystem& mobs,
                        bool thermal_active,
                        double elapsed_s,
                        double dt_s = kFixedDt);

  /** Phase 2: Registers an articulated `.glb` model for a hero dungeon boss/elite/robot. */
  bool registerHeroGlbBytes(render::HeroEntityKind kind,
                            const fs::Bytes& glb_bytes,
                            std::string* why = nullptr);

  /** Phase 2: Native helper loading all 7 boss/elite/robot GLBs from `assets/models/`. */
  std::size_t loadHeroModelsFromModelsDir(const std::string& assets_models_dir);

  /** Phase 2: Synchronizes articulated hero bosses, Cryo elites, and Union/Factory robots. */
  void syncHeroEntities(const std::vector<render::HeroEntityVisualState>& entities,
                        bool thermal_active,
                        double elapsed_s,
                        double dt_s = kFixedDt);

  /** Phase 3: Registers a Poly Haven CC0 dungeon prop `.glb` into `dungeon_props`. */
  bool registerDungeonPropGlbBytes(const std::string& key,
                                   const fs::Bytes& glb_bytes,
                                   std::string* why = nullptr);

  /** Phase 3: Native helper loading all 48 CC0 dungeon props from `assets/models/dungeon_props/`. */
  std::size_t loadDungeonPropsFromModelsDir(const std::string& assets_models_dir);

  /** Phase 3: Places a grounded CC0 Expedition Staging Depot (crate, stove, floodlight, generator). */
  void syncExpeditionStagingProps(const Vec3& anchor_pos);

  /** Step 19: Synchronizes multi-level dungeon architecture, CC0 props, ghost preview & 5 buildables. */
  void syncDungeon(const gameplay::DungeonSystem& dungeon, double elapsed_s);

  /** Step 17: Registers 7 biome atmosphere profiles + zone volumes and attaches zero-light particle mesh. */
  void initBiomeAtmosphere(const gameplay::BiomeWorldSystem& biomes);

  /** Step 17: Syncs season, biome atmosphere, world visual props, ambient arcs, and seismic shockwaves. */
  void syncBiomesAndSeason(const gameplay::BiomeWorldSystem& biomes,
                           const gameplay::BiomeTickOutput& tick,
                           const Vec3& focus_pos,
                           double elapsed_s,
                           double dt_s,
                           fs::env::DayNightSky* day_night_sky = nullptr);

  /** Drives 3D camera, entities, and replay tracers directly from Progressive Engine's `ReplayPlayback`. */
  void syncFromReplayPlayback(const fs::replay::ReplayPlayback& playback, double dt_s = kFixedDt);

  /** Registers static scene meshes into `fs::spatial::LodChunkStreamer` and returns chunk count. */
  std::size_t initLodStreaming();

  /** Steps distance-hysteresis LOD streaming relative to `viewer_pos`. */
  fs::spatial::LodStreamStepResult updateLodStreaming(const Vec3& viewer_pos, double now_s);

  /** Registers static world meshes with `SurfaceWetnessSystem` (optional micro-relief normal shader patch). */
  std::size_t initWetnessSurfaces(bool attach_micro_relief = true);

  /** Advances PBR rain-wetness sheen and porous darkening from `DynamicWeather::rainIntensity()`. */
  void updateSurfaceWetness(double dt_s, double rain_intensity);

  /** Renders remote networked players via full articulated 3rd-person rigs with holstered weapons. */
  void syncRemotePlayers3P(const std::vector<net::ReplicatedEntityState>& remotes,
                           EntityId local_id,
                           double dt_s);

  /**
   * Processes combat events into the 3D VFX system (muzzle flashes, decals,
   * particles, explosions, timed tracers) and, when `audio` is initialized,
   * triggers BVH-occluded + door-occluded 3D spatial audio (gunshots, shell casings,
   * surface impacts, explosions with speed-of-sound delay, and supersonic bullet cracks).
   */
  void processCombatEvents(
      const std::vector<net::ShotFiredNetEvent>& shots,
      const std::vector<combat::TracerSegment>& tracers,
      const std::vector<combat::ProjectileImpactEvent>& impacts,
      const std::vector<combat::GrenadeDetonationEvent>& detonations,
      const spatial::Bvh3D& bvh,
      const Vec3& listener_pos,
      const Vec3& listener_fwd,
      fs::audio::SpatialAudioEngine* audio = nullptr,
      double indoor_reverb_factor = 0.0,
      const std::vector<fs::audio::AcousticDoorObstacle>* door_obstacles = nullptr);

  /// Overload accepting local `AuthoritativeCellWorld::ShotFiredRecord` entries.
  void processCombatEvents(
      const std::vector<net::AuthoritativeCellWorld::ShotFiredRecord>& shots,
      const std::vector<combat::TracerSegment>& tracers,
      const std::vector<combat::ProjectileImpactEvent>& impacts,
      const std::vector<combat::GrenadeDetonationEvent>& detonations,
      const spatial::Bvh3D& bvh,
      const Vec3& listener_pos,
      const Vec3& listener_fwd,
      fs::audio::SpatialAudioEngine* audio = nullptr,
      double indoor_reverb_factor = 0.0,
      const std::vector<fs::audio::AcousticDoorObstacle>* door_obstacles = nullptr);
};

/**
 * Builds the multi-story shooting range arena into both `out_bvh` and
 * (when `out_scene != nullptr`) matching `fs::Mesh` nodes in `out_scene->scene`.
 * If `optional_glb_path` is non-empty and readable, parses the GLB via
 * `fs::gltf::parseGlb`, adds its `buildObject` group to the scene, and extracts
 * its collision triangles into the same BVH.
 */
[[nodiscard]] ArenaGeometrySpec buildMultiStoryRangeArena(
    spatial::Bvh3D& out_bvh,
    ShooterPeScene* out_scene = nullptr,
    const std::string& optional_glb_path = "");

#else

/**
 * Builds the multi-story shooting range arena collision BVH without a graphics layer.
 */
[[nodiscard]] ArenaGeometrySpec buildMultiStoryRangeArena(
    spatial::Bvh3D& out_bvh,
    void* out_scene = nullptr,
    const std::string& optional_glb_path = "");

#endif

}  // namespace shooter
