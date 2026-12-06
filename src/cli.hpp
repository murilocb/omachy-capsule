#pragma once

#include "paths.hpp"

#include <expected>
#include <string>
#include <vector>

namespace capsule {

inline constexpr int kSchemaVersion = 1;

std::expected<void, std::string> run_cli(const std::vector<std::string>& args,
                                         const Paths& paths,
                                         bool& out_json_mode);

} // namespace capsule
