// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <string_view>

namespace shooter {

struct BuildInfo {
  std::string_view project_version;
  std::string_view engine_version;
  bool has_engine;
};

[[nodiscard]] BuildInfo get_build_info() noexcept;

}  // namespace shooter
