// SPDX-License-Identifier: AGPL-3.0-only
#include "core/shooter_core.hpp"

#if SH_HAS_PROGRESSIVE_ENGINE
#include "core/version.h"
#endif

namespace shooter {

BuildInfo get_build_info() noexcept {
#if SH_HAS_PROGRESSIVE_ENGINE
  return BuildInfo{
      .project_version = "0.1.0",
      .engine_version = fs::pe::VERSION_STRING,
      .has_engine = true,
  };
#else
  return BuildInfo{
      .project_version = "0.1.0",
      .engine_version = "none",
      .has_engine = false,
  };
#endif
}

}  // namespace shooter
