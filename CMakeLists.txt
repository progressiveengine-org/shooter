# SPDX-License-Identifier: AGPL-3.0-only
#
# Shooter - C++26 shooter mechanics laboratory and engine prototyping
# built on Progressive Engine (Native + WebAssembly).

cmake_minimum_required(VERSION 3.20)
project(shooter VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SH_TESTS "Build Shooter unit tests" ON)
option(SH_WITH_ENGINE "Link Progressive Engine submodule when initialized" ON)

set(SH_WARN -Wall -Wextra -Wpedantic -Wno-unused-parameter)

set(SH_ENGINE_AVAILABLE FALSE)
if(SH_WITH_ENGINE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/progressive-engine/CMakeLists.txt")
  set(PE_TESTS OFF CACHE BOOL "Disable Progressive Engine tests in host build" FORCE)
  add_subdirectory(external/progressive-engine)
  set(SH_ENGINE_AVAILABLE TRUE)
endif()

add_library(shooter_core STATIC
  src/core/shooter_core.cpp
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

if(SH_TESTS)
  enable_testing()
  foreach(t
      bootstrap_smoke_test)
    add_executable(sh_${t} tests/${t}.cpp)
    target_link_libraries(sh_${t} PRIVATE shooter_core)
    target_compile_options(sh_${t} PRIVATE ${SH_WARN})
    add_test(NAME sh_${t} COMMAND sh_${t})
  endforeach()
endif()
