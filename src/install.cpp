#include "install.hpp"
#include "desktop.hpp"
#include "elf.hpp"
#include "extract.hpp"
#include "launch.hpp"
#include "procs.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <openssl/evp.h>
#include <set>
#include <sys/file.h>
#include <thread>
#include <utility>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>

extern char** environ;

namespace capsule {

namespace {

std::string percent_encode_trash_path(std::string_view path) {
  std::string out;
  out.reserve(path.size());
  for (char raw_b : path) {
    unsigned char b = static_cast<unsigned char>(raw_b);
    if (std::isalnum(b) || b == '/' || b == '-' || b == '_' || b == '.' || b == '~') {
      out.push_back(static_cast<char>(b));
    } else {
      char buf[4];
      std::snprintf(buf, sizeof(buf), "%%%02X", static_cast<unsigned>(b));
      out += buf;
    }
  }
  return out;
}

void spawn_detached_quiet(const std::vector<std::string>& argv) {
  (void)run_cmd_checked(argv, 15);
}

} // namespace

bool run_cmd_checked(const std::vector<std::string>& argv,
                     int timeout_secs,
                     const std::optional<std::pair<std::string, std::string>>& extra_env) {
  if (argv.empty()) return false;
  std::vector<char*> cargv;
  cargv.reserve(argv.size() + 1);
  for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
  cargv.push_back(nullptr);

  std::vector<std::string> env_storage;
  std::vector<char*> cenvp;
  if (extra_env) {
    std::string prefix = extra_env->first + "=";
    bool replaced = false;
    if (environ) {
      for (char** ep = environ; *ep != nullptr; ++ep) {
        std::string_view entry(*ep);
        if (entry.starts_with(prefix)) {
          if (!replaced) {
            env_storage.push_back(prefix + extra_env->second);
            replaced = true;
          }
        } else {
          env_storage.emplace_back(entry);
        }
      }
    }
    if (!replaced) env_storage.push_back(prefix + extra_env->second);
    cenvp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) cenvp.push_back(s.data());
    cenvp.push_back(nullptr);
  }

  pid_t pid = ::fork();
  if (pid < 0) return false;
  if (pid == 0) {
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    if (extra_env) {
      ::execve(cargv[0], cargv.data(), cenvp.data());
    } else {
      ::execv(cargv[0], cargv.data());
    }
    ::_exit(127);
  }
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_secs);
  int status = 0;
  while (true) {
    pid_t w = ::waitpid(pid, &status, WNOHANG);
    if (w == pid) {
      return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    if (w < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      ::kill(pid, SIGKILL);
      while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
}

AppLock::~AppLock() {
  if (gate_ >= 0) ::close(gate_);
  if (fd_ >= 0) {
    ::flock(fd_, LOCK_UN);
    ::close(fd_);
  }
}

AppLock::AppLock(AppLock&& other) noexcept : fd_(other.fd_), gate_(std::exchange(other.gate_, -1)) { other.fd_ = -1; }

AppLock& AppLock::operator=(AppLock&& other) noexcept {
  if (this != &other) {
    if (fd_ >= 0) {
      ::flock(fd_, LOCK_UN);
      ::close(fd_);
    }
    if (gate_ >= 0) ::close(gate_);
    gate_ = std::exchange(other.gate_, -1);
    fd_ = other.fd_;
    other.fd_ = -1;
  }
  return *this;
}

std::expected<AppLock, std::string> AppLock::acquire(const Paths& paths,
                                                     std::string_view app_id,
                                                     bool tighten_modes) {
  if (auto ok = paths.ensure_dirs(tighten_modes); !ok) return std::unexpected(ok.error());
  // Maintenance takes the exclusive side of the same gate as all per-app operations.
  AppLock lock;
  lock.gate_ = ::open(paths.locks_dir().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (lock.gate_ < 0)
    return std::unexpected("Capsule library is busy, retry after current operations finish");
  const int gate_op = (app_id.empty() ? LOCK_EX : LOCK_SH) | LOCK_NB;
  bool gate_ok = false;
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (::flock(lock.gate_, gate_op) == 0) { gate_ok = true; break; }
    if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) break;
    if (attempt < 4) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (!gate_ok)
    return std::unexpected("Capsule library is busy, retry after current operations finish");
  if (app_id.empty()) return lock;
  auto lp = paths.lock_path_for(app_id);
  if (!lp) return std::unexpected(lp.error());
  int fd = ::open(lp->c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return std::unexpected("failed to open lock file " + lp->string());
  if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    ::close(fd);
    return std::unexpected("another Capsule operation is already running for '" + std::string(app_id) + "'");
  }
  lock.fd_ = fd;
  return lock;
}

std::expected<AppLock, std::string> AppLock::acquire_shared_gate(const Paths& paths,
                                                                 bool tighten_modes) {
  if (auto ok = paths.ensure_dirs(tighten_modes); !ok) return std::unexpected(ok.error());
  AppLock lock;
  lock.gate_ = ::open(paths.locks_dir().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (lock.gate_ < 0)
    return std::unexpected("Capsule library is busy, retry after current operations finish");
  bool gate_ok = false;
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (::flock(lock.gate_, LOCK_SH | LOCK_NB) == 0) { gate_ok = true; break; }
    if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) break;
    if (attempt < 4) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (!gate_ok)
    return std::unexpected("Capsule library is busy, retry after current operations finish");
  return lock;
}

Json SyncReport::to_json() const {
  Json j = Json::object();
  auto to_arr = [](const std::vector<std::string>& v) {
    Json a = Json::array();
    for (const auto& s : v) a.push_back(s);
    return a;
  };
  j["added"] = to_arr(added);
  j["updated"] = to_arr(updated);
  j["missing"] = to_arr(missing);
  j["errors"] = to_arr(errors);
  return j;
}

std::expected<void, std::string> atomic_write_bytes(const fs::path& dest,
                                                    std::span<const uint8_t> data,
                                                    uint32_t mode, bool replace) {
  if (!dest.has_parent_path()) return std::unexpected("destination path has no parent");
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) return std::unexpected("failed to create parent dir: " + ec.message());

  std::string tmpl = (dest.parent_path() / ".capsule-tmp-XXXXXX").string();
  int fd = ::mkostemp(tmpl.data(), O_CLOEXEC);
  if (fd < 0) return std::unexpected("mkostemp failed: " + std::string(std::strerror(errno)));

  size_t off = 0;
  while (off < data.size()) {
    ssize_t n = ::write(fd, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      ::unlink(tmpl.c_str());
      return std::unexpected("write failed: " + std::string(std::strerror(errno)));
    }
    off += static_cast<size_t>(n);
  }
  bool flushed = ::fchmod(fd, static_cast<mode_t>(mode)) == 0 && ::fsync(fd) == 0;
  if (::close(fd) != 0 || !flushed) {
    ::unlink(tmpl.c_str());
    return std::unexpected("failed to persist " + dest.string());
  }

  if (::renameat2(AT_FDCWD, tmpl.c_str(), AT_FDCWD, dest.c_str(), replace ? 0 : RENAME_NOREPLACE) != 0) {
    ::unlink(tmpl.c_str());
    return std::unexpected("atomic rename failed into " + dest.string());
  }
  return {};
}

std::expected<void, std::string> atomic_install_file(
    const fs::path& src,
    const fs::path& dest,
    uint32_t mode,
    const std::function<std::expected<void, std::string>()>& before_replace,
    bool replace,
    std::string* out_sha256) {
  if (!dest.has_parent_path()) return std::unexpected("destination has no parent directory");
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) return std::unexpected("failed to create parent dir: " + ec.message());

  int src_fd = ::open(src.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (src_fd < 0) return std::unexpected("failed to open source " + src.string());
  struct stat src_st{};
  if (::fstat(src_fd, &src_st) != 0 || !S_ISREG(src_st.st_mode)) {
    ::close(src_fd);
    return std::unexpected("source is not a regular file: " + src.string());
  }
  (void)::posix_fadvise(src_fd, 0, 0, POSIX_FADV_SEQUENTIAL);

  std::string tmpl = (dest.parent_path() / ".capsule-inst-XXXXXX").string();
  int dst_fd = ::mkostemp(tmpl.data(), O_CLOEXEC);
  if (dst_fd < 0) {
    ::close(src_fd);
    return std::unexpected("mkostemp failed");
  }

  struct ShaGuard {
    EVP_MD_CTX* ctx = nullptr;
    ~ShaGuard() {
      if (ctx) EVP_MD_CTX_free(ctx);
    }
  } sha;
  if (out_sha256) {
    sha.ctx = EVP_MD_CTX_new();
    if (!sha.ctx || EVP_DigestInit_ex(sha.ctx, EVP_sha256(), nullptr) != 1) {
      ::close(src_fd);
      ::close(dst_fd);
      ::unlink(tmpl.c_str());
      return std::unexpected("failed to initialize SHA-256 context");
    }
  }

  std::vector<uint8_t> buf(256 * 1024);
  while (true) {
    ssize_t r = ::read(src_fd, buf.data(), buf.size());
    if (r < 0) {
      if (errno == EINTR) continue;
      ::close(src_fd);
      ::close(dst_fd);
      ::unlink(tmpl.c_str());
      return std::unexpected("read error copying " + src.string());
    }
    if (r == 0) break;
    if (sha.ctx && EVP_DigestUpdate(sha.ctx, buf.data(), static_cast<size_t>(r)) != 1) {
      ::close(src_fd);
      ::close(dst_fd);
      ::unlink(tmpl.c_str());
      return std::unexpected("failed to hash " + src.string());
    }
    size_t woff = 0;
    while (woff < static_cast<size_t>(r)) {
      ssize_t w = ::write(dst_fd, buf.data() + woff, static_cast<size_t>(r) - woff);
      if (w < 0) {
        if (errno == EINTR) continue;
        ::close(src_fd);
        ::close(dst_fd);
        ::unlink(tmpl.c_str());
        return std::unexpected("write error installing " + dest.string());
      }
      woff += static_cast<size_t>(w);
    }
  }
  ::close(src_fd);
  bool flushed = ::fchmod(dst_fd, static_cast<mode_t>(mode)) == 0 && ::fsync(dst_fd) == 0;
  if (::close(dst_fd) != 0 || !flushed) {
    ::unlink(tmpl.c_str());
    return std::unexpected("failed to persist " + dest.string());
  }

  std::string computed_sha;
  if (sha.ctx) {
    uint8_t digest[EVP_MAX_MD_SIZE];
    unsigned int dlen = 0;
    if (EVP_DigestFinal_ex(sha.ctx, digest, &dlen) != 1) {
      ::unlink(tmpl.c_str());
      return std::unexpected("failed to finalize SHA-256 for " + src.string());
    }
    computed_sha = hex_encode(std::span<const uint8_t>(digest, dlen));
  }

  if (before_replace) {
    if (auto ok = before_replace(); !ok) {
      ::unlink(tmpl.c_str());
      return std::unexpected(ok.error());
    }
  }

  if (::renameat2(AT_FDCWD, tmpl.c_str(), AT_FDCWD, dest.c_str(), replace ? 0 : RENAME_NOREPLACE) != 0) {
    ::unlink(tmpl.c_str());
    return std::unexpected("atomic rename into " + dest.string() + " failed");
  }
  if (out_sha256) *out_sha256 = std::move(computed_sha);
  return {};
}

std::expected<void, std::string> atomic_promote_file(
    const fs::path& src,
    const fs::path& dest,
    uint32_t mode,
    const std::function<std::expected<void, std::string>()>& before_replace,
    bool replace,
    std::string* out_sha256) {
  if (!dest.has_parent_path()) return std::unexpected("destination has no parent directory");
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) return std::unexpected("failed to create parent dir: " + ec.message());

  int fd = ::open(src.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return std::unexpected("failed to open source " + src.string());
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return std::unexpected("source is not a regular file: " + src.string());
  }
  struct stat dst_dir_st{};
  if (::stat(dest.parent_path().c_str(), &dst_dir_st) != 0 || st.st_dev != dst_dir_st.st_dev) {
    ::close(fd);
    return atomic_install_file(src, dest, mode, before_replace, replace, out_sha256);
  }

  std::string computed_sha;
  if (out_sha256) {
    (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx || EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
      if (ctx) EVP_MD_CTX_free(ctx);
      ::close(fd);
      return std::unexpected("failed to initialize SHA-256 context");
    }
    std::vector<uint8_t> buf(256 * 1024);
    while (true) {
      ssize_t r = ::read(fd, buf.data(), buf.size());
      if (r < 0) {
        if (errno == EINTR) continue;
        EVP_MD_CTX_free(ctx);
        ::close(fd);
        return std::unexpected("read error hashing " + src.string());
      }
      if (r == 0) break;
      if (EVP_DigestUpdate(ctx, buf.data(), static_cast<size_t>(r)) != 1) {
        EVP_MD_CTX_free(ctx);
        ::close(fd);
        return std::unexpected("failed to hash " + src.string());
      }
    }
    uint8_t digest[EVP_MAX_MD_SIZE];
    unsigned int dlen = 0;
    if (EVP_DigestFinal_ex(ctx, digest, &dlen) != 1) {
      EVP_MD_CTX_free(ctx);
      ::close(fd);
      return std::unexpected("failed to finalize SHA-256 for " + src.string());
    }
    EVP_MD_CTX_free(ctx);
    computed_sha = hex_encode(std::span<const uint8_t>(digest, dlen));
  }

  bool flushed = ::fchmod(fd, static_cast<mode_t>(mode)) == 0 && ::fsync(fd) == 0;
  if (::close(fd) != 0 || !flushed) {
    return std::unexpected("failed to persist " + src.string());
  }

  if (before_replace) {
    if (auto ok = before_replace(); !ok) return std::unexpected(ok.error());
  }

  if (::renameat2(AT_FDCWD, src.c_str(), AT_FDCWD, dest.c_str(), replace ? 0 : RENAME_NOREPLACE) != 0) {
    if (errno == EXDEV) {
      return atomic_install_file(src, dest, mode, nullptr, replace, out_sha256);
    }
    return std::unexpected("atomic rename into " + dest.string() + " failed");
  }
  if (out_sha256) *out_sha256 = std::move(computed_sha);
  return {};
}

fs::path resolve_capsule_bin(const Paths& paths) {
  fs::path preferred = paths.bin_dir / "capsule";
  std::error_code ec;
  if (fs::is_regular_file(preferred, ec)) return preferred;
  fs::path self = fs::read_symlink("/proc/self/exe", ec);
  if (!ec && !self.empty()) return self;
  return preferred;
}

bool is_appimage_filename(const fs::path& path) {
  return to_lower_ascii(path.filename().string()).ends_with(".appimage");
}

int64_t file_mtime_seconds(const fs::path& path) {
  struct stat st{};
  if (::stat(path.c_str(), &st) != 0) return 0;
  return static_cast<int64_t>(st.st_mtime);
}

void refresh_desktop_database(const fs::path& applications_dir) {
  if (auto bin = which_in_path("update-desktop-database")) {
    spawn_detached_quiet({bin->string(), applications_dir.string()});
  }
}

static bool owned_desktop(const fs::path& path, std::string_view id, bool autostart = false) {
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(path, ec)) || fs::file_size(path, ec) > 512 * 1024) return false;
  std::ifstream in(path);
  auto df = DesktopFile::parse(std::string(std::istreambuf_iterator<char>(in), {}));
  return df && df->get(autostart ? "X-Capsule-Autostart" : "X-Capsule-Managed") == "true" && df->get("X-Capsule-AppId") == id;
}

// Old libraries can contain multiple IDs for one path. Allow unregistering
// an extra ID, but never replace or delete its shared executable.
std::expected<void, std::string> check_app_destination(Database& db, const AppRecord& app,
                                                       bool check_desktop) {
  auto apps = db.list_apps(true);
  if (!apps) return std::unexpected(apps.error());
  std::error_code ec;
  auto dest = fs::weakly_canonical(app.file_path, ec);
  if (ec || dest != fs::path(app.file_path).lexically_normal())
    return std::unexpected("AppImage path changed: " + app.file_path);
  for (const auto& other : *apps) {
    if (other.id != app.id && fs::weakly_canonical(other.file_path, ec) == dest)
      return std::unexpected("AppImage already registered as " + other.id);
  }
  if (check_desktop && fs::exists(fs::symlink_status(app.desktop_path, ec)) &&
      !owned_desktop(app.desktop_path, app.id))
    return std::unexpected("desktop entry belongs to another application: " + app.desktop_path);
  return {};
}

std::expected<void, std::string> write_desktop(const fs::path& path, const DesktopFile& desktop,
                                               std::string_view app_id, bool repair) {
  std::error_code ec;
  bool owned = owned_desktop(path, app_id);
  if (!owned && fs::exists(fs::symlink_status(path, ec))) {
    if (!repair || path.filename() != "capsule-" + std::string(app_id) + ".desktop" ||
        !fs::is_regular_file(fs::symlink_status(path, ec)) ||
        !fs::copy_file(path, path.string() + ".before-repair", fs::copy_options::none, ec))
      return std::unexpected("desktop entry belongs to another application: " + path.string());
    owned = true;
  }
  auto text = desktop.render();
  auto ok = atomic_write_bytes(path, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}, 0644, owned);
  if (ok) refresh_desktop_database(path.parent_path());
  return ok;
}

struct FileStatIdentity {
  dev_t dev = 0;
  ino_t ino = 0;
  off_t size = 0;
  time_t mtime_sec = 0;
  long mtime_nsec = 0;
  bool valid = false;

  bool operator==(const FileStatIdentity& other) const = default;
};

FileStatIdentity capture_file_identity(const fs::path& p) {
  struct stat st{};
  if (::stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
  return FileStatIdentity{st.st_dev, st.st_ino, st.st_size, st.st_mtim.tv_sec, st.st_mtim.tv_nsec, true};
}

struct PreparedAppImage {
  ExtractedAppImage extracted;
  std::string sha256;
  FileStatIdentity identity;
};

std::expected<AppRecord, std::string> integrate_appimage_impl(
    const Paths& paths,
    Database& db,
    const fs::path& source_path,
    const IntegrateOptions& opts,
    PreparedAppImage* prepared) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  const Settings& settings = *settings_res;
  fs::path appimages_dir = settings.resolved_appimages_dir(paths);
  std::error_code ec;
  fs::create_directories(appimages_dir, ec);

  fs::path canon_src = fs::canonical(source_path, ec);
  if (ec) return std::unexpected("AppImage file not found: " + source_path.string());

  std::optional<ExtractedAppImage> owned_extracted;
  ExtractedAppImage* extracted = nullptr;
  if (prepared) {
    extracted = &prepared->extracted;
  } else {
    auto ex = extract_metadata(canon_src);
    if (!ex) return std::unexpected(ex.error());
    owned_extracted = std::move(*ex);
    extracted = &*owned_extracted;
  }
  if (opts.download_name && fs::path(*opts.download_name).filename() != *opts.download_name)
    return std::unexpected("invalid download name");
  fs::path logical = opts.download_name ? appimages_dir / *opts.download_name : canon_src;
  if (opts.download_name && extracted->synthetic_fallback)
    extracted->desktop = DesktopFile::synthetic(friendly_name_from_filename(logical), slugify(logical.stem().string()));
  AppImagePreview preview = extracted->to_preview(logical);

  std::string app_id = opts.id_override ? slugify(*opts.id_override) : preview.suggested_id;
  if (auto ok = validate_flat_id(app_id); !ok) return std::unexpected(ok.error());

  int side_by_side_num = 0;
  if (opts.side_by_side && !opts.id_override) {
    auto probe_existing = db.get_app(app_id);
    if (!probe_existing) return std::unexpected(probe_existing.error());
    if (*probe_existing) {
      std::string base_id = app_id;
      for (int n = 2; n <= 99; ++n) {
        std::string cand = base_id + "-" + std::to_string(n);
        auto ex = db.get_app(cand);
        if (!ex) return std::unexpected(ex.error());
        if (!*ex) {
          app_id = cand;
          side_by_side_num = n;
          break;
        }
      }
    }
  }

  auto lock = AppLock::acquire(paths, app_id);
  if (!lock) return std::unexpected(lock.error());

  if (prepared && prepared->identity.valid) {
    auto cur_id = capture_file_identity(canon_src);
    if (!cur_id.valid || !(cur_id == prepared->identity)) {
      auto ex = extract_metadata(canon_src);
      if (!ex) return std::unexpected(ex.error());
      owned_extracted = std::move(*ex);
      extracted = &*owned_extracted;
      if (opts.download_name && extracted->synthetic_fallback)
        extracted->desktop = DesktopFile::synthetic(friendly_name_from_filename(logical), slugify(logical.stem().string()));
      preview = extracted->to_preview(logical);
      prepared = nullptr;
    }
  }

  auto existing_res = db.get_app(app_id);
  if (!existing_res) return std::unexpected(existing_res.error());
  const auto& existing = *existing_res;

  std::optional<std::string> custom_name;
  std::string display_name;
  if (opts.name_override && !trim_ascii(*opts.name_override).empty()) {
    custom_name = sanitize_desktop_value(trim_ascii(*opts.name_override));
    display_name = *custom_name;
  } else if (existing && existing->custom_name && !trim_ascii(*existing->custom_name).empty()) {
    custom_name = existing->custom_name;
    display_name = *custom_name;
  } else if (side_by_side_num >= 2) {
    display_name = preview.name + " (" + std::to_string(side_by_side_num) + ")";
    custom_name = display_name;
  } else {
    display_name = preview.name;
  }
  const bool keep_hidden = existing ? existing->hidden : false;

  const bool install = opts.download_name || (!opts.in_place && settings.move_on_integrate);
  fs::path dest_dir = fs::canonical(appimages_dir, ec);
  if (ec) return std::unexpected("cannot resolve AppImages directory: " + ec.message());
  fs::path dest_path = install ? dest_dir / logical.filename() : canon_src;
  const bool publish = dest_path != canon_src;
  if (publish && opts.side_by_side && fs::exists(fs::symlink_status(dest_path, ec))) {
    std::string fname = logical.filename().string();
    std::string stem = fname;
    std::string ext;
    if (to_lower_ascii(fname).ends_with(".appimage")) {
      stem = fname.substr(0, fname.size() - 9);
      ext = fname.substr(fname.size() - 9);
    }
    for (int n = std::max(2, side_by_side_num); n <= 99; ++n) {
      fs::path cand = dest_dir / (stem + "-" + std::to_string(n) + ext);
      if (!fs::exists(fs::symlink_status(cand, ec))) {
        dest_path = cand;
        break;
      }
    }
  }
  if (publish && !opts.download_name) {
    auto registered = db.find_app_by_file_path(canon_src.string());
    if (!registered) return std::unexpected(registered.error());
    if (*registered) return std::unexpected("source already registered as " + (*registered)->id);
  }
  if (publish && fs::exists(fs::symlink_status(dest_path, ec)))
    return std::unexpected("destination already exists: " + dest_path.string());
  if (existing && (publish || fs::weakly_canonical(existing->file_path, ec) != dest_path))
    return std::unexpected("ID already belongs to another AppImage: " + app_id);
  auto desktop_path = paths.desktop_file_for(app_id);
  if (!desktop_path) return std::unexpected(desktop_path.error());
  AppRecord rec;
  rec.id = app_id;
  rec.file_path = dest_path.string();
  rec.desktop_path = desktop_path->string();
  if (auto ok = check_app_destination(db, rec); !ok) return std::unexpected(ok.error());
  std::string sha_val;
  if (prepared && !prepared->sha256.empty()) {
    sha_val = prepared->sha256;
  } else if (opts.precomputed_sha256 && !opts.precomputed_sha256->empty()) {
    sha_val = *opts.precomputed_sha256;
  }
  bool moved_by_promote = false;
  if (publish) {
    std::string* sha_out = sha_val.empty() ? &sha_val : nullptr;
    if (opts.download_name || !opts.copy_instead_of_move) {
      if (auto ok = atomic_promote_file(canon_src, dest_path, 0755, nullptr, false, sha_out); !ok)
        return std::unexpected(ok.error());
      moved_by_promote = !fs::exists(fs::symlink_status(canon_src, ec));
    } else {
      if (auto ok = atomic_install_file(canon_src, dest_path, 0755, nullptr, false, sha_out); !ok)
        return std::unexpected(ok.error());
    }
  } else {
    if (sha_val.empty()) {
      auto sha = sha256_file(canon_src);
      if (!sha) return std::unexpected(sha.error());
      sha_val = std::move(*sha);
    }
    if (auto ok = set_file_mode(dest_path, 0755); !ok) return std::unexpected(ok.error());
  }

  std::optional<fs::path> created_icon;
  bool created_desktop = false;
  auto cleanup_on_failure = [&]() {
    std::error_code cec;
    if (created_desktop && !existing) fs::remove(*desktop_path, cec);
    if (created_icon && (!existing || !existing->icon_path || *existing->icon_path != created_icon->string())) {
      fs::remove(*created_icon, cec);
    }
    if (publish) {
      if (moved_by_promote && !opts.download_name) {
        (void)::renameat2(AT_FDCWD, dest_path.c_str(), AT_FDCWD, canon_src.c_str(), RENAME_NOREPLACE);
      } else {
        fs::remove(dest_path, cec);
      }
    }
  };

  std::optional<fs::path> icon_path;
  if (extracted->icon) {
    fs::path ic = paths.icons_dir() / (app_id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
    if (auto ok = atomic_write_bytes(ic, extracted->icon->bytes, 0644); !ok) {
      cleanup_on_failure();
      return std::unexpected(ok.error());
    }
    created_icon = ic;
    icon_path = ic;
  } else if (existing && existing->icon_path && fs::is_regular_file(*existing->icon_path, ec)) {
    icon_path = fs::path(*existing->icon_path);
  }

  auto prof_res = db.get_launch_profile(app_id);
  if (!prof_res) {
    cleanup_on_failure();
    return std::unexpected(prof_res.error());
  }

  DesktopFile df = extracted->desktop;
  df.rewrite_for_capsule(resolve_capsule_bin(paths), app_id, dest_path, icon_path, display_name);
  if (!trim_ascii(prof_res->custom_wm_class).empty()) {
    df.set("StartupWMClass", sanitize_desktop_value(trim_ascii(prof_res->custom_wm_class)));
  }
  if (keep_hidden) df.set("NoDisplay", "true");
  if (!existing) {
    if (auto ok = write_desktop(*desktop_path, df, app_id); !ok) {
      cleanup_on_failure();
      return std::unexpected(ok.error());
    }
    created_desktop = true;
  }

  std::optional<std::string> symlink_path = existing ? existing->symlink_path : std::nullopt;

  uint64_t fsize = fs::file_size(dest_path, ec);
  int64_t mtime = file_mtime_seconds(dest_path);
  std::string now = now_iso();

  rec.name = display_name;
  rec.custom_name = custom_name;
  if (icon_path) rec.icon_path = icon_path->string();
  rec.version = opts.version_override
                    ? opts.version_override
                    : (preview.version ? preview.version : (existing ? existing->version : std::nullopt));
  rec.format = std::string(format_to_str(extracted->inspection.format));
  rec.arch = std::string(arch_to_str(extracted->inspection.arch));
  rec.wm_class = preview.wm_class;
  rec.comment = preview.comment;
  rec.categories = preview.categories;
  rec.symlink_path = symlink_path;
  rec.sha256 = sha_val;
  rec.size_bytes = fsize;
  rec.file_mtime = mtime;
  if (existing) {
    rec.backup_path = existing->backup_path;
    rec.backup_version = existing->backup_version;
    rec.backup_sha256 = existing->backup_sha256;
    rec.hidden = keep_hidden;
    rec.favorite = existing->favorite;
    rec.last_launched_at = existing->last_launched_at;
    rec.launch_count = existing->launch_count;
    rec.created_at = existing->created_at;
  } else {
    rec.created_at = now;
  }
  rec.updated_at = now;

  if (auto ok = db.upsert_app(rec); !ok) {
    cleanup_on_failure();
    return std::unexpected(ok.error());
  }
  if (existing) {
    if (auto ok = write_desktop(*desktop_path, df, app_id); !ok) return std::unexpected(ok.error());
  }
  if (icon_path && existing && existing->icon_path && *existing->icon_path != icon_path->string()) {
    if (auto old_c = ensure_contained(*existing->icon_path, paths.icons_dir()); old_c) {
      fs::remove(*old_c, ec);
    }
  }
  if (existing && existing->sha256 != rec.sha256) {
    if (auto ok = db.clear_available_update(app_id); !ok) return std::unexpected(ok.error());
  }
  if (existing && existing->desktop_path != rec.desktop_path && owned_desktop(existing->desktop_path, app_id))
    fs::remove(existing->desktop_path, ec);
  if (publish && !opts.copy_instead_of_move && !opts.download_name && !moved_by_promote) fs::remove(canon_src, ec);
  if (!existing) {
    LaunchProfile lp;
    lp.app_id = app_id;
    (void)db.upsert_launch_profile(lp);
  }

  auto cur_src = db.get_update_source(app_id);
  if (opts.source) {
    auto source = *opts.source;
    source.app_id = app_id;
    if (auto ok = db.upsert_update_source(source); !ok) return std::unexpected(ok.error());
  } else if (!existing && cur_src && !cur_src->has_value()) {
    if (extracted->suggested_source) {
      UpdateSource src;
      src.app_id = app_id;
      src.kind = extracted->suggested_source->kind;
      src.repo = extracted->suggested_source->repo;
      src.url = extracted->suggested_source->url;
      src.filename_glob = extracted->suggested_source->filename_glob;
      src.tag_prefix = extracted->suggested_source->tag_prefix;
      src.allow_prereleases = extracted->suggested_source->allow_prereleases;
      (void)db.upsert_update_source(src);
    }
  }

  return rec;
}

std::expected<AppRecord, std::string> integrate_appimage(const Paths& paths,
                                                         Database& db,
                                                         const fs::path& source_path,
                                                         const IntegrateOptions& opts) {
  return integrate_appimage_impl(paths, db, source_path, opts, nullptr);
}

std::expected<AppRecord, std::string> rollback_app(const Paths& paths,
                                                   Database& db,
                                                   std::string_view target) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  if (auto ok = check_app_destination(db, app); !ok) return std::unexpected(ok.error());
  if (!app.backup_path) return std::unexpected("no rollback backup available for '" + app.name + "'");
  auto backup_path = ensure_contained(*app.backup_path, paths.backups_dir());
  if (!backup_path) return std::unexpected(backup_path.error());
  std::error_code ec;
  if (!fs::is_regular_file(*backup_path, ec)) return std::unexpected("backup file missing");

  auto backup_sha = sha256_file(*backup_path);
  if (!backup_sha) return std::unexpected(backup_sha.error());
  if (app.backup_sha256 && *backup_sha != *app.backup_sha256) {
    return std::unexpected("backup integrity check failed (SHA-256 mismatch)");
  }

  fs::path dest_path(app.file_path);
  if (auto ok = atomic_install_file(*backup_path, dest_path, 0755, [&]() -> std::expected<void, std::string> {
        quit_app(dest_path, std::chrono::seconds(5));
        return {};
      });
      !ok) {
    return std::unexpected(ok.error());
  }

  app.version = app.backup_version;
  app.sha256 = *backup_sha;
  app.size_bytes = fs::file_size(dest_path, ec);
  app.file_mtime = file_mtime_seconds(dest_path);
  app.backup_path.reset();
  app.backup_version.reset();
  app.backup_sha256.reset();
  app.updated_at = now_iso();

  std::string desktop_error;
  std::optional<std::string> old_icon_path = app.icon_path;
  std::optional<fs::path> new_icon_written;
  std::optional<DesktopFile> pending_desktop;
  auto prof_res = db.get_launch_profile(app.id);
  if (auto extracted = extract_metadata(dest_path); extracted) {
    std::optional<fs::path> ic;
    if (extracted->icon) {
      fs::path ip = paths.icons_dir() / (app.id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
      if (atomic_write_bytes(ip, extracted->icon->bytes, 0644)) {
        new_icon_written = ip;
        app.icon_path = ip.string();
        ic = ip;
      }
    } else if (app.icon_path) {
      ic = fs::path(*app.icon_path);
    }
    DesktopFile df = extracted->desktop;
    df.rewrite_for_capsule(resolve_capsule_bin(paths), app.id, dest_path, ic, app.name);
    if (prof_res && !trim_ascii(prof_res->custom_wm_class).empty()) {
      df.set("StartupWMClass", sanitize_desktop_value(trim_ascii(prof_res->custom_wm_class)));
    }
    if (app.hidden) df.set("NoDisplay", "true");
    pending_desktop = std::move(df);
  }

  if (auto ok = db.upsert_app(app); !ok) {
    if (new_icon_written && (!old_icon_path || *old_icon_path != new_icon_written->string())) {
      fs::remove(*new_icon_written, ec);
    }
    return std::unexpected(ok.error());
  }
  if (old_icon_path && app.icon_path && *old_icon_path != *app.icon_path) {
    if (auto old_c = ensure_contained(*old_icon_path, paths.icons_dir()); old_c) {
      fs::remove(*old_c, ec);
    }
  }
  if (pending_desktop) {
    if (auto ok = write_desktop(app.desktop_path, *pending_desktop, app.id); !ok) desktop_error = ok.error();
  }
  if (prof_res && prof_res->autostart) {
    (void)set_app_autostart(paths, app, true, prof_res->autostart_delay);
  }
  if (auto ok = db.clear_available_update(app.id); !ok) return std::unexpected(ok.error());
  fs::remove(*backup_path, ec);
  if (!desktop_error.empty()) return std::unexpected("rolled back, but desktop update failed: " + desktop_error);
  return app;
}

std::expected<fs::path, std::string> move_to_freedesktop_trash(const Paths& paths,
                                                               const fs::path& target) {
  std::error_code ec;
  if (fs::is_symlink(fs::symlink_status(target, ec))) return std::unexpected("refusing to trash symlink target");
  fs::path canon = fs::canonical(target, ec);
  if (ec) return std::unexpected("failed to canonicalize " + target.string());

  fs::path trash_files = paths.trash_dir / "files";
  fs::path trash_info = paths.trash_dir / "info";
  fs::create_directories(trash_files, ec);
  fs::create_directories(trash_info, ec);

  std::string base = canon.filename().string();
  if (base.empty()) base = "app.AppImage";
  std::string cand = base;
  uint32_t counter = 1;
  while (fs::exists(fs::symlink_status(trash_files / cand, ec)) ||
         fs::exists(fs::symlink_status(trash_info / (cand + ".trashinfo"), ec))) {
    cand = base + "." + std::to_string(counter++);
  }

  fs::path info_path = trash_info / (cand + ".trashinfo");
  fs::path dest_file = trash_files / cand;

  std::time_t now = std::time(nullptr);
  std::tm loc{};
  localtime_r(&now, &loc);
  char dt[32];
  std::strftime(dt, sizeof(dt), "%Y-%m-%dT%H:%M:%S", &loc);

  std::string info = "[Trash Info]\nPath=" + percent_encode_trash_path(canon.string()) +
                     "\nDeletionDate=" + dt + "\n";
  if (auto ok = atomic_write_bytes(
          info_path,
          std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(info.data()), info.size()),
          0600, false);
      !ok) {
    return std::unexpected(ok.error());
  }

  if (::renameat2(AT_FDCWD, canon.c_str(), AT_FDCWD, dest_file.c_str(), RENAME_NOREPLACE) != 0) {
    const int rename_err = errno;
    if (rename_err == EXDEV && fs::is_regular_file(canon, ec)) {
      if (auto ok = atomic_install_file(canon, dest_file, 0600, nullptr, false); !ok) {
        fs::remove(info_path, ec);
        return std::unexpected(ok.error());
      }
      if (!fs::remove(canon, ec)) {
        fs::remove(dest_file, ec);
        fs::remove(info_path, ec);
        return std::unexpected("could not remove original: " + canon.string());
      }
    } else if (rename_err == EXDEV && fs::is_directory(canon, ec)) {
      std::string stage_tmpl = (trash_files / ".capsule-trash-XXXXXX").string();
      char* stage_raw = ::mkdtemp(stage_tmpl.data());
      if (!stage_raw) {
        fs::remove(info_path, ec);
        return std::unexpected("cannot stage directory for trash: " + canon.string());
      }
      fs::path stage_dir(stage_raw);
      fs::copy(canon, stage_dir, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
      if (ec || ::renameat2(AT_FDCWD, stage_dir.c_str(), AT_FDCWD, dest_file.c_str(), RENAME_NOREPLACE) != 0) {
        fs::remove_all(stage_dir, ec);
        fs::remove(info_path, ec);
        return std::unexpected("cannot copy directory to trash: " + canon.string());
      }
      fs::remove_all(canon, ec);
      if (ec) {
        return std::unexpected("copied directory to trash, but could not fully remove original: " + canon.string());
      }
    } else {
      fs::remove(info_path, ec);
      return std::unexpected("cannot move to trash: " + canon.string());
    }
  }
  return dest_file;
}

std::expected<AppRecord, std::string> remove_app(const Paths& paths,
                                                 Database& db,
                                                 std::string_view target,
                                                 bool delete_file,
                                                 bool trash_file,
                                                 bool clean_data, const std::vector<std::string>& selected_dirs) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  fs::path file_path(app.file_path);
  if (delete_file || trash_file) {
    if (auto ok = check_app_destination(db, app, false); !ok) return std::unexpected(ok.error());
  }

  std::error_code ec;
  std::vector<AppDataDir> dirs;
  if (clean_data || !selected_dirs.empty()) {
    dirs = discover_app_data_dirs(paths, app);
    for (const auto& selected : selected_dirs) {
      if (std::none_of(dirs.begin(), dirs.end(), [&](const auto& d) { return d.path == selected; }))
        return std::unexpected("data directory changed, review selection: " + selected);
    }
  }
  if (delete_file || trash_file || clean_data || !selected_dirs.empty())
    quit_app(file_path, std::chrono::seconds(5));
  for (const auto& d : dirs) {
    if (!clean_data && std::find(selected_dirs.begin(), selected_dirs.end(), d.path) == selected_dirs.end()) continue;
    if (auto moved = move_to_freedesktop_trash(paths, d.path); !moved)
      return std::unexpected("cleanup incomplete for " + d.path + ": " + moved.error());
  }
  if (fs::is_regular_file(file_path, ec)) {
    if (delete_file) {
      fs::remove(file_path, ec);
      if (ec) return std::unexpected("failed to delete " + file_path.string());
    } else if (trash_file) {
      if (auto t = move_to_freedesktop_trash(paths, file_path); !t) return std::unexpected(t.error());
    }
  }

  if (auto ok = db.delete_app(app.id); !ok) return std::unexpected(ok.error());

  if (fs::path(app.desktop_path).parent_path() == paths.applications_dir && owned_desktop(app.desktop_path, app.id))
    fs::remove(app.desktop_path, ec);
  if (app.icon_path) {
    if (auto c = ensure_contained(*app.icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
  }
  if (app.backup_path) {
    if (auto c = ensure_contained(*app.backup_path, paths.backups_dir()); c) fs::remove(*c, ec);
  }
  if (auto as_path = paths.autostart_file_for(app.id); as_path && owned_desktop(*as_path, app.id, true))
    fs::remove(*as_path, ec);
  if (app.symlink_path) {
    fs::path sp(*app.symlink_path);
    if (sp.parent_path() == paths.bin_dir && fs::is_symlink(fs::symlink_status(sp, ec))) {
      if (fs::read_symlink(sp, ec) == file_path) fs::remove(sp, ec);
    }
  }

  refresh_desktop_database(paths.applications_dir);
  return app;
}

std::expected<SyncReport, std::string> sync_library(const Paths& paths, Database& db) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  fs::path appimages_dir = settings_res->resolved_appimages_dir(paths);

  SyncReport report;
  std::error_code ec;

  struct SyncWork {
    fs::path path;
    std::optional<std::string> id_override;
    bool is_update = false;
    std::optional<PreparedAppImage> prepared;
    std::optional<std::string> err;
  };
  std::vector<SyncWork> work;

  auto existing_apps = db.list_apps(true);
  if (!existing_apps) return std::unexpected(existing_apps.error());
  std::unordered_set<std::string> known_file_paths;
  known_file_paths.reserve(existing_apps->size() * 2 + 8);
  for (auto& app : *existing_apps) {
    known_file_paths.insert(app.file_path);
    fs::path p(app.file_path);
    if (!fs::is_regular_file(p, ec)) {
      report.missing.push_back(app.id);
      continue;
    }
    if (fs::path cp = fs::canonical(p, ec); !ec) known_file_paths.insert(cp.string());
    uint64_t sz = fs::file_size(p, ec);
    int64_t mtime = file_mtime_seconds(p);
    bool size_changed = !ec && sz != app.size_bytes;
    bool mtime_changed = (app.file_mtime > 0 && mtime > 0 && mtime != app.file_mtime);
    if (!size_changed && !mtime_changed) {
      if (app.file_mtime == 0 && mtime > 0) (void)db.set_file_mtime(app.id, mtime);
      continue;
    }
    work.push_back(SyncWork{.path = p, .id_override = app.id, .is_update = true});
  }

  if (fs::is_directory(appimages_dir, ec)) {
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(appimages_dir, ec)) {
      if (entry.is_regular_file(ec) && is_appimage_filename(entry.path())) {
        files.push_back(entry.path());
      }
    }
    std::sort(files.begin(), files.end());

    for (const auto& path : files) {
      fs::path canon = fs::canonical(path, ec);
      if (ec) canon = path;
      if (known_file_paths.contains(canon.string())) continue;
      work.push_back(SyncWork{.path = canon, .id_override = std::nullopt, .is_update = false});
    }
  }

  auto prepare_one = [](SyncWork& w) {
    auto id_before = capture_file_identity(w.path);
    if (!id_before.valid) {
      w.err = "file disappeared before sync: " + w.path.string();
      return;
    }
    if (!w.is_update) {
      auto insp = inspect_appimage(w.path);
      if (!insp || !format_is_valid(insp->format)) {
        w.err = "invalid or incomplete AppImage: " + w.path.string();
        return;
      }
    }
    auto ex = extract_metadata(w.path);
    if (!ex) {
      w.err = (w.is_update ? ("failed to refresh " + *w.id_override + ": ") : ("failed to integrate " + w.path.string() + ": ")) + ex.error();
      return;
    }
    auto sha = sha256_file(w.path);
    if (!sha) {
      w.err = (w.is_update ? ("failed to refresh " + *w.id_override + ": ") : ("failed to integrate " + w.path.string() + ": ")) + sha.error();
      return;
    }
    auto id_after = capture_file_identity(w.path);
    if (!id_after.valid || !(id_before == id_after)) {
      return;
    }
    w.prepared = PreparedAppImage{.extracted = std::move(*ex), .sha256 = std::move(*sha), .identity = id_after};
  };

  if (work.size() >= 2) {
    size_t nthreads = std::min<size_t>({work.size(), 4u, std::max<size_t>(2u, std::thread::hardware_concurrency())});
    std::atomic<size_t> next_idx{0};
    std::vector<std::jthread> pool;
    pool.reserve(nthreads);
    for (size_t t = 0; t < nthreads; ++t) {
      pool.emplace_back([&]() {
        while (true) {
          size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
          if (idx >= work.size()) break;
          prepare_one(work[idx]);
        }
      });
    }
  } else {
    for (auto& w : work) prepare_one(w);
  }

  for (auto& w : work) {
    if (w.err) {
      report.errors.push_back(std::move(*w.err));
      continue;
    }
    IntegrateOptions iopts;
    iopts.in_place = true;
    iopts.id_override = w.id_override;
    auto rec = integrate_appimage_impl(paths, db, w.path, iopts, w.prepared ? &*w.prepared : nullptr);
    if (rec) {
      if (w.is_update) report.updated.push_back(rec->id);
      else report.added.push_back(rec->id);
    } else {
      report.errors.push_back((w.is_update ? ("failed to refresh " + *w.id_override + ": ") : ("failed to integrate " + w.path.string() + ": ")) + rec.error());
    }
  }

  return report;
}

Json BackupCleanupReport::to_json() const {
  Json j = Json::object();
  j["removed_count"] = static_cast<uint64_t>(removed_count);
  j["freed_bytes"] = freed_bytes;
  return j;
}

std::expected<void, std::string> set_app_autostart(const Paths& paths,
                                                   const AppRecord& app,
                                                   bool enabled,
                                                   uint32_t delay_secs) {
  auto as_path = paths.autostart_file_for(app.id);
  if (!as_path) return std::unexpected(as_path.error());
  std::error_code ec;
  bool owned = owned_desktop(*as_path, app.id, true);
  if (!enabled) {
    if (owned && !fs::remove(*as_path, ec) && ec) return std::unexpected(ec.message());
    return {};
  }
  if (!owned && fs::exists(fs::symlink_status(*as_path, ec)))
    return std::unexpected("autostart entry already exists: " + as_path->string());

  fs::create_directories(paths.autostart_dir, ec);
  fs::path bin = resolve_capsule_bin(paths);
  uint32_t clamped_delay = std::min<uint32_t>(delay_secs, 300u);
  std::string exec_line = quote_exec_arg(bin.string()) + " launch ";
  if (clamped_delay > 0) exec_line += "--delay " + std::to_string(clamped_delay) + " ";
  exec_line += quote_exec_arg(app.id);
  std::string content =
      "[Desktop Entry]\n"
      "Type=Application\n"
      "Name=" + sanitize_desktop_value(app.name) + "\n"
      "Exec=" + exec_line + "\n"
      "TryExec=" + sanitize_desktop_value(app.file_path) + "\n"
      "Icon=" + sanitize_desktop_value(app.icon_path.value_or("application-x-executable")) + "\n"
      "Terminal=false\n"
      "X-GNOME-Autostart-enabled=true\n" +
      (clamped_delay > 0 ? ("X-GNOME-Autostart-Delay=" + std::to_string(clamped_delay) + "\n") : "") +
      "X-Capsule-Autostart=true\n"
      "X-Capsule-AppId=" + sanitize_desktop_value(app.id) + "\n";

  return atomic_write_bytes(
      *as_path,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(content.data()), content.size()),
      0644, owned);
}

std::expected<AppRecord, std::string> set_app_custom_icon(const Paths& paths,
                                                          Database& db,
                                                          std::string_view target,
                                                          const fs::path& image_path) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  std::ifstream in(image_path, std::ios::binary);
  if (!in) return std::unexpected("failed to open icon file: " + image_path.string());
  std::vector<uint8_t> raw;
  std::vector<uint8_t> chunk(32 * 1024);
  while (in) {
    in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    std::streamsize n = in.gcount();
    if (n <= 0) break;
    if (raw.size() + static_cast<size_t>(n) > kMaxPngBytes) {
      return std::unexpected("icon file exceeds 8 MiB limit");
    }
    raw.insert(raw.end(), chunk.begin(), chunk.begin() + n);
  }

  auto sanitized = sanitize_icon(raw);
  if (!sanitized) return std::unexpected(sanitized.error());

  fs::path new_icon = paths.icons_dir() / (app.id + "." + std::string(icon_kind_ext(sanitized->kind)));
  if (auto ok = atomic_write_bytes(new_icon, sanitized->bytes, 0644); !ok) {
    return std::unexpected(ok.error());
  }

  std::error_code ec;
  std::optional<std::string> old_icon_path = app.icon_path;
  app.icon_path = new_icon.string();
  app.updated_at = now_iso();
  if (auto ok = db.upsert_app(app); !ok) {
    if (!old_icon_path || *old_icon_path != new_icon.string()) fs::remove(new_icon, ec);
    return std::unexpected(ok.error());
  }
  if (old_icon_path && *old_icon_path != new_icon.string()) {
    if (auto c = ensure_contained(*old_icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
  }

  // Refresh Icon= line in .desktop cleanly
  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        df->set("Icon", new_icon.string());
        if (auto ok = write_desktop(app.desktop_path, *df, app.id); !ok)
          return std::unexpected(ok.error());
      }
    }
  }
  if (auto prof = db.get_launch_profile(app.id); prof && prof->autostart) {
    (void)set_app_autostart(paths, app, true, prof->autostart_delay);
  }

  return app;
}

std::expected<AppRecord, std::string> reset_app_icon(const Paths& paths,
                                                     Database& db,
                                                     std::string_view target) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  auto extracted = extract_metadata(fs::path(app.file_path));
  if (!extracted) return std::unexpected(extracted.error());
  if (!extracted->icon) {
    return std::unexpected("no embedded icon found inside " + app.name);
  }

  fs::path new_icon = paths.icons_dir() / (app.id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
  if (auto ok = atomic_write_bytes(new_icon, extracted->icon->bytes, 0644); !ok) {
    return std::unexpected(ok.error());
  }

  std::error_code ec;
  std::optional<std::string> old_icon_path = app.icon_path;
  app.icon_path = new_icon.string();
  app.updated_at = now_iso();
  if (auto ok = db.upsert_app(app); !ok) {
    if (!old_icon_path || *old_icon_path != new_icon.string()) fs::remove(new_icon, ec);
    return std::unexpected(ok.error());
  }
  if (old_icon_path && *old_icon_path != new_icon.string()) {
    if (auto c = ensure_contained(*old_icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
  }

  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        df->set("Icon", new_icon.string());
        if (auto ok = write_desktop(app.desktop_path, *df, app.id); !ok)
          return std::unexpected(ok.error());
      }
    }
  }
  if (auto prof = db.get_launch_profile(app.id); prof && prof->autostart) {
    (void)set_app_autostart(paths, app, true, prof->autostart_delay);
  }
  return app;
}

std::expected<AppRecord, std::string> rename_app(const Paths& paths,
                                                 Database& db,
                                                 std::string_view target,
                                                 std::optional<std::string_view> new_name) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  std::string trimmed = new_name ? sanitize_desktop_value(trim_ascii(*new_name)) : "";
  if (trimmed.empty()) {
    app.custom_name.reset();
    if (auto extracted = extract_metadata(fs::path(app.file_path)); extracted) {
      app.name = extracted->to_preview(fs::path(app.file_path)).name;
    } else {
      app.name = friendly_name_from_filename(fs::path(app.file_path));
    }
  } else {
    app.custom_name = trimmed;
    app.name = trimmed;
  }
  app.updated_at = now_iso();
  if (auto ok = db.upsert_app(app); !ok) return std::unexpected(ok.error());

  std::error_code ec;
  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        df->set("Name", app.name);
        if (auto ok = write_desktop(app.desktop_path, *df, app.id); !ok)
          return std::unexpected(ok.error());
      }
    }
  }
  if (auto prof = db.get_launch_profile(app.id); prof && prof->autostart) {
    (void)set_app_autostart(paths, app, true, prof->autostart_delay);
  }
  return app;
}

std::expected<AppRecord, std::string> set_app_hidden(const Paths& paths,
                                                     Database& db,
                                                     std::string_view target,
                                                     bool hidden) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  app.hidden = hidden;
  app.updated_at = now_iso();
  if (auto ok = db.upsert_app(app); !ok) return std::unexpected(ok.error());

  std::error_code ec;
  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        if (hidden) df->set("NoDisplay", "true");
        else df->remove_key("NoDisplay");
        if (auto ok = write_desktop(app.desktop_path, *df, app.id); !ok)
          return std::unexpected(ok.error());
      }
    }
  }
  return app;
}

std::expected<BackupCleanupReport, std::string> cleanup_backups(const Paths& paths, Database& db) {
  auto lock = AppLock::acquire(paths, {});
  if (!lock) return std::unexpected(lock.error());
  BackupCleanupReport rep;
  std::error_code ec;

  if (fs::is_directory(paths.backups_dir(), ec)) {
    std::vector<fs::path> candidates;
    for (const auto& entry : fs::directory_iterator(paths.backups_dir(), ec)) {
      if (!fs::is_regular_file(entry.symlink_status(ec))) continue;
      auto contained = ensure_contained(entry.path(), paths.backups_dir());
      if (!contained || !fs::is_regular_file(*contained, ec)) continue;
      candidates.push_back(std::move(*contained));
    }
    for (const auto& file : candidates) {
      ec.clear();
      uint64_t sz = fs::file_size(file, ec);
      if (ec || !fs::remove(file, ec)) return std::unexpected("cannot clear backup: " + file.string());
      ++rep.removed_count;
      rep.freed_bytes += sz;
    }
  }

  auto apps = db.list_apps(true);
  if (!apps) return std::unexpected(apps.error());
  for (const auto& a : *apps) {
    ec.clear();
    if (a.backup_path && !fs::exists(*a.backup_path, ec) && !ec) {
      if (auto ok = db.clear_backup_metadata(a.id); !ok) return std::unexpected(ok.error());
    }
  }
  return rep;
}

StorageStats compute_backup_stats(const Paths& paths) {
  StorageStats st;
  std::error_code ec;
  if (fs::is_directory(paths.backups_dir(), ec)) {
    for (const auto& entry : fs::directory_iterator(paths.backups_dir(), ec)) {
      if (entry.is_regular_file(ec)) {
        uint64_t sz = fs::file_size(entry.path(), ec);
        if (!ec) {
          ++st.backups_count;
          st.backups_total_bytes += sz;
        }
      }
    }
  }
  return st;
}

StorageStats compute_storage_stats(const Paths& paths, const std::vector<AppRecord>& apps) {
  StorageStats st = compute_backup_stats(paths);
  std::error_code ec;
  for (const auto& a : apps) {
    uint64_t sz = fs::file_size(a.file_path, ec);
    st.apps_total_bytes += ec ? a.size_bytes : sz;
  }
  return st;
}

Json DoctorReport::to_json() const {
  Json j = Json::object();
  Json arr = Json::array();
  for (const auto& is : issues) {
    Json o = Json::object();
    o["app_id"] = is.app_id;
    o["kind"] = is.kind;
    o["message"] = is.message;
    o["fixed"] = is.fixed;
    arr.push_back(std::move(o));
  }
  j["issues"] = std::move(arr);
  j["issues_count"] = static_cast<uint64_t>(issues.size());
  j["fixed_count"] = static_cast<uint64_t>(fixed_count);
  j["unfixable_count"] = static_cast<uint64_t>(unfixable_count);
  return j;
}

namespace {

uint64_t dir_size_bytes(const fs::path& dir) {
  uint64_t total = 0;
  size_t entries_seen = 0;
  constexpr size_t kMaxEntries = 50000;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(
           dir, fs::directory_options::skip_permission_denied, ec)) {
    if (++entries_seen > kMaxEntries) break;
    if ((entries_seen & 511u) == 0 && std::chrono::steady_clock::now() >= deadline) break;
    if (entry.is_regular_file(ec)) {
      uint64_t sz = entry.file_size(ec);
      if (!ec) total += sz;
    }
  }
  return total;
}

bool is_protected_dir_name(std::string_view low) {
  if (low.size() < 4) return true;
  static constexpr std::string_view kDeny[] = {
      "app", "apps", "autostart", "bin", "cache", "capsule", "config", "data",
      "desktop", "etc", "fontconfig", "git", "glib", "gnome", "gtk", "hypr",
      "kde", "local", "mesa", "mesa_shader_cache", "nvidia", "omarchy",
      "pipewire", "pulse", "qt5ct", "qt6ct", "share", "state", "systemd",
      "tmp", "trash", "xdg",
  };
  for (auto d : kDeny) {
    if (low == d) return true;
  }
  return false;
}

} // namespace

std::vector<AppDataDir> discover_app_data_dirs(const Paths& paths, const AppRecord& app) {
  std::vector<AppDataDir> out;
  std::error_code ec;

  // 1. Bubblewrap sandbox dir managed directly by Capsule
  fs::path sandbox_dir = paths.state_dir / "sandboxes" / app.id;
  if (fs::is_directory(fs::symlink_status(sandbox_dir, ec)) && ensure_contained(sandbox_dir, paths.state_dir / "sandboxes")) {
    out.push_back(AppDataDir{
        .path = sandbox_dir.string(),
        .kind = "sandbox",
        .size_bytes = dir_size_bytes(sandbox_dir),
    });
  }

  for (std::string_view suffix : {".home", ".config"}) {
    fs::path pdir(app.file_path + std::string(suffix));
    if (fs::is_directory(fs::symlink_status(pdir, ec))) {
      out.push_back(AppDataDir{
          .path = pdir.string(),
          .kind = "portable",
          .size_bytes = dir_size_bytes(pdir),
      });
    }
  }

  // 2. XDG config & cache directories matching app.id or StartupWMClass safely
  std::vector<std::string> names;
  names.push_back(app.id);
  if (app.wm_class && !trim_ascii(*app.wm_class).empty()) {
    std::string wm = trim_ascii(*app.wm_class);
    if (validate_flat_id(wm)) names.push_back(wm);
  }

  fs::path xdg_config = paths.config_dir.parent_path();
  fs::path xdg_cache = paths.cache_dir.empty() ? (paths.home_dir / ".cache") : paths.cache_dir.parent_path();
  std::vector<fs::path> seen;

  std::vector<fs::path> protected_exact;
  for (const auto& pp : {paths.config_dir, paths.cache_dir, paths.autostart_dir}) {
    if (!pp.empty()) {
      std::error_code pec;
      fs::path pc = fs::weakly_canonical(pp, pec);
      protected_exact.push_back(pec ? pp : std::move(pc));
    }
  }

  auto check_root = [&](const fs::path& root, std::string_view kind) {
    if (!fs::is_directory(root, ec)) return;
    for (const auto& n : names) {
      std::string low = to_lower_ascii(n);
      if (is_protected_dir_name(low)) continue;
      for (const auto& cand_name : {n, low}) {
        fs::path cand = root / cand_name;
        if (!fs::is_directory(fs::symlink_status(cand, ec))) continue;
        auto contained = ensure_contained(cand, root);
        if (!contained) continue;
        if (std::find(protected_exact.begin(), protected_exact.end(), *contained) != protected_exact.end()) continue;
        if (std::find(seen.begin(), seen.end(), *contained) != seen.end()) continue;
        seen.push_back(*contained);
        out.push_back(AppDataDir{
            .path = contained->string(),
            .kind = std::string(kind),
            .size_bytes = dir_size_bytes(*contained),
        });
      }
    }
  };

  check_root(xdg_config, "config");
  check_root(xdg_cache, "cache");
  return out;
}

std::expected<DoctorReport, std::string> run_doctor(const Paths& paths,
                                                    Database& db,
                                                    bool fix,
                                                    bool refresh_icons) {
  bool state_dir_was_broad = false;
  {
    struct stat st{};
    if (::lstat(paths.state_dir.c_str(), &st) == 0 && (st.st_mode & 0077) != 0) {
      state_dir_was_broad = true;
    }
  }
  if (auto ok = paths.ensure_dirs(fix); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  const Settings& settings = *settings_res;

  auto gate = AppLock::acquire(paths, {}, fix);
  if (!gate) return std::unexpected(gate.error());
  auto apps_res = db.list_apps(true);
  if (!apps_res) return std::unexpected(apps_res.error());
  auto all_profiles_res = db.get_all_launch_profiles();
  if (!all_profiles_res) return std::unexpected(all_profiles_res.error());
  const auto& all_profiles = *all_profiles_res;
  auto profile_for = [&](const std::string& id) -> LaunchProfile {
    if (auto it = all_profiles.find(id); it != all_profiles.end()) return it->second;
    return LaunchProfile{.app_id = id};
  };

  DoctorReport rep;
  std::error_code ec;
  std::vector<fs::path> referenced_icons;
  std::vector<fs::path> referenced_backups;

  std::map<fs::path, std::string> owners;
  for (const auto& app : *apps_res) {
    if (app.icon_path) referenced_icons.push_back(fs::weakly_canonical(*app.icon_path, ec));
    if (app.backup_path) referenced_backups.push_back(fs::weakly_canonical(*app.backup_path, ec));
    auto canonical = fs::weakly_canonical(app.file_path, ec);
    if (!ec && !owners.emplace(canonical, app.id).second) {
      rep.issues.push_back({app.id, "duplicate_path", "AppImage also registered as " + owners[canonical], false});
      ++rep.unfixable_count;
    }
  }
  for (auto& app : *apps_res) {
    fs::path file_path(app.file_path);
    if (!fs::is_regular_file(file_path, ec)) {
      rep.issues.push_back({app.id, "missing_file", "AppImage binary missing: " + app.file_path, false});
      ++rep.unfixable_count;
      continue;
    }

    auto prof = profile_for(app.id);

    // Check icon integrity, or upgrade missing/low-res icons when refresh_icons is requested
    bool icon_broken = app.icon_path.has_value() && !fs::is_regular_file(*app.icon_path, ec);
    bool icon_absent = !app.icon_path.has_value();
    bool icon_needs_upgrade = false;
    uint64_t cur_icon_score = 0;
    if (!icon_broken && !icon_absent && refresh_icons && to_lower_ascii(*app.icon_path).ends_with(".png")) {
      std::ifstream ic_in(*app.icon_path, std::ios::binary);
      if (ic_in) {
        std::vector<uint8_t> hdr(24);
        ic_in.read(reinterpret_cast<char*>(hdr.data()), 24);
        if (ic_in.gcount() == 24) {
          auto [w, h] = png_dimensions(hdr);
          cur_icon_score = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
          if (cur_icon_score < 64ULL * 64ULL) icon_needs_upgrade = true;
        }
      }
    }

    if (icon_broken || (refresh_icons && (icon_absent || icon_needs_upgrade))) {
      bool fixed_icon = false;
      if (fix) {
        if (auto extracted = extract_metadata(file_path); extracted && extracted->icon) {
          uint64_t new_score = icon_quality_score(*extracted->icon);
          if (icon_broken || icon_absent || new_score > cur_icon_score) {
            fs::path new_ic = paths.icons_dir() /
                              (app.id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
            if (atomic_write_bytes(new_ic, extracted->icon->bytes, 0644)) {
              std::optional<std::string> old_icon_path = app.icon_path;
              app.icon_path = new_ic.string();
              app.updated_at = now_iso();
              if (db.upsert_app(app)) {
                if (old_icon_path && *old_icon_path != new_ic.string()) {
                  if (auto c = ensure_contained(*old_icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
                }
                if (owned_desktop(app.desktop_path, app.id)) {
                  std::ifstream din(app.desktop_path);
                  if (din) {
                    std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
                    if (auto df = DesktopFile::parse(dtxt); df && df->get("Icon").value_or("") != *app.icon_path) {
                      df->set("Icon", *app.icon_path);
                      if (auto ok = write_desktop(app.desktop_path, *df, app.id); !ok)
                        return std::unexpected(ok.error());
                    }
                  }
                }
                fixed_icon = true;
              } else {
                app.icon_path = old_icon_path;
                if (!old_icon_path || *old_icon_path != new_ic.string()) fs::remove(new_ic, ec);
              }
            }
          }
        }
      }
      if (icon_broken || icon_needs_upgrade || fixed_icon) {
        rep.issues.push_back({
            app.id,
            icon_broken ? "missing_icon" : "low_res_icon",
            icon_broken ? "Icon file missing on disk"
                        : (fixed_icon ? "Upgraded low-resolution icon" : "Low-resolution icon (<64px)"),
            fixed_icon,
        });
        if (fixed_icon) ++rep.fixed_count;
        else if (icon_broken) ++rep.unfixable_count;
      }
    }

    if (app.icon_path && fs::is_regular_file(*app.icon_path, ec)) {
      if (auto c = fs::canonical(*app.icon_path, ec); !ec) referenced_icons.push_back(c);
    }
    // Check .desktop file integrity (skip Exec= hijacked check if app uses a custom wrapper)
    auto desired = paths.desktop_file_for(app.id);
    if (!desired) return std::unexpected(desired.error());
    bool legacy = *desired != app.desktop_path;
    bool desktop_bad = legacy || !owned_desktop(app.desktop_path, app.id);
    if (!desktop_bad && trim_ascii(prof.custom_wrapper).empty()) {
      std::ifstream din(app.desktop_path);
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      auto df = DesktopFile::parse(txt);
      if (!df) {
        desktop_bad = true;
      } else {
        auto ex = df->get("Exec").value_or("");
        if (ex.find("capsule") == std::string_view::npos) desktop_bad = true;
        if (app.icon_path && df->get("Icon").value_or("") != *app.icon_path) desktop_bad = true;
      }
    }
    if (desktop_bad) {
      bool fixed_desk = false;
      if (fix) {
        if (auto extracted = extract_metadata(file_path); extracted) {
          DesktopFile df = extracted->desktop;
          std::optional<fs::path> ic = app.icon_path ? std::optional<fs::path>(*app.icon_path) : std::nullopt;
          df.rewrite_for_capsule(resolve_capsule_bin(paths), app.id, file_path, ic, app.name);
          if (!trim_ascii(prof.custom_wm_class).empty()) {
            df.set("StartupWMClass", sanitize_desktop_value(trim_ascii(prof.custom_wm_class)));
          }
          if (app.hidden) df.set("NoDisplay", "true");
          if (write_desktop(*desired, df, app.id, !legacy)) {
            if (legacy) {
              auto previous = app.desktop_path;
              app.desktop_path = desired->string();
              if (auto ok = db.upsert_app(app); !ok) return std::unexpected(ok.error());
              if (owned_desktop(previous, app.id)) fs::remove(previous, ec);
            }
            fixed_desk = true;
          }
        }
      }
      rep.issues.push_back({app.id, "desktop_entry", "Desktop entry missing or overwritten", fixed_desk});
      if (fixed_desk) ++rep.fixed_count;
    }

    // Check autostart entry when enabled
    if (prof.autostart) {
      if (auto as_p = paths.autostart_file_for(app.id); as_p && !fs::is_regular_file(*as_p, ec)) {
        bool fixed_as = false;
        if (fix && set_app_autostart(paths, app, true, prof.autostart_delay)) fixed_as = true;
        rep.issues.push_back({app.id, "autostart", "Autostart desktop entry missing", fixed_as});
        if (fixed_as) ++rep.fixed_count;
      }
    }
  }

  // Detect orphaned icons & backups in Capsule state directories
  auto check_orphans = [&](const fs::path& dir, const std::vector<fs::path>& refs, std::string_view kind) {
    if (!fs::is_directory(dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
      if (!fs::is_regular_file(entry.symlink_status(ec))) continue;
      auto c = ensure_contained(entry.path(), dir);
      if (!c || !fs::is_regular_file(*c, ec)) continue;
      if (std::find(refs.begin(), refs.end(), *c) == refs.end()) {
        bool removed = false;
        if (fix) removed = fs::remove(*c, ec);
        rep.issues.push_back({"_", std::string(kind), "Orphaned file: " + c->filename().string(), removed});
        if (removed) ++rep.fixed_count;
      }
    }
  };

  check_orphans(paths.icons_dir(), referenced_icons, "orphan_icon");
  check_orphans(paths.backups_dir(), referenced_backups, "orphan_backup");

  fs::path appimages_dir = settings.resolved_appimages_dir(paths);
  if (fs::is_directory(appimages_dir, ec)) {
    for (const auto& entry : fs::directory_iterator(appimages_dir, ec)) {
      if (!fs::is_regular_file(entry.symlink_status(ec))) continue;
      std::string fname = entry.path().filename().string();
      if (fname.starts_with(".capsule-dl-") || fname.starts_with(".capsule-tmp-") ||
          fname.starts_with(".capsule-repo-") || fname.starts_with(".capsule-inst-")) {
        bool removed = false;
        if (fix) removed = fs::remove(entry.path(), ec);
        rep.issues.push_back({"_", "orphan_temp", "Orphaned temporary file: " + fname, removed});
        if (removed) ++rep.fixed_count;
      }
    }
  }

  std::set<std::string> known_ids;
  bool any_sandbox = false;
  bool any_gamemode = false;
  bool any_mangohud = false;
  for (const auto& app : *apps_res) {
    known_ids.insert(app.id);
    auto prof = profile_for(app.id);
    if (prof.sandbox) any_sandbox = true;
    if (prof.gamemode) any_gamemode = true;
    if (prof.mangohud) any_mangohud = true;
  }

  fs::path sandboxes_root = paths.state_dir / "sandboxes";
  if (fs::is_directory(sandboxes_root, ec)) {
    for (const auto& entry : fs::directory_iterator(sandboxes_root, ec)) {
      std::string name = entry.path().filename().string();
      if (name.starts_with(".dbus-") && name.ends_with(".sock")) {
        auto st = entry.symlink_status(ec);
        if (!ec && fs::is_socket(st)) {
          bool pid_alive = false;
          size_t dash = name.rfind('-');
          size_t dot = name.rfind(".sock");
          if (dash != std::string::npos && dot != std::string::npos && dot > dash + 1) {
            try {
              int p = std::stoi(name.substr(dash + 1, dot - dash - 1));
              if (p > 1 && ::kill(static_cast<pid_t>(p), 0) == 0) pid_alive = true;
            } catch (...) {}
          }
          if (!pid_alive) {
            bool removed = false;
            if (fix) removed = fs::remove(entry.path(), ec);
            rep.issues.push_back({"_", "stale_dbus_socket", "Stale sandbox D-Bus proxy socket: " + name, removed});
            if (removed) ++rep.fixed_count;
          }
        }
        continue;
      }
      if (!fs::is_directory(entry.symlink_status(ec))) continue;
      if (!known_ids.contains(name)) {
        bool removed = false;
        if (fix) {
          if (auto c = ensure_contained(entry.path(), sandboxes_root); c) {
            fs::remove_all(*c, ec);
            removed = !ec;
          }
        }
        rep.issues.push_back({"_", "orphan_sandbox", "Orphaned sandbox directory: " + name, removed});
        if (removed) ++rep.fixed_count;
      }
    }
  }

  if (auto ok_db = db.integrity_check(); !ok_db || !*ok_db) {
    rep.issues.push_back({"_", "db_integrity",
                          ok_db ? "SQLite database integrity check failed" : ok_db.error(), false});
  }

  auto check_private_mode = [&](const fs::path& p, uint32_t want_mode, std::string_view label) {
    struct stat st{};
    if (::lstat(p.c_str(), &st) == 0 && (st.st_mode & 0077) != 0) {
      bool repaired = false;
      if (fix) repaired = set_file_mode(p, want_mode).has_value();
      rep.issues.push_back({"_", "permissions",
                            std::string(label) + " has overly broad permissions", repaired});
      if (repaired) ++rep.fixed_count;
    }
  };
  if (state_dir_was_broad) {
    struct stat st{};
    bool tightened = fix && (::lstat(paths.state_dir.c_str(), &st) == 0 && (st.st_mode & 0077) == 0);
    rep.issues.push_back({"_", "permissions", "Capsule state directory has overly broad permissions", tightened});
    if (tightened) ++rep.fixed_count;
  } else {
    check_private_mode(paths.state_dir, 0700, "Capsule state directory");
  }
  check_private_mode(paths.db_path(), 0600, "Capsule state database");

  if (any_sandbox && !which_in_path("bwrap")) {
    rep.issues.push_back({"_", "missing_runtime", "Bubblewrap ('bwrap') is not installed but sandboxed apps are configured", false});
  }
  if (any_sandbox && !which_in_path("xdg-dbus-proxy")) {
    rep.issues.push_back({"_", "missing_runtime", "'xdg-dbus-proxy' is not installed (sandboxed apps will lack filtered D-Bus portals)", false});
  }
  if (any_gamemode && !which_in_path("gamemoderun")) {
    rep.issues.push_back({"_", "missing_runtime", "'gamemoderun' is not installed but GameMode is enabled on an app", false});
  }
  if (any_mangohud && !which_in_path("mangohud")) {
    rep.issues.push_back({"_", "missing_runtime", "'mangohud' is not installed but MangoHud is enabled on an app", false});
  }

  rep.unfixable_count = rep.issues.size() - rep.fixed_count;
  return rep;
}

std::expected<std::optional<std::string>, std::string> pick_desktop_file(std::string_view kind) {
  std::vector<std::string> argv;
  bool is_icon = (kind == "icon");
  bool is_json = (kind == "json");
  bool is_dir = (kind == "dir");

  if (auto zenity = which_in_path("zenity")) {
    argv = {zenity->string(), "--file-selection"};
    if (is_dir) {
      argv.push_back("--directory");
      argv.push_back("--title=Choose AppImages folder");
    } else if (is_icon) {
      argv.push_back("--title=Choose custom icon");
      argv.push_back("--file-filter=Icons (PNG, SVG) | *.png *.svg *.PNG *.SVG");
    } else if (is_json) {
      argv.push_back("--title=Choose Capsule library JSON");
      argv.push_back("--file-filter=JSON files | *.json");
    } else {
      argv.push_back("--title=Choose AppImage");
      argv.push_back("--file-filter=AppImages | *.AppImage *.appimage");
      argv.push_back("--file-filter=All files | *");
    }
  } else if (auto kdialog = which_in_path("kdialog")) {
    if (is_dir) {
      argv = {kdialog->string(), "--getexistingdirectory", "."};
    } else {
      argv = {kdialog->string(), "--getopenfilename", "."};
      if (is_icon) argv.push_back("*.png *.svg|Icons");
      else if (is_json) argv.push_back("*.json|JSON files");
      else argv.push_back("*.AppImage *.appimage|AppImages");
    }
  } else if (auto qarma = which_in_path("qarma")) {
    argv = {qarma->string(), "--file-selection"};
    if (is_dir) argv.push_back("--directory");
  } else {
    return std::unexpected("no file dialog helper installed (install zenity or kdialog)");
  }

  int pipefd[2];
  if (::pipe2(pipefd, O_CLOEXEC) != 0) return std::unexpected("pipe failed");
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return std::unexpected("fork failed");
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
    for (auto& s : argv) cargv.push_back(s.data());
    cargv.push_back(nullptr);
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  }

  ::close(pipefd[1]);
  std::string out;
  char buf[1024];
  while (true) {
    ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (n == 0) break;
    if (out.size() + static_cast<size_t>(n) > 16384) break;
    out.append(buf, static_cast<size_t>(n));
  }
  ::close(pipefd[0]);

  int status = 0;
  pid_t wr = -1;
  do {
    wr = ::waitpid(pid, &status, 0);
  } while (wr < 0 && errno == EINTR);
  if (wr != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return std::optional<std::string>{std::nullopt};
  }
  std::string trimmed = trim_ascii(out);
  if (trimmed.empty()) return std::optional<std::string>{std::nullopt};
  return std::optional<std::string>{std::move(trimmed)};
}

Json VerifyItemResult::to_json() const {
  Json j = Json::object();
  j["app_id"] = app_id;
  j["name"] = name;
  j["status"] = status;
  j["recorded_sha256"] = Json::from_optional(recorded_sha256);
  j["actual_sha256"] = Json::from_optional(actual_sha256);
  j["has_embedded_signature"] = has_embedded_signature;
  j["has_embedded_sig_key"] = has_embedded_sig_key;
  j["gpg_status"] = gpg_status;
  return j;
}

std::expected<std::vector<VerifyItemResult>, std::string> verify_installed_apps(
    const Database& db,
    std::optional<std::string_view> target) {
  std::vector<AppRecord> apps;
  if (target && !target->empty()) {
    auto found = db.find_app_by_target(*target);
    if (!found) return std::unexpected(found.error());
    if (!*found) return std::unexpected("AppImage '" + std::string(*target) + "' not found");
    apps.push_back(**found);
  } else {
    auto all = db.list_apps(true);
    if (!all) return std::unexpected(all.error());
    apps = std::move(*all);
  }

  auto gpg_bin = which_in_path("gpg");
  std::vector<VerifyItemResult> out(apps.size());

  auto verify_one = [&](size_t idx) {
    const auto& app = apps[idx];
    VerifyItemResult r;
    r.app_id = app.id;
    r.name = app.name;
    r.recorded_sha256 = app.sha256;

    std::error_code ec;
    fs::path p(app.file_path);
    if (!fs::is_regular_file(p, ec)) {
      r.status = "missing";
      out[idx] = std::move(r);
      return;
    }

    auto sha = sha256_file(p);
    if (!sha) {
      r.status = "error";
      out[idx] = std::move(r);
      return;
    }
    r.actual_sha256 = *sha;

    if (!app.sha256 || app.sha256->empty()) {
      r.status = "unrecorded";
    } else if (to_lower_ascii(*app.sha256) == to_lower_ascii(*sha)) {
      r.status = "ok";
    } else {
      r.status = "mismatch";
    }

    std::optional<ElfInspection> elf_insp;
    if (auto insp = inspect_appimage(p); insp) {
      r.has_embedded_signature = insp->has_embedded_signature;
      r.has_embedded_sig_key = insp->has_embedded_sig_key;
      elf_insp = std::move(*insp);
    }

    if (gpg_bin) {
      std::optional<fs::path> sig_file;
      for (std::string_view ext : {".asc", ".sig"}) {
        fs::path cand(app.file_path + std::string(ext));
        if (fs::is_regular_file(cand, ec)) {
          sig_file = cand;
          break;
        }
      }
      if (sig_file) {
        bool ok_gpg = run_cmd_checked({
            gpg_bin->string(), "--batch", "--no-tty", "--no-autostart", "--verify",
            sig_file->string(), p.string(),
        }, 15);
        r.gpg_status = ok_gpg ? "valid" : "untrusted_or_failed";
      } else if (elf_insp && elf_insp->has_embedded_signature && elf_insp->sig_section) {
        auto sig_txt = read_elf_section_trimmed(p, *elf_insp->sig_section, 16384);
        auto payload_sha = sha256_appimage_payload_for_sig(p, *elf_insp);
        if (sig_txt && payload_sha && !sig_txt->empty()) {
          fs::path tmp_root = fs::temp_directory_path(ec);
          std::string tmpl = ec ? std::string() : (tmp_root / "capsule-gpg-XXXXXX").string();
          if (char* td = tmpl.empty() ? nullptr : ::mkdtemp(tmpl.data()); td) {
            fs::path tmp_dir(td);
            (void)set_file_mode(tmp_dir, 0700);
            fs::path sf = tmp_dir / "sig.asc";
            fs::path df = tmp_dir / "digest.txt";
            {
              std::ofstream os(sf, std::ios::binary);
              os.write(sig_txt->data(), static_cast<std::streamsize>(sig_txt->size()));
            }
            {
              std::ofstream od(df, std::ios::binary);
              od.write(payload_sha->data(), static_cast<std::streamsize>(payload_sha->size()));
            }
            if (run_cmd_checked({gpg_bin->string(), "--batch", "--no-tty", "--no-autostart", "--verify", sf.string(), df.string()}, 15)) {
              r.gpg_status = "embedded_trusted";
            } else if (elf_insp->has_embedded_sig_key && elf_insp->sig_key_section) {
              auto key_txt = read_elf_section_trimmed(p, *elf_insp->sig_key_section, 32768);
              if (key_txt && !key_txt->empty()) {
                fs::path gnupg_dir = tmp_dir / "gnupg";
                fs::create_directories(gnupg_dir, ec);
                (void)set_file_mode(gnupg_dir, 0700);
                fs::path kf = tmp_dir / "key.asc";
                {
                  std::ofstream ok(kf, std::ios::binary);
                  ok.write(key_txt->data(), static_cast<std::streamsize>(key_txt->size()));
                }
                std::pair<std::string, std::string> env_pair{"GNUPGHOME", gnupg_dir.string()};
                (void)run_cmd_checked({gpg_bin->string(), "--batch", "--no-tty", "--no-autostart", "--import", kf.string()}, 15, env_pair);
                if (run_cmd_checked({gpg_bin->string(), "--batch", "--no-tty", "--no-autostart", "--verify", sf.string(), df.string()}, 15, env_pair)) {
                  r.gpg_status = "embedded_self_signed";
                } else {
                  r.gpg_status = "embedded_invalid";
                }
              } else {
                r.gpg_status = "embedded_untrusted";
              }
            } else {
              r.gpg_status = "embedded_untrusted";
            }
            fs::remove_all(tmp_dir, ec);
          }
        }
      }
    }

    out[idx] = std::move(r);
  };

  if (apps.size() >= 2) {
    size_t nthreads = std::min<size_t>({apps.size(), 4u, std::max<size_t>(2u, std::thread::hardware_concurrency())});
    std::atomic<size_t> next_idx{0};
    std::vector<std::jthread> pool;
    pool.reserve(nthreads);
    for (size_t t = 0; t < nthreads; ++t) {
      pool.emplace_back([&]() {
        while (true) {
          size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
          if (idx >= apps.size()) break;
          verify_one(idx);
        }
      });
    }
  } else {
    for (size_t i = 0; i < apps.size(); ++i) verify_one(i);
  }

  return out;
}

} // namespace capsule
