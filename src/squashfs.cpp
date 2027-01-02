#include "squashfs.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <lz4.h>
#include <lzma.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include <zstd.h>

namespace capsule {

namespace {

constexpr uint32_t kSquashfsMagic = 0x73717368u; // "hsqs"
constexpr size_t kMetaBlockMax = 8192;
constexpr size_t kMaxMetaCacheBlocks = 4096;
constexpr size_t kMaxDirCacheEntries = 512;
constexpr uint32_t kNoFragment = 0xFFFFFFFFu;
constexpr uint32_t kUncompressedBit = 0x01000000u;
constexpr uint32_t kBlockSizeMask = 0x00FFFFFFu;
constexpr int kMaxSymlinkDepth = 8;

std::optional<uint64_t> checked_add_u64(uint64_t a, uint64_t b) {
  if (a > UINT64_MAX - b) return std::nullopt;
  return a + b;
}

uint16_t le16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t le64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(p[i]) << (i * 8));
  return v;
}

std::vector<std::string_view> split_path_components(std::string_view p) {
  std::vector<std::string_view> out;
  size_t i = 0;
  while (i < p.size()) {
    while (i < p.size() && p[i] == '/') ++i;
    size_t start = i;
    while (i < p.size() && p[i] != '/') ++i;
    if (i > start) out.push_back(p.substr(start, i - start));
  }
  return out;
}

} // namespace

std::expected<std::string, std::string> resolve_internal_symlink(std::string_view link_path,
                                                                 std::string_view target) {
  if (target.find('\0') != std::string_view::npos) {
    return std::unexpected("symlink target contains NUL byte");
  }
  std::vector<std::string_view> parts;
  if (!target.starts_with('/')) {
    size_t slash = link_path.rfind('/');
    if (slash != std::string_view::npos && slash > 0) {
      parts = split_path_components(link_path.substr(0, slash));
    }
  }
  size_t i = 0;
  while (i <= target.size()) {
    size_t slash = target.find('/', i);
    std::string_view comp = (slash == std::string_view::npos) ? target.substr(i) : target.substr(i, slash - i);
    if (!comp.empty() && comp != ".") {
      if (comp == "..") {
        if (parts.empty()) return std::unexpected("symlink escapes SquashFS root");
        parts.pop_back();
      } else {
        parts.push_back(comp);
      }
    }
    if (slash == std::string_view::npos) break;
    i = slash + 1;
  }
  std::string out = "/";
  for (size_t idx = 0; idx < parts.size(); ++idx) {
    if (idx > 0) out.push_back('/');
    out.append(parts[idx]);
  }
  return out;
}

SquashfsReader::~SquashfsReader() {
  if (zstd_dctx_) ZSTD_freeDCtx(static_cast<ZSTD_DCtx*>(zstd_dctx_));
  if (fd_ >= 0) ::close(fd_);
}

SquashfsReader::SquashfsReader(SquashfsReader&& other) noexcept
    : fd_(other.fd_),
      zstd_dctx_(other.zstd_dctx_),
      file_size_(other.file_size_),
      base_offset_(other.base_offset_),
      sb_(other.sb_),
      meta_cache_(std::move(other.meta_cache_)),
      dir_cache_(std::move(other.dir_cache_)),
      last_frag_(std::move(other.last_frag_)) {
  other.fd_ = -1;
  other.zstd_dctx_ = nullptr;
}

SquashfsReader& SquashfsReader::operator=(SquashfsReader&& other) noexcept {
  if (this != &other) {
    if (zstd_dctx_) ZSTD_freeDCtx(static_cast<ZSTD_DCtx*>(zstd_dctx_));
    if (fd_ >= 0) ::close(fd_);
    fd_ = other.fd_;
    zstd_dctx_ = other.zstd_dctx_;
    file_size_ = other.file_size_;
    base_offset_ = other.base_offset_;
    sb_ = other.sb_;
    meta_cache_ = std::move(other.meta_cache_);
    dir_cache_ = std::move(other.dir_cache_);
    last_frag_ = std::move(other.last_frag_);
    other.fd_ = -1;
    other.zstd_dctx_ = nullptr;
  }
  return *this;
}

std::expected<SquashfsReader, std::string> SquashfsReader::open(const fs::path& path,
                                                                uint64_t payload_offset) {
  int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::unexpected("failed to open AppImage");
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return std::unexpected("failed to stat SquashFS image");
  }
  uint64_t fsize = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0ULL;
  if (payload_offset > fsize || fsize - payload_offset < 96) {
    ::close(fd);
    return std::unexpected("SquashFS payload offset out of range");
  }

  SquashfsReader r;
  r.fd_ = fd;
  r.file_size_ = fsize;
  r.base_offset_ = payload_offset;

  std::array<uint8_t, 96> buf{};
  if (auto ok = r.read_raw_at(payload_offset, buf.data(), buf.size()); !ok) {
    return std::unexpected(ok.error());
  }

  if (le32(buf.data()) != kSquashfsMagic) {
    return std::unexpected("invalid SquashFS LE magic");
  }
  uint16_t major = le16(buf.data() + 28);
  uint16_t minor = le16(buf.data() + 30);
  if (major != 4 || minor != 0) {
    return std::unexpected("unsupported SquashFS version");
  }

  r.sb_.inodes = le32(buf.data() + 4);
  r.sb_.block_size = le32(buf.data() + 12);
  r.sb_.fragments = le32(buf.data() + 16);
  r.sb_.compression = le16(buf.data() + 20);
  r.sb_.block_log = le16(buf.data() + 22);
  r.sb_.flags = le16(buf.data() + 24);
  r.sb_.root_inode = le64(buf.data() + 32);
  r.sb_.bytes_used = le64(buf.data() + 40);
  r.sb_.inode_table_start = le64(buf.data() + 64);
  r.sb_.directory_table_start = le64(buf.data() + 72);
  r.sb_.fragment_table_start = le64(buf.data() + 80);

  if (r.sb_.block_size < 4096 || r.sb_.block_size > (1u << 20) ||
      r.sb_.block_log > 20 || (1u << r.sb_.block_log) != r.sb_.block_size) {
    return std::unexpected("invalid SquashFS block_size / block_log");
  }
  if (r.sb_.compression != 1 && r.sb_.compression != 4 &&
      r.sb_.compression != 5 && r.sb_.compression != 6) {
    return std::unexpected("unsupported SquashFS compression id " + std::to_string(r.sb_.compression));
  }
  return r;
}

std::expected<void, std::string> SquashfsReader::read_raw_at(uint64_t abs_off,
                                                             uint8_t* dst,
                                                             size_t len) const {
  if (abs_off > file_size_ || len > file_size_ - abs_off) {
    return std::unexpected("SquashFS read out of file bounds");
  }
  size_t done = 0;
  while (done < len) {
    ssize_t n = ::pread(fd_, dst + done, len - done, static_cast<off_t>(abs_off + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      return std::unexpected("SquashFS read error");
    }
    if (n == 0) return std::unexpected("SquashFS short read");
    done += static_cast<size_t>(n);
  }
  return {};
}

std::expected<std::vector<uint8_t>, std::string> SquashfsReader::decompress(
    const uint8_t* src, size_t src_len, size_t max_out) {
  std::vector<uint8_t> out(max_out);

  switch (sb_.compression) {
    case 1: { // gzip / zlib
      uLongf dest_len = static_cast<uLongf>(out.size());
      int rc = ::uncompress(out.data(), &dest_len, src, static_cast<uLong>(src_len));
      if (rc != Z_OK) return std::unexpected("zlib decompress failed");
      out.resize(dest_len);
      return out;
    }
    case 4: { // xz
      lzma_stream strm = LZMA_STREAM_INIT;
      if (lzma_stream_decoder(&strm, 64 * 1024 * 1024, 0) != LZMA_OK) {
        return std::unexpected("lzma_stream_decoder init failed");
      }
      strm.next_in = src;
      strm.avail_in = src_len;
      strm.next_out = out.data();
      strm.avail_out = out.size();
      lzma_ret ret = lzma_code(&strm, LZMA_FINISH);
      size_t produced = out.size() - strm.avail_out;
      lzma_end(&strm);
      if (ret != LZMA_STREAM_END) {
        return std::unexpected("xz decompress failed");
      }
      out.resize(produced);
      return out;
    }
    case 5: { // lz4
      int rc = LZ4_decompress_safe(reinterpret_cast<const char*>(src),
                                   reinterpret_cast<char*>(out.data()),
                                   static_cast<int>(src_len),
                                   static_cast<int>(out.size()));
      if (rc < 0) return std::unexpected("lz4 decompress failed");
      out.resize(static_cast<size_t>(rc));
      return out;
    }
    case 6: { // zstd
      if (!zstd_dctx_) {
        zstd_dctx_ = ZSTD_createDCtx();
        if (!zstd_dctx_) return std::unexpected("zstd context allocation failed");
      }
      size_t rc = ZSTD_decompressDCtx(static_cast<ZSTD_DCtx*>(zstd_dctx_), out.data(), out.size(), src, src_len);
      if (ZSTD_isError(rc)) {
        return std::unexpected(std::string("zstd decompress failed: ") + ZSTD_getErrorName(rc));
      }
      out.resize(rc);
      return out;
    }
    default:
      return std::unexpected("unsupported SquashFS compressor");
  }
}

std::expected<const SquashfsReader::MetaBlock*, std::string>
SquashfsReader::load_meta_block(uint64_t table_base, uint64_t block_rel) {
  auto t_abs = checked_add_u64(base_offset_, table_base);
  auto abs_opt = t_abs ? checked_add_u64(*t_abs, block_rel) : std::nullopt;
  if (!abs_opt) return std::unexpected("SquashFS metadata offset overflow");
  uint64_t abs_block = *abs_opt;
  auto it = meta_cache_.find(abs_block);
  if (it != meta_cache_.end()) return &it->second;
  if (meta_cache_.size() >= kMaxMetaCacheBlocks) {
    return std::unexpected("SquashFS metadata cache limit exceeded");
  }

  std::array<uint8_t, 2> hdr{};
  if (auto ok = read_raw_at(abs_block, hdr.data(), 2); !ok) return std::unexpected(ok.error());
  uint16_t raw_hdr = le16(hdr.data());
  bool uncompressed = (raw_hdr & 0x8000u) != 0;
  size_t disk_size = static_cast<size_t>(raw_hdr & 0x7FFFu);
  if (disk_size == 0 || disk_size > kMetaBlockMax) {
    return std::unexpected("invalid SquashFS metadata block size");
  }

  auto data_off = checked_add_u64(abs_block, 2);
  if (!data_off) return std::unexpected("SquashFS metadata block overflow");

  std::vector<uint8_t> raw(disk_size);
  if (auto ok = read_raw_at(*data_off, raw.data(), disk_size); !ok) {
    return std::unexpected(ok.error());
  }

  MetaBlock mb;
  mb.raw_size = 2 + disk_size;
  if (uncompressed) {
    mb.data = std::move(raw);
  } else {
    auto dec = decompress(raw.data(), raw.size(), kMetaBlockMax);
    if (!dec) return std::unexpected(dec.error());
    mb.data = std::move(*dec);
  }
  if (mb.data.empty()) return std::unexpected("empty SquashFS metadata block");

  auto [inserted, _] = meta_cache_.emplace(abs_block, std::move(mb));
  return &inserted->second;
}

std::expected<void, std::string> SquashfsReader::read_meta(MetaCursor& cur,
                                                           uint8_t* dst,
                                                           size_t len) {
  size_t done = 0;
  while (done < len) {
    auto blk = load_meta_block(cur.table_base, cur.block_rel);
    if (!blk) return std::unexpected(blk.error());
    if (cur.offset > (*blk)->data.size()) {
      return std::unexpected("SquashFS metadata cursor offset out of block");
    }
    if (cur.offset == (*blk)->data.size()) {
      auto next_rel = checked_add_u64(cur.block_rel, (*blk)->raw_size);
      if (!next_rel) return std::unexpected("SquashFS metadata block overflow");
      cur.block_rel = *next_rel;
      cur.offset = 0;
      continue;
    }
    size_t avail = (*blk)->data.size() - cur.offset;
    size_t take = std::min(avail, len - done);
    std::memcpy(dst + done, (*blk)->data.data() + cur.offset, take);
    cur.offset += take;
    done += take;
    if (cur.offset == (*blk)->data.size()) {
      auto next_rel = checked_add_u64(cur.block_rel, (*blk)->raw_size);
      if (!next_rel) return std::unexpected("SquashFS metadata block overflow");
      cur.block_rel = *next_rel;
      cur.offset = 0;
    }
  }
  return {};
}

std::expected<const std::vector<SquashfsDirEntry>*, std::string>
SquashfsReader::list_dir_inode_cached(uint64_t inode_ref) {
  auto cit = dir_cache_.find(inode_ref);
  if (cit != dir_cache_.end()) return &cit->second;

  MetaCursor icur{sb_.inode_table_start, inode_ref >> 16, static_cast<size_t>(inode_ref & 0xFFFFu)};
  std::array<uint8_t, 16> common{};
  if (auto ok = read_meta(icur, common.data(), 16); !ok) return std::unexpected(ok.error());

  uint16_t itype = le16(common.data());
  uint32_t dir_block_start = 0;
  uint32_t dir_size = 0;
  uint16_t dir_block_offset = 0;

  if (itype == 1) { // Basic directory
    std::array<uint8_t, 16> body{};
    if (auto ok = read_meta(icur, body.data(), 16); !ok) return std::unexpected(ok.error());
    dir_block_start = le32(body.data());
    dir_size = le16(body.data() + 8);
    dir_block_offset = le16(body.data() + 10);
  } else if (itype == 8) { // Extended directory
    std::array<uint8_t, 24> body{};
    if (auto ok = read_meta(icur, body.data(), 24); !ok) return std::unexpected(ok.error());
    dir_size = le32(body.data() + 4);
    dir_block_start = le32(body.data() + 8);
    dir_block_offset = le16(body.data() + 18);
  } else {
    return std::unexpected("inode is not a directory");
  }

  std::vector<SquashfsDirEntry> entries;
  if (dir_size > 3) {
    size_t remaining = static_cast<size_t>(dir_size - 3);
    if (remaining > 32 * 1024 * 1024) return std::unexpected("SquashFS directory too large");

    MetaCursor dcur{sb_.directory_table_start, dir_block_start, dir_block_offset};
    constexpr size_t kMaxDirEntries = 65536;
    size_t read_bytes = 0;
    while (read_bytes < remaining) {
      if (remaining - read_bytes < 12) break;
      std::array<uint8_t, 12> dh{};
      if (auto ok = read_meta(dcur, dh.data(), 12); !ok) return std::unexpected(ok.error());
      read_bytes += 12;

      uint32_t raw_count = le32(dh.data());
      uint32_t start_block = le32(dh.data() + 4);
      if (raw_count >= 256) return std::unexpected("SquashFS directory batch count > 256");
      uint32_t count = raw_count + 1;

      for (uint32_t i = 0; i < count && read_bytes < remaining; ++i) {
        if (entries.size() >= kMaxDirEntries) {
          return std::unexpected("SquashFS directory entry limit exceeded");
        }
        if (remaining - read_bytes < 8) {
          return std::unexpected("SquashFS truncated directory entry");
        }
        std::array<uint8_t, 8> de{};
        if (auto ok = read_meta(dcur, de.data(), 8); !ok) return std::unexpected(ok.error());
        read_bytes += 8;

        uint16_t off = le16(de.data());
        uint16_t type = le16(de.data() + 4);
        uint16_t raw_name_len = le16(de.data() + 6);
        if (raw_name_len >= 256) {
          return std::unexpected("SquashFS invalid directory entry name_len");
        }
        uint16_t name_len = static_cast<uint16_t>(raw_name_len + 1);
        if (remaining - read_bytes < name_len) {
          return std::unexpected("SquashFS invalid directory entry name_len");
        }
        std::string name(name_len, '\0');
        if (auto ok = read_meta(dcur, reinterpret_cast<uint8_t*>(name.data()), name_len); !ok) {
          return std::unexpected(ok.error());
        }
        read_bytes += name_len;

        SquashfsDirEntry entry;
        entry.name = std::move(name);
        entry.type = type;
        entry.inode_ref = (static_cast<uint64_t>(start_block) << 16) | off;
        entries.push_back(std::move(entry));
      }
    }
  }

  if (dir_cache_.size() >= kMaxDirCacheEntries) dir_cache_.clear();
  auto [ins, _] = dir_cache_.emplace(inode_ref, std::move(entries));
  return &ins->second;
}

std::expected<std::vector<SquashfsDirEntry>, std::string> SquashfsReader::list_root() {
  auto entries = list_dir_inode_cached(sb_.root_inode);
  if (!entries) return std::unexpected(entries.error());
  return **entries;
}

std::expected<uint64_t, std::string> SquashfsReader::resolve_path(std::string_view abs_path,
                                                                  int depth) {
  if (depth > kMaxSymlinkDepth) return std::unexpected("SquashFS symlink depth exceeded");
  auto comps = split_path_components(abs_path);
  uint64_t cur_inode = sb_.root_inode;
  std::string walked;

  for (size_t idx = 0; idx < comps.size(); ++idx) {
    auto entries = list_dir_inode_cached(cur_inode);
    if (!entries) return std::unexpected(entries.error());
    const SquashfsDirEntry* found = nullptr;
    for (const auto& e : **entries) {
      if (e.name == comps[idx]) {
        found = &e;
        break;
      }
    }
    if (!found) return std::unexpected("path not found in SquashFS: " + std::string(abs_path));

    walked.push_back('/');
    walked.append(comps[idx]);
    cur_inode = found->inode_ref;

    // Check if inode is a symlink (type 3 or 10)
    MetaCursor icur{sb_.inode_table_start, cur_inode >> 16, static_cast<size_t>(cur_inode & 0xFFFFu)};
    std::array<uint8_t, 16> common{};
    if (auto ok = read_meta(icur, common.data(), 16); !ok) return std::unexpected(ok.error());
    uint16_t itype = le16(common.data());
    if (itype == 3 || itype == 10) {
      std::array<uint8_t, 8> sh{};
      if (auto ok = read_meta(icur, sh.data(), 8); !ok) return std::unexpected(ok.error());
      uint32_t target_len = le32(sh.data() + 4);
      if (target_len == 0 || target_len > 4096) return std::unexpected("invalid symlink length");
      std::string target(target_len, '\0');
      if (auto ok = read_meta(icur, reinterpret_cast<uint8_t*>(target.data()), target_len); !ok) {
        return std::unexpected(ok.error());
      }
      auto resolved = resolve_internal_symlink(walked, target);
      if (!resolved) return std::unexpected(resolved.error());
      std::string rest = *resolved;
      for (size_t j = idx + 1; j < comps.size(); ++j) {
        if (rest != "/") rest.push_back('/');
        rest.append(comps[j]);
      }
      return resolve_path(rest, depth + 1);
    }
  }
  return cur_inode;
}

std::expected<std::vector<SquashfsDirEntry>, std::string>
SquashfsReader::list_dir(std::string_view abs_path) {
  auto inode = resolve_path(abs_path, 0);
  if (!inode) return std::unexpected(inode.error());
  auto entries = list_dir_inode_cached(*inode);
  if (!entries) return std::unexpected(entries.error());
  return **entries;
}

std::expected<std::vector<uint8_t>, std::string>
SquashfsReader::read_file_inode(uint64_t inode_ref, size_t max_bytes) {
  MetaCursor icur{sb_.inode_table_start, inode_ref >> 16, static_cast<size_t>(inode_ref & 0xFFFFu)};
  std::array<uint8_t, 16> common{};
  if (auto ok = read_meta(icur, common.data(), 16); !ok) return std::unexpected(ok.error());
  uint16_t itype = le16(common.data());

  uint64_t blocks_start = 0;
  uint64_t file_size = 0;
  uint32_t frag_idx = kNoFragment;
  uint32_t frag_off = 0;

  if (itype == 2) { // Basic file
    std::array<uint8_t, 16> body{};
    if (auto ok = read_meta(icur, body.data(), 16); !ok) return std::unexpected(ok.error());
    blocks_start = le32(body.data());
    frag_idx = le32(body.data() + 4);
    frag_off = le32(body.data() + 8);
    file_size = le32(body.data() + 12);
  } else if (itype == 9) { // Extended file
    std::array<uint8_t, 40> body{};
    if (auto ok = read_meta(icur, body.data(), 40); !ok) return std::unexpected(ok.error());
    blocks_start = le64(body.data());
    file_size = le64(body.data() + 8);
    frag_idx = le32(body.data() + 28);
    frag_off = le32(body.data() + 32);
  } else {
    return std::unexpected("inode is not a regular file");
  }

  if (file_size > max_bytes) {
    return std::unexpected("file size exceeds cap");
  }
  if (file_size == 0) return std::vector<uint8_t>{};

  uint64_t bs = sb_.block_size;
  size_t full_blocks = (frag_idx == kNoFragment)
                           ? static_cast<size_t>((file_size + bs - 1) / bs)
                           : static_cast<size_t>(file_size / bs);
  size_t frag_size = (frag_idx == kNoFragment) ? 0 : static_cast<size_t>(file_size % bs);

  std::vector<uint32_t> block_words(full_blocks);
  if (full_blocks > 0) {
    std::vector<uint8_t> raw_words(full_blocks * 4);
    if (auto ok = read_meta(icur, raw_words.data(), raw_words.size()); !ok) {
      return std::unexpected(ok.error());
    }
    for (size_t i = 0; i < full_blocks; ++i) {
      block_words[i] = le32(raw_words.data() + i * 4);
    }
  }

  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(file_size));

  auto cur_disk_opt = checked_add_u64(base_offset_, blocks_start);
  if (!cur_disk_opt) return std::unexpected("SquashFS data block offset overflow");
  uint64_t cur_disk = *cur_disk_opt;
  for (size_t i = 0; i < full_blocks; ++i) {
    size_t want = static_cast<size_t>(std::min<uint64_t>(bs, file_size - out.size()));
    uint32_t word = block_words[i];
    uint32_t disk_sz = word & kBlockSizeMask;
    bool uncomp = (word & kUncompressedBit) != 0;

    if (disk_sz == 0) {
      out.insert(out.end(), want, 0);
      continue;
    }
    if (disk_sz > sb_.block_size) return std::unexpected("invalid SquashFS data block size");
    std::vector<uint8_t> raw(disk_sz);
    if (auto ok = read_raw_at(cur_disk, raw.data(), disk_sz); !ok) {
      return std::unexpected(ok.error());
    }
    auto next_disk = checked_add_u64(cur_disk, disk_sz);
    if (!next_disk) return std::unexpected("SquashFS data block offset overflow");
    cur_disk = *next_disk;

    if (uncomp) {
      if (raw.size() < want) return std::unexpected("short uncompressed SquashFS block");
      out.insert(out.end(), raw.begin(), raw.begin() + static_cast<ptrdiff_t>(want));
    } else {
      auto dec = decompress(raw.data(), raw.size(), sb_.block_size);
      if (!dec) return std::unexpected(dec.error());
      if (dec->size() < want) return std::unexpected("short decompressed SquashFS block");
      out.insert(out.end(), dec->begin(), dec->begin() + static_cast<ptrdiff_t>(want));
    }
  }

  if (frag_size > 0 && frag_idx != kNoFragment) {
    if (frag_idx >= sb_.fragments) return std::unexpected("SquashFS fragment index out of range");
    const std::vector<uint8_t>* frag_ptr = nullptr;
    if (last_frag_ && last_frag_->first == frag_idx) {
      frag_ptr = &last_frag_->second;
    } else {
      uint64_t index_block_num = frag_idx / 512;
      uint64_t index_in_block = frag_idx % 512;

      std::array<uint8_t, 8> ptr_buf{};
      auto ft_abs = checked_add_u64(base_offset_, sb_.fragment_table_start);
      auto ptr_off = ft_abs ? checked_add_u64(*ft_abs, index_block_num * 8) : std::nullopt;
      if (!ptr_off) return std::unexpected("SquashFS fragment table offset overflow");
      if (auto ok = read_raw_at(*ptr_off, ptr_buf.data(), 8); !ok) return std::unexpected(ok.error());
      uint64_t frag_meta_rel = le64(ptr_buf.data());

      MetaCursor fcur{0, frag_meta_rel, static_cast<size_t>(index_in_block * 16)};
      std::array<uint8_t, 16> fentry{};
      if (auto ok = read_meta(fcur, fentry.data(), 16); !ok) return std::unexpected(ok.error());

      uint64_t f_start = le64(fentry.data());
      uint32_t f_word = le32(fentry.data() + 8);
      uint32_t f_disk_sz = f_word & kBlockSizeMask;
      bool f_uncomp = (f_word & kUncompressedBit) != 0;

      if (f_disk_sz == 0 || f_disk_sz > sb_.block_size) {
        return std::unexpected("invalid SquashFS fragment size");
      }
      auto frag_abs = checked_add_u64(base_offset_, f_start);
      if (!frag_abs) return std::unexpected("SquashFS fragment offset overflow");
      std::vector<uint8_t> raw(f_disk_sz);
      if (auto ok = read_raw_at(*frag_abs, raw.data(), f_disk_sz); !ok) {
        return std::unexpected(ok.error());
      }
      std::vector<uint8_t> frag_data;
      if (f_uncomp) {
        frag_data = std::move(raw);
      } else {
        auto dec = decompress(raw.data(), raw.size(), sb_.block_size);
        if (!dec) return std::unexpected(dec.error());
        frag_data = std::move(*dec);
      }
      last_frag_ = std::make_pair(frag_idx, std::move(frag_data));
      frag_ptr = &last_frag_->second;
    }
    if (frag_off > frag_ptr->size() || frag_size > frag_ptr->size() - frag_off) {
      return std::unexpected("SquashFS fragment slice out of bounds");
    }
    out.insert(out.end(),
               frag_ptr->begin() + static_cast<ptrdiff_t>(frag_off),
               frag_ptr->begin() + static_cast<ptrdiff_t>(frag_off + frag_size));
  }

  return out;
}

std::expected<std::vector<uint8_t>, std::string>
SquashfsReader::read_file(std::string_view abs_path, size_t max_bytes) {
  auto inode = resolve_path(abs_path, 0);
  if (!inode) return std::unexpected(inode.error());
  return read_file_inode(*inode, max_bytes);
}

} // namespace capsule
