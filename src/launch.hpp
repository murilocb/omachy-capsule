#pragma once

#include "db.hpp"
#include "paths.hpp"

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

struct SandboxPathBind {
  fs::path host_path;
  bool read_write = false;
};

bool has_fuse2();
bool is_valid_env_key(std::string_view k);
std::vector<std::string> split_shell_words(std::string_view input);
std::vector<SandboxPathBind> parse_sandbox_extra_paths(std::string_view raw, const fs::path& home_dir);

/// Launches an integrated AppImage (or focuses its Hyprland window if already running).
/// On successful exec, replaces the current process via execv (does not return).
/// Returns `true` if an existing Hyprland window was focused instead of launching a new instance.
std::expected<bool, std::string> launch_app(const Paths& paths,
                                            const Database& db,
                                            std::string_view target,
                                            bool new_instance,
                                            const std::vector<std::string>& extra_args,
                                            std::optional<std::string_view> action_id = std::nullopt,
                                            uint32_t delay_secs = 0);

std::expected<int, std::string> run_appimage_ephemeral(const Paths& paths,
                                                       const fs::path& file_path,
                                                       bool use_sandbox,
                                                       bool sandbox_net,
                                                       const std::vector<std::string>& extra_args);

} // namespace capsule
