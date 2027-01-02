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

struct BwrapLaunchOptions {
  fs::path bwrap_bin;
  fs::path app_path;
  fs::path sandbox_home;
  fs::path host_home;
  bool allow_net = true;
  bool strict_dev = false;
  std::vector<SandboxPathBind> extra_paths;
  std::map<std::string, std::string> extra_env;
  std::optional<std::string> hidpi_scale;
  std::optional<std::string> wayland_hint;
  std::optional<fs::path> dbus_proxy_socket;
  std::optional<int> sync_fd;
  bool die_with_parent = false;
  const std::map<std::string, std::string>* host_env_override = nullptr;
  std::optional<std::string> app_id;
  bool gamemode = false;
  bool mangohud = false;
  std::optional<fs::path> gamemode_bin;
  std::optional<fs::path> mangohud_bin;
};

bool has_fuse2();
bool is_valid_env_key(std::string_view k);
std::vector<std::string> split_shell_words(std::string_view input);
std::vector<SandboxPathBind> parse_sandbox_extra_paths(std::string_view raw, const fs::path& home_dir);
std::vector<std::string> build_bwrap_argv(const BwrapLaunchOptions& opts);

/// Launches an integrated AppImage (or focuses its Hyprland window if already running).
/// On successful exec, replaces the current process via execv (does not return).
/// Returns `true` if an existing Hyprland window was focused instead of launching a new instance.
std::expected<bool, std::string> launch_app(const Paths& paths,
                                            Database& db,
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
