#pragma once

#include "desktop.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

struct AppRecord {
  std::string id;
  std::string name;
  std::string file_path;
  std::string desktop_path;
  std::optional<std::string> icon_path;
  std::optional<std::string> version;
  std::string format;
  std::string arch = "unknown";
  std::optional<std::string> wm_class;
  std::optional<std::string> comment;
  std::optional<std::string> categories;
  std::optional<std::string> symlink_path;
  std::optional<std::string> sha256;
  uint64_t size_bytes = 0;
  std::optional<std::string> backup_path;
  std::optional<std::string> backup_version;
  std::optional<std::string> backup_sha256;
  bool hidden = false;
  bool favorite = false;
  std::optional<std::string> custom_name;
  int64_t file_mtime = 0;
  std::optional<std::string> last_launched_at;
  uint64_t launch_count = 0;
  std::string created_at;
  std::string updated_at;

  Json to_json() const;
};

struct CatalogRow {
  std::string name;
  std::string description;
  std::string categories;
  std::optional<std::string> github;
  std::optional<std::string> download_url;
  std::optional<std::string> homepage;
  std::string install_target;
};

struct UpdateHistoryEntry {
  int64_t id = 0;
  std::string app_id;
  std::optional<std::string> from_version;
  std::optional<std::string> to_version;
  std::string verification;
  bool used_delta = false;
  uint64_t bytes_downloaded = 0;
  uint64_t bytes_saved = 0;
  std::string created_at;

  Json to_json() const;
};

struct UpdateSource {
  std::string app_id;
  std::string kind = "github";
  std::optional<std::string> repo;
  std::optional<std::string> url;
  std::optional<std::string> filename_glob;
  std::optional<std::string> tag_prefix;
  bool allow_prereleases = false;
  bool allow_unverified = false;
  bool pinned = false;
  std::optional<std::string> etag;
  std::optional<std::string> last_checked_at;
  std::optional<std::string> last_error;
  std::optional<std::string> available_version;
  std::optional<std::string> available_url;
  std::optional<uint64_t> available_size;
  std::optional<std::string> available_digest;
  std::optional<std::string> available_notes;
  std::optional<std::string> available_page_url;
  std::optional<std::string> verification;
  std::optional<std::string> notified_version;

  bool same_origin(const UpdateSource& other) const {
    return kind == other.kind && repo == other.repo && url == other.url &&
           filename_glob == other.filename_glob && tag_prefix == other.tag_prefix &&
           allow_prereleases == other.allow_prereleases;
  }
  void reset_cache() {
    etag.reset();
    last_checked_at.reset();
    last_error.reset();
    available_version.reset();
    available_url.reset();
    available_digest.reset();
    available_size.reset();
    available_notes.reset();
    available_page_url.reset();
    verification.reset();
    notified_version.reset();
  }

  Json to_json() const;
};

struct LaunchProfile {
  std::string app_id;
  std::string args;
  std::map<std::string, std::string> env;
  std::string hidpi_scale = "auto";
  std::string wayland_hint = "auto";
  bool gamemode = false;
  bool mangohud = false;
  bool sandbox = false;
  bool sandbox_net = true;
  bool sandbox_strict_dev = false;
  std::string sandbox_extra_paths;
  bool portable_home = false;
  bool extract_and_run = false;
  bool manage_symlink = true;
  std::string custom_wrapper;
  std::string custom_wm_class;
  bool autostart = false;
  uint32_t autostart_delay = 0;

  Json to_json() const;
};

struct Settings {
  std::string appimages_dir;
  bool auto_check_enabled = true;
  uint32_t check_interval_minutes = 360;
  bool move_on_integrate = true;
  bool keep_backup = true;
  bool create_symlinks = true;
  bool watch_folder = true;
  bool notify_updates = true;
  bool auto_update_verified = false;

  static Settings defaults(const Paths& paths);
  fs::path resolved_appimages_dir(const Paths& paths) const;
  Json to_json() const;
};

struct LibraryCounts {
  uint64_t total = 0;
  uint64_t hidden = 0;
  uint64_t updates = 0;
};

struct AppView {
  AppRecord app;
  std::optional<UpdateSource> update_source;
  LaunchProfile launch_profile;
  bool running = false;
  std::vector<uint32_t> pids;
  bool update_available = false;
  bool version_differs = false;
  bool can_rollback = false;
  bool file_exists = false;
  std::vector<DesktopAction> actions;

  Json to_json() const;
};

struct LegacyAppEntry {
  std::string section_key;
  std::optional<std::string> name;
  std::optional<std::string> appimage_path;
  std::optional<std::string> desktop_file_path;
  std::optional<std::string> icon_path;
  std::optional<std::string> source_kind;
  std::optional<std::string> repo;
  std::optional<std::string> url;
  std::optional<std::string> glob;
  bool allow_prereleases = false;
  bool allow_unverified = false;
  std::optional<std::string> args;
  std::map<std::string, std::string> env;
  std::optional<std::string> hidpi;
};

std::vector<LegacyAppEntry> parse_legacy_glasschan_ini(std::string_view content);

class Database {
public:
  Database() = default;
  ~Database();
  Database(const Database&) = delete;
  Database& operator=(const Database&) = delete;
  Database(Database&& other) noexcept;
  Database& operator=(Database&& other) noexcept;

  static std::expected<Database, std::string> open(const fs::path& path, bool tighten_mode = true);

  std::expected<void, std::string> upsert_app(const AppRecord& app);
  std::expected<LibraryCounts, std::string> library_counts() const;
  std::expected<std::optional<AppRecord>, std::string> get_app(std::string_view id) const;
  std::expected<std::optional<AppRecord>, std::string> find_app_by_target(std::string_view target) const;
  std::expected<std::optional<AppRecord>, std::string> find_app_by_file_path(std::string_view path) const;
  std::expected<std::vector<AppRecord>, std::string> list_apps(bool include_hidden) const;
  std::expected<bool, std::string> delete_app(std::string_view id);
  std::expected<void, std::string> set_favorite(std::string_view id, bool favorite);
  std::expected<void, std::string> set_hidden(std::string_view id, bool hidden);
  std::expected<void, std::string> set_file_mtime(std::string_view id, int64_t mtime);
  std::expected<void, std::string> record_launch(std::string_view id);
  std::expected<void, std::string> clear_backup_metadata(std::string_view id);

  std::expected<void, std::string> replace_catalog_entries(const std::vector<CatalogRow>& rows,
                                                           int64_t synced_mtime);
  int64_t catalog_synced_mtime() const;
  std::expected<std::vector<CatalogRow>, std::string> search_catalog_index(
      std::string_view query,
      size_t limit,
      std::optional<std::string_view> category = std::nullopt,
      size_t offset = 0) const;

  std::expected<void, std::string> record_update_history(const UpdateHistoryEntry& entry);
  std::expected<std::vector<UpdateHistoryEntry>, std::string> list_update_history(
      std::optional<std::string_view> app_id = std::nullopt,
      size_t limit = 30) const;
  std::expected<bool, std::string> integrity_check() const;

  std::expected<void, std::string> upsert_update_source(const UpdateSource& src);
  std::expected<std::optional<UpdateSource>, std::string> get_update_source(std::string_view app_id) const;
  std::expected<std::map<std::string, UpdateSource>, std::string> get_all_update_sources() const;
  std::expected<bool, std::string> delete_update_source(std::string_view app_id);
  std::expected<void, std::string> mark_notified(std::string_view app_id, std::string_view version);
  std::expected<void, std::string> clear_available_update(std::string_view app_id);

  std::expected<void, std::string> upsert_launch_profile(const LaunchProfile& prof);
  std::expected<LaunchProfile, std::string> get_launch_profile(std::string_view app_id) const;
  std::expected<std::map<std::string, LaunchProfile>, std::string> get_all_launch_profiles() const;

  std::expected<Settings, std::string> get_settings(const Paths& paths) const;
  std::expected<void, std::string> set_setting(std::string_view key, std::string_view value);
  std::expected<void, std::string> save_settings(const Settings& s);

  std::expected<AppView, std::string> build_app_view(AppRecord app,
                                                     std::vector<uint32_t> running_pids) const;
  AppView build_app_view(AppRecord app,
                         std::vector<uint32_t> running_pids,
                         std::optional<UpdateSource> src,
                         LaunchProfile prof) const;
  std::optional<std::string> latest_checked_at() const;

private:
  std::expected<void, std::string> exec_sql(const char* sql) const;
  std::expected<void, std::string> migrate();
  sqlite3* conn_ = nullptr;
};

} // namespace capsule
