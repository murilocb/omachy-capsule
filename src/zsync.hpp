#pragma once

#include "net.hpp"

#include <array>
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

struct ZsyncBlockHash {
  uint32_t rsum = 0;
  std::vector<uint8_t> md4_prefix;
};

struct ZsyncControl {
  std::optional<std::string> filename;
  std::string target_url;
  uint64_t length = 0;
  size_t blocksize = 0;
  size_t seq_matches = 1;
  size_t rsum_len = 2;
  size_t checksum_len = 16;
  std::string sha1_hex;
  std::vector<ZsyncBlockHash> blocks;
};

struct ZsyncDownloadReport {
  DownloadSummary summary;
  uint64_t reused_bytes = 0;
  uint64_t downloaded_bytes = 0;
  bool used_delta = false;
};

std::string_view zsync_base_url(std::string_view request_url, std::string_view final_url);
std::expected<ZsyncControl, std::string> parse_zsync(std::span<const uint8_t> raw,
                                                     std::string_view zsync_url);
std::expected<ZsyncControl, std::string> fetch_zsync_control(const HttpClient& client,
                                                             std::string_view zsync_url);
std::expected<ZsyncDownloadReport, std::string> download_with_zsync(
    const HttpClient& client,
    const ZsyncControl& control,
    const std::optional<fs::path>& seed_path,
    const fs::path& dest_path,
    const ProgressCallback& on_progress);

uint32_t zsync_rsum(std::span<const uint8_t> block, size_t rsum_len);
std::array<uint8_t, 16> md4(std::span<const uint8_t> input);

} // namespace capsule
