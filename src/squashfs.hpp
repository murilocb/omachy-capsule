#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

struct SquashfsDirEntry {
  std::string name;
  uint16_t type = 0;
  uint64_t inode_ref = 0;
};

/// Hardened, on-demand SquashFS v4.0 (LE) reader in pure C++23.
/// Supports gzip, zstd, xz, and lz4 via system libraries; decompresses only the
/// metadata blocks needed for queried paths (O(depth), zero full-tree extraction).
class SquashfsReader {
public:
  SquashfsReader() = default;
  ~SquashfsReader();
  SquashfsReader(const SquashfsReader&) = delete;
  SquashfsReader& operator=(const SquashfsReader&) = delete;
  SquashfsReader(SquashfsReader&& other) noexcept;
  SquashfsReader& operator=(SquashfsReader&& other) noexcept;

  static std::expected<SquashfsReader, std::string> open(const fs::path& path,
                                                         uint64_t payload_offset);

  std::expected<std::vector<SquashfsDirEntry>, std::string> list_root();
  std::expected<std::vector<SquashfsDirEntry>, std::string> list_dir(std::string_view abs_path);
  std::expected<std::vector<uint8_t>, std::string> read_file(std::string_view abs_path,
                                                             size_t max_bytes);

private:
  struct Superblock {
    uint32_t inodes = 0;
    uint32_t block_size = 0;
    uint32_t fragments = 0;
    uint16_t compression = 0;
    uint16_t block_log = 0;
    uint16_t flags = 0;
    uint64_t root_inode = 0;
    uint64_t bytes_used = 0;
    uint64_t inode_table_start = 0;
    uint64_t directory_table_start = 0;
    uint64_t fragment_table_start = 0;
  };

  struct MetaBlock {
    std::vector<uint8_t> data;
    uint64_t raw_size = 0;
  };

  struct MetaCursor {
    uint64_t table_base = 0;
    uint64_t block_rel = 0;
    size_t offset = 0;
  };

  std::expected<void, std::string> read_raw_at(uint64_t abs_off, uint8_t* dst, size_t len) const;
  std::expected<const MetaBlock*, std::string> load_meta_block(uint64_t table_base,
                                                               uint64_t block_rel);
  std::expected<void, std::string> read_meta(MetaCursor& cur, uint8_t* dst, size_t len);
  std::expected<std::vector<uint8_t>, std::string> decompress(const uint8_t* src,
                                                              size_t src_len,
                                                              size_t max_out);

  std::expected<const std::vector<SquashfsDirEntry>*, std::string> list_dir_inode_cached(uint64_t inode_ref);
  std::expected<uint64_t, std::string> resolve_path(std::string_view abs_path, int depth);
  std::expected<std::vector<uint8_t>, std::string> read_file_inode(uint64_t inode_ref,
                                                                   size_t max_bytes);

  int fd_ = -1;
  void* zstd_dctx_ = nullptr;
  uint64_t file_size_ = 0;
  uint64_t base_offset_ = 0;
  Superblock sb_{};
  std::unordered_map<uint64_t, MetaBlock> meta_cache_;
  std::unordered_map<uint64_t, std::vector<SquashfsDirEntry>> dir_cache_;
  std::optional<std::pair<uint32_t, std::vector<uint8_t>>> last_frag_;
};

std::expected<std::string, std::string> resolve_internal_symlink(std::string_view link_path,
                                                                 std::string_view target);

} // namespace capsule
