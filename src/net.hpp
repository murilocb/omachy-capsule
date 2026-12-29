#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

inline constexpr size_t kMaxMetadataBytes = 4 * 1024 * 1024;
inline constexpr uint64_t kMaxDownloadBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;

struct FetchResult {
  bool not_modified = false;
  std::vector<uint8_t> body;
  std::optional<std::string> etag;
  std::string final_url;
  std::optional<std::string> last_modified;
};

struct DownloadSummary {
  uint64_t bytes = 0;
  std::string sha256;
  std::string sha1;
  std::string sha512;
  std::string final_url;
  std::optional<std::string> etag;
};

struct TokenStore {
  std::optional<std::string> github;
  std::optional<std::string> gitlab;
};

using ProgressCallback = std::function<void(uint64_t downloaded, std::optional<uint64_t> total)>;

class HttpClient {
public:
  explicit HttpClient(bool allow_local_http = false);

  std::expected<std::string, std::string> validate_url(std::string_view raw_url) const;

  std::expected<FetchResult, std::string> get_bytes(
      std::string_view raw_url,
      std::optional<std::string_view> etag,
      std::optional<std::string_view> github_token,
      std::optional<std::string_view> accept,
      size_t max_bytes,
      bool metadata_only = false,
      std::optional<std::string_view> gitlab_token = std::nullopt) const;

  /// Returns std::nullopt if server returned HTTP 200 (no Range support) instead of 206.
  std::expected<std::optional<std::vector<uint8_t>>, std::string> get_range(
      std::string_view raw_url,
      uint64_t start,
      uint64_t end_inclusive) const;

  std::expected<DownloadSummary, std::string> download_to_file(
      std::string_view raw_url,
      const fs::path& dest_path,
      uint64_t max_bytes,
      const ProgressCallback& on_progress) const;

private:
  bool allow_local_http_ = false;
};

std::expected<std::string, std::string> validate_url_policy(std::string_view raw_url,
                                                            bool allow_local_http);
std::expected<std::string, std::string> resolve_relative_url(std::string_view base_url,
                                                             std::string_view relative);
struct Paths;
TokenStore load_stored_tokens(const Paths& paths);
std::expected<void, std::string> save_stored_tokens(const Paths& paths, const TokenStore& tokens);
std::optional<std::string> discover_github_token(const Paths* paths = nullptr);
std::optional<std::string> discover_gitlab_token(const Paths* paths = nullptr);

} // namespace capsule
