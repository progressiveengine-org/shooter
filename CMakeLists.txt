# SPDX-License-Identifier: AGPL-3.0-only
#
# Shooter - C++26 shooter mechanics laboratory and MMO-scale gameplay/networking
# incubator built on Progressive Engine (Native + WebAssembly).

cmake_minimum_required(VERSION 3.20)
project(shooter VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(EMSCRIPTEN)
  set(CMAKE_CXX_EXTENSIONS ON)
else()
  set(CMAKE_CXX_EXTENSIONS OFF)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SH_WASM "Build WebAssembly browser client (Emscripten)" ${EMSCRIPTEN})
option(SH_TESTS "Build Shooter unit tests" ON)
option(SH_WITH_ENGINE "Link Progressive Engine submodule when initialized" ON)
option(SH_SANDBOX "Build interactive SDL3 + GLES3 3D sandbox when SDL3 is available" ON)
option(SH_WITH_BODY_SIM "Discover and attach sibling body-simulator headers when available" OFF)
option(SH_WITH_MATERIAL_SIM "Discover and attach sibling material-simulator headers when available" OFF)
set(SH_BODY_SIM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../body-simulator" CACHE PATH "Optional path to sibling body-simulator repository")
set(SH_MATERIAL_SIM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../material-simulator" CACHE PATH "Optional path to sibling material-simulator repository")

set(SH_WARN -Wall -Wextra -Wpedantic -Wno-unused-parameter)

# --- WebAssembly (Emscripten) browser build ----------------------------------
if(SH_WASM)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/progressive-engine/CMakeLists.txt")
    message(FATAL_ERROR "Progressive Engine submodule not found at external/progressive-engine.")
  endif()

  set(PE_WASM ON CACHE BOOL "Build Progressive Engine for WebAssembly" FORCE)
  set(PE_SDL OFF CACHE BOOL "Disable Progressive Engine pe_sdl in WASM build" FORCE)
  set(PE_TESTS OFF CACHE BOOL "Disable Progressive Engine tests in WASM build" FORCE)
  set(PE_TOOLS OFF CACHE BOOL "Disable Progressive Engine tools in WASM build" FORCE)
  set(PE_GAME_NAME "Shooter" CACHE STRING "Progressive Engine host application name" FORCE)
  add_subdirectory(external/progressive-engine)

  set(SH_WASM_SOURCES
    src/app/shooter_web_main.cpp
    src/core/shooter_core.cpp
    src/spatial/bvh3d.cpp
    src/spatial/parkhaus_glb.cpp
    src/weapons/weapon_core.cpp
    src/combat/ballistics_and_grenades.cpp
    src/net/bitstream.cpp
    src/net/hitbox_history.cpp
    src/net/sim_loopback.cpp
    src/net/client_interp.cpp
    src/net/net_protocol.cpp
    src/net/ws_bridge.cpp
    src/net/cell_cluster.cpp
    src/ai/tactical_ai_alife.cpp
    src/gameplay/inventory_and_modes.cpp
    src/gameplay/squad_and_tactical.cpp
    src/gameplay/mod_pack.cpp
    src/gameplay/safe_zone_and_world.cpp
    src/gameplay/economy_and_gunsmith.cpp
    src/gameplay/respawn_and_stealth.cpp
    src/gameplay/quests_and_factions.cpp
    src/gameplay/dev_sandbox_and_anim.cpp
    src/gameplay/interactive_world.cpp
    src/gameplay/map_editor_and_gunsmith.cpp
    src/gameplay/tactical_movement.cpp
    src/gameplay/security_and_events.cpp
    src/gameplay/gadgets_and_recon.cpp
    src/gameplay/hideout_craft_market.cpp
    src/gameplay/squad_ai_and_contracts.cpp
    src/gameplay/cover_and_aperture.cpp
    src/gameplay/optics_and_ballistics2.cpp
    src/gameplay/vertical_and_breach.cpp
    src/gameplay/online_raid_ux.cpp
    src/gameplay/mobs_and_lairs.cpp
    src/gameplay/biomes_and_seasons.cpp
    src/gameplay/wildlife_and_hunting.cpp
    src/gameplay/dungeon_system.cpp
    src/gameplay/deep_rift_raid.cpp
    src/gameplay/cryo_vault_dungeon.cpp
    src/adapters/ecosystem_bridges.cpp
    src/render/combat_vfx.cpp
    src/render/combat_hud.cpp
    src/render/weapon_viewmodel.cpp
    src/render/third_person_rig.cpp
    src/render/mob_3d_renderer.cpp
    src/render/hero_entity_renderer.cpp
    src/render/dungeon_prop_catalog.cpp
    src/render/dungeon_3d_renderer.cpp
    src/render/biome_world_builder.cpp
    src/render/wildlife_3d_renderer.cpp
    src/render/pe_shooter_scene.cpp
  )

  add_executable(shooter_web
    ${SH_WASM_SOURCES}
    ${PE_WASM_SOURCES}
  )
  target_include_directories(shooter_web PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${PE_INCLUDE_DIR}"
    "${PE_CONFIG_INCLUDE_DIR}"
  )
  target_compile_definitions(shooter_web PRIVATE
    SH_HAS_PROGRESSIVE_ENGINE=1
    SH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_compile_options(shooter_web PRIVATE
    -O2 -Wall -Wextra -Wno-unused-parameter -fwasm-exceptions -pthread -sUSE_ZLIB=1
  )
  target_precompile_headers(shooter_web PRIVATE ${PE_PCH})

  set(SH_SITE_DIR "${CMAKE_BINARY_DIR}/site")
  file(MAKE_DIRECTORY "${SH_SITE_DIR}")
  set_target_properties(shooter_web PROPERTIES
    OUTPUT_NAME "shooter_web"
    SUFFIX ".js"
    RUNTIME_OUTPUT_DIRECTORY "${SH_SITE_DIR}"
  )
  target_link_options(shooter_web PRIVATE
    -O2 -fwasm-exceptions -pthread -sUSE_ZLIB=1
    "SHELL:-s WASM=1"
    "SHELL:-s MIN_WEBGL_VERSION=2"
    "SHELL:-s MAX_WEBGL_VERSION=2"
    "SHELL:-s ALLOW_MEMORY_GROWTH=1"
    "SHELL:-s INITIAL_MEMORY=134217728"
    "SHELL:-s MAXIMUM_MEMORY=2147483648"
    "SHELL:-s STACK_SIZE=4194304"
    "SHELL:-s PTHREAD_POOL_SIZE=4"
    "SHELL:-s PTHREAD_POOL_SIZE_STRICT=0"
    "SHELL:-s ENVIRONMENT=web,worker"
    "SHELL:-s EXIT_RUNTIME=0"
    "SHELL:-s EXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8','HEAPF32','HEAPF64','HEAP32']"
    "SHELL:-s EXPORTED_FUNCTIONS=['_main','_malloc','_free','_fsx_back']"
    "SHELL:-s EXPORT_EXCEPTION_HANDLING_HELPERS=1"
    "SHELL:-s ASSERTIONS=0"
  )
  foreach(lib IN LISTS PE_WASM_JS_LIBS)
    target_link_options(shooter_web PRIVATE "SHELL:--js-library ${lib}")
  endforeach()
  set_property(TARGET shooter_web APPEND PROPERTY LINK_DEPENDS ${PE_WASM_JS_LIBS})

  add_custom_command(TARGET shooter_web POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/web" "${SH_SITE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets" "${SH_SITE_DIR}/assets"
    COMMENT "Copying browser shell (web/) and CC0 assets (assets/) beside shooter_web.js/.wasm"
  )
  return()
endif()

# --- Native (Linux, macOS, Windows) ------------------------------------------
set(SH_SDL3_AVAILABLE FALSE)
if(SH_SANDBOX)
  find_package(SDL3 QUIET CONFIG)
  if(TARGET SDL3::SDL3)
    set(SH_SDL3_AVAILABLE TRUE)
  endif()
endif()

set(SH_ENGINE_AVAILABLE FALSE)
if(SH_WITH_ENGINE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/progressive-engine/CMakeLists.txt")
  set(PE_TESTS OFF CACHE BOOL "Disable Progressive Engine tests in host build" FORCE)
  set(PE_GAME_NAME "Shooter" CACHE STRING "Progressive Engine host application name" FORCE)
  if(SH_SDL3_AVAILABLE)
    set(PE_SDL ON CACHE BOOL "Enable Progressive Engine pe_sdl host target" FORCE)
  else()
    set(PE_SDL OFF CACHE BOOL "Disable Progressive Engine pe_sdl host target" FORCE)
  endif()
  add_subdirectory(external/progressive-engine)
  set(SH_ENGINE_AVAILABLE TRUE)
endif()

add_library(shooter_core STATIC
  src/core/shooter_core.cpp
  src/spatial/bvh3d.cpp
  src/spatial/parkhaus_glb.cpp
  src/weapons/weapon_core.cpp
  src/combat/ballistics_and_grenades.cpp
  src/net/bitstream.cpp
  src/net/hitbox_history.cpp
  src/net/sim_loopback.cpp
  src/net/client_interp.cpp
  src/net/udp_transport.cpp
  src/net/net_protocol.cpp
  src/net/dedicated_server.cpp
  src/net/ws_bridge.cpp
  src/net/cell_cluster.cpp
  src/net/mmo_cluster_net.cpp
  src/net/cluster_dashboard.cpp
  src/net/match_replay.cpp
  src/ai/tactical_ai_alife.cpp
  src/gameplay/inventory_and_modes.cpp
  src/gameplay/squad_and_tactical.cpp
  src/gameplay/mod_pack.cpp
  src/gameplay/safe_zone_and_world.cpp
  src/gameplay/economy_and_gunsmith.cpp
  src/gameplay/respawn_and_stealth.cpp
  src/gameplay/quests_and_factions.cpp
  src/gameplay/dev_sandbox_and_anim.cpp
  src/gameplay/interactive_world.cpp
  src/gameplay/map_editor_and_gunsmith.cpp
  src/gameplay/tactical_movement.cpp
  src/gameplay/security_and_events.cpp
  src/gameplay/gadgets_and_recon.cpp
  src/gameplay/hideout_craft_market.cpp
  src/gameplay/squad_ai_and_contracts.cpp
  src/gameplay/cover_and_aperture.cpp
  src/gameplay/optics_and_ballistics2.cpp
  src/gameplay/vertical_and_breach.cpp
  src/gameplay/online_raid_ux.cpp
  src/gameplay/mobs_and_lairs.cpp
  src/gameplay/biomes_and_seasons.cpp
  src/gameplay/wildlife_and_hunting.cpp
  src/gameplay/dungeon_system.cpp
  src/gameplay/deep_rift_raid.cpp
  src/gameplay/cryo_vault_dungeon.cpp
  src/adapters/ecosystem_bridges.cpp
  src/render/combat_vfx.cpp
  src/render/combat_hud.cpp
  src/render/weapon_viewmodel.cpp
  src/render/third_person_rig.cpp
  src/render/mob_3d_renderer.cpp
  src/render/hero_entity_renderer.cpp
  src/render/dungeon_prop_catalog.cpp
  src/render/dungeon_3d_renderer.cpp
  src/render/biome_world_builder.cpp
  src/render/wildlife_3d_renderer.cpp
  src/render/pe_shooter_scene.cpp
)
target_include_directories(shooter_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(shooter_core PUBLIC SH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(shooter_core PRIVATE ${SH_WARN})

if(SH_WITH_BODY_SIM AND EXISTS "${SH_BODY_SIM_DIR}/src")
  target_include_directories(shooter_core SYSTEM PUBLIC "${SH_BODY_SIM_DIR}/src")
  target_compile_definitions(shooter_core PUBLIC SH_HAS_BODY_SIMULATOR=1)
  message(STATUS "Shooter: sibling body-simulator headers attached from ${SH_BODY_SIM_DIR}")
else()
  target_compile_definitions(shooter_core PUBLIC SH_HAS_BODY_SIMULATOR=0)
endif()

if(SH_WITH_MATERIAL_SIM AND EXISTS "${SH_MATERIAL_SIM_DIR}/src")
  target_include_directories(shooter_core SYSTEM PUBLIC "${SH_MATERIAL_SIM_DIR}/src")
  target_compile_definitions(shooter_core PUBLIC SH_HAS_MATERIAL_SIMULATOR=1)
  message(STATUS "Shooter: sibling material-simulator headers attached from ${SH_MATERIAL_SIM_DIR}")
else()
  target_compile_definitions(shooter_core PUBLIC SH_HAS_MATERIAL_SIMULATOR=0)
endif()

find_package(Threads REQUIRED)
target_link_libraries(shooter_core PUBLIC Threads::Threads)

if(SH_ENGINE_AVAILABLE AND TARGET pe_engine)
  target_include_directories(shooter_core SYSTEM PUBLIC "${PE_INCLUDE_DIR}")
  if(DEFINED PE_CONFIG_INCLUDE_DIR)
    target_include_directories(shooter_core SYSTEM PUBLIC "${PE_CONFIG_INCLUDE_DIR}")
  endif()
  if(APPLE)
    target_link_libraries(shooter_core PUBLIC ${PE_LAYERS})
  else()
    string(REPLACE ";" "," sh_pe_group "${PE_LAYERS}")
    target_link_libraries(shooter_core PUBLIC "$<LINK_GROUP:RESCAN,${sh_pe_group}>")
  endif()
  target_compile_definitions(shooter_core PUBLIC SH_HAS_PROGRESSIVE_ENGINE=1)
else()
  target_compile_definitions(shooter_core PUBLIC SH_HAS_PROGRESSIVE_ENGINE=0)
endif()

# Headless dedicated authoritative UDP + WebSocket server (builds without SDL3/display).
add_executable(sh_server src/app/shooter_server_main.cpp)
target_link_libraries(sh_server PRIVATE shooter_core)
target_compile_options(sh_server PRIVATE ${SH_WARN})

# Standalone multi-process MMO cluster executables (BaseApp router + CellApp shard node).
add_executable(sh_router src/app/shooter_base_router_main.cpp)
target_link_libraries(sh_router PRIVATE shooter_core)
target_compile_options(sh_router PRIVATE ${SH_WARN})

add_executable(sh_cell_node src/app/shooter_cell_node_main.cpp)
target_link_libraries(sh_cell_node PRIVATE shooter_core)
target_compile_options(sh_cell_node PRIVATE ${SH_WARN})

# Interactive SDL3 + GLES3 3D sandbox using Progressive Engine's native `pe_sdl`.
if(SH_SANDBOX AND SH_ENGINE_AVAILABLE AND TARGET pe_sdl)
  add_executable(sh_sandbox src/app/shooter_sandbox_main.cpp)
  target_link_libraries(sh_sandbox PRIVATE shooter_core pe_sdl)
  target_compile_options(sh_sandbox PRIVATE ${SH_WARN})
  message(STATUS "Shooter: building interactive SDL3 sandbox target 'sh_sandbox' (via pe_sdl)")
elseif(SH_SANDBOX)
  message(STATUS "Shooter: SDL3 / pe_sdl not available; skipping optional 'sh_sandbox' target")
endif()

if(SH_TESTS)
  enable_testing()
  foreach(t
      bootstrap_smoke_test
      bvh3d_test
      multistory_parkhaus_test
      weapon_combat_test
      step7_weapons_safezone_ai_test
      step9_weapons_laser_test
      baunatal_glb_arena_test
      net_lagcomp_test
      net_udp_server_test
      ws_bridge_crossplay_test
      mmo_cell_cluster_test
      mmo_multiprocess_cluster_test
      mmo_ws_2d_stash_replay_test
      mmo_world_sync_crossplay_test
      mmo_chat_squad_trade_test
      interp_squad_tactical_test
      tactical_ai_alife_test
      inventory_modes_test
      economy_gunsmith_mail_test
      quests_factions_npc_test
      dev_sandbox_vault_mounts_test
      third_person_rig_test
      interactive_world_test
      map_editor_gunsmith_test
      step11_tactile_vfx_mp3p_test
      tactical_movement_test
      security_and_events_test
      step12_scene_wetness_test
      ecosystem_and_editor_io_test
      gadgets_and_recon_test
      hideout_craft_market_test
      squad_ai_and_contracts_test
      step13_replay_lod_scene_test
      cover_and_aperture_test
      step14_cover_render_test
      optics_and_ballistics2_test
      vertical_and_breach_test
      squad_tactics_ai2_test
      step15_online_raid_test
      mobs_and_lairs_test
      step16_mobs_render_test
      phase2_hero_models_render_test
      phase3_dungeon_props_test
      step19_dungeon_building_test
      step20_deep_rift_raid_test
      step21_dungeons_replayability_test
      step17_biomes_world_test
      step18_wildlife_hunting_test
      step18_wildlife_render_test
      respawn_navmesh_stealth_test
      cluster_dashboard_test
      mod_pack_test
      ecosystem_bridges_test
      combat_hud_test
      pe_sandbox_render_test
      weapon_viewmodel_textures_test
      sandbox_gameplay_integration_test)
    add_executable(sh_${t} tests/${t}.cpp)
    target_link_libraries(sh_${t} PRIVATE shooter_core)
    target_compile_options(sh_${t} PRIVATE ${SH_WARN})
    add_test(NAME sh_${t} COMMAND sh_${t})
  endforeach()
endif()
