#include "db.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <fcntl.h>
#include <sys/file.h>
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
  sqlite3_bind_text(st, idx, s.data(), static_cast<int>(s.size()), SQLITE_TRANSIENT);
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

std::optional<std::string> extract_repo_from_url(std::string_view url, std::string_view marker) {
  size_t pos = url.find(marker);
  if (pos == std::string_view::npos) return std::nullopt;
  std::string_view rest = url.substr(pos + marker.size());
  size_t s1 = rest.find('/');
  if (s1 == std::string_view::npos || s1 == 0) return std::nullopt;
  std::string_view owner = rest.substr(0, s1);
  std::string_view rem = rest.substr(s1 + 1);
  size_t s2 = rem.find('/');
  std::string repo(s2 == std::string_view::npos ? rem : rem.substr(0, s2));
  if (repo.ends_with(".git")) repo.resize(repo.size() - 4);
  if (repo.empty()) return std::nullopt;
  return std::string(owner) + "/" + repo;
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

Json UpdateHistoryEntry::to_json() const {
  Json j = Json::object();
  j["id"] = id;
  j["app_id"] = app_id;
  j["from_version"] = Json::from_optional(from_version);
  j["to_version"] = Json::from_optional(to_version);
  j["verification"] = verification;
  j["used_delta"] = used_delta;
  j["bytes_downloaded"] = bytes_downloaded;
  j["bytes_saved"] = bytes_saved;
  j["created_at"] = created_at;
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
  j["manage_symlink"] = manage_symlink;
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
  j["create_symlinks"] = create_symlinks;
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
  if (init.fd < 0 || ::flock(init.fd, LOCK_EX) != 0) return std::unexpected("cannot lock database initialization");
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
    if (user_ver >= 5) return {};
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
    if (auto ok = exec_sql(R"SQL(
      CREATE TABLE IF NOT EXISTS catalog_entries (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        name TEXT NOT NULL,
        description TEXT NOT NULL DEFAULT '',
        categories TEXT NOT NULL DEFAULT '',
        github TEXT,
        download_url TEXT,
        homepage TEXT,
        install_target TEXT NOT NULL
      );
      CREATE INDEX IF NOT EXISTS idx_catalog_name ON catalog_entries(LOWER(name));
    )SQL"); !ok) {
      return fail_rollback(ok.error());
    }
    (void)exec_sql(
        "CREATE VIRTUAL TABLE IF NOT EXISTS catalog_fts USING fts5("
        "name, description, categories, github, content='catalog_entries', content_rowid='id', tokenize='trigram');");
  }
  if (user_ver < 4) {
    if (auto ok = exec_sql(R"SQL(
      CREATE TABLE IF NOT EXISTS update_history (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        app_id TEXT NOT NULL,
        from_version TEXT,
        to_version TEXT,
        verification TEXT NOT NULL DEFAULT 'none',
        used_delta INTEGER NOT NULL DEFAULT 0,
        bytes_downloaded INTEGER NOT NULL DEFAULT 0,
        bytes_saved INTEGER NOT NULL DEFAULT 0,
        created_at TEXT NOT NULL
      );
      CREATE INDEX IF NOT EXISTS idx_update_history_app ON update_history(app_id, id DESC);
    )SQL"); !ok) {
      return fail_rollback(ok.error());
    }
  }
  if (user_ver < 5) {
    if (auto ok = exec_sql("DELETE FROM settings WHERE key = 'catalog_synced_mtime';"); !ok) {
      return fail_rollback(ok.error());
    }
  }
  if (auto ok = exec_sql("PRAGMA user_version=5; COMMIT;"); !ok) {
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
      last_launched_at = COALESCE(excluded.last_launched_at, apps.last_launched_at),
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

std::expected<void, std::string> Database::replace_catalog_entries(const std::vector<CatalogRow>& rows,
                                                                   int64_t synced_mtime) {
  if (auto ok = exec_sql("BEGIN IMMEDIATE"); !ok) return ok;
  auto fail = [&](std::string err) -> std::expected<void, std::string> {
    (void)exec_sql("ROLLBACK");
    return std::unexpected(std::move(err));
  };
  if (auto ok = exec_sql("DELETE FROM catalog_entries;"); !ok) return fail(ok.error());
  StmtGuard ins;
  if (sqlite3_prepare_v2(
          conn_,
          "INSERT INTO catalog_entries (name, description, categories, github, download_url, homepage, install_target)"
          " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)",
          -1, &ins.stmt, nullptr) != SQLITE_OK) {
    return fail(sqlite3_errmsg(conn_));
  }
  for (const auto& r : rows) {
    sqlite3_reset(ins.stmt);
    sqlite3_clear_bindings(ins.stmt);
    bind_text(ins.stmt, 1, r.name);
    bind_text(ins.stmt, 2, r.description);
    bind_text(ins.stmt, 3, r.categories);
    bind_opt_text(ins.stmt, 4, r.github);
    bind_opt_text(ins.stmt, 5, r.download_url);
    bind_opt_text(ins.stmt, 6, r.homepage);
    bind_text(ins.stmt, 7, r.install_target);
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) return fail(sqlite3_errmsg(conn_));
  }
  (void)exec_sql("INSERT INTO catalog_fts(catalog_fts) VALUES('rebuild');");
  StmtGuard meta;
  if (sqlite3_prepare_v2(
          conn_,
          "INSERT INTO settings (key, value) VALUES ('catalog_synced_mtime', ?1)"
          " ON CONFLICT(key) DO UPDATE SET value = excluded.value",
          -1, &meta.stmt, nullptr) != SQLITE_OK) {
    return fail(sqlite3_errmsg(conn_));
  }
  std::string ms = std::to_string(synced_mtime);
  bind_text(meta.stmt, 1, ms);
  if (sqlite3_step(meta.stmt) != SQLITE_DONE) return fail(sqlite3_errmsg(conn_));
  if (auto ok = exec_sql("COMMIT;"); !ok) return fail(ok.error());
  return {};
}

int64_t Database::catalog_synced_mtime() const {
  StmtGuard g;
  if (sqlite3_prepare_v2(
          conn_,
          "SELECT value FROM settings WHERE key = 'catalog_synced_mtime'",
          -1, &g.stmt, nullptr) != SQLITE_OK) {
    return 0;
  }
  if (sqlite3_step(g.stmt) != SQLITE_ROW) return 0;
  std::string v = col_text(g.stmt, 0);
  int64_t out = 0;
  auto r = std::from_chars(v.data(), v.data() + v.size(), out);
  return (r.ec == std::errc{} && r.ptr == v.data() + v.size()) ? out : 0;
}

std::expected<std::vector<CatalogRow>, std::string> Database::search_catalog_index(
    std::string_view query,
    size_t limit,
    std::optional<std::string_view> category,
    size_t offset) const {
  size_t lim = std::clamp<size_t>(limit, 1, 100);
  size_t off = std::min<size_t>(offset, 10000);
  auto escape_like = [](std::string_view raw) {
    std::string esc;
    esc.reserve(raw.size());
    for (char ch : raw) {
      if (ch == '\\' || ch == '%' || ch == '_') esc.push_back('\\');
      esc.push_back(ch);
    }
    return esc;
  };
  std::string q = to_lower_ascii(trim_ascii(query));
  std::string q_esc = escape_like(q);
  std::string cat = category ? to_lower_ascii(trim_ascii(*category)) : "";
  std::string cat_pat = cat.empty() ? "" : ("%," + escape_like(cat) + ",%");
  std::vector<CatalogRow> out;

  auto read_row = [](sqlite3_stmt* st) {
    CatalogRow r;
    r.name = col_text(st, 0);
    r.description = col_text(st, 1);
    r.categories = col_text(st, 2);
    r.github = col_opt_text(st, 3);
    r.download_url = col_opt_text(st, 4);
    r.homepage = col_opt_text(st, 5);
    r.install_target = col_text(st, 6);
    return r;
  };

  if (q.empty()) {
    StmtGuard g;
    const char* sql = cat.empty()
                          ? "SELECT name, description, categories, github, download_url, homepage, install_target"
                            " FROM catalog_entries"
                            " ORDER BY"
                            "   CASE WHEN github IS NOT NULL AND TRIM(description) != '' AND SUBSTR(LOWER(name),1,1) BETWEEN 'a' AND 'z' THEN 0"
                            "        WHEN github IS NOT NULL AND TRIM(description) != '' THEN 1"
                            "        WHEN github IS NOT NULL THEN 2"
                            "        ELSE 3 END,"
                            "   LOWER(name) ASC LIMIT ?1 OFFSET ?2"
                          : "SELECT name, description, categories, github, download_url, homepage, install_target"
                            " FROM catalog_entries"
                            " WHERE (',' || LOWER(categories) || ',') LIKE ?2 ESCAPE '\\'"
                            " ORDER BY"
                            "   CASE WHEN github IS NOT NULL AND TRIM(description) != '' AND SUBSTR(LOWER(name),1,1) BETWEEN 'a' AND 'z' THEN 0"
                            "        WHEN github IS NOT NULL AND TRIM(description) != '' THEN 1"
                            "        WHEN github IS NOT NULL THEN 2"
                            "        ELSE 3 END,"
                            "   LOWER(name) ASC LIMIT ?1 OFFSET ?3";
    if (sqlite3_prepare_v2(conn_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
      return std::unexpected(sqlite3_errmsg(conn_));
    }
    sqlite3_bind_int64(g.stmt, 1, static_cast<sqlite3_int64>(lim));
    if (cat.empty()) {
      sqlite3_bind_int64(g.stmt, 2, static_cast<sqlite3_int64>(off));
    } else {
      bind_text(g.stmt, 2, cat_pat);
      sqlite3_bind_int64(g.stmt, 3, static_cast<sqlite3_int64>(off));
    }
    int rc = SQLITE_OK;
    while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) out.push_back(read_row(g.stmt));
    if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
    return out;
  }

  std::string fts_expr;
  bool all_trigram_ready = std::all_of(q.begin(), q.end(), [](char c) {
    return static_cast<unsigned char>(c) < 0x80;
  });
  size_t pos = 0;
  while (all_trigram_ready && pos < q.size()) {
    while (pos < q.size() && !std::isalnum(static_cast<unsigned char>(q[pos]))) ++pos;
    size_t st = pos;
    while (pos < q.size() && std::isalnum(static_cast<unsigned char>(q[pos]))) ++pos;
    if (pos > st) {
      if (pos - st < 3) { all_trigram_ready = false; break; }
      if (!fts_expr.empty()) fts_expr += " AND ";
      fts_expr += "\"";
      fts_expr.append(q.data() + st, pos - st);
      fts_expr += "\"";
    }
  }

  if (all_trigram_ready && !fts_expr.empty()) {
    StmtGuard g;
    const char* fts_sql =
        cat.empty()
            ? "SELECT c.name, c.description, c.categories, c.github, c.download_url, c.homepage, c.install_target"
              " FROM catalog_fts f JOIN catalog_entries c ON c.id = f.rowid"
              " WHERE catalog_fts MATCH ?1"
              " ORDER BY"
              "   CASE WHEN LOWER(c.name) = ?2 THEN 0"
              "        WHEN LOWER(c.name) LIKE ?3 ESCAPE '\\' THEN 1"
              "        WHEN LOWER(c.name) LIKE ?4 ESCAPE '\\' THEN 2"
              "        ELSE 3 END,"
              "   CASE WHEN c.github IS NOT NULL THEN 0 ELSE 1 END,"
              "   bm25(catalog_fts), LOWER(c.name) ASC"
              " LIMIT ?5 OFFSET ?6"
            : "SELECT c.name, c.description, c.categories, c.github, c.download_url, c.homepage, c.install_target"
              " FROM catalog_fts f JOIN catalog_entries c ON c.id = f.rowid"
              " WHERE catalog_fts MATCH ?1 AND (',' || LOWER(c.categories) || ',') LIKE ?6 ESCAPE '\\'"
              " ORDER BY"
              "   CASE WHEN LOWER(c.name) = ?2 THEN 0"
              "        WHEN LOWER(c.name) LIKE ?3 ESCAPE '\\' THEN 1"
              "        WHEN LOWER(c.name) LIKE ?4 ESCAPE '\\' THEN 2"
              "        ELSE 3 END,"
              "   CASE WHEN c.github IS NOT NULL THEN 0 ELSE 1 END,"
              "   bm25(catalog_fts), LOWER(c.name) ASC"
              " LIMIT ?5 OFFSET ?7";
    if (sqlite3_prepare_v2(conn_, fts_sql, -1, &g.stmt, nullptr) == SQLITE_OK) {
      std::string pfx = q_esc + "%";
      std::string sub = "%" + q_esc + "%";
      bind_text(g.stmt, 1, fts_expr);
      bind_text(g.stmt, 2, q);
      bind_text(g.stmt, 3, pfx);
      bind_text(g.stmt, 4, sub);
      sqlite3_bind_int64(g.stmt, 5, static_cast<sqlite3_int64>(lim));
      if (cat.empty()) {
        sqlite3_bind_int64(g.stmt, 6, static_cast<sqlite3_int64>(off));
      } else {
        bind_text(g.stmt, 6, cat_pat);
        sqlite3_bind_int64(g.stmt, 7, static_cast<sqlite3_int64>(off));
      }
      int rc = SQLITE_OK;
      while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) out.push_back(read_row(g.stmt));
      if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
      if (!out.empty() || off > 0) return out;
    }
  }

  StmtGuard fb;
  const char* like_sql =
      cat.empty()
          ? "SELECT name, description, categories, github, download_url, homepage, install_target"
            " FROM catalog_entries"
            " WHERE LOWER(name) LIKE ?1 ESCAPE '\\' OR LOWER(description) LIKE ?1 ESCAPE '\\' OR LOWER(categories) LIKE ?1 ESCAPE '\\' OR LOWER(COALESCE(github,'')) LIKE ?1 ESCAPE '\\' OR LOWER(install_target) LIKE ?1 ESCAPE '\\'"
            " ORDER BY"
            "   CASE WHEN LOWER(name) = ?2 THEN 0"
            "        WHEN LOWER(name) LIKE ?3 ESCAPE '\\' THEN 1"
            "        WHEN LOWER(name) LIKE ?1 ESCAPE '\\' THEN 2"
            "        ELSE 3 END,"
            "   CASE WHEN github IS NOT NULL THEN 0 ELSE 1 END,"
            "   LOWER(name) ASC"
            " LIMIT ?4 OFFSET ?5"
          : "SELECT name, description, categories, github, download_url, homepage, install_target"
            " FROM catalog_entries"
            " WHERE (LOWER(name) LIKE ?1 ESCAPE '\\' OR LOWER(description) LIKE ?1 ESCAPE '\\' OR LOWER(categories) LIKE ?1 ESCAPE '\\' OR LOWER(COALESCE(github,'')) LIKE ?1 ESCAPE '\\' OR LOWER(install_target) LIKE ?1 ESCAPE '\\')"
            "   AND (',' || LOWER(categories) || ',') LIKE ?5 ESCAPE '\\'"
            " ORDER BY"
            "   CASE WHEN LOWER(name) = ?2 THEN 0"
            "        WHEN LOWER(name) LIKE ?3 ESCAPE '\\' THEN 1"
            "        WHEN LOWER(name) LIKE ?1 ESCAPE '\\' THEN 2"
            "        ELSE 3 END,"
            "   CASE WHEN github IS NOT NULL THEN 0 ELSE 1 END,"
            "   LOWER(name) ASC"
            " LIMIT ?4 OFFSET ?6";
  if (sqlite3_prepare_v2(conn_, like_sql, -1, &fb.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  std::string sub = "%" + q_esc + "%";
  std::string pfx = q_esc + "%";
  bind_text(fb.stmt, 1, sub);
  bind_text(fb.stmt, 2, q);
  bind_text(fb.stmt, 3, pfx);
  sqlite3_bind_int64(fb.stmt, 4, static_cast<sqlite3_int64>(lim));
  if (cat.empty()) {
    sqlite3_bind_int64(fb.stmt, 5, static_cast<sqlite3_int64>(off));
  } else {
    bind_text(fb.stmt, 5, cat_pat);
    sqlite3_bind_int64(fb.stmt, 6, static_cast<sqlite3_int64>(off));
  }
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(fb.stmt)) == SQLITE_ROW) out.push_back(read_row(fb.stmt));
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return out;
}

std::expected<void, std::string> Database::record_update_history(const UpdateHistoryEntry& entry) {
  static constexpr const char* kSql =
      "INSERT INTO update_history (app_id, from_version, to_version, verification, used_delta,"
      " bytes_downloaded, bytes_saved, created_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, kSql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  std::string ts = entry.created_at.empty() ? now_iso() : entry.created_at;
  bind_text(g.stmt, 1, entry.app_id);
  bind_opt_text(g.stmt, 2, entry.from_version);
  bind_opt_text(g.stmt, 3, entry.to_version);
  bind_text(g.stmt, 4, entry.verification);
  sqlite3_bind_int64(g.stmt, 5, entry.used_delta ? 1 : 0);
  sqlite3_bind_int64(g.stmt, 6, static_cast<sqlite3_int64>(entry.bytes_downloaded));
  sqlite3_bind_int64(g.stmt, 7, static_cast<sqlite3_int64>(entry.bytes_saved));
  bind_text(g.stmt, 8, ts);
  if (sqlite3_step(g.stmt) != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  (void)exec_sql(
      "DELETE FROM update_history WHERE id NOT IN ("
      "SELECT id FROM update_history ORDER BY id DESC LIMIT 500);");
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

std::expected<std::vector<UpdateHistoryEntry>, std::string> Database::list_update_history(
    std::optional<std::string_view> app_id, size_t limit) const {
  size_t lim = std::clamp<size_t>(limit, 1, 200);
  const char* sql = app_id && !app_id->empty()
                        ? "SELECT id, app_id, from_version, to_version, verification, used_delta,"
                          " bytes_downloaded, bytes_saved, created_at FROM update_history"
                          " WHERE app_id = ?1 ORDER BY id DESC LIMIT ?2"
                        : "SELECT id, app_id, from_version, to_version, verification, used_delta,"
                          " bytes_downloaded, bytes_saved, created_at FROM update_history"
                          " ORDER BY id DESC LIMIT ?1";
  StmtGuard g;
  if (sqlite3_prepare_v2(conn_, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
    return std::unexpected(sqlite3_errmsg(conn_));
  }
  if (app_id && !app_id->empty()) {
    bind_text(g.stmt, 1, *app_id);
    sqlite3_bind_int64(g.stmt, 2, static_cast<sqlite3_int64>(lim));
  } else {
    sqlite3_bind_int64(g.stmt, 1, static_cast<sqlite3_int64>(lim));
  }
  std::vector<UpdateHistoryEntry> out;
  int rc = SQLITE_OK;
  while ((rc = sqlite3_step(g.stmt)) == SQLITE_ROW) {
    UpdateHistoryEntry e;
    e.id = sqlite3_column_int64(g.stmt, 0);
    e.app_id = col_text(g.stmt, 1);
    e.from_version = col_opt_text(g.stmt, 2);
    e.to_version = col_opt_text(g.stmt, 3);
    e.verification = col_text(g.stmt, 4);
    e.used_delta = sqlite3_column_int64(g.stmt, 5) != 0;
    sqlite3_int64 dl = sqlite3_column_int64(g.stmt, 6);
    sqlite3_int64 sv = sqlite3_column_int64(g.stmt, 7);
    e.bytes_downloaded = dl > 0 ? static_cast<uint64_t>(dl) : 0ULL;
    e.bytes_saved = sv > 0 ? static_cast<uint64_t>(sv) : 0ULL;
    e.created_at = col_text(g.stmt, 8);
    out.push_back(std::move(e));
  }
  if (rc != SQLITE_DONE) return std::unexpected(sqlite3_errmsg(conn_));
  return out;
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
  sqlite3_bind_int64(g.stmt, 10, p.manage_symlink ? 1 : 0);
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
    p.manage_symlink = sqlite3_column_int64(g.stmt, 9) != 0;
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
    p.manage_symlink = sqlite3_column_int64(g.stmt, 9) != 0;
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
    else if (k == "create_symlinks") s.create_symlinks = parse_bool_str(v, s.create_symlinks);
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
           {"create_symlinks", std::string(bstr(s.create_symlinks))},
           {"watch_folder", std::string(bstr(s.watch_folder))},
           {"notify_updates", std::string(bstr(s.notify_updates))},
           {"auto_update_verified", std::string(bstr(s.auto_update_verified))},
       }) {
    if (auto ok = set_setting(k, v); !ok) {
      (void)exec_sql("ROLLBACK");
      return ok;
    }
  }
  return exec_sql("COMMIT");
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
  v.file_exists = fs::is_regular_file(app.file_path, ec);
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

std::vector<LegacyAppEntry> parse_legacy_glasschan_ini(std::string_view content) {
  // Maintain insertion order while merging paired [app.<hash>] and [app.<hash>.update_manager] sections.
  std::vector<std::string> order;
  std::map<std::string, LegacyAppEntry> by_key;
  LegacyAppEntry* current = nullptr;

  auto strip_field_codes = [](std::string_view raw_args) -> std::string {
    std::string out;
    size_t i = 0;
    while (i < raw_args.size()) {
      while (i < raw_args.size() && std::isspace(static_cast<unsigned char>(raw_args[i]))) ++i;
      size_t st = i;
      while (i < raw_args.size() && !std::isspace(static_cast<unsigned char>(raw_args[i]))) ++i;
      std::string_view tok = raw_args.substr(st, i - st);
      if (tok.empty() || tok == "%u" || tok == "%U" || tok == "%f" || tok == "%F") continue;
      if (!out.empty()) out.push_back(' ');
      out.append(tok);
    }
    return out;
  };

  size_t pos = 0;
  while (pos <= content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view raw = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    std::string line = trim_ascii(raw);

    if (!line.empty() && line.front() != '#' && line.front() != ';') {
      if (line.front() == '[' && line.back() == ']' && line.size() > 2) {
        current = nullptr;
        std::string sec = trim_ascii(std::string_view(line).substr(1, line.size() - 2));
        if (sec != "settings" && sec != "general") {
          if (sec.starts_with("app.")) sec.erase(0, 4);
          else if (sec.starts_with("app:")) sec.erase(0, 4);
          if (sec.ends_with(".update_manager")) {
            sec.resize(sec.size() - std::string_view(".update_manager").size());
          }
          auto [it, inserted] = by_key.try_emplace(sec, LegacyAppEntry{.section_key = sec});
          if (inserted) order.push_back(sec);
          current = &it->second;
        }
      } else if (current) {
        size_t eq = line.find('=');
        if (eq != std::string::npos) {
          std::string k = to_lower_ascii(trim_ascii(std::string_view(line).substr(0, eq)));
          std::string v = trim_ascii(std::string_view(line).substr(eq + 1));
          if (!v.empty()) {
            if (k == "name") {
              current->name = v;
            } else if (k == "appimage_path" || k == "file_path") {
              current->appimage_path = v;
            } else if (k == "desktop_file_path") {
              current->desktop_file_path = v;
            } else if (k == "icon_path") {
              current->icon_path = v;
            } else if (k == "manager") {
              std::string low = to_lower_ascii(v);
              if (low.find("github") != std::string::npos) current->source_kind = "github";
              else if (low.find("gitlab") != std::string::npos) current->source_kind = "gitlab";
              else if (low.find("codeberg") != std::string::npos) current->source_kind = "codeberg";
              else if (low.find("forgejo") != std::string::npos) current->source_kind = "forgejo";
              else if (low.find("zsync") != std::string::npos) current->source_kind = "zsync";
              else if (low.find("static") != std::string::npos) current->source_kind = "static";
            } else if (k == "update_source" || k == "source" || k == "provider") {
              std::string low = to_lower_ascii(v);
              if (low.starts_with("github:")) {
                current->source_kind = "github";
                current->repo = trim_ascii(std::string_view(v).substr(7));
              } else if (low.starts_with("gitlab:")) {
                current->source_kind = "gitlab";
                current->repo = trim_ascii(std::string_view(v).substr(7));
              } else if (low.starts_with("codeberg:")) {
                current->source_kind = "codeberg";
                current->repo = trim_ascii(std::string_view(v).substr(9));
              } else if (low.starts_with("zsync:")) {
                current->source_kind = "zsync";
                current->url = trim_ascii(std::string_view(v).substr(6));
              } else if (low.starts_with("static:")) {
                current->source_kind = "static";
                current->url = trim_ascii(std::string_view(v).substr(7));
              } else {
                current->source_kind = low;
              }
            } else if (k == "repo" || k == "update_repo" || k == "github_repo") {
              current->repo = v;
              if (!current->source_kind) current->source_kind = "github";
            } else if (k == "url" || k == "update_url") {
              if (v.find("github.com/") != std::string::npos && !current->repo) {
                if (auto r = extract_repo_from_url(v, "github.com/"); r) {
                  current->source_kind = "github";
                  current->repo = *r;
                }
              } else {
                current->url = v;
              }
            } else if (k == "glob" || k == "asset_glob" || k == "update_glob" ||
                       k == "filename_glob" || k == "repo_filename") {
              current->glob = v;
            } else if (k == "allow_prereleases" || k == "prereleases" || k == "prerelease") {
              current->allow_prereleases = parse_bool_str(v, false);
            } else if (k == "allow_unverified") {
              current->allow_unverified = parse_bool_str(v, false);
            } else if (k == "args" || k == "launch_args" || k == "default_exec_arguments") {
              std::string clean = strip_field_codes(v);
              if (!clean.empty()) current->args = clean;
            } else if (k == "hidpi" || k == "hidpi_scale") {
              current->hidpi = v;
            } else if (k == "env") {
              size_t p = 0;
              while (p < v.size()) {
                while (p < v.size() && std::isspace(static_cast<unsigned char>(v[p]))) ++p;
                size_t st = p;
                while (p < v.size() && !std::isspace(static_cast<unsigned char>(v[p]))) ++p;
                std::string_view pair = std::string_view(v).substr(st, p - st);
                if (size_t e = pair.find('='); e != std::string_view::npos && e > 0) {
                  current->env[std::string(pair.substr(0, e))] = std::string(pair.substr(e + 1));
                }
              }
            }
          }
        }
      }
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }

  std::vector<LegacyAppEntry> entries;
  entries.reserve(order.size());
  for (const auto& k : order) entries.push_back(std::move(by_key[k]));
  return entries;
}

} // namespace capsule
