#pragma once

#include "db.hpp"
#include "elf.hpp"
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
  std::optional<std::string> verification;
  bool cached_304 = false;
  std::optional<std::string> error;

  Json to_json() const;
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
    bool send_notify);

std::expected<UpdateApplyResult, std::string> apply_update(
    const Paths& paths,
    Database& db,
    std::string_view target,
    bool allow_unverified_override,
    const EventEmitter& emit);

// Exposed for unit tests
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
