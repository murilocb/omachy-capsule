#include "db.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace capsule {

namespace {

struct StmtGuard {
  sqlite3_stmt* stmt = nullptr;
  ~StmtGuard() {
    if (stmt) sqlite3_finalize(stmt);
  }
};

void bind_text(sqlite3_stmt* st, int idx, std::string_view s) {
  sqlite3_bind_text(st, idx, s.empty() ? "" : s.data(), static_cast<int>(s.size()), SQLITE_TRANSIENT);
}

void bind_opt_text(sqlite3_stmt* st, int idx, const std::optional<std::string>& opt) {
  if (opt) bind_text(st, idx, *opt);
  else sqlite3_bind_null(st, idx);
}

void bind_opt_u64(sqlite3_stmt* st, int idx, const std::optional<uint64_t>& opt) {
  if (opt) sqlite3_bind_int64(st, idx, static_cast<sqlite3_int64>(*opt));
  else sqlite3_bind_null(st, idx);
}

std::string col_text(sqlite3_stmt* st, int idx) {
  const unsigned char* p = sqlite3_column_text(st, idx);
  int n = sqlite3_column_bytes(st, idx);
  if (!p || n <= 0) return {};
  return std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(n));
}

std::optional<std::string> col_opt_text(sqlite3_stmt* st, int idx) {
  if (sqlite3_column_type(st, idx) == SQLITE_NULL) return std::nullopt;
  return col_text(st, idx);
}

std::optional<uint64_t> col_opt_u64(sqlite3_stmt* st, int idx) {
  if (sqlite3_column_type(st, idx) == SQLITE_NULL) return std::nullopt;
  sqlite3_int64 v = sqlite3_column_int64(st, idx);
  return v > 0 ? static_cast<uint64_t>(v) : 0ULL;
}

AppRecord row_to_app(sqlite3_stmt* st) {
  AppRecord a;
  a.id = col_text(st, 0);
  a.name = col_text(st, 1);
  a.file_path = col_text(st, 2);
  a.desktop_path = col_text(st, 3);
  a.icon_path = col_opt_text(st, 4);
  a.version = col_opt_text(st, 5);
  a.format = col_text(st, 6);
  a.arch = col_text(st, 7);
  a.wm_class = col_opt_text(st, 8);
  a.comment = col_opt_text(st, 9);
  a.categories = col_opt_text(st, 10);
  a.symlink_path = col_opt_text(st, 11);
  a.sha256 = col_opt_text(st, 12);
  sqlite3_int64 sz = sqlite3_column_int64(st, 13);
  a.size_bytes = sz > 0 ? static_cast<uint64_t>(sz) : 0ULL;
  a.backup_path = col_opt_text(st, 14);
  a.backup_version = col_opt_text(st, 15);
  a.backup_sha256 = col_opt_text(st, 16);
  a.hidden = sqlite3_column_int64(st, 17) != 0;
  a.created_at = col_text(st, 18);
  a.updated_at = col_text(st, 19);
  a.favorite = sqlite3_column_int64(st, 20) != 0;
  a.custom_name = col_opt_text(st, 21);
  a.file_mtime = sqlite3_column_int64(st, 22);
  a.last_launched_at = col_opt_text(st, 23);
  sqlite3_int64 lc = sqlite3_column_int64(st, 24);
  a.launch_count = lc > 0 ? static_cast<uint64_t>(lc) : 0ULL;
  return a;
}

UpdateSource row_to_source(sqlite3_stmt* st) {
  UpdateSource u;
  u.app_id = col_text(st, 0);
  u.kind = col_text(st, 1);
  u.repo = col_opt_text(st, 2);
  u.url = col_opt_text(st, 3);
  u.filename_glob = col_opt_text(st, 4);
  u.tag_prefix = col_opt_text(st, 5);
  u.allow_prereleases = sqlite3_column_int64(st, 6) != 0;
  u.allow_unverified = sqlite3_column_int64(st, 7) != 0;
  u.etag = col_opt_text(st, 8);
  u.last_checked_at = col_opt_text(st, 9);
  u.last_error = col_opt_text(st, 10);
  u.available_version = col_opt_text(st, 11);
  u.available_url = col_opt_text(st, 12);
  u.available_size = col_opt_u64(st, 13);
  u.available_digest = col_opt_text(st, 14);
  u.verification = col_opt_text(st, 15);
  u.notified_version = col_opt_text(st, 16);
  u.pinned = sqlite3_column_int64(st, 17) != 0;
  u.available_notes = col_opt_text(st, 18);
  u.available_page_url = col_opt_text(st, 19);
  return u;
}

bool parse_bool_str(std::string_view s, bool fallback) {
  std::string l = to_lower_ascii(trim_ascii(s));
  if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
  if (l == "0" || l == "false" || l == "no" || l == "off") return false;
  return fallback;
}

} // namespace

Json AppRecord::to_json() const {
  Json j = Json::object();
  j["id"] = id;
  j["name"] = name;
  j["file_path"] = file_path;
  j["desktop_path"] = desktop_path;
  j["icon_path"] = Json::from_optional(icon_path);
  j["version"] = Json::from_optional(version);
  j["format"] = format;
  j["arch"] = arch;
  j["wm_class"] = Json::from_optional(wm_class);
  j["comment"] = Json::from_optional(comment);
  j["categories"] = Json::from_optional(categories);
  j["symlink_path"] = Json::from_optional(symlink_path);
  j["sha256"] = Json::from_optional(sha256);
  j["size_bytes"] = size_bytes;
  j["backup_path"] = Json::from_optional(backup_path);
  j["backup_version"] = Json::from_optional(backup_version);
  j["backup_sha256"] = Json::from_optional(backup_sha256);
  j["hidden"] = hidden;
  j["favorite"] = favorite;
  j["custom_name"] = Json::from_optional(custom_name);
  j["file_mtime"] = file_mtime;
  j["last_launched_at"] = Json::from_optional(last_launched_at);
  j["launch_count"] = launch_count;
  j["created_at"] = created_at;
  j["updated_at"] = updated_at;
  return j;
}

Json UpdateSource::to_json() const {
  Json j = Json::object();
  j["app_id"] = app_id;
  j["kind"] = kind;
  j["repo"] = Json::from_optional(repo);
  j["url"] = Json::from_optional(url);
  j["filename_glob"] = Json::from_optional(filename_glob);
  j["tag_prefix"] = Json::from_optional(tag_prefix);
  j["allow_prereleases"] = allow_prereleases;
  j["allow_unverified"] = allow_unverified;
  j["pinned"] = pinned;
  j["etag"] = Json::from_optional(etag);
  j["last_checked_at"] = Json::from_optional(last_checked_at);
  j["last_error"] = Json::from_optional(last_error);
  j["available_version"] = Json::from_optional(available_version);
  j["available_url"] = Json::from_optional(available_url);
  j["available_size"] = Json::from_optional(available_size);
  j["available_digest"] = Json::from_optional(available_digest);
  j["available_notes"] = Json::from_optional(available_notes);
  j["available_page_url"] = Json::from_optional(available_page_url);
  j["verification"] = Json::from_optional(verification);
  j["notified_version"] = Json::from_optional(notified_version);
  return j;
}

Json LaunchProfile::to_json() const {
  Json j = Json::object();
  j["app_id"] = app_id;
  j["args"] = args;
  Json e = Json::object();
  for (const auto& [k, v] : env) e[k] = v;
  j["env"] = std::move(e);
  j["hidpi_scale"] = hidpi_scale;
  j["wayland_hint"] = wayland_hint;
  j["gamemode"] = gamemode;
  j["mangohud"] = mangohud;
  j["sandbox"] = sandbox;
  j["sandbox_net"] = sandbox_net;
  j["sandbox_strict_dev"] = sandbox_strict_dev;
  j["sandbox_extra_paths"] = sandbox_extra_paths;
  j["portable_home"] = portable_home;
  j["extract_and_run"] = extract_and_run;
  j["custom_wrapper"] = custom_wrapper;
  j["custom_wm_class"] = custom_wm_class;
  j["autostart"] = autostart;
  j["autostart_delay"] = static_cast<int64_t>(autostart_delay);
  return j;
}

Settings Settings::defaults(const Paths& paths) {
  Settings s;
  s.appimages_dir = paths.default_appimages_dir.string();
  return s;
}

fs::path Settings::resolved_appimages_dir(const Paths& paths) const {
  return expand_tilde(appimages_dir, paths.home_dir);
}

Json Settings::to_json() const {
  Json j = Json::object();
  j["appimages_dir"] = appimages_dir;
  j["auto_check_enabled"] = auto_check_enabled;
  j["check_interval_minutes"] = static_cast<int64_t>(check_interval_minutes);
  j["move_on_integrate"] = move_on_integrate;
  j["keep_backup"] = keep_backup;
  j["watch_folder"] = watch_folder;
  j["notify_updates"] = notify_updates;
  j["auto_update_verified"] = auto_update_verified;
  return j;
}

Json AppView::to_json() const {
  Json j = app.to_json();
  j["update_source"] = update_source ? update_source->to_json() : Json(nullptr);
  j["launch_profile"] = launch_profile.to_json();
  j["running"] = running;
  Json p = Json::array();
  for (uint32_t pid : pids) p.push_back(static_cast<int64_t>(pid));
  j["pids"] = std::move(p);
  j["update_available"] = update_available;
  j["version_differs"] = version_differs;
  j["can_rollback"] = can_rollback;
  j["file_exists"] = file_exists;
  Json acts = Json::array();
  for (const auto& a : actions) {
    Json aj = Json::object();
    aj["id"] = a.id;
    aj["name"] = a.name;
    acts.push_back(std::move(aj));
  }
  j["actions"] = std::move(acts);
  return j;
}

Database::~Database() {
  if (conn_) sqlite3_close(conn_);
}

Database::Database(Database&& other) noexcept : conn_(other.conn_) { other.conn_ = nullptr; }

Database& Database::operator=(Database&& other) noexcept {
  if (this != &other) {
    if (conn_) sqlite3_close(conn_);
    conn_ = other.conn_;
    other.conn_ = nullptr;
  }
  return *this;
}

std::expected<void, std::string> Database::exec_sql(const char* sql) const {
  char* err = nullptr;
  int rc = sqlite3_exec(conn_, sql, nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    std::string msg = err ? err : sqlite3_errmsg(conn_);
    if (err) sqlite3_free(err);
    return std::unexpected("SQLite error: " + msg);
  }
  return {};
}

std::expected<Database, std::string> Database::open(const fs::path& path, bool tighten_mode) {
  std::error_code ec;
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);

  // WAL negotiation can return SQLITE_BUSY before the busy handler is installed.
  // Serialize only initialization, never the lifetime of a CLI command or watcher.
  struct InitLock {
    int fd;
    ~InitLock() { if (fd >= 0) ::close(fd); }
  } init{::open((path.string() + ".init.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600)};
  if (init.fd < 0) return std::unexpected("cannot lock database initialization");
  while (::flock(init.fd, LOCK_EX) != 0) {
    if (errno != EINTR) return std::unexpected("cannot lock database initialization");
  }
  Database db;
  if (sqlite3_open(path.c_str(), &db.conn_) != SQLITE_OK) {
    std::string msg = db.conn_ ? sqlite3_errmsg(db.conn_) : "out of memory";
    return std::unexpected("failed to open SQLite DB: " + msg);
  }
  if (tighten_mode) (void)set_file_mode(path, 0600);
  if (auto ok = db.exec_sql(
          "PRAGMA busy_timeout = 5000;"
          "PRAGMA journal_mode = WAL;"
          "PRAGMA foreign_keys = ON;"
          "PRAGMA synchronous = NORMAL;"
          "PRAGMA temp_store = MEMORY;");
      !ok) {
    return std::unexpected(ok.error());
  }
  if (auto ok = db.migrate(); !ok) return std::unexpected(ok.error());
  return db;
}

std::expected<void, std::string> Database::migrate() {
  int user_ver = 0;
  {
    StmtGuard g;
    if (sqlite3_prepare_v2(conn_, "PRAGMA user_version", -1, &g.stmt, nullptr) != SQLITE_OK ||
        sqlite3_step(g.stmt) != SQLITE_ROW) return std::unexpected(sqlite3_errmsg(conn_));
    user_ver = sqlite3_column_int(g.stmt, 0);
    if (user_ver >= 7) return {};
  }
  if (auto ok = exec_sql("BEGIN IMMEDIATE"); !ok) return ok;
  auto fail_rollback = [this](std::string err) -> std::expected<void, std::string> {
    (void)exec_sql("ROLLBACK");
    return std::unexpected(std::move(err));
  };
  if (user_ver < 1) {
    if (auto ok = exec_sql(R"SQL(
    CREATE TABLE IF NOT EXISTS apps (
      id TEXT PRIMARY KEY,
      name TEXT NOT NULL,
      file_path TEXT NOT NULL,
      desktop_path TEXT NOT NULL,
      icon_path TEXT,
      version TEXT,
      format TEXT NOT NULL,
      arch TEXT NOT NULL DEFAULT 'unknown',
      wm_class TEXT,
      comment TEXT,
      categories TEXT,
      symlink_path TEXT,
      sha256 TEXT,
      size_bytes INTEGER NOT NULL DEFAULT 0,
      backup_path TEXT,
      backup_version TEXT,
      backup_sha256 TEXT,
      hidden INTEGER NOT NULL DEFAULT 0,
      favorite INTEGER NOT NULL DEFAULT 0,
      custom_name TEXT,
      file_mtime INTEGER NOT NULL DEFAULT 0,
      last_launched_at TEXT,
      launch_count INTEGER NOT NULL DEFAULT 0,
      created_at TEXT NOT NULL,
      updated_at TEXT NOT NULL
    );
    CREATE TABLE IF NOT EXISTS update_sources (
      app_id TEXT PRIMARY KEY REFERENCES apps(id) ON DELETE CASCADE,
      kind TEXT NOT NULL,
      repo TEXT,
      url TEXT,
      filename_glob TEXT,
      tag_prefix TEXT,
      allow_prereleases INTEGER NOT NULL DEFAULT 0,
      allow_unverified INTEGER NOT NULL DEFAULT 0,
      etag TEXT,
      last_checked_at TEXT,
      last_error TEXT,
      available_version TEXT,
      available_url TEXT,
      available_size INTEGER,
      available_digest TEXT,
      verification TEXT,
      notified_version TEXT,
      pinned INTEGER NOT NULL DEFAULT 0,
      available_notes TEXT,
      available_page_url TEXT
    );
    CREATE TABLE IF NOT EXISTS launch_profiles (
      app_id TEXT PRIMARY KEY REFERENCES apps(id) ON DELETE CASCADE,
      args TEXT NOT NULL DEFAULT '',
      env_json TEXT NOT NULL DEFAULT '{}',
      hidpi_scale TEXT NOT NULL DEFAULT 'auto',
      wayland_hint TEXT NOT NULL DEFAULT 'auto',
      gamemode INTEGER NOT NULL DEFAULT 0,
      mangohud INTEGER NOT NULL DEFAULT 0,
      sandbox INTEGER NOT NULL DEFAULT 0,
      extract_and_run INTEGER NOT NULL DEFAULT 0,
      manage_symlink INTEGER NOT NULL DEFAULT 1,
      custom_wrapper TEXT NOT NULL DEFAULT '',
      autostart INTEGER NOT NULL DEFAULT 0,
      sandbox_net INTEGER NOT NULL DEFAULT 1,
      sandbox_strict_dev INTEGER NOT NULL DEFAULT 0,
      sandbox_extra_paths TEXT NOT NULL DEFAULT '',
      portable_home INTEGER NOT NULL DEFAULT 0,
      custom_wm_class TEXT NOT NULL DEFAULT '',
      autostart_delay INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS settings (
      key TEXT PRIMARY KEY,
      value TEXT NOT NULL
    );
    CREATE INDEX IF NOT EXISTS idx_apps_file_path ON apps(file_path);
  )SQL");
        !ok) {
      return fail_rollback(ok.error());
    }

    for (auto [table, column, type] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
             {"apps","favorite","INTEGER NOT NULL DEFAULT 0"}, {"apps","custom_name","TEXT"},
             {"apps","file_mtime","INTEGER NOT NULL DEFAULT 0"},
             {"launch_profiles","custom_wrapper","TEXT NOT NULL DEFAULT ''"},
             {"launch_profiles","autostart","INTEGER NOT NULL DEFAULT 0"}}) {
      if (sqlite3_table_column_metadata(conn_, nullptr, table, column, nullptr, nullptr, nullptr, nullptr, nullptr) == SQLITE_OK) continue;
      auto sql = std::string("ALTER TABLE ") + table + " ADD COLUMN " + column + " " + type;
      if (auto ok = exec_sql(sql.c_str()); !ok) return fail_rollback(ok.error());
    }
    // Leave old conflicting records accessible for repair. Never drop a user's data.
    StmtGuard dup;
    if (sqlite3_prepare_v2(conn_, "SELECT 1 FROM apps GROUP BY file_path HAVING COUNT(*)>1 LIMIT 1",
                           -1, &dup.stmt, nullptr) != SQLITE_OK) return fail_rollback(sqlite3_errmsg(conn_));
    int rc = sqlite3_step(dup.stmt);
    if (rc == SQLITE_DONE) {
      if (auto ok = exec_sql("CREATE UNIQUE INDEX IF NOT EXISTS unique_app_file ON apps(file_path)"); !ok) return fail_rollback(ok.error());
    } else if (rc != SQLITE_ROW) return fail_rollback(sqlite3_errmsg(conn_));
    // Older releases could cache an asset from a different source.
    if (auto ok = exec_sql("UPDATE update_sources SET etag=NULL,available_version=NULL,available_url=NULL,"
                           "available_size=NULL,available_digest=NULL,verification=NULL,notified_version=NULL,last_error=NULL,last_checked_at=NULL;");
        !ok) {
      return fail_rollback(ok.error());
    }
  }
  if (user_ver < 2) {
    for (auto [table, column, type] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
             {"update_sources","pinned","INTEGER NOT NULL DEFAULT 0"},
             {"update_sources","available_notes","TEXT"},
             {"update_sources","available_page_url","TEXT"},
             {"launch_profiles","sandbox_net","INTEGER NOT NULL DEFAULT 1"},
             {"launch_profiles","sandbox_strict_dev","INTEGER NOT NULL DEFAULT 0"},
             {"launch_profiles","sandbox_extra_paths","TEXT NOT NULL DEFAULT ''"},
             {"launch_profiles","portable_home","INTEGER NOT NULL DEFAULT 0"},
             {"launch_profiles","custom_wm_class","TEXT NOT NULL DEFAULT ''"},
             {"launch_profiles","autostart_delay","INTEGER NOT NULL DEFAULT 0"}}) {
      if (sqlite3_table_column_metadata(conn_, nullptr, table, column, nullptr, nullptr, nullptr, nullptr, nullptr) == SQLITE_OK) continue;
      auto sql = std::string("ALTER TABLE ") + table + " ADD COLUMN " + column + " " + type;
      if (auto ok = exec_sql(sql.c_str()); !ok) return fail_rollback(ok.error());
    }
  }
  if (user_ver < 3) {
    for (auto [table, column, type] : std::initializer_list<std::tuple<const char*, const char*, const char*>>{
             {"apps","last_launched_at","TEXT"},
             {"apps","launch_count","INTEGER NOT NULL DEFAULT 0"}}) {
      if (sqlite3_table_column_metadata(conn_, nullptr, table, column, nullptr, nullptr, nullptr, nullptr, nullptr) == SQLITE_OK) continue;
      auto sql = std::string("ALTER TABLE ") + table + " ADD COLUMN " + column + " " + type;
      if (auto ok = exec_sql(sql.c_str()); !ok) return fail_rollback(ok.error());
    }
  }
  if (user_ver < 6) {
    if (auto ok = exec_sql("DROP TABLE IF EXISTS update_history;"); !ok) {
      return fail_rollback(ok.error());
    }
    bool has_unique = false;
    {
      StmtGuard uidx;
      if (sqlite3_prepare_v2(conn_, "SELECT 1 FROM sqlite_master WHERE type='index' AND name='unique_app_file'",
                             -1, &uidx.stmt, nullptr) == SQLITE_OK &&
          sqlite3_step(uidx.stmt) == SQLITE_ROW) {
        has_unique = true;
      }
    }
    if (has_unique) {
      if (auto ok = exec_sql("DROP INDEX IF EXISTS idx_apps_file_path;"); !ok) {
        return fail_rollback(ok.error());
      }
    }
  }
  if (user_ver < 7) {
    if (auto ok = exec_sql(
            "DROP TABLE IF EXISTS catalog_fts;"
            "DROP TABLE IF EXISTS catalog_entries;"
            "DROP INDEX IF EXISTS idx_catalog_name;"
            "DELETE FROM settings WHERE key = 'catalog_synced_mtime';");
        !ok) {
      return fail_rollback(ok.error());
    }
  }
  if (auto ok = exec_sql("PRAGMA user_version=7; COMMIT;"); !ok) {
    return fail_rollback(ok.error());
  }
  return {};
}

std::expected<void, std::string> Database::upsert_app(const AppRecord& app) {
  static constexpr const char* kSql = R"SQL(
    INSERT INTO apps (
      id, name, file_path, desktop_path, icon_path, version, format, arch,
      wm_class, comment, categories, symlink_path, sha256, size_bytes,
      backup_path, backup_version, backup_sha256, hidden, created_at, updated_at, favorite,
      custom_name, file_mtime, last_launched_at, launch_count
    ) VALUES (
      ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8,
      ?9, ?10, ?11, ?12, ?13, ?14,
      ?15, ?16, ?17, ?18, ?19, ?20, ?21,
      ?22, ?23, ?24, ?25
    )
    ON CONFLICT(id) DO UPDATE SET
      name = excluded.name,
      file_path = excluded.file_path,
      desktop_path = excluded.desktop_path,
      icon_path = excluded.icon_path,
      version = excluded.version,
      format = excluded.format,
      arch = excluded.arch,
      wm_class = excluded.wm_class,
      comment = excluded.comment,
      categories = excluded.categories,
      symlink_path = excluded.symlink_path,
      sha256 = excluded.sha256,
      size_bytes = excluded.size_bytes,
      backup_path = excluded.backup_path,
      backup_version = excluded.backup_version,
      backup_sha256 = excluded.backup_sha256,
      hidden = excluded.hidden,
      updated_at = excluded.updated_at,
      favorite = excluded.favorite,
      custom_name = excluded.custom_name,
      file_mtime = excluded.file_mtime,
      last_launched_at = NULLIF(MAX(COALESCE(excluded.last_launched_at, ''), COALESCE(apps.last_launched_at, '')), ''),
      launch_count = MAX(excluded.launch_count, apps.launch_count)
  )SQL";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, app.id);
  bind_text(g.stmt, 2, app.name);
  bind_text(g.stmt, 3, app.file_path);
  bind_text(g.stmt, 4, app.desktop_path);
  bind_opt_text(g.stmt, 5, app.icon_path);
  bind_opt_text(g.stmt, 6, app.version);
  bind_text(g.stmt, 7, app.format);
  bind_text(g.stmt, 8, app.arch);
  bind_opt_text(g.stmt, 9, app.wm_class);
  bind_opt_text(g.stmt, 10, app.comment);
  bind_opt_text(g.stmt, 11, app.categories);
  bind_opt_text(g.stmt, 12, app.symlink_path);
  bind_opt_text(g.stmt, 13, app.sha256);
  sqlite3_bind_int64(g.stmt, 14, static_cast<sqlite3_int64>(app.size_bytes));
  bind_opt_text(g.stmt, 15, app.backup_path);
  bind_opt_text(g.stmt, 16, app.backup_version);
  bind_opt_text(g.stmt, 17, app.backup_sha256);
  sqlite3_bind_int64(g.stmt, 18, app.hidden ? 1 : 0);
  bind_text(g.stmt, 19, app.created_at);
  bind_text(g.stmt, 20, app.updated_at);
  sqlite3_bind_int64(g.stmt, 21, app.favorite ? 1 : 0);
  bind_opt_text(g.stmt, 22, app.custom_name);
  sqlite3_bind_int64(g.stmt, 23, static_cast<sqlite3_int64>(app.file_mtime));
  bind_opt_text(g.stmt, 24, app.last_launched_at);
  sqlite3_bind_int64(g.stmt, 25, static_cast<sqlite3_int64>(app.launch_count));

  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<std::optional<AppRecord>, std::string> Database::get_app(std::string_view id) const {
  static constexpr const char* kSql =
      "SELECT id, name, file_path, desktop_path, icon_path, version, format, arch,"
      " wm_class, comment, categories, symlink_path, sha256, size_bytes,"
      " backup_path, backup_version, backup_sha256, hidden, created_at, updated_at, favorite,"
      " custom_name, file_mtime, last_launched_at, launch_count"
      " FROM apps WHERE id = ?1";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  int rc = sqlite3_step(g.stmt);
  if (rc == SQLITE_ROW) return row_to_app(g.stmt);
  if (rc == SQLITE_DONE) return std::nullopt;
  return std::unexpected(sqlite3_errmsg(conn_));
}

std::expected<std::optional<AppRecord>, std::string>
Database::find_app_by_file_path(std::string_view path) const {
  static constexpr const char* kSql =
      "SELECT id, name, file_path, desktop_path, icon_path, version, format, arch,"
      " wm_class, comment, categories, symlink_path, sha256, size_bytes,"
      " backup_path, backup_version, backup_sha256, hidden, created_at, updated_at, favorite,"
      " custom_name, file_mtime, last_launched_at, launch_count"
      " FROM apps WHERE file_path = ?1";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, path);
  int rc = sqlite3_step(g.stmt);
  if (rc == SQLITE_ROW) return row_to_app(g.stmt);
  if (rc == SQLITE_DONE) return std::nullopt;
  return std::unexpected(sqlite3_errmsg(conn_));
}

std::expected<std::optional<AppRecord>, std::string>
Database::find_app_by_target(std::string_view target) const {
  auto direct = get_app(target);
  if (!direct) return std::unexpected(direct.error());
  if (*direct) return *direct;

  auto all = list_apps(true);
  if (!all) return std::unexpected(all.error());
  std::string low = to_lower_ascii(target);
  for (const auto& a : *all) {
    if (to_lower_ascii(a.id) == low) return a;
  }
  for (const auto& a : *all) {
    if (to_lower_ascii(a.name) == low) return a;
  }
  for (const auto& a : *all) {
    if (a.file_path == target) return a;
  }
  return std::nullopt;
}

// The bar does not need launch profiles, desktop files or a scan of /proc.
std::expected<LibraryCounts, std::string> Database::library_counts() const {
  StmtGuard g;
  constexpr auto sql =
      "SELECT a.hidden,a.version,a.sha256,u.available_version,u.available_digest,u.tag_prefix,COALESCE(u.pinned,0) FROM apps a "
      "LEFT JOIN update_sources u ON u.app_id=a.id";
  if (sqlite3_prepare_v2(conn_, sql, -1, &g.stmt, nullptr) != SQLITE_OK)
    return std::unexpected(sqlite3_errmsg(conn_));
  LibraryCounts counts;
  int rc;
  while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) {
    ++counts.total;
    if (sqlite3_column_int(g.stmt, 0)) { ++counts.hidden; continue; }
    if (sqlite3_column_int(g.stmt, 6)) continue;
    auto cur_ver = col_opt_text(g.stmt, 1);
    auto cur_sha = col_opt_text(g.stmt, 2);
    auto avail_ver = col_opt_text(g.stmt, 3);
    auto avail_dig = col_opt_text(g.stmt, 4);
    auto tag_pfx = col_opt_text(g.stmt, 5);
    if (avail_ver) {
      auto st = evaluate_update_status(cur_ver, cur_sha, *avail_ver, avail_dig, tag_pfx);
      if (st.available) ++counts.updates;
    }
  }
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return counts;
}

std::expected<std::vector<AppRecord>, std::string> Database::list_apps(bool include_hidden) const {
  const char* sql =
      include_hidden
          ? "SELECT id, name, file_path, desktop_path, icon_path, version, format, arch,"
            " wm_class, comment, categories, symlink_path, sha256, size_bytes,"
            " backup_path, backup_version, backup_sha256, hidden, created_at, updated_at, favorite,"
            " custom_name, file_mtime, last_launched_at, launch_count"
            " FROM apps ORDER BY favorite DESC, LOWER(name) ASC"
          : "SELECT id, name, file_path, desktop_path, icon_path, version, format, arch,"
            " wm_class, comment, categories, symlink_path, sha256, size_bytes,"
            " backup_path, backup_version, backup_sha256, hidden, created_at, updated_at, favorite,"
            " custom_name, file_mtime, last_launched_at, launch_count"
            " FROM apps WHERE hidden = 0 ORDER BY favorite DESC, LOWER(name) ASC";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  std::vector<AppRecord> out;
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) {
    out.push_back(row_to_app(g.stmt));
  }
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return out;
}

std::expected<bool, std::string> Database::delete_app(std::string_view id) {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "DELETE FROM apps WHERE id = ?1", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return sqlite3_changes(conn_) > 0;
}

std::expected<void, std::string> Database::set_favorite(std::string_view id, bool favorite) {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "UPDATE apps SET favorite = ?2 WHERE id = ?1", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  sqlite3_bind_int64(g.stmt, 2, favorite ? 1 : 0);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::set_hidden(std::string_view id, bool hidden) {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "UPDATE apps SET hidden = ?2 WHERE id = ?1", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  sqlite3_bind_int64(g.stmt, 2, hidden ? 1 : 0);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::set_file_mtime(std::string_view id, int64_t mtime) {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "UPDATE apps SET file_mtime = ?2 WHERE id = ?1", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  sqlite3_bind_int64(g.stmt, 2, static_cast<sqlite3_int64>(mtime));
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::record_launch(std::string_view id) {
  StmtGuard g;
  if (sqlite3_prepare_v2(
          conn_,
          "UPDATE apps SET last_launched_at = ?2, launch_count = launch_count + 1 WHERE id = ?1",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  std::string ts = now_iso();
  bind_text(g.stmt, 2, ts);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<bool, std::string> Database::integrity_check() const {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "PRAGMA quick_check(1);", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  if (sqlite3_step(g.stmt) == SQLITE_ROW) {
    return to_lower_ascii(trim_ascii(col_text(g.stmt, 0))) == "ok";
  }
  return false;
}

std::expected<void, std::string> Database::clear_backup_metadata(std::string_view id) {
  StmtGuard g;
  static constexpr const char* kSql =
      "UPDATE apps SET backup_path = NULL, backup_version = NULL, backup_sha256 = NULL WHERE id = ?1";
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::upsert_update_source(const UpdateSource& src) {
  static constexpr const char* kSql = R"SQL(
    INSERT INTO update_sources (
      app_id, kind, repo, url, filename_glob, tag_prefix,
      allow_prereleases, allow_unverified, etag, last_checked_at, last_error,
      available_version, available_url, available_size, available_digest,
      verification, notified_version, pinned, available_notes, available_page_url
    ) VALUES (
      ?1, ?2, ?3, ?4, ?5, ?6,
      ?7, ?8, ?9, ?10, ?11,
      ?12, ?13, ?14, ?15,
      ?16, ?17, ?18, ?19, ?20
    )
    ON CONFLICT(app_id) DO UPDATE SET
      kind = excluded.kind,
      repo = excluded.repo,
      url = excluded.url,
      filename_glob = excluded.filename_glob,
      tag_prefix = excluded.tag_prefix,
      allow_prereleases = excluded.allow_prereleases,
      allow_unverified = excluded.allow_unverified,
      etag = excluded.etag,
      last_checked_at = excluded.last_checked_at,
      last_error = excluded.last_error,
      available_version = excluded.available_version,
      available_url = excluded.available_url,
      available_size = excluded.available_size,
      available_digest = excluded.available_digest,
      verification = excluded.verification,
      notified_version = excluded.notified_version,
      pinned = excluded.pinned,
      available_notes = excluded.available_notes,
      available_page_url = excluded.available_page_url
  )SQL";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, src.app_id);
  bind_text(g.stmt, 2, src.kind);
  bind_opt_text(g.stmt, 3, src.repo);
  bind_opt_text(g.stmt, 4, src.url);
  bind_opt_text(g.stmt, 5, src.filename_glob);
  bind_opt_text(g.stmt, 6, src.tag_prefix);
  sqlite3_bind_int64(g.stmt, 7, src.allow_prereleases ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 8, src.allow_unverified ? 1 : 0);
  bind_opt_text(g.stmt, 9, src.etag);
  bind_opt_text(g.stmt, 10, src.last_checked_at);
  bind_opt_text(g.stmt, 11, src.last_error);
  bind_opt_text(g.stmt, 12, src.available_version);
  bind_opt_text(g.stmt, 13, src.available_url);
  bind_opt_u64(g.stmt, 14, src.available_size);
  bind_opt_text(g.stmt, 15, src.available_digest);
  bind_opt_text(g.stmt, 16, src.verification);
  bind_opt_text(g.stmt, 17, src.notified_version);
  sqlite3_bind_int64(g.stmt, 18, src.pinned ? 1 : 0);
  bind_opt_text(g.stmt, 19, src.available_notes);
  bind_opt_text(g.stmt, 20, src.available_page_url);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<std::optional<UpdateSource>, std::string>
Database::get_update_source(std::string_view app_id) const {
  static constexpr const char* kSql =
      "SELECT app_id, kind, repo, url, filename_glob, tag_prefix,"
      " allow_prereleases, allow_unverified, etag, last_checked_at, last_error,"
      " available_version, available_url, available_size, available_digest,"
      " verification, notified_version, pinned, available_notes, available_page_url"
      " FROM update_sources WHERE app_id = ?1";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, app_id);
  int rc = sqlite3_step(g.stmt);
  if (rc == SQLITE_ROW) return row_to_source(g.stmt);
  if (rc == SQLITE_DONE) return std::nullopt;
  return std::unexpected(sqlite3_errmsg(conn_));
}

std::expected<std::map<std::string, UpdateSource>, std::string>
Database::get_all_update_sources() const {
  static constexpr const char* kSql =
      "SELECT app_id, kind, repo, url, filename_glob, tag_prefix,"
      " allow_prereleases, allow_unverified, etag, last_checked_at, last_error,"
      " available_version, available_url, available_size, available_digest,"
      " verification, notified_version, pinned, available_notes, available_page_url"
      " FROM update_sources";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  std::map<std::string, UpdateSource> out;
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) {
    UpdateSource src = row_to_source(g.stmt);
    std::string id = src.app_id;
    out.emplace(std::move(id), std::move(src));
  }
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return out;
}

std::expected<bool, std::string> Database::delete_update_source(std::string_view app_id) {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "DELETE FROM update_sources WHERE app_id = ?1", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, app_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return sqlite3_changes(conn_) > 0;
}

std::expected<void, std::string> Database::mark_notified(std::string_view app_id,
                                                         std::string_view version) {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "UPDATE update_sources SET notified_version = ?2 WHERE app_id = ?1",
                         -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, app_id);
  bind_text(g.stmt, 2, version);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::clear_available_update(std::string_view app_id) {
  StmtGuard g;
  static constexpr const char* kSql =
      "UPDATE update_sources SET available_version = NULL, available_url = NULL,"
      " available_size = NULL, available_digest = NULL, available_notes = NULL,"
      " available_page_url = NULL, verification = NULL, last_error = NULL,"
      " etag = NULL, notified_version = NULL"
      " WHERE app_id = ?1";
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, app_id);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::upsert_launch_profile(const LaunchProfile& p) {
  if (p.sandbox && !trim_ascii(p.custom_wrapper).empty())
    return std::unexpected("Bubblewrap and a custom wrapper cannot be enabled together");
  if (p.sandbox && p.portable_home)
    return std::unexpected("Bubblewrap sandbox and portable home cannot be enabled together");
  Json env_obj = Json::object();
  for (const auto& [k, v] : p.env) env_obj[k] = v;
  std::string env_json = env_obj.dump();

  static constexpr const char* kSql = R"SQL(
    INSERT INTO launch_profiles (
      app_id, args, env_json, hidpi_scale, wayland_hint,
      gamemode, mangohud, sandbox, extract_and_run, manage_symlink,
      custom_wrapper, autostart, sandbox_net, sandbox_strict_dev,
      sandbox_extra_paths, portable_home, custom_wm_class, autostart_delay
    ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18)
    ON CONFLICT(app_id) DO UPDATE SET
      args = excluded.args,
      env_json = excluded.env_json,
      hidpi_scale = excluded.hidpi_scale,
      wayland_hint = excluded.wayland_hint,
      gamemode = excluded.gamemode,
      mangohud = excluded.mangohud,
      sandbox = excluded.sandbox,
      extract_and_run = excluded.extract_and_run,
      manage_symlink = excluded.manage_symlink,
      custom_wrapper = excluded.custom_wrapper,
      autostart = excluded.autostart,
      sandbox_net = excluded.sandbox_net,
      sandbox_strict_dev = excluded.sandbox_strict_dev,
      sandbox_extra_paths = excluded.sandbox_extra_paths,
      portable_home = excluded.portable_home,
      custom_wm_class = excluded.custom_wm_class,
      autostart_delay = excluded.autostart_delay
  )SQL";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, p.app_id);
  bind_text(g.stmt, 2, p.args);
  bind_text(g.stmt, 3, env_json);
  bind_text(g.stmt, 4, p.hidpi_scale);
  bind_text(g.stmt, 5, p.wayland_hint);
  sqlite3_bind_int64(g.stmt, 6, p.gamemode ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 7, p.mangohud ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 8, p.sandbox ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 9, p.extract_and_run ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 10, 0);
  bind_text(g.stmt, 11, p.custom_wrapper);
  sqlite3_bind_int64(g.stmt, 12, p.autostart ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 13, p.sandbox_net ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 14, p.sandbox_strict_dev ? 1 : 0);
  bind_text(g.stmt, 15, p.sandbox_extra_paths);
  sqlite3_bind_int64(g.stmt, 16, p.portable_home ? 1 : 0);
  bind_text(g.stmt, 17, p.custom_wm_class);
  sqlite3_bind_int64(g.stmt, 18, static_cast<sqlite3_int64>(std::min<uint32_t>(p.autostart_delay, 300u)));
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<LaunchProfile, std::string>
Database::get_launch_profile(std::string_view app_id) const {
  static constexpr const char* kSql =
      "SELECT app_id, args, env_json, hidpi_scale, wayland_hint,"
      " gamemode, mangohud, sandbox, extract_and_run, manage_symlink,"
      " custom_wrapper, autostart, sandbox_net, sandbox_strict_dev,"
      " sandbox_extra_paths, portable_home, custom_wm_class, autostart_delay"
      " FROM launch_profiles WHERE app_id = ?1";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, app_id);
  int rc = sqlite3_step(g.stmt);
  if (rc == SQLITE_ROW) {
    LaunchProfile p;
    p.app_id = col_text(g.stmt, 0);
    p.args = col_text(g.stmt, 1);
    if (auto parsed = Json::parse(col_text(g.stmt, 2)); parsed && parsed->is_object()) {
      for (const auto& [k, v] : parsed->as_object()) {
        if (v.is_string()) p.env[k] = v.as_string();
      }
    }
    p.hidpi_scale = col_text(g.stmt, 3);
    p.wayland_hint = col_text(g.stmt, 4);
    p.gamemode = sqlite3_column_int64(g.stmt, 5) != 0;
    p.mangohud = sqlite3_column_int64(g.stmt, 6) != 0;
    p.sandbox = sqlite3_column_int64(g.stmt, 7) != 0;
    p.extract_and_run = sqlite3_column_int64(g.stmt, 8) != 0;
    p.custom_wrapper = col_text(g.stmt, 10);
    p.autostart = sqlite3_column_int64(g.stmt, 11) != 0;
    p.sandbox_net = sqlite3_column_int64(g.stmt, 12) != 0;
    p.sandbox_strict_dev = sqlite3_column_int64(g.stmt, 13) != 0;
    p.sandbox_extra_paths = col_text(g.stmt, 14);
    p.portable_home = sqlite3_column_int64(g.stmt, 15) != 0;
    p.custom_wm_class = col_text(g.stmt, 16);
    sqlite3_int64 dl = sqlite3_column_int64(g.stmt, 17);
    p.autostart_delay = dl > 0 ? static_cast<uint32_t>(std::min<sqlite3_int64>(dl, 300)) : 0u;
    return p;
  }
  if (rc == SQLITE_DONE) {
    LaunchProfile def;
    def.app_id = std::string(app_id);
    return def;
  }
  return std::unexpected(sqlite3_errmsg(conn_));
}

std::expected<std::map<std::string, LaunchProfile>, std::string>
Database::get_all_launch_profiles() const {
  static constexpr const char* kSql =
      "SELECT app_id, args, env_json, hidpi_scale, wayland_hint,"
      " gamemode, mangohud, sandbox, extract_and_run, manage_symlink,"
      " custom_wrapper, autostart, sandbox_net, sandbox_strict_dev,"
      " sandbox_extra_paths, portable_home, custom_wm_class, autostart_delay"
      " FROM launch_profiles";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  std::map<std::string, LaunchProfile> out;
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) {
    LaunchProfile p;
    p.app_id = col_text(g.stmt, 0);
    p.args = col_text(g.stmt, 1);
    if (auto parsed = Json::parse(col_text(g.stmt, 2)); parsed && parsed->is_object()) {
      for (const auto& [k, v] : parsed->as_object()) {
        if (v.is_string()) p.env[k] = v.as_string();
      }
    }
    p.hidpi_scale = col_text(g.stmt, 3);
    p.wayland_hint = col_text(g.stmt, 4);
    p.gamemode = sqlite3_column_int64(g.stmt, 5) != 0;
    p.mangohud = sqlite3_column_int64(g.stmt, 6) != 0;
    p.sandbox = sqlite3_column_int64(g.stmt, 7) != 0;
    p.extract_and_run = sqlite3_column_int64(g.stmt, 8) != 0;
    p.custom_wrapper = col_text(g.stmt, 10);
    p.autostart = sqlite3_column_int64(g.stmt, 11) != 0;
    p.sandbox_net = sqlite3_column_int64(g.stmt, 12) != 0;
    p.sandbox_strict_dev = sqlite3_column_int64(g.stmt, 13) != 0;
    p.sandbox_extra_paths = col_text(g.stmt, 14);
    p.portable_home = sqlite3_column_int64(g.stmt, 15) != 0;
    p.custom_wm_class = col_text(g.stmt, 16);
    sqlite3_int64 dl = sqlite3_column_int64(g.stmt, 17);
    p.autostart_delay = dl > 0 ? static_cast<uint32_t>(std::min<sqlite3_int64>(dl, 300)) : 0u;
    std::string id = p.app_id;
    out.emplace(std::move(id), std::move(p));
  }
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return out;
}

std::expected<Settings, std::string> Database::get_settings(const Paths& paths) const {
  Settings s = Settings::defaults(paths);
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "SELECT key, value FROM settings", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  int rc;
  while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) {
    std::string k = col_text(g.stmt, 0);
    std::string v = col_text(g.stmt, 1);
    if (k == "appimages_dir" && !v.empty()) s.appimages_dir = v;
    else if (k == "auto_check_enabled") s.auto_check_enabled = parse_bool_str(v, s.auto_check_enabled);
    else if (k == "check_interval_minutes") {
      uint32_t n = 0;
      auto res = std::from_chars(v.data(), v.data() + v.size(), n);
      if (res.ec == std::errc{}) s.check_interval_minutes = std::clamp(n, 5u, 10080u);
    } else if (k == "move_on_integrate") s.move_on_integrate = parse_bool_str(v, s.move_on_integrate);
    else if (k == "keep_backup") s.keep_backup = parse_bool_str(v, s.keep_backup);
    else if (k == "watch_folder") s.watch_folder = parse_bool_str(v, s.watch_folder);
    else if (k == "notify_updates") s.notify_updates = parse_bool_str(v, s.notify_updates);
    else if (k == "auto_update_verified") s.auto_update_verified = parse_bool_str(v, s.auto_update_verified);
  }
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return s;
}

std::expected<void, std::string> Database::set_setting(std::string_view key,
                                                       std::string_view value) {
  StmtGuard g;
  static constexpr const char* kSql =
      "INSERT INTO settings (key, value) VALUES (?1, ?2)"
      " ON CONFLICT(key) DO UPDATE SET value = excluded.value";
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  bind_text(g.stmt, 1, key);
  bind_text(g.stmt, 2, value);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return {};
}

std::expected<void, std::string> Database::save_settings(const Settings& s) {
  auto bstr = [](bool b) -> std::string_view { return b ? "true" : "false"; };
  if (auto ok = exec_sql("BEGIN IMMEDIATE"); !ok) return ok;
  for (auto [k, v] : std::vector<std::pair<std::string_view, std::string>>{
           {"appimages_dir", s.appimages_dir},
           {"auto_check_enabled", std::string(bstr(s.auto_check_enabled))},
           {"check_interval_minutes", std::to_string(s.check_interval_minutes)},
           {"move_on_integrate", std::string(bstr(s.move_on_integrate))},
           {"keep_backup", std::string(bstr(s.keep_backup))},
           {"watch_folder", std::string(bstr(s.watch_folder))},
           {"notify_updates", std::string(bstr(s.notify_updates))},
           {"auto_update_verified", std::string(bstr(s.auto_update_verified))},
       }) {
    if (auto ok = set_setting(k, v); !ok) {
      (void)exec_sql("ROLLBACK");
      return ok;
    }
  }
  auto ok = exec_sql("COMMIT");
  if (!ok) {
    (void)exec_sql("ROLLBACK");
    return ok;
  }
  return {};
}

AppView Database::build_app_view(AppRecord app,
                                 std::vector<uint32_t> running_pids,
                                 std::optional<UpdateSource> src,
                                 LaunchProfile prof) const {
  AppView v;
  std::optional<std::string_view> tp =
      (src.has_value() && src->tag_prefix)
          ? std::optional<std::string_view>(*src->tag_prefix)
          : std::nullopt;
  if (src && src->available_version && !src->pinned) {
    auto st = evaluate_update_status(
        app.version, app.sha256, src->available_version, src->available_digest, tp);
    v.update_available = st.available;
    v.version_differs = st.version_differs;
  }

  std::error_code ec;
  v.can_rollback = app.backup_path.has_value() && fs::is_regular_file(*app.backup_path, ec);
  struct stat app_st{};
  if (::stat(app.file_path.c_str(), &app_st) == 0 && S_ISREG(app_st.st_mode)) {
    v.file_exists = true;
    if (app_st.st_size >= 0) app.size_bytes = static_cast<uint64_t>(app_st.st_size);
  } else {
    v.file_exists = false;
  }
  if (fs::is_regular_file(app.desktop_path, ec)) {
    std::ifstream din(app.desktop_path, std::ios::binary | std::ios::ate);
    if (din) {
      std::streampos sz = din.tellg();
      if (sz > 0 && sz <= 512 * 1024) {
        std::string txt(static_cast<size_t>(sz), '\0');
        din.seekg(0);
        if (din.read(txt.data(), sz) && txt.find("[Desktop Action ") != std::string::npos) {
          if (auto df = DesktopFile::parse(txt); df) {
            v.actions = df->list_actions();
          }
        }
      }
    }
  }
  v.running = !running_pids.empty();
  v.pids = std::move(running_pids);
  v.app = std::move(app);
  v.update_source = std::move(src);
  v.launch_profile = std::move(prof);
  return v;
}

std::expected<AppView, std::string> Database::build_app_view(AppRecord app,
                                                             std::vector<uint32_t> running_pids) const {
  auto src = get_update_source(app.id);
  if (!src) return std::unexpected(src.error());
  auto prof = get_launch_profile(app.id);
  if (!prof) return std::unexpected(prof.error());
  return build_app_view(std::move(app), std::move(running_pids), std::move(*src), std::move(*prof));
}

std::optional<std::string> Database::latest_checked_at() const {
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, "SELECT MAX(last_checked_at) FROM update_sources", -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::nullopt;
  }
  if (sqlite3_step(g.stmt) == SQLITE_ROW) {
    return col_opt_text(g.stmt, 0);
  }
  return std::nullopt;
}

} // namespace capsule
