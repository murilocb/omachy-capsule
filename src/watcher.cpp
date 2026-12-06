#include "watcher.hpp"
#include "install.hpp"
#include "json.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

namespace capsule {

std::expected<void, std::string> watch_folder(const Paths& paths, Database& db) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings = db.get_settings(paths);
  if (!settings) return std::unexpected(settings.error());
  fs::path watch_dir = settings->resolved_appimages_dir(paths);

  std::error_code ec;
  fs::create_directories(watch_dir, ec);

  int ifd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (ifd < 0) return std::unexpected("inotify_init1 failed: " + std::string(std::strerror(errno)));

  uint32_t mask = IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE;
  int wd = ::inotify_add_watch(ifd, watch_dir.c_str(), mask);
  if (wd < 0) {
    ::close(ifd);
    return std::unexpected("inotify_add_watch failed on " + watch_dir.string());
  }

  Json ready = Json::object();
  ready["event"] = "watching";
  ready["path"] = watch_dir.string();
  std::cout << ready.dump() << std::endl;

  alignas(inotify_event) char buf[8192];
  bool pending = false;
  std::chrono::steady_clock::time_point pending_since;
  constexpr auto kDebounce = std::chrono::milliseconds(750);

  while (true) {
    pollfd pfd{ifd, POLLIN, 0};
    int timeout_ms = pending ? 200 : 30000;
    int pr = ::poll(&pfd, 1, timeout_ms);
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if (pr > 0 && (pfd.revents & POLLIN)) {
      while (true) {
        ssize_t len = ::read(ifd, buf, sizeof(buf));
        if (len <= 0) break;
        ssize_t off = 0;
        while (off < len) {
          const auto* ev = reinterpret_cast<const inotify_event*>(buf + off);
          if (ev->len > 0) {
            std::string_view name(ev->name);
            if (!name.empty() && name.front() != '.' && to_lower_ascii(name).ends_with(".appimage")) {
              pending = true;
              pending_since = std::chrono::steady_clock::now();
            }
          }
          off += static_cast<ssize_t>(sizeof(inotify_event) + ev->len);
        }
      }
    }

    if (pending && (std::chrono::steady_clock::now() - pending_since) >= kDebounce) {
      pending = false;
      auto rep = sync_library(paths, db, false);
      if (rep && (!rep->added.empty() || !rep->updated.empty() || !rep->missing.empty())) {
        Json ev = rep->to_json();
        ev["event"] = "synced";
        std::cout << ev.dump() << std::endl;
      }
    }
  }

  ::inotify_rm_watch(ifd, wd);
  ::close(ifd);
  return {};
}

} // namespace capsule
