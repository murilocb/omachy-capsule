#include "launch.hpp"
#include "desktop.hpp"
#include "elf.hpp"
#include "hyprland.hpp"
#include "procs.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sys/wait.h>
#include <thread>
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

std::vector<SandboxPathBind> parse_sandbox_extra_paths(std::string_view raw, const fs::path& home_dir) {
  std::vector<SandboxPathBind> out;
  std::error_code home_ec;
  fs::path home_canon = fs::weakly_canonical(home_dir, home_ec);
  std::optional<fs::path> rtd_canon;
  if (const char* rtd = std::getenv("XDG_RUNTIME_DIR"); rtd && *rtd) {
    std::error_code ec;
    fs::path c = fs::canonical(rtd, ec);
    if (!ec) rtd_canon = std::move(c);
  }
  auto is_same_or_subpath = [](const fs::path& p, const fs::path& prefix) {
    auto pi = p.begin();
    for (auto qi = prefix.begin(); qi != prefix.end(); ++qi, ++pi) {
      if (pi == p.end() || *pi != *qi) return false;
    }
    return true;
  };
  auto overlaps = [&](const fs::path& a, const fs::path& b) {
    return is_same_or_subpath(a, b) || is_same_or_subpath(b, a);
  };
  std::vector<fs::path> sensitive_paths;
  auto add_sensitive = [&](const fs::path& candidate) {
    std::error_code sec;
    fs::path c = fs::weakly_canonical(candidate, sec);
    sensitive_paths.push_back(sec ? candidate : std::move(c));
  };
  if (rtd_canon) sensitive_paths.push_back(*rtd_canon);
  add_sensitive("/run/dbus");
  if (!home_ec) {
    for (const char* rel : {".ssh", ".gnupg", ".pki", ".config/capsule", ".config/autostart",
                            ".local/state/capsule", ".local/bin"}) {
      add_sensitive(home_canon / rel);
    }
  }
  if (const char* xcfg = std::getenv("XDG_CONFIG_HOME"); xcfg && *xcfg) {
    add_sensitive(fs::path(xcfg) / "capsule");
    add_sensitive(fs::path(xcfg) / "autostart");
  }
  if (const char* xst = std::getenv("XDG_STATE_HOME"); xst && *xst) {
    add_sensitive(fs::path(xst) / "capsule");
  }
  auto is_denied = [&](const fs::path& p, bool rw) {
    std::string s = p.string();
    if (s.empty() || s == "/") return true;
    if (!home_ec && is_same_or_subpath(home_canon, p)) return true;
    if (s == "/tmp" || (is_same_or_subpath(p, fs::path("/tmp")) && (home_ec || !is_same_or_subpath(p, home_canon)))) {
      return true;
    }
    for (const char* d : {"/proc", "/sys", "/dev", "/boot", "/root"}) {
      if (is_same_or_subpath(p, fs::path(d))) return true;
    }
    for (std::string_view d : {"/etc", "/usr", "/bin", "/sbin", "/lib", "/lib64", "/run"}) {
      if (s == d) return true;
      if (rw && is_same_or_subpath(p, fs::path(d))) return true;
    }
    for (const char* sens : {"/etc/shadow", "/etc/gshadow", "/etc/sudoers", "/etc/sudoers.d"}) {
      if (is_same_or_subpath(p, fs::path(sens))) return true;
    }
    for (const auto& sp : sensitive_paths) {
      if (overlaps(p, sp)) return true;
    }
    return false;
  };

  size_t pos = 0;
  while (pos <= raw.size()) {
    size_t sep = raw.find_first_of(",\n", pos);
    std::string item = trim_ascii(sep == std::string_view::npos ? raw.substr(pos) : raw.substr(pos, sep - pos));
    if (!item.empty() && item.find('\0') == std::string::npos) {
      bool rw = false;
      if (item.size() > 3 && to_lower_ascii(std::string_view(item).substr(item.size() - 3)) == ":rw") {
        rw = true;
        item.resize(item.size() - 3);
      } else if (item.size() > 3 && to_lower_ascii(std::string_view(item).substr(item.size() - 3)) == ":ro") {
        rw = false;
        item.resize(item.size() - 3);
      }
      item = trim_ascii(item);
      if (!item.empty()) {
        fs::path expanded = expand_tilde(item, home_dir);
        std::error_code ec;
        if (expanded.is_absolute() && fs::exists(expanded, ec)) {
          fs::path canon = fs::canonical(expanded, ec);
          if (!ec && !is_denied(canon, rw)) {
            out.push_back(SandboxPathBind{.host_path = std::move(canon), .read_write = rw});
          }
        }
      }
    }
    if (sep == std::string_view::npos) break;
    pos = sep + 1;
  }
  return out;
}

namespace {

std::optional<std::string> get_host_env(const BwrapLaunchOptions& opts, const char* key) {
  if (opts.host_env_override) {
    auto it = opts.host_env_override->find(key);
    if (it != opts.host_env_override->end() && !it->second.empty()) return it->second;
    return std::nullopt;
  }
  if (const char* v = std::getenv(key); v && *v) return std::string(v);
  return std::nullopt;
}

bool is_flat_socket_name(std::string_view s) {
  if (s.empty() || s == "." || s == "..") return false;
  return s.find('/') == std::string_view::npos && s.find('\0') == std::string_view::npos;
}

std::optional<std::string> parse_x11_display_num(std::string_view disp) {
  if (disp.size() < 2 || disp.front() != ':') return std::nullopt;
  size_t i = 1;
  while (i < disp.size() && std::isdigit(static_cast<unsigned char>(disp[i]))) ++i;
  if (i == 1) return std::nullopt;
  if (i < disp.size() && disp[i] != '.') return std::nullopt;
  return std::string(disp.substr(1, i - 1));
}

std::optional<fs::path> start_dbus_proxy(const Paths& paths,
                                         std::string_view label,
                                         int& keepalive_fd,
                                         pid_t& proxy_pid,
                                         bool allow_gamemode = false,
                                         bool detach_proxy = false) {
  keepalive_fd = -1;
  proxy_pid = -1;
  auto proxy_bin = which_in_path("xdg-dbus-proxy");
  if (!proxy_bin) return std::nullopt;
  const char* dbus_addr = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  if (!dbus_addr || !*dbus_addr) return std::nullopt;

  std::error_code ec;
  fs::path dir = paths.state_dir / "sandboxes";
  fs::create_directories(dir, ec);
  (void)set_file_mode(dir, 0700);
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    std::string fname = entry.path().filename().string();
    if (!fname.starts_with(".dbus-") || !fname.ends_with(".sock")) continue;
    auto st = entry.symlink_status(ec);
    if (ec || !fs::is_socket(st)) continue;
    size_t dash = fname.rfind('-');
    size_t dot = fname.rfind(".sock");
    if (dash != std::string::npos && dot != std::string::npos && dot > dash + 1) {
      int spid = 0;
      auto r = std::from_chars(fname.data() + dash + 1, fname.data() + dot, spid);
      if (r.ec == std::errc{} && r.ptr == fname.data() + dot && spid > 1) {
        if (::kill(static_cast<pid_t>(spid), 0) != 0 && errno == ESRCH) {
          fs::remove(entry.path(), ec);
        }
      }
    }
  }
  fs::path sock = dir / (".dbus-" + std::string(label) + "-" + std::to_string(::getpid()) + ".sock");
  fs::remove(sock, ec);

  int pfd[2]{-1, -1};
  if (::pipe(pfd) != 0) return std::nullopt;
  for (int& fd : pfd) {
    if (fd <= 2) {
      int nfd = ::fcntl(fd, F_DUPFD, 3);
      if (nfd < 0) {
        ::close(pfd[0]);
        ::close(pfd[1]);
        return std::nullopt;
      }
      ::close(fd);
      fd = nfd;
    }
  }

  auto exec_proxy = [&]() {
    ::close(pfd[0]);
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    std::string fd_arg = "--fd=" + std::to_string(pfd[1]);
    std::vector<std::string> argv = {
        proxy_bin->string(),
        std::string(dbus_addr),
        sock.string(),
        fd_arg,
        "--filter",
        "--talk=org.freedesktop.portal.*",
        "--talk=org.freedesktop.Notifications",
        "--talk=org.kde.StatusNotifierWatcher",
    };
    if (allow_gamemode) argv.push_back("--talk=com.feralinteractive.GameMode");
    std::vector<char*> cargv;
    for (auto& s : argv) cargv.push_back(s.data());
    cargv.push_back(nullptr);
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  };

  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pfd[0]);
    ::close(pfd[1]);
    return std::nullopt;
  }
  if (pid == 0) {
    if (detach_proxy) {
      pid_t grand = ::fork();
      if (grand < 0) ::_exit(1);
      if (grand > 0) ::_exit(0);
    }
    exec_proxy();
  }
  ::close(pfd[1]);
  if (detach_proxy) {
    int mid_st = 0;
    while (::waitpid(pid, &mid_st, 0) < 0 && errno == EINTR) {}
    pid = -1;
  }

  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
  while (std::chrono::steady_clock::now() < deadline) {
    auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                   deadline - std::chrono::steady_clock::now())
                   .count();
    if (rem <= 0) break;
    pollfd pf{pfd[0], POLLIN, 0};
    int pr = ::poll(&pf, 1, static_cast<int>(rem));
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pr == 0) break;
    char ready_byte = 0;
    ssize_t rn = ::read(pfd[0], &ready_byte, 1);
    if (rn == 1) {
      keepalive_fd = pfd[0];
      proxy_pid = pid;
      return sock;
    }
    if (rn < 0 && errno == EINTR) continue;
    break;
  }
  ::close(pfd[0]);
  if (pid > 0) {
    ::kill(pid, SIGTERM);
    while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
  }
  fs::remove(sock, ec);
  return std::nullopt;
}

}

std::vector<std::string> build_bwrap_argv(const BwrapLaunchOptions& opts) {
  std::error_code ec;
  std::vector<std::string> argv;
  argv.push_back(opts.bwrap_bin.string());
  if (opts.die_with_parent) argv.push_back("--die-with-parent");
  if (opts.sync_fd && *opts.sync_fd >= 0) {
    argv.insert(argv.end(), {"--sync-fd", std::to_string(*opts.sync_fd)});
  }
  argv.insert(argv.end(), {
      "--unshare-pid",
      "--unshare-ipc",
      "--unshare-uts",
      "--unshare-cgroup-try",
      "--new-session",
      "--cap-drop", "ALL",
      "--clearenv",
      "--ro-bind", "/usr", "/usr",
      "--ro-bind", "/lib", "/lib",
      "--ro-bind", "/etc", "/etc",
      "--proc", "/proc",
      "--tmpfs", "/tmp",
  });
  if (!opts.allow_net) {
    argv.push_back("--unshare-net");
  } else {
    std::error_code res_ec;
    auto rst = fs::symlink_status("/etc/resolv.conf", res_ec);
    if (!res_ec && fs::is_symlink(rst)) {
      fs::path raw_link = fs::read_symlink("/etc/resolv.conf", res_ec);
      if (!res_ec && raw_link.string().starts_with("/var/run/")) {
        argv.insert(argv.end(), {"--symlink", "/run", "/var/run"});
      }
      res_ec.clear();
      fs::path rcanon = fs::canonical("/etc/resolv.conf", res_ec);
      if (!res_ec && !rcanon.empty() && !rcanon.string().starts_with("/etc/")) {
        fs::path rparent = rcanon.parent_path();
        if (rparent == "/run/systemd/resolve" && fs::is_directory(rparent, res_ec)) {
          argv.insert(argv.end(), {"--ro-bind", rparent.string(), rparent.string()});
        } else {
          argv.insert(argv.end(), {"--ro-bind", rcanon.string(), rcanon.string()});
        }
      }
    }
  }
  if (opts.strict_dev) {
    argv.insert(argv.end(), {"--dev", "/dev"});
    if (fs::exists("/dev/dri", ec)) argv.insert(argv.end(), {"--dev-bind", "/dev/dri", "/dev/dri"});
    std::vector<fs::path> nvidia_devs;
    std::error_code dev_ec;
    for (const auto& entry : fs::directory_iterator("/dev", dev_ec)) {
      std::string fname = entry.path().filename().string();
      if (fname.starts_with("nvidia")) nvidia_devs.push_back(entry.path());
    }
    std::sort(nvidia_devs.begin(), nvidia_devs.end());
    for (const auto& nd : nvidia_devs) {
      argv.insert(argv.end(), {"--dev-bind", nd.string(), nd.string()});
    }
    if (fs::exists("/sys/dev/char", ec)) argv.insert(argv.end(), {"--ro-bind", "/sys/dev/char", "/sys/dev/char"});
    if (fs::exists("/sys/devices", ec)) argv.insert(argv.end(), {"--ro-bind", "/sys/devices", "/sys/devices"});
  } else {
    argv.insert(argv.end(), {"--dev-bind", "/dev", "/dev"});
    if (fs::exists("/sys", ec)) argv.insert(argv.end(), {"--ro-bind", "/sys", "/sys"});
  }
  if (fs::exists("/bin", ec)) argv.insert(argv.end(), {"--ro-bind", "/bin", "/bin"});
  if (fs::exists("/sbin", ec)) argv.insert(argv.end(), {"--ro-bind", "/sbin", "/sbin"});
  if (fs::exists("/lib64", ec)) argv.insert(argv.end(), {"--ro-bind", "/lib64", "/lib64"});

  std::string wh = opts.wayland_hint.value_or("auto");
  auto rtd = get_host_env(opts, "XDG_RUNTIME_DIR");
  bool bound_wayland = false;
  if (rtd && fs::path(*rtd).is_absolute() && rtd->find("..") == std::string::npos) {
    fs::path rtd_path(*rtd);
    argv.insert(argv.end(), {"--tmpfs", *rtd});
    if (wh != "x11") {
      if (auto wd = get_host_env(opts, "WAYLAND_DISPLAY"); wd && is_flat_socket_name(*wd)) {
        fs::path ws = rtd_path / *wd;
        if (fs::exists(ws, ec)) {
          argv.insert(argv.end(), {"--bind", ws.string(), ws.string()});
          bound_wayland = true;
        }
      }
    }
    fs::path pw = rtd_path / "pipewire-0";
    if (fs::exists(pw, ec)) {
      argv.insert(argv.end(), {"--bind", pw.string(), pw.string()});
    }
    fs::path pa = rtd_path / "pulse" / "native";
    if (fs::exists(pa, ec)) {
      argv.insert(argv.end(), {"--dir", (rtd_path / "pulse").string(), "--bind", pa.string(), pa.string()});
    }
    if (opts.dbus_proxy_socket && fs::exists(*opts.dbus_proxy_socket, ec)) {
      fs::path bus_dst = rtd_path / "bus";
      argv.insert(argv.end(), {
          "--bind", opts.dbus_proxy_socket->string(), bus_dst.string(),
          "--setenv", "DBUS_SESSION_BUS_ADDRESS", "unix:path=" + bus_dst.string(),
      });
    }
  }

  bool bound_x11 = false;
  std::optional<std::string> x11_disp;
  std::optional<std::string> x11_auth;
  if (wh != "wayland") {
    if (auto disp = get_host_env(opts, "DISPLAY"); disp) {
      if (auto dnum = parse_x11_display_num(*disp); dnum) {
        fs::path xsock = fs::path("/tmp/.X11-unix") / ("X" + *dnum);
        if (fs::exists(xsock, ec)) {
          argv.insert(argv.end(), {"--dir", "/tmp/.X11-unix", "--bind", xsock.string(), xsock.string()});
          bound_x11 = true;
          x11_disp = *disp;
          if (auto xa = get_host_env(opts, "XAUTHORITY");
              xa && fs::path(*xa).is_absolute() && xa->find("..") == std::string::npos &&
              fs::is_regular_file(*xa, ec)) {
            x11_auth = *xa;
          }
        }
      }
    }
  }

  argv.insert(argv.end(), {"--bind", opts.sandbox_home.string(), opts.host_home.string()});
  if (x11_auth) {
    argv.insert(argv.end(), {"--ro-bind", *x11_auth, *x11_auth});
  }
  static constexpr std::string_view kThemeDirs[] = {
      ".local/share/fonts",
      ".fonts",
      ".config/fontconfig",
      ".local/share/icons",
      ".icons",
      ".themes",
      ".config/gtk-3.0",
      ".config/gtk-4.0",
  };
  for (std::string_view rel : kThemeDirs) {
    fs::path host_sub = opts.host_home / rel;
    if (fs::is_directory(host_sub, ec)) {
      if (auto contained = ensure_contained(host_sub, opts.host_home); contained) {
        argv.insert(argv.end(), {"--ro-bind", contained->string(), host_sub.string()});
      }
    }
  }
  if (opts.mangohud) {
    fs::path mh_cfg = opts.host_home / ".config/MangoHud";
    if (fs::is_directory(mh_cfg, ec)) {
      if (auto contained = ensure_contained(mh_cfg, opts.host_home); contained) {
        argv.insert(argv.end(), {"--ro-bind", contained->string(), mh_cfg.string()});
      }
    }
  }
  for (const auto& extra : opts.extra_paths) {
    argv.insert(argv.end(), {
        extra.read_write ? "--bind" : "--ro-bind",
        extra.host_path.string(),
        extra.host_path.string(),
    });
  }

  static constexpr const char* kAllowEnv[] = {
      "PATH", "USER", "LOGNAME", "LANG", "LC_ALL", "LC_CTYPE", "LC_MESSAGES",
      "LC_NUMERIC", "LC_TIME", "TZ", "TERM", "COLORTERM", "XDG_SESSION_TYPE",
      "XDG_CURRENT_DESKTOP", "XDG_DESKTOP_SESSION", "XDG_DATA_DIRS", "XDG_RUNTIME_DIR",
      "QT_QPA_PLATFORM", "QT_QPA_PLATFORMTHEME", "GTK_THEME", "ICON_THEME",
      "XCURSOR_THEME", "XCURSOR_SIZE", "PULSE_SERVER", "PIPEWIRE_RUNTIME_DIR",
      "GDK_SCALE", "ELECTRON_OZONE_PLATFORM_HINT", "OZONE_PLATFORM",
  };
  bool disable_hidpi = opts.hidpi_scale && *opts.hidpi_scale == "off";
  for (const char* k : kAllowEnv) {
    if (disable_hidpi && std::string_view(k) == "GDK_SCALE") continue;
    if (auto v = get_host_env(opts, k); v) {
      argv.insert(argv.end(), {"--setenv", k, *v});
    }
  }
  if (bound_wayland) {
    if (auto wd = get_host_env(opts, "WAYLAND_DISPLAY"); wd) {
      argv.insert(argv.end(), {"--setenv", "WAYLAND_DISPLAY", *wd});
    }
  }
  if (bound_x11 && x11_disp) {
    argv.insert(argv.end(), {"--setenv", "DISPLAY", *x11_disp});
    if (x11_auth) argv.insert(argv.end(), {"--setenv", "XAUTHORITY", *x11_auth});
  }

  argv.insert(argv.end(), {
      "--setenv", "HOME", opts.host_home.string(),
      "--setenv", "DESKTOPINTEGRATION", "1",
      "--setenv", "APPIMAGE_EXTRACT_AND_RUN", "1",
      "--setenv", "CAPSULE_APP_PATH", opts.app_path.string(),
  });
  if (opts.app_id && !opts.app_id->empty()) {
    argv.insert(argv.end(), {"--setenv", "CAPSULE_APP_ID", *opts.app_id});
  }

  if (opts.hidpi_scale && !opts.hidpi_scale->empty() && !disable_hidpi) {
    argv.insert(argv.end(), {"--setenv", "GDK_SCALE", *opts.hidpi_scale});
  }
  if (wh == "auto" && bound_wayland && !get_host_env(opts, "ELECTRON_OZONE_PLATFORM_HINT")) {
    argv.insert(argv.end(), {"--setenv", "ELECTRON_OZONE_PLATFORM_HINT", "auto"});
  } else if (wh == "wayland") {
    argv.insert(argv.end(), {
        "--setenv", "ELECTRON_OZONE_PLATFORM_HINT", "wayland",
        "--setenv", "OZONE_PLATFORM", "wayland",
        "--setenv", "GDK_BACKEND", "wayland",
        "--setenv", "QT_QPA_PLATFORM", "wayland",
    });
  } else if (wh == "x11") {
    argv.insert(argv.end(), {
        "--setenv", "ELECTRON_OZONE_PLATFORM_HINT", "x11",
        "--setenv", "OZONE_PLATFORM", "x11",
        "--setenv", "GDK_BACKEND", "x11",
        "--setenv", "QT_QPA_PLATFORM", "xcb",
    });
  }

  for (const auto& [k, v] : opts.extra_env) {
    if (is_valid_env_key(k) && v.find('\0') == std::string::npos) {
      argv.insert(argv.end(), {"--setenv", k, v});
    }
  }

  argv.insert(argv.end(), {
      "--ro-bind", opts.app_path.string(), "/app.AppImage",
      "--",
  });
  if (opts.gamemode && opts.gamemode_bin) argv.push_back(opts.gamemode_bin->string());
  if (opts.mangohud && opts.mangohud_bin) argv.push_back(opts.mangohud_bin->string());
  argv.push_back("/app.AppImage");
  return argv;
}

std::expected<bool, std::string> launch_app(const Paths& paths,
                                            Database& db,
                                            std::string_view target,
                                            bool new_instance,
                                            const std::vector<std::string>& extra_args,
                                            std::optional<std::string_view> action_id,
                                            uint32_t delay_secs) {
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

  if (delay_secs > 0) {
    std::this_thread::sleep_for(std::chrono::seconds(std::min<uint32_t>(delay_secs, 300u)));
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
    std::string custom_wm = trim_ascii(prof.custom_wm_class);
    std::optional<std::string_view> wm =
        !custom_wm.empty()
            ? std::optional<std::string_view>(custom_wm)
            : (app.wm_class ? std::optional<std::string_view>(*app.wm_class) : std::nullopt);
    if (!running.empty() && hyprland_focus_window(wm, running)) {
      (void)db.record_launch(app.id);
      return true;
    }
  }

  auto args = split_shell_words(prof.args);
  args.insert(args.end(), action_args.begin(), action_args.end());
  args.insert(args.end(), extra_args.begin(), extra_args.end());

  fs::path canon_app = fs::canonical(app_path, ec);
  if (ec) canon_app = app_path;

  std::vector<std::string> argv;
  if (!prof.sandbox) {
    if (prof.gamemode) {
      if (auto gm = which_in_path("gamemoderun")) argv.push_back(gm->string());
    }
    if (prof.mangohud) {
      if (auto mh = which_in_path("mangohud")) argv.push_back(mh->string());
    }
  }

  if (prof.sandbox && !trim_ascii(prof.custom_wrapper).empty())
    return std::unexpected("Bubblewrap and a custom wrapper cannot be enabled together");
  if (prof.sandbox && prof.portable_home)
    return std::unexpected("Bubblewrap sandbox and portable home cannot be enabled together");
  int dbus_keepalive_fd = -1;
  pid_t dbus_proxy_pid = -1;
  std::optional<fs::path> dbus_sock;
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
    (void)set_file_mode(sandbox_home, 0700);

    std::optional<std::string> resolved_hidpi;
    if (prof.hidpi_scale == "auto") {
      if (!std::getenv("GDK_SCALE")) {
        if (auto sc = hyprland_focused_monitor_scale(); sc && *sc >= 1.5) {
          resolved_hidpi = std::to_string(static_cast<int>(std::lround(*sc)));
        }
      }
    } else if (prof.hidpi_scale == "off") {
      resolved_hidpi = "off";
    } else if (!trim_ascii(prof.hidpi_scale).empty()) {
      resolved_hidpi = trim_ascii(prof.hidpi_scale);
    }

    dbus_sock = start_dbus_proxy(paths, app.id, dbus_keepalive_fd, dbus_proxy_pid, prof.gamemode, true);

    BwrapLaunchOptions bopts{
        .bwrap_bin = *bwrap,
        .app_path = canon_app,
        .sandbox_home = sandbox_home,
        .host_home = paths.home_dir,
        .allow_net = prof.sandbox_net,
        .strict_dev = prof.sandbox_strict_dev,
        .extra_paths = parse_sandbox_extra_paths(prof.sandbox_extra_paths, paths.home_dir),
        .extra_env = prof.env,
        .hidpi_scale = resolved_hidpi,
        .wayland_hint = prof.wayland_hint,
        .dbus_proxy_socket = dbus_sock,
        .sync_fd = (dbus_keepalive_fd >= 0) ? std::optional<int>(dbus_keepalive_fd) : std::nullopt,
        .die_with_parent = false,
        .app_id = app.id,
        .gamemode = prof.gamemode,
        .mangohud = prof.mangohud,
        .gamemode_bin = prof.gamemode ? which_in_path("gamemoderun") : std::nullopt,
        .mangohud_bin = prof.mangohud ? which_in_path("mangohud") : std::nullopt,
    };
    auto bwrap_argv = build_bwrap_argv(bopts);
    argv.insert(argv.end(), bwrap_argv.begin(), bwrap_argv.end());
  } else {
    argv.push_back(app.file_path);
  }

  argv.insert(argv.end(), args.begin(), args.end());

  ::unsetenv("APPIMAGE");
  ::setenv("CAPSULE_APP_ID", app.id.c_str(), 1);
  ::setenv("CAPSULE_APP_PATH", canon_app.c_str(), 1);

  if (!prof.sandbox) {
    if (prof.portable_home) {
      fs::path portable_home = fs::path(app.file_path + ".home");
      fs::path portable_cfg = fs::path(app.file_path + ".config");
      fs::path portable_data = portable_home / ".local/share";
      fs::path portable_cache = portable_home / ".cache";
      fs::path portable_state = portable_home / ".local/state";
      for (const auto& d : {portable_home, portable_cfg, portable_data, portable_cache, portable_state}) {
        fs::create_directories(d, ec);
        (void)set_file_mode(d, 0700);
      }
      ::setenv("HOME", portable_home.c_str(), 1);
      ::setenv("XDG_CONFIG_HOME", portable_cfg.c_str(), 1);
      ::setenv("XDG_DATA_HOME", portable_data.c_str(), 1);
      ::setenv("XDG_CACHE_HOME", portable_cache.c_str(), 1);
      ::setenv("XDG_STATE_HOME", portable_state.c_str(), 1);
    }

    ::setenv("DESKTOPINTEGRATION", "1", 1);
    if (prof.extract_and_run || !has_fuse2()) {
      ::setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
    }

    if (prof.hidpi_scale == "auto") {
      if (!std::getenv("GDK_SCALE")) {
        if (auto sc = hyprland_focused_monitor_scale(); sc && *sc >= 1.5) {
          std::string rounded = std::to_string(static_cast<int>(std::lround(*sc)));
          ::setenv("GDK_SCALE", rounded.c_str(), 1);
        }
      }
    } else if (prof.hidpi_scale == "off") {
      ::unsetenv("GDK_SCALE");
    } else if (!trim_ascii(prof.hidpi_scale).empty()) {
      ::setenv("GDK_SCALE", trim_ascii(prof.hidpi_scale).c_str(), 1);
    }

    if (prof.wayland_hint == "auto") {
      if (std::getenv("WAYLAND_DISPLAY") && !std::getenv("ELECTRON_OZONE_PLATFORM_HINT")) {
        ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "auto", 1);
      }
    } else if (prof.wayland_hint == "wayland") {
      ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "wayland", 1);
      ::setenv("OZONE_PLATFORM", "wayland", 1);
      ::setenv("GDK_BACKEND", "wayland", 1);
      ::setenv("QT_QPA_PLATFORM", "wayland", 1);
    } else if (prof.wayland_hint == "x11") {
      ::setenv("ELECTRON_OZONE_PLATFORM_HINT", "x11", 1);
      ::setenv("OZONE_PLATFORM", "x11", 1);
      ::setenv("GDK_BACKEND", "x11", 1);
      ::setenv("QT_QPA_PLATFORM", "xcb", 1);
    }

    for (const auto& [k, v] : prof.env) {
      if (is_valid_env_key(k) && v.find('\0') == std::string::npos) {
        ::setenv(k.c_str(), v.c_str(), 1);
      }
    }
  }

  (void)set_file_mode(app_path, 0755);
  (void)db.record_launch(app.id);

  std::vector<char*> cargv;
  cargv.reserve(argv.size() + 1);
  for (auto& s : argv) cargv.push_back(s.data());
  cargv.push_back(nullptr);

  ::execv(cargv[0], cargv.data());
  int saved_errno = errno;
  if (dbus_keepalive_fd >= 0) ::close(dbus_keepalive_fd);
  if (dbus_proxy_pid > 0) ::waitpid(dbus_proxy_pid, nullptr, 0);
  if (dbus_sock) fs::remove(*dbus_sock, ec);
  return std::unexpected("execv failed for " + argv[0] + ": " + std::strerror(saved_errno));
}

std::expected<int, std::string> run_appimage_ephemeral(const Paths& paths,
                                                       const fs::path& file_path,
                                                       bool use_sandbox,
                                                       bool sandbox_net,
                                                       const std::vector<std::string>& extra_args) {
  std::error_code ec;
  fs::path canon = fs::canonical(file_path, ec);
  if (ec || !fs::is_regular_file(canon, ec)) {
    return std::unexpected("AppImage file not found: " + file_path.string());
  }
  auto insp = inspect_appimage(canon);
  if (!insp) return std::unexpected(insp.error());
  if (!format_is_valid(insp->format)) {
    return std::unexpected(file_path.string() + " is not a valid AppImage");
  }

  (void)set_file_mode(canon, 0755);

  if (use_sandbox) {
    auto bwrap = which_in_path("bwrap");
    if (!bwrap) return std::unexpected("sandbox mode requested but 'bwrap' is not installed");
    std::string tmpl = (fs::temp_directory_path() / "capsule-try-XXXXXX").string();
    char* created = ::mkdtemp(tmpl.data());
    if (!created) return std::unexpected("failed to create temporary sandbox directory");
    fs::path tmp_home(created);
    (void)set_file_mode(tmp_home, 0700);

    int dbus_keepalive_fd = -1;
    pid_t dbus_proxy_pid = -1;
    auto dbus_sock = start_dbus_proxy(paths, "try", dbus_keepalive_fd, dbus_proxy_pid);

    BwrapLaunchOptions bopts{
        .bwrap_bin = *bwrap,
        .app_path = canon,
        .sandbox_home = tmp_home,
        .host_home = paths.home_dir,
        .allow_net = sandbox_net,
        .strict_dev = true,
        .dbus_proxy_socket = dbus_sock,
        .die_with_parent = true,
    };
    auto argv = build_bwrap_argv(bopts);
    argv.insert(argv.end(), extra_args.begin(), extra_args.end());

    pid_t pid = ::fork();
    if (pid < 0) {
      if (dbus_keepalive_fd >= 0) ::close(dbus_keepalive_fd);
      if (dbus_proxy_pid > 0) {
        while (::waitpid(dbus_proxy_pid, nullptr, 0) < 0 && errno == EINTR) {}
      }
      if (dbus_sock) fs::remove(*dbus_sock, ec);
      fs::remove_all(tmp_home, ec);
      return std::unexpected("fork failed");
    }
    if (pid == 0) {
      if (dbus_keepalive_fd >= 0) ::close(dbus_keepalive_fd);
      std::vector<char*> cargv;
      cargv.reserve(argv.size() + 1);
      for (auto& s : argv) cargv.push_back(s.data());
      cargv.push_back(nullptr);
      ::execv(cargv[0], cargv.data());
      ::_exit(127);
    }
    int status = 0;
    pid_t wr = -1;
    do {
      wr = ::waitpid(pid, &status, 0);
    } while (wr < 0 && errno == EINTR);
    if (dbus_keepalive_fd >= 0) ::close(dbus_keepalive_fd);
    if (dbus_proxy_pid > 0) {
      while (::waitpid(dbus_proxy_pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
    if (dbus_sock) fs::remove(*dbus_sock, ec);
    fs::remove_all(tmp_home, ec);
    if (wr == pid && WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
  }

  std::vector<std::string> argv = {canon.string()};
  argv.insert(argv.end(), extra_args.begin(), extra_args.end());
  ::unsetenv("APPIMAGE");
  ::unsetenv("CAPSULE_APP_PATH");
  ::unsetenv("CAPSULE_APP_ID");
  if (!has_fuse2()) ::setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
  ::setenv("DESKTOPINTEGRATION", "1", 1);

  std::vector<char*> cargv;
  cargv.reserve(argv.size() + 1);
  for (auto& s : argv) cargv.push_back(s.data());
  cargv.push_back(nullptr);
  ::execv(cargv[0], cargv.data());
  return std::unexpected("execv failed for " + canon.string() + ": " + std::strerror(errno));
}

} // namespace capsule
