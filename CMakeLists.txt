# SPDX-License-Identifier: AGPL-3.0-only
#
# Shooter - C++26 shooter mechanics laboratory and MMO-scale gameplay/networking
# incubator built on Progressive Engine (Native + WebAssembly).

cmake_minimum_required(VERSION 3.20)
project(shooter VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SH_TESTS "Build Shooter unit tests" ON)
option(SH_WITH_ENGINE "Link Progressive Engine submodule when initialized" ON)
option(SH_SANDBOX "Build interactive SDL3 + GLES3 3D sandbox when SDL3 is available" ON)

set(SH_WARN -Wall -Wextra -Wpedantic -Wno-unused-parameter)

set(SH_ENGINE_AVAILABLE FALSE)
if(SH_WITH_ENGINE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/progressive-engine/CMakeLists.txt")
  set(PE_TESTS OFF CACHE BOOL "Disable Progressive Engine tests in host build" FORCE)
  add_subdirectory(external/progressive-engine)
  set(SH_ENGINE_AVAILABLE TRUE)
endif()

add_library(shooter_core STATIC
  src/core/shooter_core.cpp
  src/spatial/bvh3d.cpp
  src/weapons/weapon_core.cpp
  src/combat/ballistics_and_grenades.cpp
  src/net/bitstream.cpp
  src/net/hitbox_history.cpp
  src/net/sim_loopback.cpp
  src/render/pe_shooter_scene.cpp
)
target_include_directories(shooter_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(shooter_core PUBLIC SH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(shooter_core PRIVATE ${SH_WARN})

find_package(Threads REQUIRED)
target_link_libraries(shooter_core PUBLIC Threads::Threads)

if(SH_ENGINE_AVAILABLE AND TARGET pe_engine)
  target_include_directories(shooter_core SYSTEM PUBLIC "${PE_INCLUDE_DIR}")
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

if(SH_SANDBOX AND SH_ENGINE_AVAILABLE AND PE_EGL_FOUND)
  find_package(SDL3 QUIET CONFIG)
  set(SH_SDL3_TARGET "")
  if(TARGET SDL3::SDL3)
    set(SH_SDL3_TARGET SDL3::SDL3)
  else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(SH_SDL3 QUIET IMPORTED_TARGET sdl3)
      if(SH_SDL3_FOUND)
        set(SH_SDL3_TARGET PkgConfig::SH_SDL3)
      endif()
    endif()
  endif()

  if(SH_SDL3_TARGET)
    file(GLOB SH_PE_SDL_SOURCES CONFIGURE_DEPENDS "${PE_SDL_DIR}/*.cpp")
    add_library(sh_pe_sdl STATIC ${SH_PE_SDL_SOURCES})
    target_include_directories(sh_pe_sdl SYSTEM PUBLIC "${PE_INCLUDE_DIR}")
    target_link_libraries(sh_pe_sdl PUBLIC ${SH_SDL3_TARGET} pe_platform)
    target_compile_options(sh_pe_sdl PRIVATE -O1 -Wall -Wextra -Wno-unused-parameter)

    add_executable(sh_sandbox src/app/shooter_sandbox_main.cpp)
    target_link_libraries(sh_sandbox PRIVATE shooter_core sh_pe_sdl ${SH_SDL3_TARGET})
    target_compile_options(sh_sandbox PRIVATE ${SH_WARN})
    message(STATUS "Shooter: building interactive SDL3 sandbox target 'sh_sandbox'")
  else()
    message(STATUS "Shooter: SDL3 not found; skipping optional 'sh_sandbox' target")
  endif()
endif()

if(SH_TESTS)
  enable_testing()
  foreach(t
      bootstrap_smoke_test
      bvh3d_test
      weapon_combat_test
      net_lagcomp_test
      pe_sandbox_render_test)
    add_executable(sh_${t} tests/${t}.cpp)
    target_link_libraries(sh_${t} PRIVATE shooter_core)
    target_compile_options(sh_${t} PRIVATE ${SH_WARN})
    add_test(NAME sh_${t} COMMAND sh_${t})
  endforeach()
endif()
