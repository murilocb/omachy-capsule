#include "hyprland.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace capsule {

namespace {

bool hyprland_active() {
  const char* sig = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
  return sig && *sig != '\0';
}

std::optional<std::string> capture_cmd(const std::vector<std::string>& argv) {
  if (argv.empty()) return std::nullopt;
  int pipefd[2];
  if (::pipe(pipefd) != 0) return std::nullopt;

  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return std::nullopt;
  }
  if (pid == 0) {
    ::close(pipefd[0]);
    ::dup2(pipefd[1], STDOUT_FILENO);
    ::close(pipefd[1]);
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    std::vector<char*> cargv;
    for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
    cargv.push_back(nullptr);
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  }

  ::close(pipefd[1]);
  std::string out;
  char buf[4096];
  ssize_t n = 0;
  while ((n = ::read(pipefd[0], buf, sizeof(buf))) > 0) {
    if (out.size() + static_cast<size_t>(n) > 2 * 1024 * 1024) break;
    out.append(buf, static_cast<size_t>(n));
  }
  ::close(pipefd[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
  return out;
}

} // namespace

std::optional<double> hyprland_focused_monitor_scale() {
  if (!hyprland_active()) return std::nullopt;
  auto bin = which_in_path("hyprctl");
  if (!bin) return std::nullopt;
  auto out = capture_cmd({bin->string(), "monitors", "-j"});
  if (!out) return std::nullopt;
  auto parsed = Json::parse(*out);
  if (!parsed || !parsed->is_array()) return std::nullopt;

  std::optional<double> fallback;
  for (const auto& mon : parsed->as_array()) {
    auto sc = mon.get_double("scale");
    if (!sc || !std::isfinite(*sc) || *sc <= 0.0) continue;
    if (!fallback) fallback = *sc;
    if (mon.get_bool("focused").value_or(false)) return *sc;
  }
  return fallback;
}

bool hyprland_focus_window(std::optional<std::string_view> wm_class,
                           const std::vector<uint32_t>& pids) {
  if (!hyprland_active()) return false;
  auto bin = which_in_path("hyprctl");
  if (!bin) return false;
  auto out = capture_cmd({bin->string(), "clients", "-j"});
  if (!out) return false;
  auto parsed = Json::parse(*out);
  if (!parsed || !parsed->is_array()) return false;

  std::optional<std::string> target_addr;
  for (const auto& c : parsed->as_array()) {
    auto cpid = c.get_int("pid");
    if (cpid && *cpid > 0 &&
        std::find(pids.begin(), pids.end(), static_cast<uint32_t>(*cpid)) != pids.end()) {
      target_addr = c.get_string("address");
      if (target_addr) break;
    }
  }

  if (!target_addr && wm_class && !trim_ascii(*wm_class).empty()) {
    std::string target_low = to_lower_ascii(trim_ascii(*wm_class));
    for (const auto& c : parsed->as_array()) {
      auto cls = c.get_string("class");
      auto icls = c.get_string("initialClass");
      if ((cls && to_lower_ascii(*cls) == target_low) ||
          (icls && to_lower_ascii(*icls) == target_low)) {
        target_addr = c.get_string("address");
        if (target_addr) break;
      }
    }
  }

  if (!target_addr || target_addr->empty()) return false;
  return capture_cmd({bin->string(), "dispatch", "focuswindow", "address:" + *target_addr}).has_value();
}

} // namespace capsule
