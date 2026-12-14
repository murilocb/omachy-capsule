#pragma once

#include "db.hpp"
#include "paths.hpp"

#include <expected>
#include <string>

namespace capsule {

std::expected<void, std::string> watch_folder(const Paths& paths, Database& db, bool import_legacy,
                                              bool include_launch, bool allow_unverified);

} // namespace capsule
