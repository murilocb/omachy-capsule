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

  static std::expected<AppLock, std::string> acquire(const Paths& paths, std::string_view app_id);

private:
  int fd_ = -1;
};

struct IntegrateOptions {
  std::optional<std::string> id_override;
  std::optional<std::string> name_override;
  bool in_place = false;
  bool copy_instead_of_move = false;
  std::optional<std::string> version_override;
  std::optional<bool> create_symlink;
};

struct SyncReport {
  std::vector<std::string> added;
  std::vector<std::string> updated;
  std::vector<std::string> missing;
  size_t imported_legacy_sources = 0;
  std::vector<std::string> errors;

  Json to_json() const;
};

std::expected<void, std::string> atomic_write_bytes(const fs::path& dest,
                                                    std::span<const uint8_t> data,
                                                    uint32_t mode);
std::expected<void, std::string> atomic_install_file(
    const fs::path& src,
    const fs::path& dest,
    uint32_t mode,
    const std::function<std::expected<void, std::string>()>& before_replace);

fs::path resolve_capsule_bin(const Paths& paths);
bool is_appimage_filename(const fs::path& path);
void refresh_desktop_database(const fs::path& applications_dir);

std::expected<std::optional<std::string>, std::string> ensure_cli_symlink(
    const Paths& paths, std::string_view app_id, const fs::path& appimage_path);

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
                                                 bool trash_file);
std::expected<fs::path, std::string> move_to_freedesktop_trash(const Paths& paths,
                                                               const fs::path& target);
std::expected<SyncReport, std::string> sync_library(const Paths& paths,
                                                    Database& db,
                                                    bool import_legacy);
std::expected<fs::path, std::string> register_mime_handler(const Paths& paths);

} // namespace capsule
