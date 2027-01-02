#include "hyprland.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace capsule {

namespace {

std::optional<std::string> hyprland_signature() {
  const char* sig = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (!sig || *sig == '\0') return std::nullopt;
  std::string s(sig);
  if (s.find('/') != std::string::npos || s.find("..") != std::string::npos || s.size() > 128) {
    return std::nullopt;
  }
  return s;
}

std::optional<fs::path> hyprland_socket_path() {
  auto sig = hyprland_signature();
  if (!sig) return std::nullopt;
  std::error_code ec;
  if (const char* rtd = std::getenv("XDG_RUNTIME_DIR"); rtd && *rtd) {
    fs::path p = fs::path(rtd) / "hypr" / *sig / ".socket.sock";
    if (fs::exists(p, ec)) return p;
  }
  fs::path legacy = fs::path("/tmp/hypr") / *sig / ".socket.sock";
  if (fs::exists(legacy, ec)) return legacy;
  return std::nullopt;
}

std::optional<std::string> hyprland_ipc(std::string_view cmd) {
  auto sock_path = hyprland_socket_path();
  if (!sock_path) return std::nullopt;
  std::string path_str = sock_path->string();
  sockaddr_un addr{};
  if (path_str.size() >= sizeof(addr.sun_path)) return std::nullopt;

  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return std::nullopt;
  timeval tv{};
  tv.tv_sec = 0;
  tv.tv_usec = 500000;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    ::close(fd);
    return std::nullopt;
  }

  size_t off = 0;
  while (off < cmd.size()) {
    ssize_t n = ::send(fd, cmd.data() + off, cmd.size() - off, MSG_NOSIGNAL);
    if (n <= 0) {
      ::close(fd);
      return std::nullopt;
    }
    off += static_cast<size_t>(n);
  }
  ::shutdown(fd, SHUT_WR);

  std::string out;
  char buf[4096];
  ssize_t n = 0;
  while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0) {
    if (out.size() + static_cast<size_t>(n) > 2 * 1024 * 1024) break;
    out.append(buf, static_cast<size_t>(n));
  }
  ::close(fd);
  if (n < 0 && out.empty()) return std::nullopt;
  return out;
}

std::optional<std::string> capture_cmd_bounded(const std::vector<std::string>& argv) {
  if (argv.empty()) return std::nullopt;
  int pipefd[2];
  if (::pipe2(pipefd, O_CLOEXEC) != 0) return std::nullopt;

  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return std::nullopt;
  }
  if (pid == 0) {
    ::close(pipefd[0]);
    if (pipefd[1] != STDOUT_FILENO) {
      ::dup2(pipefd[1], STDOUT_FILENO);
      ::close(pipefd[1]);
    } else {
      ::fcntl(STDOUT_FILENO, F_SETFD, 0);
    }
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
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < deadline) {
    auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      deadline - std::chrono::steady_clock::now())
                      .count();
    if (rem_ms <= 0) break;
    pollfd pfd{pipefd[0], POLLIN, 0};
    int pr = ::poll(&pfd, 1, static_cast<int>(std::min<int64_t>(rem_ms, 50)));
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pr == 0) continue;
    ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (n == 0) break;
    if (out.size() + static_cast<size_t>(n) > 2 * 1024 * 1024) break;
    out.append(buf, static_cast<size_t>(n));
  }
  ::close(pipefd[0]);
  int status = 0;
  auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  pid_t w = 0;
  while (true) {
    w = ::waitpid(pid, &status, WNOHANG);
    if (w == pid) break;
    if (w < 0) {
      if (errno == EINTR) continue;
      return std::nullopt;
    }
    if (std::chrono::steady_clock::now() >= wait_deadline) {
      ::kill(pid, SIGKILL);
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
      return std::nullopt;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
  return out;
}

bool is_safe_hypr_address(std::string_view addr) {
  if (addr.empty() || addr.size() > 64) return false;
  for (char raw : addr) {
    unsigned char c = static_cast<unsigned char>(raw);
    if (!(std::isxdigit(c) || c == 'x' || c == 'X')) return false;
  }
  return true;
}

}

std::optional<double> hyprland_focused_monitor_scale() {
  if (!hyprland_signature()) return std::nullopt;
  auto out = hyprland_ipc("j/monitors");
  if (!out) {
    auto bin = which_in_path("hyprctl");
    if (!bin) return std::nullopt;
    out = capture_cmd_bounded({bin->string(), "monitors", "-j"});
  }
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
  if (!hyprland_signature()) return false;
  auto out = hyprland_ipc("j/clients");
  if (!out) {
    auto bin = which_in_path("hyprctl");
    if (!bin) return false;
    out = capture_cmd_bounded({bin->string(), "clients", "-j"});
  }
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

  if (!target_addr || !is_safe_hypr_address(*target_addr)) return false;
  if (auto resp = hyprland_ipc("dispatch focuswindow address:" + *target_addr); resp) {
    return trim_ascii(*resp) == "ok";
  }
  auto bin = which_in_path("hyprctl");
  if (!bin) return false;
  return capture_cmd_bounded({bin->string(), "dispatch", "focuswindow", "address:" + *target_addr}).has_value();
}

}
