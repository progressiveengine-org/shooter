// SPDX-License-Identifier: AGPL-3.0-only
#include <cassert>
#include <cstdio>

#include "core/shooter_core.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "engine/engine.h"
#endif

int main() {
  const auto info = shooter::get_build_info();
  assert(!info.project_version.empty());
  assert(!info.engine_version.empty());

#if SH_HAS_PROGRESSIVE_ENGINE
  assert(info.has_engine);
  auto scene = fs::make<fs::Scene>();
  assert(scene != nullptr);
  std::printf("Shooter %.*s linked with Progressive Engine %.*s\n",
              static_cast<int>(info.project_version.size()),
              info.project_version.data(),
              static_cast<int>(info.engine_version.size()),
              info.engine_version.data());
#else
  assert(!info.has_engine);
  std::printf("Shooter %.*s standalone build (no engine submodule)\n",
              static_cast<int>(info.project_version.size()),
              info.project_version.data());
#endif
  return 0;
}
