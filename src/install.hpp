#pragma once

#include "db.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

class AppLock {
public:
  AppLock() = default;
  ~AppLock();
  AppLock(const AppLock&) = delete;
  AppLock& operator=(const AppLock&) = delete;
  AppLock(AppLock&& other) noexcept;
  AppLock& operator=(AppLock&& other) noexcept;

  static std::expected<AppLock, std::string> acquire(const Paths& paths,
                                                     std::string_view app_id,
                                                     bool tighten_modes = true);
  static std::expected<AppLock, std::string> acquire_shared_gate(const Paths& paths,
                                                                 bool tighten_modes = true);

private:
  int fd_ = -1;
  int gate_ = -1;
};

struct IntegrateOptions {
  std::optional<std::string> id_override;
  std::optional<std::string> name_override;
  bool in_place = false;
  bool copy_instead_of_move = false;
  bool side_by_side = false;
  std::optional<std::string> version_override;
  std::optional<std::string> download_name;
  std::optional<std::string> precomputed_sha256;
  std::optional<UpdateSource> source;
};

struct SyncReport {
  std::vector<std::string> added;
  std::vector<std::string> updated;
  std::vector<std::string> missing;
  std::vector<std::string> errors;

  Json to_json() const;
};

bool run_cmd_checked(
    const std::vector<std::string>& argv,
    int timeout_secs = 20,
    const std::optional<std::pair<std::string, std::string>>& extra_env = std::nullopt);
std::expected<void, std::string> atomic_write_bytes(const fs::path& dest,
                                                    std::span<const uint8_t> data,
                                                    uint32_t mode, bool replace = true);
std::expected<void, std::string> atomic_install_file(
    const fs::path& src,
    const fs::path& dest,
    uint32_t mode,
    const std::function<std::expected<void, std::string>()>& before_replace,
    bool replace = true,
    std::string* out_sha256 = nullptr);
std::expected<void, std::string> atomic_promote_file(
    const fs::path& src,
    const fs::path& dest,
    uint32_t mode,
    const std::function<std::expected<void, std::string>()>& before_replace,
    bool replace = true,
    std::string* out_sha256 = nullptr);

std::expected<void, std::string> check_app_destination(Database& db, const AppRecord& app,
                                                       bool check_desktop = true);
std::expected<void, std::string> write_desktop(const fs::path& path, const DesktopFile& desktop,
                                               std::string_view app_id, bool repair = false);

fs::path resolve_capsule_bin(const Paths& paths);
bool is_appimage_filename(const fs::path& path);
int64_t file_mtime_seconds(const fs::path& path);
void refresh_desktop_database(const fs::path& applications_dir);

std::expected<AppRecord, std::string> integrate_appimage(const Paths& paths,
                                                         Database& db,
                                                         const fs::path& source_path,
                                                         const IntegrateOptions& opts);
std::expected<AppRecord, std::string> rollback_app(const Paths& paths,
                                                   Database& db,
                                                   std::string_view target);
std::expected<AppRecord, std::string> remove_app(const Paths& paths,
                                                 Database& db,
                                                 std::string_view target,
                                                 bool delete_file,
                                                 bool trash_file,
                                                 bool clean_data = false,
                                                 const std::vector<std::string>& selected_dirs = {});
std::expected<fs::path, std::string> move_to_freedesktop_trash(const Paths& paths,
                                                               const fs::path& target);
std::expected<SyncReport, std::string> sync_library(const Paths& paths,
                                                    Database& db);
struct BackupCleanupReport {
  size_t removed_count = 0;
  uint64_t freed_bytes = 0;

  Json to_json() const;
};

struct StorageStats {
  uint64_t apps_total_bytes = 0;
  size_t backups_count = 0;
  uint64_t backups_total_bytes = 0;
};

std::expected<void, std::string> set_app_autostart(const Paths& paths,
                                                   const AppRecord& app,
                                                   bool enabled,
                                                   uint32_t delay_secs = 0);
std::expected<AppRecord, std::string> set_app_custom_icon(const Paths& paths,
                                                          Database& db,
                                                          std::string_view target,
                                                          const fs::path& image_path);
std::expected<AppRecord, std::string> reset_app_icon(const Paths& paths,
                                                     Database& db,
                                                     std::string_view target);
std::expected<AppRecord, std::string> rename_app(const Paths& paths,
                                                 Database& db,
                                                 std::string_view target,
                                                 std::optional<std::string_view> new_name);
std::expected<AppRecord, std::string> set_app_hidden(const Paths& paths,
                                                     Database& db,
                                                     std::string_view target,
                                                     bool hidden);
std::expected<BackupCleanupReport, std::string> cleanup_backups(const Paths& paths, Database& db);
StorageStats compute_backup_stats(const Paths& paths);
StorageStats compute_storage_stats(const Paths& paths, const std::vector<AppRecord>& apps);

struct DoctorIssue {
  std::string app_id;
  std::string kind;
  std::string message;
  bool fixed = false;
};

struct DoctorReport {
  std::vector<DoctorIssue> issues;
  size_t fixed_count = 0;
  size_t unfixable_count = 0;

  Json to_json() const;
};

struct AppDataDir {
  std::string path;
  std::string kind; // "sandbox" | "config" | "cache"
  uint64_t size_bytes = 0;
};

std::expected<DoctorReport, std::string> run_doctor(const Paths& paths,
                                                    Database& db,
                                                    bool fix,
                                                    bool refresh_icons = false);
std::vector<AppDataDir> discover_app_data_dirs(const Paths& paths, const AppRecord& app);

std::expected<std::optional<std::string>, std::string> pick_desktop_file(std::string_view kind);

struct VerifyItemResult {
  std::string app_id;
  std::string name;
  std::string status;
  std::optional<std::string> recorded_sha256;
  std::optional<std::string> actual_sha256;
  bool has_embedded_signature = false;
  bool has_embedded_sig_key = false;
  std::string gpg_status = "none";

  Json to_json() const;
};

std::expected<std::vector<VerifyItemResult>, std::string> verify_installed_apps(
    const Database& db,
    std::optional<std::string_view> target);

} // namespace capsule
