#pragma once

#include "db.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

std::map<std::string, std::vector<uint32_t>> find_running_for_apps(const std::vector<AppRecord>& apps);
std::vector<uint32_t> find_running_pids(const fs::path& appimage_path);
bool quit_app(const fs::path& appimage_path, std::chrono::milliseconds grace);

} // namespace capsule
