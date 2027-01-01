#pragma once

#include "db.hpp"
#include "paths.hpp"

#include <expected>
#include <string>

namespace capsule {

std::expected<void, std::string> watch_folder(const Paths& paths, Database& db);

} // namespace capsule
