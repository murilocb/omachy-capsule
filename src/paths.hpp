#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

struct Paths {
  fs::path home_dir;
  fs::path data_dir;
  fs::path state_dir;
  fs::path config_dir;
  fs::path applications_dir;
  fs::path autostart_dir;
  fs::path bin_dir;
  fs::path default_appimages_dir;
  fs::path trash_dir;
  fs::path legacy_glasschan_ini;

  static std::expected<Paths, std::string> from_env();
  static Paths in_dir(const fs::path& root);

  fs::path db_path() const { return state_dir / "state.db"; }
  fs::path icons_dir() const { return state_dir / "icons"; }
  fs::path backups_dir() const { return state_dir / "backups"; }
  fs::path locks_dir() const { return state_dir / "locks"; }
  fs::path tokens_path() const { return config_dir / "tokens.json"; }
  fs::path catalog_cache_path() const { return state_dir / "appimagehub-feed.json"; }
  fs::path catalog_etag_path() const { return state_dir / "appimagehub-feed.etag"; }

  std::expected<void, std::string> ensure_dirs(bool tighten_modes = true) const;
  std::expected<fs::path, std::string> desktop_file_for(std::string_view app_id) const;
  std::expected<fs::path, std::string> autostart_file_for(std::string_view app_id) const;
  std::expected<fs::path, std::string> symlink_path_for(std::string_view slug) const;
  std::expected<fs::path, std::string> backup_path_for(std::string_view app_id) const;
  std::expected<fs::path, std::string> lock_path_for(std::string_view app_id) const;
};

std::string slugify(std::string_view input);
std::string friendly_name_from_filename(const fs::path& path);
std::expected<void, std::string> validate_flat_id(std::string_view id);
std::expected<fs::path, std::string> ensure_contained(const fs::path& candidate,
                                                      const fs::path& allowed_root);
fs::path expand_tilde(std::string_view raw, const fs::path& home_dir);
std::expected<void, std::string> set_file_mode(const fs::path& path, uint32_t mode);
std::optional<fs::path> which_in_path(std::string_view bin);

std::string to_lower_ascii(std::string_view s);
std::string trim_ascii(std::string_view s);
bool glob_match_ci(std::string_view pattern, std::string_view text);
std::string hex_encode(std::span<const uint8_t> bytes);
std::expected<std::string, std::string> sha256_file(const fs::path& path);
std::string sha256_bytes(std::span<const uint8_t> data);
std::string sha1_bytes(std::span<const uint8_t> data);
std::string now_iso();
enum class VersionChange { Same, Newer, Older, Different };
VersionChange compare_versions(std::string_view current, std::string_view available,
                               std::optional<std::string_view> prefix = std::nullopt);
std::string normalize_version(std::string_view v,
                              std::optional<std::string_view> tag_prefix = std::nullopt);

struct UpdateStatus {
  bool available = false;
  bool version_differs = false;
};

UpdateStatus evaluate_update_status(std::optional<std::string_view> current_version,
                                    std::optional<std::string_view> current_sha256,
                                    std::optional<std::string_view> available_version,
                                    std::optional<std::string_view> available_digest,
                                    std::optional<std::string_view> tag_prefix = std::nullopt);

} // namespace capsule
