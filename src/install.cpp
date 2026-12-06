#include "install.hpp"
#include "desktop.hpp"
#include "elf.hpp"
#include "extract.hpp"
#include "procs.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace capsule {

namespace {

std::optional<UpdateSource> source_from_upd_info(std::string_view app_id, const ParsedUpdInfo& p) {
  if (p.transport == "gh-releases-zsync" && p.owner && p.repo) {
    UpdateSource src;
    src.app_id = std::string(app_id);
    src.kind = "github";
    src.repo = *p.owner + "/" + *p.repo;
    if (p.filename_glob) {
      std::string g = *p.filename_glob;
      if (g.ends_with(".zsync")) g.resize(g.size() - 6);
      src.filename_glob = std::move(g);
    }
    return src;
  }
  if (p.transport == "zsync" && p.zsync_url && p.zsync_url->starts_with("https://")) {
    UpdateSource src;
    src.app_id = std::string(app_id);
    src.kind = "zsync";
    src.url = *p.zsync_url;
    return src;
  }
  return std::nullopt;
}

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
  if (argv.empty()) return;
  pid_t pid = ::fork();
  if (pid == 0) {
    int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > 2) ::close(devnull);
    }
    std::vector<char*> cargv;
    for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
    cargv.push_back(nullptr);
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  } else if (pid > 0) {
    int status = 0;
    ::waitpid(pid, &status, 0);
  }
}

} // namespace

AppLock::~AppLock() {
  if (fd_ >= 0) {
    ::flock(fd_, LOCK_UN);
    ::close(fd_);
  }
}

AppLock::AppLock(AppLock&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

AppLock& AppLock::operator=(AppLock&& other) noexcept {
  if (this != &other) {
    if (fd_ >= 0) {
      ::flock(fd_, LOCK_UN);
      ::close(fd_);
    }
    fd_ = other.fd_;
    other.fd_ = -1;
  }
  return *this;
}

std::expected<AppLock, std::string> AppLock::acquire(const Paths& paths, std::string_view app_id) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto lp = paths.lock_path_for(app_id);
  if (!lp) return std::unexpected(lp.error());
  int fd = ::open(lp->c_str(), O_CREAT | O_RDWR, 0600);
  if (fd < 0) return std::unexpected("failed to open lock file " + lp->string());
  if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    ::close(fd);
    return std::unexpected("another Capsule operation is already running for '" + std::string(app_id) + "'");
  }
  AppLock lock;
  lock.fd_ = fd;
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
  j["imported_legacy_sources"] = static_cast<uint64_t>(imported_legacy_sources);
  j["errors"] = to_arr(errors);
  return j;
}

std::expected<void, std::string> atomic_write_bytes(const fs::path& dest,
                                                    std::span<const uint8_t> data,
                                                    uint32_t mode) {
  if (!dest.has_parent_path()) return std::unexpected("destination path has no parent");
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) return std::unexpected("failed to create parent dir: " + ec.message());

  std::string tmpl = (dest.parent_path() / ".capsule-tmp-XXXXXX").string();
  int fd = ::mkstemp(tmpl.data());
  if (fd < 0) return std::unexpected("mkstemp failed: " + std::string(std::strerror(errno)));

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
  ::fsync(fd);
  ::fchmod(fd, static_cast<mode_t>(mode));
  ::close(fd);

  if (::rename(tmpl.c_str(), dest.c_str()) != 0) {
    ::unlink(tmpl.c_str());
    return std::unexpected("atomic rename failed into " + dest.string());
  }
  return {};
}

std::expected<void, std::string> atomic_install_file(
    const fs::path& src,
    const fs::path& dest,
    uint32_t mode,
    const std::function<std::expected<void, std::string>()>& before_replace) {
  if (!dest.has_parent_path()) return std::unexpected("destination has no parent directory");
  std::error_code ec;
  fs::create_directories(dest.parent_path(), ec);
  if (ec) return std::unexpected("failed to create parent dir: " + ec.message());

  int src_fd = ::open(src.c_str(), O_RDONLY | O_NOFOLLOW);
  if (src_fd < 0) return std::unexpected("failed to open source " + src.string());

  std::string tmpl = (dest.parent_path() / ".capsule-inst-XXXXXX").string();
  int dst_fd = ::mkstemp(tmpl.data());
  if (dst_fd < 0) {
    ::close(src_fd);
    return std::unexpected("mkstemp failed");
  }

  std::vector<uint8_t> buf(64 * 1024);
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
  ::fsync(dst_fd);
  ::fchmod(dst_fd, static_cast<mode_t>(mode));
  ::close(dst_fd);

  if (before_replace) {
    if (auto ok = before_replace(); !ok) {
      ::unlink(tmpl.c_str());
      return std::unexpected(ok.error());
    }
  }

  if (::rename(tmpl.c_str(), dest.c_str()) != 0) {
    ::unlink(tmpl.c_str());
    return std::unexpected("atomic rename into " + dest.string() + " failed");
  }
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

std::expected<std::optional<std::string>, std::string>
ensure_cli_symlink(const Paths& paths, std::string_view app_id, const fs::path& appimage_path) {
  auto lp = paths.symlink_path_for(app_id);
  if (!lp) return std::unexpected(lp.error());

  std::error_code ec;
  auto st = fs::symlink_status(*lp, ec);
  if (!ec && fs::exists(st)) {
    if (!fs::is_symlink(st)) {
      return std::optional<std::string>{std::nullopt}; // Never clobber real binary
    }
    fs::path cur = fs::read_symlink(*lp, ec);
    if (!ec) {
      if (cur == appimage_path) return std::optional<std::string>{lp->string()};
      bool is_appimage_link =
          to_lower_ascii(cur.string()).ends_with(".appimage") || !fs::exists(cur, ec);
      if (!is_appimage_link) return std::optional<std::string>{std::nullopt};
    }
    fs::remove(*lp, ec);
  }

  fs::create_symlink(appimage_path, *lp, ec);
  if (ec) return std::unexpected("failed to create symlink " + lp->string() + ": " + ec.message());
  return std::optional<std::string>{lp->string()};
}

std::expected<AppRecord, std::string> integrate_appimage(const Paths& paths,
                                                         Database& db,
                                                         const fs::path& source_path,
                                                         const IntegrateOptions& opts) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  const Settings& settings = *settings_res;
  fs::path appimages_dir = settings.resolved_appimages_dir(paths);
  std::error_code ec;
  fs::create_directories(appimages_dir, ec);

  fs::path canon_src = fs::canonical(source_path, ec);
  if (ec) return std::unexpected("AppImage file not found: " + source_path.string());

  auto extracted = extract_metadata(canon_src);
  if (!extracted) return std::unexpected(extracted.error());
  AppImagePreview preview = extracted->to_preview(canon_src);

  std::string app_id = opts.id_override ? slugify(*opts.id_override) : preview.suggested_id;
  if (auto ok = validate_flat_id(app_id); !ok) return std::unexpected(ok.error());

  auto lock = AppLock::acquire(paths, app_id);
  if (!lock) return std::unexpected(lock.error());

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
  } else {
    display_name = preview.name;
  }
  const bool keep_hidden = existing ? existing->hidden : false;

  fs::path dest_path;
  if (opts.in_place || !settings.move_on_integrate) {
    (void)set_file_mode(canon_src, 0755);
    dest_path = canon_src;
  } else {
    std::string fname = canon_src.filename().string();
    if (fname.empty()) fname = app_id + ".AppImage";
    fs::path candidate = appimages_dir / fname;
    fs::path cand_canon = fs::canonical(candidate, ec);
    bool already_there = (!ec && cand_canon == canon_src);
    if (already_there) {
      (void)set_file_mode(canon_src, 0755);
      dest_path = candidate;
    } else if (opts.copy_instead_of_move) {
      if (auto ok = atomic_install_file(canon_src, candidate, 0755, nullptr); !ok) {
        return std::unexpected(ok.error());
      }
      dest_path = candidate;
    } else {
      if (::rename(canon_src.c_str(), candidate.c_str()) == 0) {
        (void)set_file_mode(candidate, 0755);
      } else {
        if (auto ok = atomic_install_file(canon_src, candidate, 0755, nullptr); !ok) {
          return std::unexpected(ok.error());
        }
        fs::remove(canon_src, ec);
      }
      dest_path = candidate;
    }
  }

  std::optional<fs::path> icon_path;
  if (extracted->icon) {
    fs::path ic = paths.icons_dir() / (app_id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
    if (auto ok = atomic_write_bytes(ic, extracted->icon->bytes, 0644); !ok) {
      return std::unexpected(ok.error());
    }
    icon_path = ic;
  } else if (existing && existing->icon_path && fs::is_regular_file(*existing->icon_path, ec)) {
    icon_path = fs::path(*existing->icon_path);
  }

  DesktopFile df = extracted->desktop;
  df.rewrite_for_capsule(resolve_capsule_bin(paths), app_id, dest_path, icon_path, display_name);
  if (keep_hidden) df.set("NoDisplay", "true");
  auto desktop_path = paths.desktop_file_for(app_id);
  if (!desktop_path) return std::unexpected(desktop_path.error());
  std::string rendered = df.render();
  if (auto ok = atomic_write_bytes(
          *desktop_path,
          std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
          0644);
      !ok) {
    return std::unexpected(ok.error());
  }
  refresh_desktop_database(paths.applications_dir);

  auto prof_res = db.get_launch_profile(app_id);
  if (!prof_res) return std::unexpected(prof_res.error());
  bool want_symlink = opts.create_symlink.value_or(settings.create_symlinks && prof_res->manage_symlink);
  std::optional<std::string> symlink_path;
  if (want_symlink) {
    auto sym = ensure_cli_symlink(paths, app_id, dest_path);
    if (!sym) return std::unexpected(sym.error());
    symlink_path = *sym;
  } else if (existing) {
    symlink_path = existing->symlink_path;
  }

  auto sha = sha256_file(dest_path);
  if (!sha) return std::unexpected(sha.error());
  uint64_t fsize = fs::file_size(dest_path, ec);
  int64_t mtime = file_mtime_seconds(dest_path);
  std::string now = now_iso();

  AppRecord rec;
  rec.id = app_id;
  rec.name = display_name;
  rec.custom_name = custom_name;
  rec.file_path = dest_path.string();
  rec.desktop_path = desktop_path->string();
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
  rec.sha256 = *sha;
  rec.size_bytes = fsize;
  rec.file_mtime = mtime;
  if (existing) {
    rec.backup_path = existing->backup_path;
    rec.backup_version = existing->backup_version;
    rec.backup_sha256 = existing->backup_sha256;
    rec.hidden = keep_hidden;
    rec.favorite = existing->favorite;
    rec.created_at = existing->created_at;
  } else {
    rec.created_at = now;
  }
  rec.updated_at = now;

  if (auto ok = db.upsert_app(rec); !ok) return std::unexpected(ok.error());
  if (!existing) {
    LaunchProfile lp;
    lp.app_id = app_id;
    (void)db.upsert_launch_profile(lp);
  }

  auto cur_src = db.get_update_source(app_id);
  if (cur_src && !cur_src->has_value()) {
    if (extracted->suggested_source) {
      UpdateSource src;
      src.app_id = app_id;
      src.kind = extracted->suggested_source->kind;
      src.repo = extracted->suggested_source->repo;
      src.url = extracted->suggested_source->url;
      src.filename_glob = extracted->suggested_source->filename_glob;
      (void)db.upsert_update_source(src);
    } else if (extracted->inspection.parsed_upd_info) {
      if (auto src = source_from_upd_info(app_id, *extracted->inspection.parsed_upd_info); src) {
        (void)db.upsert_update_source(*src);
      }
    }
  }

  return rec;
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

  fs::remove(*backup_path, ec);
  app.version = app.backup_version;
  app.sha256 = *backup_sha;
  app.size_bytes = fs::file_size(dest_path, ec);
  app.file_mtime = file_mtime_seconds(dest_path);
  app.backup_path.reset();
  app.backup_version.reset();
  app.backup_sha256.reset();
  app.updated_at = now_iso();

  if (auto extracted = extract_metadata(dest_path); extracted) {
    std::optional<fs::path> ic;
    if (extracted->icon) {
      fs::path ip = paths.icons_dir() / (app.id + "." + std::string(icon_kind_ext(extracted->icon->kind)));
      if (atomic_write_bytes(ip, extracted->icon->bytes, 0644)) {
        app.icon_path = ip.string();
        ic = ip;
      }
    } else if (app.icon_path) {
      ic = fs::path(*app.icon_path);
    }
    DesktopFile df = extracted->desktop;
    df.rewrite_for_capsule(resolve_capsule_bin(paths), app.id, dest_path, ic, app.name);
    if (app.hidden) df.set("NoDisplay", "true");
    std::string rendered = df.render();
    (void)atomic_write_bytes(
        app.desktop_path,
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
        0644);
    refresh_desktop_database(paths.applications_dir);
  }

  if (auto ok = db.upsert_app(app); !ok) return std::unexpected(ok.error());
  (void)db.clear_available_update(app.id);
  return app;
}

std::expected<fs::path, std::string> move_to_freedesktop_trash(const Paths& paths,
                                                               const fs::path& target) {
  std::error_code ec;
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
  while (fs::exists(trash_files / cand, ec) || fs::exists(trash_info / (cand + ".trashinfo"), ec)) {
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
          0600);
      !ok) {
    return std::unexpected(ok.error());
  }

  if (::rename(canon.c_str(), dest_file.c_str()) != 0) {
    if (auto ok = atomic_install_file(canon, dest_file, 0600, nullptr); !ok) {
      return std::unexpected(ok.error());
    }
    fs::remove(canon, ec);
  }
  return dest_file;
}

std::expected<AppRecord, std::string> remove_app(const Paths& paths,
                                                 Database& db,
                                                 std::string_view target,
                                                 bool delete_file,
                                                 bool trash_file,
                                                 bool clean_data) {
  auto found = db.find_app_by_target(target);
  if (!found) return std::unexpected(found.error());
  if (!*found) return std::unexpected("AppImage '" + std::string(target) + "' not found");
  AppRecord app = **found;

  auto lock = AppLock::acquire(paths, app.id);
  if (!lock) return std::unexpected(lock.error());

  fs::path file_path(app.file_path);
  quit_app(file_path, std::chrono::seconds(5));

  std::error_code ec;
  if (auto c = ensure_contained(app.desktop_path, paths.applications_dir); c) fs::remove(*c, ec);
  if (app.icon_path) {
    if (auto c = ensure_contained(*app.icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
  }
  if (app.backup_path) {
    if (auto c = ensure_contained(*app.backup_path, paths.backups_dir()); c) fs::remove(*c, ec);
  }
  if (auto as_path = paths.autostart_file_for(app.id); as_path) {
    if (auto c = ensure_contained(*as_path, paths.autostart_dir); c) fs::remove(*c, ec);
  }
  if (app.symlink_path) {
    fs::path sp(*app.symlink_path);
    if (sp.parent_path() == paths.bin_dir && fs::is_symlink(fs::symlink_status(sp, ec))) {
      if (fs::read_symlink(sp, ec) == file_path) fs::remove(sp, ec);
    }
  }

  if (clean_data) {
    for (const auto& d : discover_app_data_dirs(paths, app)) {
      fs::path dp(d.path);
      if (d.kind == "sandbox") {
        if (auto c = ensure_contained(dp, paths.state_dir / "sandboxes"); c) {
          fs::remove_all(*c, ec);
        }
      } else {
        (void)move_to_freedesktop_trash(paths, dp);
      }
    }
  }

  if (fs::is_regular_file(file_path, ec)) {
    if (delete_file) {
      fs::remove(file_path, ec);
      if (ec) return std::unexpected("failed to delete " + file_path.string());
    } else if (trash_file) {
      if (auto t = move_to_freedesktop_trash(paths, file_path); !t) return std::unexpected(t.error());
    }
  }

  (void)db.delete_app(app.id);
  refresh_desktop_database(paths.applications_dir);
  return app;
}

std::expected<SyncReport, std::string> sync_library(const Paths& paths,
                                                    Database& db,
                                                    bool import_legacy) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  fs::path appimages_dir = settings_res->resolved_appimages_dir(paths);

  SyncReport report;
  std::error_code ec;

  auto existing_apps = db.list_apps(true);
  if (!existing_apps) return std::unexpected(existing_apps.error());
  for (auto& app : *existing_apps) {
    fs::path p(app.file_path);
    if (!fs::is_regular_file(p, ec)) {
      report.missing.push_back(app.id);
      continue;
    }
    uint64_t sz = fs::file_size(p, ec);
    int64_t mtime = file_mtime_seconds(p);
    bool size_changed = !ec && sz != app.size_bytes;
    bool mtime_changed = (app.file_mtime > 0 && mtime > 0 && mtime != app.file_mtime);
    if (!size_changed && !mtime_changed) {
      if (app.file_mtime == 0 && mtime > 0) (void)db.set_file_mtime(app.id, mtime);
      continue;
    }

    // File was replaced on disk (size or mtime changed) -> refresh metadata, icon, version, and SHA-256
    auto prof = db.get_launch_profile(app.id).value_or(LaunchProfile{.app_id = app.id});
    if (trim_ascii(prof.custom_wrapper).empty()) {
      IntegrateOptions iopts;
      iopts.id_override = app.id;
      iopts.in_place = true;
      if (auto rec = integrate_appimage(paths, db, p, iopts); rec) {
        report.updated.push_back(app.id);
        continue;
      }
    }
    if (auto sha = sha256_file(p); sha) {
      app.sha256 = *sha;
      app.size_bytes = sz;
      app.file_mtime = mtime;
      if (auto extracted = extract_metadata(p); extracted) {
        auto pv = extracted->to_preview(p);
        if (pv.version) app.version = pv.version;
      }
      app.updated_at = now_iso();
      (void)db.upsert_app(app);
      report.updated.push_back(app.id);
    }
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
      auto found = db.find_app_by_file_path(canon.string());
      if (found && found->has_value()) continue;

      auto insp = inspect_appimage(canon);
      if (!insp || !format_is_valid(insp->format)) continue;

      IntegrateOptions opts;
      opts.in_place = true;
      auto rec = integrate_appimage(paths, db, canon, opts);
      if (rec) report.added.push_back(rec->id);
      else report.errors.push_back("failed to integrate " + canon.string() + ": " + rec.error());
    }
  }

  if (import_legacy && fs::is_regular_file(paths.legacy_glasschan_ini, ec)) {
    std::ifstream in(paths.legacy_glasschan_ini);
    if (in) {
      std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      auto legacy_entries = parse_legacy_glasschan_ini(content);
      auto all_apps = db.list_apps(true).value_or(std::vector<AppRecord>{});

      for (const auto& leg : legacy_entries) {
        std::string key_slug = slugify(leg.section_key);
        std::string name_slug = leg.name ? slugify(*leg.name) : "";
        std::string repo_tail = leg.repo && leg.repo->find('/') != std::string::npos
                                    ? slugify(leg.repo->substr(leg.repo->find('/') + 1))
                                    : "";
        AppRecord* matched = nullptr;
        for (auto& a : all_apps) {
          std::string stem_slug = slugify(fs::path(a.file_path).stem().string());
          if ((leg.appimage_path && a.file_path == *leg.appimage_path) ||
              a.id == leg.section_key || a.id == key_slug ||
              slugify(a.name) == key_slug || stem_slug == key_slug ||
              (!name_slug.empty() && (slugify(a.name) == name_slug || a.id == name_slug)) ||
              (!repo_tail.empty() && (a.id == repo_tail || stem_slug == repo_tail)) ||
              (leg.glob && glob_match_ci(*leg.glob, fs::path(a.file_path).filename().string()))) {
            matched = &a;
            break;
          }
        }
        if (!matched) continue;

        // Preserve version from legacy desktop entry if AppImage did not embed one
        if (!matched->version && leg.desktop_file_path && fs::is_regular_file(*leg.desktop_file_path, ec)) {
          std::ifstream din(*leg.desktop_file_path);
          if (din) {
            std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
            if (auto df = DesktopFile::parse(dtxt); df) {
              if (auto v = df->get("X-AppImage-Version"); v && !trim_ascii(*v).empty()) {
                matched->version = std::string(*v);
                (void)db.upsert_app(*matched);
              }
            }
          }
        }

        if (leg.source_kind) {
          auto cur = db.get_update_source(matched->id);
          if (cur && !cur->has_value()) {
            UpdateSource src;
            src.app_id = matched->id;
            src.kind = *leg.source_kind;
            src.repo = leg.repo;
            src.url = leg.url;
            src.filename_glob = leg.glob;
            src.allow_prereleases = leg.allow_prereleases;
            src.allow_unverified = leg.allow_unverified;
            if (db.upsert_update_source(src)) ++report.imported_legacy_sources;
          }
        }

        if (leg.args || !leg.env.empty() || leg.hidpi) {
          if (auto prof = db.get_launch_profile(matched->id); prof) {
            if (leg.args && prof->args.empty()) prof->args = *leg.args;
            for (const auto& [k, v] : leg.env) prof->env.try_emplace(k, v);
            if (leg.hidpi) prof->hidpi_scale = *leg.hidpi;
            (void)db.upsert_launch_profile(*prof);
          }
        }
      }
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
                                                   bool enabled) {
  auto as_path = paths.autostart_file_for(app.id);
  if (!as_path) return std::unexpected(as_path.error());
  std::error_code ec;
  if (!enabled) {
    if (fs::exists(*as_path, ec)) {
      if (auto c = ensure_contained(*as_path, paths.autostart_dir); c) fs::remove(*c, ec);
    }
    return {};
  }

  fs::create_directories(paths.autostart_dir, ec);
  fs::path bin = resolve_capsule_bin(paths);
  std::string content =
      "[Desktop Entry]\n"
      "Type=Application\n"
      "Name=" + sanitize_desktop_value(app.name) + "\n"
      "Exec=" + quote_exec_arg(bin.string()) + " launch " + quote_exec_arg(app.id) + "\n"
      "TryExec=" + sanitize_desktop_value(app.file_path) + "\n"
      "Icon=" + sanitize_desktop_value(app.icon_path.value_or("application-x-executable")) + "\n"
      "Terminal=false\n"
      "X-GNOME-Autostart-enabled=true\n"
      "X-Capsule-Autostart=true\n"
      "X-Capsule-AppId=" + sanitize_desktop_value(app.id) + "\n";

  return atomic_write_bytes(
      *as_path,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(content.data()), content.size()),
      0644);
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

  // Remove old icon if extension changed (e.g. png -> svg)
  std::error_code ec;
  if (app.icon_path && *app.icon_path != new_icon.string()) {
    if (auto c = ensure_contained(*app.icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
  }

  app.icon_path = new_icon.string();
  app.updated_at = now_iso();
  if (auto ok = db.upsert_app(app); !ok) return std::unexpected(ok.error());

  // Refresh Icon= line in .desktop cleanly
  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        df->set("Icon", new_icon.string());
        std::string rendered = df->render();
        (void)atomic_write_bytes(
            app.desktop_path,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
            0644);
        refresh_desktop_database(paths.applications_dir);
      }
    }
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
  if (app.icon_path && *app.icon_path != new_icon.string()) {
    if (auto c = ensure_contained(*app.icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
  }

  app.icon_path = new_icon.string();
  app.updated_at = now_iso();
  if (auto ok = db.upsert_app(app); !ok) return std::unexpected(ok.error());

  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path);
    if (din) {
      std::string txt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
      if (auto df = DesktopFile::parse(txt); df) {
        df->set("Icon", new_icon.string());
        std::string rendered = df->render();
        (void)atomic_write_bytes(
            app.desktop_path,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
            0644);
        refresh_desktop_database(paths.applications_dir);
      }
    }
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
        std::string rendered = df->render();
        (void)atomic_write_bytes(
            app.desktop_path,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
            0644);
        refresh_desktop_database(paths.applications_dir);
      }
    }
  }
  if (auto prof = db.get_launch_profile(app.id); prof && prof->autostart) {
    (void)set_app_autostart(paths, app, true);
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
        std::string rendered = df->render();
        (void)atomic_write_bytes(
            app.desktop_path,
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
            0644);
        refresh_desktop_database(paths.applications_dir);
      }
    }
  }
  return app;
}

std::expected<BackupCleanupReport, std::string> cleanup_backups(const Paths& paths, Database& db) {
  BackupCleanupReport rep;
  std::error_code ec;

  if (fs::is_directory(paths.backups_dir(), ec)) {
    for (const auto& entry : fs::directory_iterator(paths.backups_dir(), ec)) {
      auto contained = ensure_contained(entry.path(), paths.backups_dir());
      if (!contained || !fs::is_regular_file(*contained, ec)) continue;
      uint64_t sz = fs::file_size(*contained, ec);
      if (fs::remove(*contained, ec)) {
        ++rep.removed_count;
        rep.freed_bytes += ec ? 0 : sz;
      }
    }
  }

  if (auto apps = db.list_apps(true); apps) {
    for (const auto& a : *apps) {
      if (a.backup_path) (void)db.clear_backup_metadata(a.id);
    }
  }
  return rep;
}

StorageStats compute_storage_stats(const Paths& paths, const std::vector<AppRecord>& apps) {
  StorageStats st;
  std::error_code ec;
  for (const auto& a : apps) {
    uint64_t sz = fs::file_size(a.file_path, ec);
    st.apps_total_bytes += ec ? a.size_bytes : sz;
  }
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

Json ExtractReport::to_json() const {
  Json j = Json::object();
  j["target"] = target;
  j["output_dir"] = output_dir;
  j["format"] = format;
  return j;
}

namespace {

uint64_t dir_size_bytes(const fs::path& dir) {
  uint64_t total = 0;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(
           dir, fs::directory_options::skip_permission_denied, ec)) {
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
      "app", "apps", "bin", "cache", "config", "data", "desktop", "etc",
      "fontconfig", "git", "glib", "gnome", "gtk", "hypr", "kde", "local",
      "mesa", "mesa_shader_cache", "nvidia", "omarchy", "pipewire", "pulse",
      "qt5ct", "qt6ct", "share", "state", "systemd", "tmp", "trash", "xdg",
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
  if (fs::is_directory(sandbox_dir, ec)) {
    out.push_back(AppDataDir{
        .path = sandbox_dir.string(),
        .kind = "sandbox",
        .size_bytes = dir_size_bytes(sandbox_dir),
    });
  }

  // 2. XDG config & cache directories matching app.id or StartupWMClass safely
  std::vector<std::string> names;
  names.push_back(app.id);
  if (app.wm_class && !trim_ascii(*app.wm_class).empty()) {
    std::string wm = trim_ascii(*app.wm_class);
    if (validate_flat_id(wm)) names.push_back(wm);
  }

  fs::path xdg_config = paths.config_dir.parent_path();
  fs::path xdg_cache = paths.home_dir / ".cache";
  std::vector<fs::path> seen;

  auto check_root = [&](const fs::path& root, std::string_view kind) {
    if (!fs::is_directory(root, ec)) return;
    for (const auto& n : names) {
      std::string low = to_lower_ascii(n);
      if (is_protected_dir_name(low)) continue;
      for (const auto& cand_name : {n, low}) {
        fs::path cand = root / cand_name;
        if (!fs::is_directory(cand, ec)) continue;
        auto contained = ensure_contained(cand, root);
        if (!contained) continue;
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
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  auto settings_res = db.get_settings(paths);
  if (!settings_res) return std::unexpected(settings_res.error());
  const Settings& settings = *settings_res;

  auto apps_res = db.list_apps(true);
  if (!apps_res) return std::unexpected(apps_res.error());

  DoctorReport rep;
  std::error_code ec;
  std::vector<fs::path> referenced_icons;
  std::vector<fs::path> referenced_backups;
  bool touched_desktop = false;

  for (auto& app : *apps_res) {
    fs::path file_path(app.file_path);
    if (!fs::is_regular_file(file_path, ec)) {
      rep.issues.push_back({app.id, "missing_file", "AppImage binary missing: " + app.file_path, false});
      ++rep.unfixable_count;
      continue;
    }

    auto prof = db.get_launch_profile(app.id).value_or(LaunchProfile{.app_id = app.id});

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
              if (app.icon_path && *app.icon_path != new_ic.string()) {
                if (auto c = ensure_contained(*app.icon_path, paths.icons_dir()); c) fs::remove(*c, ec);
              }
              app.icon_path = new_ic.string();
              app.updated_at = now_iso();
              (void)db.upsert_app(app);
              // Update Icon= in .desktop safely without touching custom wrappers
              if (fs::is_regular_file(app.desktop_path, ec)) {
                std::ifstream din(app.desktop_path);
                if (din) {
                  std::string dtxt((std::istreambuf_iterator<char>(din)), std::istreambuf_iterator<char>());
                  if (auto df = DesktopFile::parse(dtxt); df && df->get("Icon").value_or("") != *app.icon_path) {
                    df->set("Icon", *app.icon_path);
                    std::string rendered = df->render();
                    (void)atomic_write_bytes(
                        app.desktop_path,
                        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
                        0644);
                    touched_desktop = true;
                  }
                }
              }
              fixed_icon = true;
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
    if (app.backup_path && fs::is_regular_file(*app.backup_path, ec)) {
      if (auto c = fs::canonical(*app.backup_path, ec); !ec) referenced_backups.push_back(c);
    }

    // Check .desktop file integrity (skip Exec= hijacked check if app uses a custom wrapper)
    bool desktop_bad = !fs::is_regular_file(app.desktop_path, ec);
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
          if (app.hidden) df.set("NoDisplay", "true");
          std::string rendered = df.render();
          if (atomic_write_bytes(
                  app.desktop_path,
                  std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rendered.data()), rendered.size()),
                  0644)) {
            fixed_desk = true;
            touched_desktop = true;
          }
        }
      }
      rep.issues.push_back({app.id, "desktop_entry", "Desktop entry missing or overwritten", fixed_desk});
      if (fixed_desk) ++rep.fixed_count;
    }

    // Check CLI symlink in ~/.local/bin/<id>
    if (settings.create_symlinks && prof.manage_symlink) {
      auto lp = paths.symlink_path_for(app.id);
      if (lp) {
        auto st = fs::symlink_status(*lp, ec);
        bool broken_sym = false;
        if (ec || !fs::exists(st)) {
          broken_sym = true;
        } else if (fs::is_symlink(st)) {
          fs::path target = fs::read_symlink(*lp, ec);
          if (ec || target != file_path) broken_sym = true;
        }
        if (broken_sym) {
          bool fixed_sym = false;
          if (fix) {
            if (auto sym = ensure_cli_symlink(paths, app.id, file_path); sym && sym->has_value()) {
              app.symlink_path = **sym;
              (void)db.upsert_app(app);
              fixed_sym = true;
            }
          }
          rep.issues.push_back({app.id, "symlink", "CLI symlink missing or pointing elsewhere", fixed_sym});
          if (fixed_sym) ++rep.fixed_count;
        }
      }
    }

    // Check autostart entry when enabled
    if (prof.autostart) {
      if (auto as_p = paths.autostart_file_for(app.id); as_p && !fs::is_regular_file(*as_p, ec)) {
        bool fixed_as = false;
        if (fix && set_app_autostart(paths, app, true)) fixed_as = true;
        rep.issues.push_back({app.id, "autostart", "Autostart desktop entry missing", fixed_as});
        if (fixed_as) ++rep.fixed_count;
      }
    }
  }

  // Detect orphaned icons & backups in Capsule state directories
  auto check_orphans = [&](const fs::path& dir, const std::vector<fs::path>& refs, std::string_view kind) {
    if (!fs::is_directory(dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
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

  if (touched_desktop) refresh_desktop_database(paths.applications_dir);
  return rep;
}

std::expected<ExtractReport, std::string> extract_appimage_to_dir(
    const Paths& paths,
    const Database& db,
    std::string_view target,
    std::optional<fs::path> output_dir_override) {
  fs::path app_path;
  std::string label;

  if (auto found = db.find_app_by_target(target); found && found->has_value()) {
    app_path = fs::path((*found)->file_path);
    label = (*found)->id;
  } else {
    app_path = expand_tilde(target, paths.home_dir);
    label = slugify(app_path.stem().string());
  }

  std::error_code ec;
  if (!fs::is_regular_file(app_path, ec)) {
    return std::unexpected("AppImage file not found: " + app_path.string());
  }

  auto insp = inspect_appimage(app_path);
  if (!insp) return std::unexpected(insp.error());
  if (!format_is_valid(insp->format) || !insp->payload_offset) {
    return std::unexpected("unsupported AppImage format for extraction");
  }

  fs::path out_dir;
  if (output_dir_override) {
    out_dir = *output_dir_override;
  } else {
    auto s = db.get_settings(paths);
    fs::path base = s ? s->resolved_appimages_dir(paths) : paths.default_appimages_dir;
    out_dir = base / "extracted" / label;
  }
  fs::create_directories(out_dir.parent_path(), ec);

  auto run_sync_quiet = [](std::vector<std::string> argv) -> std::expected<void, std::string> {
    pid_t pid = ::fork();
    if (pid < 0) return std::unexpected("fork failed");
    if (pid == 0) {
      int devnull = ::open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        ::dup2(devnull, STDIN_FILENO);
        ::dup2(devnull, STDOUT_FILENO);
        ::dup2(devnull, STDERR_FILENO);
        if (devnull > 2) ::close(devnull);
      }
      std::vector<char*> cargv;
      for (auto& s : argv) cargv.push_back(s.data());
      cargv.push_back(nullptr);
      ::execv(cargv[0], cargv.data());
      ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      return std::unexpected("extraction command failed");
    }
    return {};
  };

  if (format_is_squashfs(insp->format)) {
    auto bin = which_in_path("unsquashfs");
    if (!bin) return std::unexpected("'unsquashfs' (squashfs-tools) is required for full extraction");
    if (auto ok = run_sync_quiet({
            bin->string(),
            "-f", "-n", "-no-xattrs",
            "-o", std::to_string(*insp->payload_offset),
            "-d", out_dir.string(),
            app_path.string(),
        });
        !ok) {
      return std::unexpected("unsquashfs extraction failed");
    }
  } else if (format_is_dwarfs(insp->format)) {
    auto dw = which_in_path("dwarfsextract");
    if (!dw) return std::unexpected("'dwarfsextract' is required to extract DwarFS AppImages");
    fs::create_directories(out_dir, ec);
    if (auto ok = run_sync_quiet({
            dw->string(),
            "-i", app_path.string(),
            "-o", out_dir.string(),
            "-O", std::to_string(*insp->payload_offset),
        });
        !ok) {
      return std::unexpected("dwarfsextract extraction failed");
    }
  } else {
    return std::unexpected("extraction is supported for SquashFS and DwarFS AppImages");
  }

  return ExtractReport{
      .target = label,
      .output_dir = out_dir.string(),
      .format = std::string(format_to_str(insp->format)),
  };
}

std::expected<std::optional<std::string>, std::string> pick_desktop_file(std::string_view kind) {
  std::vector<std::string> argv;
  bool is_icon = (kind == "icon");
  bool is_json = (kind == "json");

  if (auto zenity = which_in_path("zenity")) {
    argv = {zenity->string(), "--file-selection"};
    if (is_icon) {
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
    argv = {kdialog->string(), "--getopenfilename", "."};
    if (is_icon) argv.push_back("*.png *.svg|Icons");
    else if (is_json) argv.push_back("*.json|JSON files");
    else argv.push_back("*.AppImage *.appimage|AppImages");
  } else if (auto qarma = which_in_path("qarma")) {
    argv = {qarma->string(), "--file-selection"};
  } else {
    return std::unexpected("no file dialog helper installed (install zenity or kdialog)");
  }

  int pipefd[2];
  if (::pipe(pipefd) != 0) return std::unexpected("pipe failed");
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return std::unexpected("fork failed");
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
    for (auto& s : argv) cargv.push_back(s.data());
    cargv.push_back(nullptr);
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  }

  ::close(pipefd[1]);
  std::string out;
  char buf[1024];
  ssize_t n = 0;
  while ((n = ::read(pipefd[0], buf, sizeof(buf))) > 0) {
    if (out.size() + static_cast<size_t>(n) > 16384) break;
    out.append(buf, static_cast<size_t>(n));
  }
  ::close(pipefd[0]);

  int status = 0;
  ::waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return std::optional<std::string>{std::nullopt}; // user cancelled
  }
  std::string trimmed = trim_ascii(out);
  if (trimmed.empty()) return std::optional<std::string>{std::nullopt};
  return std::optional<std::string>{std::move(trimmed)};
}

std::expected<fs::path, std::string> register_mime_handler(const Paths& paths) {
  if (auto ok = paths.ensure_dirs(); !ok) return std::unexpected(ok.error());
  fs::path bin = resolve_capsule_bin(paths);
  fs::path desktop_path = paths.applications_dir / "capsule-handler.desktop";
  std::string content =
      "[Desktop Entry]\n"
      "Type=Application\n"
      "Name=Capsule AppImage Manager\n"
      "Comment=Integrate and run AppImages with Capsule\n"
      "Exec=" + quote_exec_arg(bin.string()) + " integrate %f\n"
      "Icon=package-x-generic\n"
      "MimeType=application/vnd.appimage;application/x-iso9660-appimage;\n"
      "NoDisplay=true\n"
      "Terminal=false\n";
  if (auto ok = atomic_write_bytes(
          desktop_path,
          std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(content.data()), content.size()),
          0644);
      !ok) {
    return std::unexpected(ok.error());
  }
  refresh_desktop_database(paths.applications_dir);
  if (auto xm = which_in_path("xdg-mime")) {
    spawn_detached_quiet({xm->string(), "default", "capsule-handler.desktop", "application/vnd.appimage"});
    spawn_detached_quiet({xm->string(), "default", "capsule-handler.desktop", "application/x-iso9660-appimage"});
  }
  return desktop_path;
}

} // namespace capsule
