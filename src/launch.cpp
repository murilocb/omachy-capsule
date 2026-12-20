#include "launch.hpp"
#include "desktop.hpp"
#include "hyprland.hpp"
#include "procs.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <unistd.h>

namespace capsule {

bool is_valid_env_key(std::string_view k) {
  if (k.empty()) return false;
  for (char raw_b : k) {
    unsigned char b = static_cast<unsigned char>(raw_b);
    if (!(std::isalnum(b) || b == '_')) return false;
  }
  return true;
}

bool has_fuse2() {
  static constexpr const char* kCandidates[] = {
      "/usr/lib/libfuse.so.2",
      "/usr/lib64/libfuse.so.2",
      "/lib/x86_64-linux-gnu/libfuse.so.2",
      "/usr/lib/x86_64-linux-gnu/libfuse.so.2",
      "/lib/aarch64-linux-gnu/libfuse.so.2",
      "/usr/lib/aarch64-linux-gnu/libfuse.so.2",
  };
  std::error_code ec;
  for (const char* p : kCandidates) {
    if (fs::exists(p, ec)) return true;
  }
  return false;
}

std::vector<std::string> split_shell_words(std::string_view input) {
  std::vector<std::string> out;
  std::string cur;
  bool in_single = false, in_double = false, escaped = false;

  for (char ch : input) {
    if (escaped) {
      cur.push_back(ch);
      escaped = false;
      continue;
    }
    if (in_single) {
      if (ch == '\'') in_single = false;
      else cur.push_back(ch);
      continue;
    }
    if (in_double) {
      if (ch == '"') in_double = false;
      else if (ch == '\\') escaped = true;
      else cur.push_back(ch);
      continue;
    }
    if (ch == '\\') escaped = true;
    else if (ch == '\'') in_single = true;
    else if (ch == '"') in_double = true;
    else if (std::isspace(static_cast<unsigned char>(ch))) {
      if (!cur.empty()) {
        out.push_back(std::move(cur));
        cur.clear();
      }
    } else {
      cur.push_back(ch);
    }
  }
  if (!cur.empty()) out.push_back(std::move(cur));
  return out;
}

std::expected<bool, std::string> launch_app(const Paths& paths,
                                            const Database& db,
                                            std::string_view target,
                                            bool new_instance,
                                            const std::vector<std::string>& extra_args,
                                            std::optional<std::string_view> action_id) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  const AppRecord& app = **found;

  auto prof_res = db.get_launch_profile(app.id);
  if (!prof_res) return std::unexpected(prof_res.error());
  const LaunchProfile& prof = *prof_res;

  std::error_code ec;
  fs::path app_path(app.file_path);
  if (!fs::is_regular_file(app_path, ec)) {
    return std::unexpected("AppImage file missing: " + app.file_path);
  }

  std::vector<std::string> action_args;
  if (action_id && !action_id->empty()) {
    new_instance = true;
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        for (const auto& act : df->list_actions()) {
          if (act.id == *action_id) {
            action_args = split_shell_words(act.extra_args);
            break;
          }
        }
      }
    }
  }

  if (!new_instance && extra_args.empty() && action_args.empty()) {
    auto running = find_running_pids(app_path);
    std::optional<std::string_view> wm = app.wm_class ? std::optional<std::string_view>(*app.wm_class) : std::nullopt;
    if (!running.empty() && hyprland_focus_window(wm, running)) {
      return true;
    }
  }

  auto args = split_shell_words(prof.args);
  args.insert(args.end(), action_args.begin(), action_args.end());
  args.insert(args.end(), extra_args.begin(), extra_args.end());

  std::vector<std::string> argv;
  if (prof.gamemode) {
    if (auto gm = which_in_path("gamemoderun")) argv.push_back(gm->string());
  }
  if (prof.mangohud) {
    if (auto mh = which_in_path("mangohud")) argv.push_back(mh->string());
  }

  if (prof.sandbox && !trim_ascii(prof.custom_wrapper).empty())
    return std::unexpected("Bubblewrap and a custom wrapper cannot be enabled together");
  if (!trim_ascii(prof.custom_wrapper).empty()) {
    fs::path wrapper = expand_tilde(trim_ascii(prof.custom_wrapper), paths.home_dir);
    if (!fs::is_regular_file(wrapper, ec)) {
      return std::unexpected("custom wrapper not found: " + wrapper.string());
    }
    argv.push_back(wrapper.string());
  } else if (prof.sandbox) {
    if (auto ok = validate_flat_id(app.id); !ok) return std::unexpected(ok.error());
    auto bwrap = which_in_path("bwrap");
    if (!bwrap) return std::unexpected("sandbox mode requested but 'bwrap' is not installed");
    fs::path sandbox_home = paths.state_dir / "sandboxes" / app.id;
    fs::create_directories(sandbox_home, ec);
    fs::path canon_app = fs::canonical(app_path, ec);
    if (ec) canon_app = app_path;

    argv.push_back(bwrap->string());
    argv.insert(argv.end(), {
        "--die-with-parent",
        "--ro-bind", "/usr", "/usr",
        "--ro-bind", "/lib", "/lib",
        "--ro-bind", "/etc", "/etc",
        "--proc", "/proc",
        "--dev-bind", "/dev", "/dev",
        "--tmpfs", "/tmp",
    });
    if (fs::exists("/bin", ec)) argv.insert(argv.end(), {"--ro-bind", "/bin", "/bin"});
    if (fs::exists("/sbin", ec)) argv.insert(argv.end(), {"--ro-bind", "/sbin", "/sbin"});
    if (fs::exists("/lib64", ec)) argv.insert(argv.end(), {"--ro-bind", "/lib64", "/lib64"});
    if (fs::exists("/sys", ec)) argv.insert(argv.end(), {"--ro-bind", "/sys", "/sys"});
    if (const char* rtd = std::getenv("XDG_RUNTIME_DIR"); rtd && fs::exists(rtd, ec)) {
      argv.insert(argv.end(), {"--bind", rtd, rtd});
    }
    argv.insert(argv.end(), {
        "--bind", sandbox_home.string(), paths.home_dir.string(),
        "--ro-bind", canon_app.string(), "/app.AppImage",
        "--", "/app.AppImage",
    });
  } else {
    argv.push_back(app.file_path);
  }

  argv.insert(argv.end(), args.begin(), args.end());

  ::setenv("DESKTOPINTEGRATION", "1", 1);
  if (prof.extract_and_run || prof.sandbox || !has_fuse2()) {
    ::setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
  }

  if (prof.hidpi_scale == "auto") {
    if (!std::getenv("GDK_SCALE")) {
      if (auto sc = hyprland_focused_monitor_scale(); sc && *sc >= 1.5) {
        std::string rounded = std::to_string(static_cast<int>(std::lround(*sc)));
        ::setenv("GDK_SCALE", rounded.c_str(), 1);
      }
    }
  } else if (prof.hidpi_scale != "off" && !trim_ascii(prof.hidpi_scale).empty()) {
    ::setenv("GDK_SCALE", trim_ascii(prof.hidpi_scale).c_str(), 1);
  }

  if (prof.wayland_hint == "auto") {
    if (std::getenv("WAYLAND_DISPLAY") && !std::getenv("ELECTRON_OZONE_PLATFORM_HINT")) {
      ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "auto", 1);
    }
  } else if (prof.wayland_hint == "wayland") {
    ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "wayland", 1);
    ::setenv("OZONE_PLATFORM", "wayland", 1);
  } else if (prof.wayland_hint == "x11") {
    ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "x11", 1);
    ::setenv("OZONE_PLATFORM", "x11", 1);
  }

  for (const auto& [k, v] : prof.env) {
    if (is_valid_env_key(k) && v.find('\0') == std::string::npos) {
      ::setenv(k.c_str(), v.c_str(), 1);
    }
  }

  (void)set_file_mode(app_path, 0755);

  std::vector<char*> cargv;
  cargv.reserve(argv.size() + 1);
  for (auto& s : argv) cargv.push_back(s.data());
  cargv.push_back(nullptr);

  ::execv(cargv[0], cargv.data());
  return std::unexpected("execv failed for " + argv[0] + ": " + std::strerror(errno));
}

} // namespace capsule
