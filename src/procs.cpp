#include "procs.hpp"
#include "paths.hpp"

#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace capsule {

namespace {

struct FuseMount {
  std::string source_name;
  fs::path mount_point;
};

std::string unescape_mount_field(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    if (s[i] == '\\' && i + 3 < s.size() &&
        s[i + 1] >= '0' && s[i + 1] <= '3' &&
        s[i + 2] >= '0' && s[i + 2] <= '7' &&
        s[i + 3] >= '0' && s[i + 3] <= '7') {
      unsigned val = static_cast<unsigned>((s[i + 1] - '0') * 64 +
                                           (s[i + 2] - '0') * 8 +
                                           (s[i + 3] - '0'));
      out.push_back(static_cast<char>(val));
      i += 4;
    } else {
      out.push_back(s[i]);
      ++i;
    }
  }
  return out;
}

std::vector<FuseMount> read_fuse_mounts() {
  std::vector<FuseMount> mounts;
  std::ifstream in("/proc/mounts");
  if (!in) return mounts;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream iss(line);
    std::string source, target, fstype;
    if (!(iss >> source >> target >> fstype)) continue;
    if (!fstype.starts_with("fuse")) continue;
    source = unescape_mount_field(source);
    target = unescape_mount_field(target);
    std::string base = fs::path(source).filename().string();
    if (target.find("/.mount_") != std::string::npos ||
        to_lower_ascii(base).ends_with(".appimage") ||
        fstype.find("dwarfs") != std::string::npos ||
        fstype.find("squashfuse") != std::string::npos ||
        fstype.find("appimage") != std::string::npos) {
      mounts.push_back(FuseMount{std::move(base), fs::path(target)});
    }
  }
  return mounts;
}

bool path_starts_with(const fs::path& p, const fs::path& prefix) {
  auto pi = p.begin();
  for (auto qi = prefix.begin(); qi != prefix.end(); ++qi, ++pi) {
    if (pi == p.end() || *pi != *qi) return false;
  }
  return true;
}

bool can_skip_environ_read(const fs::path& clean_exe,
                           const std::vector<std::pair<fs::path, std::string>>& mount_to_app) {
  if (clean_exe.empty()) return false;
  std::string s = clean_exe.string();
  if (!(s.starts_with("/usr/") || s.starts_with("/bin/") || s.starts_with("/sbin/"))) return false;
  for (const auto& [mp, _] : mount_to_app) {
    if (path_starts_with(clean_exe, mp)) return false;
  }
  std::string base = to_lower_ascii(clean_exe.filename().string());
  if (base == "bwrap" || base == "sh" || base == "bash" || base == "dash" || base == "zsh" ||
      base == "env" || base == "node" || base == "electron" || base == "java" ||
      base.starts_with("python") || base.starts_with("ruby") || base.starts_with("perl")) {
    return false;
  }
  return true;
}

std::optional<std::string> match_pid_to_app(
    const fs::path& proc_dir,
    const std::map<fs::path, std::string>& by_canonical,
    const std::vector<std::pair<fs::path, std::string>>& mount_to_app,
    std::string& env_buf) {
  std::error_code ec;
  fs::path exe = fs::read_symlink(proc_dir / "exe", ec);
  fs::path clean_exe;
  if (!ec) {
    std::string exe_str = exe.string();
    constexpr std::string_view kDel = " (deleted)";
    if (exe_str.ends_with(kDel)) exe_str.resize(exe_str.size() - kDel.size());
    clean_exe = fs::path(exe_str);

    if (auto it = by_canonical.find(clean_exe); it != by_canonical.end()) {
      return it->second;
    }
    if (can_skip_environ_read(clean_exe, mount_to_app)) {
      return std::nullopt;
    }
  }

  // Fast bounded POSIX read of /proc/<pid>/environ (avoids stream overhead across hundreds of PIDs).
  // Check APPIMAGE= before falling back to basename-only FUSE mount matching so two different
  // AppImage files sharing a filename never cross-match each other.
  bool saw_appimage_env = false;
  constexpr size_t kMaxEnvironBytes = 128 * 1024;
  int fd = ::open((proc_dir / "environ").c_str(), O_RDONLY | O_CLOEXEC);
  if (fd >= 0) {
    env_buf.clear();
    char chunk[16384];
    ssize_t n = 0;
    while (env_buf.size() < kMaxEnvironBytes && (n = ::read(fd, chunk, sizeof(chunk))) > 0) {
      size_t take = std::min(static_cast<size_t>(n), kMaxEnvironBytes - env_buf.size());
      env_buf.append(chunk, take);
    }
    ::close(fd);
    std::optional<std::string_view> appimage_val;
    std::optional<std::string_view> capsule_path_val;
    size_t pos = 0;
    while (pos < env_buf.size()) {
      size_t end = env_buf.find('\0', pos);
      std::string_view entry = (end == std::string::npos) ? std::string_view(env_buf).substr(pos)
                                                          : std::string_view(env_buf).substr(pos, end - pos);
      if (entry.starts_with("APPIMAGE=") && !appimage_val) {
        appimage_val = entry.substr(9);
      } else if (entry.starts_with("CAPSULE_APP_PATH=") && !capsule_path_val) {
        capsule_path_val = entry.substr(17);
      }
      if (end == std::string::npos) break;
      pos = end + 1;
    }

    auto match_path_str = [&](std::string_view raw) -> std::optional<std::string> {
      if (raw.empty()) return std::nullopt;
      fs::path ap(raw);
      if (auto it = by_canonical.find(ap); it != by_canonical.end()) return it->second;
      fs::path canon = fs::canonical(ap, ec);
      if (!ec) {
        if (auto it = by_canonical.find(canon); it != by_canonical.end()) return it->second;
      }
      return std::nullopt;
    };

    if (appimage_val && !appimage_val->empty() && *appimage_val != "/app.AppImage") {
      saw_appimage_env = true;
      return match_path_str(*appimage_val);
    }
    if (capsule_path_val && !capsule_path_val->empty()) {
      saw_appimage_env = true;
      return match_path_str(*capsule_path_val);
    }
    if (appimage_val && !appimage_val->empty()) {
      saw_appimage_env = true;
      if (auto m = match_path_str(*appimage_val); m) return m;
    }
  }

  if (!saw_appimage_env && !clean_exe.empty()) {
    for (const auto& [mp, id] : mount_to_app) {
      if (path_starts_with(clean_exe, mp)) return id;
    }
  }
  return std::nullopt;
}

bool pid_still_matches_app(uint32_t pid,
                           const std::map<fs::path, std::string>& by_canonical,
                           const std::vector<std::pair<fs::path, std::string>>& mount_to_app,
                           std::string& env_buf) {
  return match_pid_to_app(fs::path("/proc") / std::to_string(pid), by_canonical, mount_to_app, env_buf).has_value();
}

} // namespace

std::map<std::string, std::vector<uint32_t>>
find_running_for_apps(const std::vector<AppRecord>& apps) {
  std::map<std::string, std::vector<uint32_t>> result;
  if (apps.empty()) return result;

  std::map<fs::path, std::string> by_canonical;
  std::map<std::string, std::string> by_basename;
  std::set<std::string> ambiguous_basenames;
  std::error_code ec;

  for (const auto& app : apps) {
    fs::path p(app.file_path);
    fs::path canon = fs::canonical(p, ec);
    if (ec) canon = p;
    by_canonical[canon] = app.id;
    std::string base = canon.filename().string();
    if (!base.empty()) {
      if (!ambiguous_basenames.contains(base)) {
        auto [it, inserted] = by_basename.emplace(base, app.id);
        if (!inserted && it->second != app.id) {
          by_basename.erase(it);
          ambiguous_basenames.insert(std::move(base));
        }
      }
    }
  }

  std::vector<std::pair<fs::path, std::string>> mount_to_app;
  for (const auto& m : read_fuse_mounts()) {
    if (auto it = by_basename.find(m.source_name); it != by_basename.end()) {
      mount_to_app.emplace_back(m.mount_point, it->second);
    }
  }

  uint32_t my_pid = static_cast<uint32_t>(::getpid());
  uid_t my_uid = ::getuid();
  std::string env_buf;
  env_buf.reserve(8192);
  for (const auto& entry : fs::directory_iterator("/proc", ec)) {
    std::string name = entry.path().filename().string();
    uint32_t pid = 0;
    auto r = std::from_chars(name.data(), name.data() + name.size(), pid);
    if (r.ec != std::errc{} || r.ptr != name.data() + name.size() || pid == my_pid) continue;
    struct stat st{};
    if (::lstat(entry.path().c_str(), &st) != 0 || st.st_uid != my_uid) continue;
    if (auto app_id = match_pid_to_app(entry.path(), by_canonical, mount_to_app, env_buf); app_id) {
      result[*app_id].push_back(pid);
    }
  }

  for (auto& [_, pids] : result) {
    std::sort(pids.begin(), pids.end());
    pids.erase(std::unique(pids.begin(), pids.end()), pids.end());
  }
  return result;
}

std::vector<uint32_t> find_running_pids(const fs::path& appimage_path) {
  AppRecord dummy;
  dummy.id = "target";
  dummy.file_path = appimage_path.string();
  auto map = find_running_for_apps({dummy});
  auto it = map.find("target");
  return it == map.end() ? std::vector<uint32_t>{} : it->second;
}

bool quit_app(const fs::path& appimage_path, std::chrono::milliseconds grace) {
  auto initial = find_running_pids(appimage_path);
  if (initial.empty()) return false;

  std::error_code ec;
  fs::path canon = fs::canonical(appimage_path, ec);
  if (ec) canon = appimage_path;
  std::map<fs::path, std::string> by_canonical;
  by_canonical[canon] = "target";
  std::string base = canon.filename().string();
  auto build_mounts = [&]() {
    std::vector<std::pair<fs::path, std::string>> m2a;
    if (!base.empty()) {
      for (const auto& m : read_fuse_mounts()) {
        if (m.source_name == base) m2a.emplace_back(m.mount_point, "target");
      }
    }
    return m2a;
  };
  std::string env_buf;

  {
    auto mounts = build_mounts();
    auto is_bwrap_pid = [](uint32_t pid) {
      std::error_code lec;
      fs::path exe = fs::read_symlink(fs::path("/proc") / std::to_string(pid) / "exe", lec);
      if (lec) return false;
      std::string fn = to_lower_ascii(exe.filename().string());
      if (fn.ends_with(" (deleted)")) fn.resize(fn.size() - 10);
      return fn == "bwrap";
    };
    bool sent_inner = false;
    for (uint32_t pid : initial) {
      if (!is_bwrap_pid(pid) && pid_still_matches_app(pid, by_canonical, mounts, env_buf)) {
        ::kill(static_cast<pid_t>(pid), SIGTERM);
        sent_inner = true;
      }
    }
    if (!sent_inner) {
      for (uint32_t pid : initial) {
        if (pid_still_matches_app(pid, by_canonical, mounts, env_buf)) {
          ::kill(static_cast<pid_t>(pid), SIGTERM);
        }
      }
    }
  }

  auto deadline = std::chrono::steady_clock::now() + grace;
  while (std::chrono::steady_clock::now() < deadline) {
    if (find_running_pids(appimage_path).empty()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
  }

  auto survivors = find_running_pids(appimage_path);
  auto mounts = build_mounts();
  for (uint32_t pid : survivors) {
    if (pid_still_matches_app(pid, by_canonical, mounts, env_buf)) {
      ::kill(static_cast<pid_t>(pid), SIGKILL);
    }
  }

  auto kill_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < kill_deadline) {
    if (find_running_pids(appimage_path).empty()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return true;
}

} // namespace capsule
