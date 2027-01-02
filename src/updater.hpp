#pragma once

#include "db.hpp"
#include "elf.hpp"
#include "install.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

struct CheckItemResult {
  std::string app_id;
  std::string name;
  std::string status; // "update_available" | "up_to_date" | "not_modified" | "error" | "no_source"
  std::optional<std::string> current_version;
  std::optional<std::string> available_version;
  std::optional<std::string> available_url;
  std::optional<uint64_t> available_size;
  std::optional<std::string> available_notes;
  std::optional<std::string> available_page_url;
  std::optional<std::string> verification;
  bool cached_304 = false;
  bool version_differs = false;
  std::optional<std::string> error;

  Json to_json() const;
};

struct ReleaseSummary {
  std::string tag;
  std::optional<std::string> published_at;
  bool prerelease = false;
  std::string asset_name;
  std::optional<uint64_t> size;
  std::string verification;
  std::optional<std::string> page_url;

  Json to_json() const;
};

struct CatalogEntry {
  std::string name;
  std::string description;
  std::string kind;
  std::string repo;
  std::optional<std::string> homepage;
  std::optional<std::string> icon_rel;
  std::optional<std::string> icon_path;
  std::vector<std::string> categories;

  Json to_json() const;
};

struct ElectronYmlRelease {
  std::string version;
  std::string asset_name;
  std::string download_url;
  std::optional<uint64_t> size;
  std::optional<std::string> sha512_hex;
  std::optional<std::string> release_notes;
};

struct UpdateProgressEvent {
  std::string event; // "stage" | "progress" | "done" | "error"
  std::string app_id;
  std::optional<std::string> stage;
  std::optional<uint64_t> downloaded;
  std::optional<uint64_t> total;
  std::optional<uint8_t> percent;
  std::optional<std::string> message;
  std::optional<bool> used_delta;
  std::optional<uint64_t> reused_bytes;
  std::optional<uint64_t> speed_bps;
  std::optional<uint64_t> eta_seconds;

  Json to_json() const;
};

struct UpdateApplyResult {
  std::string app_id;
  std::string name;
  std::optional<std::string> previous_version;
  std::optional<std::string> new_version;
  std::string verification;
  bool used_delta = false;
  uint64_t reused_bytes = 0;
  uint64_t downloaded_bytes = 0;
  bool backup_saved = false;

  Json to_json() const;
};

using EventEmitter = std::function<void(const UpdateProgressEvent&)>;

std::expected<std::vector<CheckItemResult>, std::string> check_updates(
    const Paths& paths,
    Database& db,
    std::optional<std::string_view> target_id,
    bool send_notify,
    bool auto_update = false);

std::expected<UpdateApplyResult, std::string> apply_update(
    const Paths& paths,
    Database& db,
    std::string_view target,
    bool allow_unverified_override,
    const EventEmitter& emit,
    std::optional<std::string_view> version_override = std::nullopt,
    bool verified_only = false,
    bool skip_running = false);

bool is_strong_verification(std::string_view verification);

std::expected<std::vector<ReleaseSummary>, std::string> list_releases(
    const Paths& paths,
    const Database& db,
    std::string_view target,
    size_t limit = 15);

std::expected<std::vector<CatalogEntry>, std::string> search_catalog(
    const Paths& paths,
    std::string_view query,
    size_t limit = 20,
    bool force_refresh = false,
    Database* db = nullptr,
    std::optional<std::string_view> category = std::nullopt,
    size_t offset = 0);

std::expected<ElectronYmlRelease, std::string> probe_electron_yml_url(
    std::string_view base_url,
    AppImageArch target_arch);

std::expected<ElectronYmlRelease, std::string> parse_electron_latest_yml(
    std::string_view content,
    std::string_view base_url,
    std::optional<std::string_view> filename_glob,
    AppImageArch target_arch);

std::vector<CatalogEntry> filter_catalog_json(
    const Json& feed,
    std::string_view query,
    size_t limit,
    std::optional<std::string_view> category = std::nullopt,
    size_t offset = 0);

std::optional<std::string> validate_catalog_icon_rel(std::string_view raw);
fs::path catalog_icon_cache_path(const Paths& paths, std::string_view icon_rel);
std::expected<std::map<std::string, std::string>, std::string> fetch_catalog_icons(
    const Paths& paths,
    const std::vector<std::string>& icon_rels,
    const std::function<void(const std::string&, const std::string&)>& on_ready = nullptr);

struct RepoSpec {
  std::string kind; // "github" | "gitlab" | "codeberg"
  std::string repo; // "owner/repo"
  std::optional<std::string> base_url;
};

struct RepoResolvePreview {
  std::string kind;
  std::string repo;
  std::string version;
  std::string asset_name;
  std::string download_url;
  std::optional<uint64_t> size;
  std::optional<std::string> digest;
  std::string verification;
  std::string suggested_id;
  std::string name;

  Json to_json() const;
};

bool is_valid_repo_slug(std::string_view repo, bool allow_subgroups = false);
std::optional<RepoSpec> parse_repo_input(std::string_view input);
std::optional<UpdateSource> infer_source_from_download_url(std::string_view url, bool allow_unverified);

std::expected<RepoResolvePreview, std::string> resolve_repo_for_install(
    const RepoSpec& spec,
    std::optional<std::string_view> filename_glob,
    std::optional<std::string_view> tag_prefix,
    bool allow_prereleases,
    const Paths* paths = nullptr);

std::expected<AppRecord, std::string> install_from_repo(
    const Paths& paths,
    Database& db,
    const RepoSpec& spec,
    std::optional<std::string_view> filename_glob,
    std::optional<std::string_view> tag_prefix,
    bool allow_prereleases,
    bool allow_unverified,
    const IntegrateOptions& integrate_opts,
    const EventEmitter& emit);

// Exposed for unit tests
std::expected<std::string, std::string> encode_url_path_segment(std::string_view raw);
std::string escape_pango_markup(std::string_view input);
std::optional<std::string> parse_sha256sums_for_file(std::string_view content,
                                                     std::string_view target_filename);

struct ReleaseAssetCandidate {
  std::string name;
  std::string url;
  std::optional<uint64_t> size;
  std::optional<std::string> digest;
};

std::optional<size_t> pick_best_asset_index(const std::vector<ReleaseAssetCandidate>& assets,
                                            std::optional<std::string_view> glob_pat,
                                            AppImageArch target_arch);

} // namespace capsule
