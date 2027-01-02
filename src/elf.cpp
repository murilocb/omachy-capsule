#include "elf.hpp"
#include "paths.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <openssl/evp.h>
#include <unistd.h>
#include <vector>

namespace capsule {

namespace {

constexpr uint64_t kMaxShstrtabBytes = 1024 * 1024;
constexpr uint64_t kMaxUpdInfoBytes = 4096;

uint16_t read_u16(const uint8_t* p, bool le) {
  if (le) return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_u32(const uint8_t* p, bool le) {
  if (le) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
  }
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t read_u64(const uint8_t* p, bool le) {
  uint64_t v = 0;
  if (le) {
    for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(p[i]) << (i * 8));
  } else {
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  }
  return v;
}

struct ElfHeader {
  bool is_64 = false;
  bool is_le = true;
  uint16_t e_machine = 0;
  uint64_t e_phoff = 0;
  uint16_t e_phentsize = 0;
  uint16_t e_phnum = 0;
  uint64_t e_shoff = 0;
  uint16_t e_shentsize = 0;
  uint16_t e_shnum = 0;
  uint16_t e_shstrndx = 0;
  std::array<uint8_t, 3> ai_magic{};
};

std::optional<ElfHeader> parse_elf_header(const std::array<uint8_t, 64>& buf) {
  if (buf[0] != 0x7F || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') return std::nullopt;
  ElfHeader h;
  if (buf[4] == 1) h.is_64 = false;
  else if (buf[4] == 2) h.is_64 = true;
  else return std::nullopt;

  if (buf[5] == 1) h.is_le = true;
  else if (buf[5] == 2) h.is_le = false;
  else return std::nullopt;

  h.ai_magic = {buf[8], buf[9], buf[10]};
  h.e_machine = read_u16(buf.data() + 18, h.is_le);
  if (h.is_64) {
    h.e_phoff = read_u64(buf.data() + 32, h.is_le);
    h.e_shoff = read_u64(buf.data() + 40, h.is_le);
    h.e_phentsize = read_u16(buf.data() + 54, h.is_le);
    h.e_phnum = read_u16(buf.data() + 56, h.is_le);
    h.e_shentsize = read_u16(buf.data() + 58, h.is_le);
    h.e_shnum = read_u16(buf.data() + 60, h.is_le);
    h.e_shstrndx = read_u16(buf.data() + 62, h.is_le);
  } else {
    h.e_phoff = read_u32(buf.data() + 28, h.is_le);
    h.e_shoff = read_u32(buf.data() + 32, h.is_le);
    h.e_phentsize = read_u16(buf.data() + 42, h.is_le);
    h.e_phnum = read_u16(buf.data() + 44, h.is_le);
    h.e_shentsize = read_u16(buf.data() + 46, h.is_le);
    h.e_shnum = read_u16(buf.data() + 48, h.is_le);
    h.e_shstrndx = read_u16(buf.data() + 50, h.is_le);
  }
  return h;
}

std::optional<uint64_t> max_pt_load_end(std::ifstream& file, const ElfHeader& h, uint64_t file_size) {
  const uint64_t min_sz = h.is_64 ? 56 : 32;
  if (h.e_phoff == 0 || h.e_phnum == 0 || h.e_phentsize < min_sz || h.e_phnum > 512) return std::nullopt;
  uint64_t tbl = static_cast<uint64_t>(h.e_phentsize) * h.e_phnum;
  if (h.e_phoff > file_size || tbl > file_size - h.e_phoff) return std::nullopt;
  uint64_t max_end = 0;
  std::array<uint8_t, 56> buf{};
  for (uint16_t i = 0; i < h.e_phnum; ++i) {
    uint64_t off = h.e_phoff + static_cast<uint64_t>(i) * h.e_phentsize;
    file.seekg(static_cast<std::streamoff>(off));
    if (!file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(min_sz))) {
      file.clear();
      return std::nullopt;
    }
    uint32_t p_type = read_u32(buf.data(), h.is_le);
    if (p_type != 1u) continue;
    uint64_t p_off = h.is_64 ? read_u64(buf.data() + 8, h.is_le) : read_u32(buf.data() + 4, h.is_le);
    uint64_t p_fsz = h.is_64 ? read_u64(buf.data() + 32, h.is_le) : read_u32(buf.data() + 16, h.is_le);
    if (p_off <= file_size && p_fsz <= file_size - p_off) {
      max_end = std::max(max_end, p_off + p_fsz);
    }
  }
  file.clear();
  if (max_end > 0 && max_end < file_size) return max_end;
  return std::nullopt;
}

bool looks_like_squashfs_superblock(const uint8_t* p, size_t avail) {
  if (avail < 32) return false;
  bool le = (std::memcmp(p, "hsqs", 4) == 0);
  bool be = (std::memcmp(p, "sqsh", 4) == 0);
  if (!le && !be) return false;
  uint32_t inodes = read_u32(p + 4, le);
  uint32_t bsize = read_u32(p + 12, le);
  uint16_t major = read_u16(p + 28, le);
  uint16_t minor = read_u16(p + 30, le);
  if (inodes == 0 || major != 4 || minor != 0) return false;
  if (bsize < 4096 || bsize > 1048576 || (bsize & (bsize - 1)) != 0) return false;
  return true;
}

bool looks_like_dwarfs_header(const uint8_t* p, size_t avail) {
  if (avail < 8 || std::memcmp(p, "DWARFS", 6) != 0) return false;
  return p[6] >= 1 && p[6] <= 4 && p[7] <= 10;
}

struct SectionHdr {
  uint32_t sh_name = 0;
  uint64_t sh_offset = 0;
  uint64_t sh_size = 0;
};

std::optional<SectionHdr> read_section_hdr(std::ifstream& file, uint64_t off, const ElfHeader& h,
                                           uint64_t file_size) {
  const uint64_t len = h.is_64 ? 64 : 40;
  if (off > file_size || file_size - off < len) return std::nullopt;
  std::array<uint8_t, 64> buf{};
  file.seekg(static_cast<std::streamoff>(off));
  if (!file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(len))) {
    file.clear();
    return std::nullopt;
  }
  SectionHdr s;
  s.sh_name = read_u32(buf.data(), h.is_le);
  if (h.is_64) {
    s.sh_offset = read_u64(buf.data() + 24, h.is_le);
    s.sh_size = read_u64(buf.data() + 32, h.is_le);
  } else {
    s.sh_offset = read_u32(buf.data() + 16, h.is_le);
    s.sh_size = read_u32(buf.data() + 20, h.is_le);
  }
  return s;
}

struct ElfSectionInfo {
  std::optional<std::string> upd_info;
  bool has_embedded_signature = false;
  bool has_embedded_sig_key = false;
  std::optional<ElfSectionSpan> sig_section;
  std::optional<ElfSectionSpan> sig_key_section;
};

ElfSectionInfo read_appimage_sections(std::ifstream& file, const ElfHeader& h, uint64_t file_size,
                                      std::optional<uint64_t> payload_offset) {
  ElfSectionInfo out;
  if (h.e_shoff == 0 || h.e_shnum == 0 || h.e_shstrndx >= h.e_shnum) return out;
  if (h.e_shentsize < (h.is_64 ? 64u : 40u) || h.e_shnum > 4096) return out;
  uint64_t tbl = static_cast<uint64_t>(h.e_shnum) * h.e_shentsize;
  if (h.e_shoff > file_size || tbl > file_size - h.e_shoff) return out;

  uint64_t shstr_hdr_off = h.e_shoff + static_cast<uint64_t>(h.e_shstrndx) * h.e_shentsize;
  auto shstr = read_section_hdr(file, shstr_hdr_off, h, file_size);
  if (!shstr || shstr->sh_size == 0 || shstr->sh_size > kMaxShstrtabBytes) return out;
  if (shstr->sh_offset > file_size || file_size - shstr->sh_offset < shstr->sh_size) {
    return out;
  }

  std::vector<char> shstrtab(static_cast<size_t>(shstr->sh_size));
  file.seekg(static_cast<std::streamoff>(shstr->sh_offset));
  if (!file.read(shstrtab.data(), static_cast<std::streamsize>(shstrtab.size()))) {
    file.clear();
    return out;
  }

  auto section_has_nonzero = [&](const SectionHdr& sec, uint64_t limit) -> bool {
    if (sec.sh_size == 0 || sec.sh_offset >= file_size) return false;
    uint64_t to_read = std::min({sec.sh_size, limit, file_size - sec.sh_offset});
    std::vector<uint8_t> buf(static_cast<size_t>(to_read));
    file.seekg(static_cast<std::streamoff>(sec.sh_offset));
    if (!file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read))) {
      file.clear();
      return false;
    }
    for (uint8_t b : buf) {
      if (b != 0) return true;
    }
    return false;
  };

  uint64_t runtime_bound = payload_offset.value_or(file_size);
  for (uint16_t idx = 0; idx < h.e_shnum; ++idx) {
    uint64_t sec_hdr_off = h.e_shoff + static_cast<uint64_t>(idx) * h.e_shentsize;
    auto sec = read_section_hdr(file, sec_hdr_off, h, file_size);
    if (!sec || sec->sh_name >= shstrtab.size()) continue;
    const char* start = shstrtab.data() + sec->sh_name;
    size_t max_len = shstrtab.size() - sec->sh_name;
    const void* nul = std::memchr(start, '\0', max_len);
    size_t slen = nul ? static_cast<size_t>(static_cast<const char*>(nul) - start) : max_len;
    std::string_view name(start, slen);
    if (name == ".upd_info") {
      if (sec->sh_size == 0 || sec->sh_offset >= file_size) continue;
      uint64_t to_read = std::min({sec->sh_size, kMaxUpdInfoBytes, file_size - sec->sh_offset});
      std::string raw(static_cast<size_t>(to_read), '\0');
      file.seekg(static_cast<std::streamoff>(sec->sh_offset));
      if (!file.read(raw.data(), static_cast<std::streamsize>(to_read))) {
        file.clear();
        continue;
      }
      size_t zero = raw.find('\0');
      if (zero != std::string::npos) raw.resize(zero);
      std::string trimmed = trim_ascii(raw);
      if (!trimmed.empty()) out.upd_info = std::move(trimmed);
    } else if (name == ".sha256_sig") {
      if (sec->sh_size > 0 && sec->sh_size <= 16384u &&
          sec->sh_offset < runtime_bound && sec->sh_size <= runtime_bound - sec->sh_offset) {
        out.sig_section = ElfSectionSpan{.offset = sec->sh_offset, .size = sec->sh_size};
        out.has_embedded_signature = section_has_nonzero(*sec, 16384u);
      }
    } else if (name == ".sig_key") {
      if (sec->sh_size > 0 && sec->sh_size <= 32768u &&
          sec->sh_offset < runtime_bound && sec->sh_size <= runtime_bound - sec->sh_offset) {
        out.sig_key_section = ElfSectionSpan{.offset = sec->sh_offset, .size = sec->sh_size};
        out.has_embedded_sig_key = section_has_nonzero(*sec, 32768u);
      }
    }
  }
  return out;
}

std::optional<std::string> non_empty_opt(std::string_view sv) {
  std::string t = trim_ascii(sv);
  if (t.empty()) return std::nullopt;
  return t;
}

} // namespace

std::string_view format_to_str(AppImageFormat f) {
  switch (f) {
    case AppImageFormat::Type1Iso: return "type1-iso";
    case AppImageFormat::Type2Squashfs: return "type2-squashfs";
    case AppImageFormat::Type2Dwarfs: return "type2-dwarfs";
    case AppImageFormat::MagiclessSquashfs: return "magicless-squashfs";
    case AppImageFormat::MagiclessDwarfs: return "magicless-dwarfs";
    case AppImageFormat::Unknown: return "unknown";
  }
  return "unknown";
}

bool format_is_squashfs(AppImageFormat f) {
  return f == AppImageFormat::Type2Squashfs || f == AppImageFormat::MagiclessSquashfs;
}

bool format_is_dwarfs(AppImageFormat f) {
  return f == AppImageFormat::Type2Dwarfs || f == AppImageFormat::MagiclessDwarfs;
}

bool format_is_valid(AppImageFormat f) { return f != AppImageFormat::Unknown; }

std::string_view arch_to_str(AppImageArch a) {
  switch (a) {
    case AppImageArch::X86_64: return "x86_64";
    case AppImageArch::Aarch64: return "aarch64";
    case AppImageArch::X86: return "i386";
    case AppImageArch::Arm: return "armhf";
    case AppImageArch::Riscv64: return "riscv64";
    case AppImageArch::Unknown: return "unknown";
  }
  return "unknown";
}

AppImageArch host_arch() {
#if defined(__x86_64__)
  return AppImageArch::X86_64;
#elif defined(__aarch64__)
  return AppImageArch::Aarch64;
#elif defined(__i386__)
  return AppImageArch::X86;
#elif defined(__arm__)
  return AppImageArch::Arm;
#elif defined(__riscv) && (__riscv_xlen == 64)
  return AppImageArch::Riscv64;
#else
  return AppImageArch::Unknown;
#endif
}

AppImageArch parse_arch_str(std::string_view s) {
  if (s == "x86_64") return AppImageArch::X86_64;
  if (s == "aarch64") return AppImageArch::Aarch64;
  if (s == "i386") return AppImageArch::X86;
  if (s == "armhf") return AppImageArch::Arm;
  if (s == "riscv64") return AppImageArch::Riscv64;
  return host_arch();
}

std::optional<ParsedUpdInfo> parse_upd_info(std::string_view raw) {
  std::string trimmed = trim_ascii(raw);
  if (trimmed.empty()) return std::nullopt;
  std::vector<std::string_view> parts;
  size_t start = 0;
  while (start <= trimmed.size()) {
    size_t bar = trimmed.find('|', start);
    if (bar == std::string::npos) {
      parts.push_back(std::string_view(trimmed).substr(start));
      break;
    }
    parts.push_back(std::string_view(trimmed).substr(start, bar - start));
    start = bar + 1;
  }
  if (parts.empty()) return std::nullopt;
  ParsedUpdInfo info;
  info.raw = trimmed;
  info.transport = trim_ascii(parts[0]);
  if (info.transport == "gh-releases-zsync" && parts.size() >= 5) {
    info.owner = non_empty_opt(parts[1]);
    info.repo = non_empty_opt(parts[2]);
    info.release_tag = non_empty_opt(parts[3]);
    info.filename_glob = non_empty_opt(parts[4]);
  } else if (info.transport == "zsync" && parts.size() >= 2) {
    info.zsync_url = non_empty_opt(parts[1]);
  } else {
    if (parts.size() > 1) info.owner = non_empty_opt(parts[1]);
    if (parts.size() > 2) info.repo = non_empty_opt(parts[2]);
    if (parts.size() > 3) info.release_tag = non_empty_opt(parts[3]);
    if (parts.size() > 4) info.filename_glob = non_empty_opt(parts[4]);
  }
  return info;
}

std::expected<ElfInspection, std::string> inspect_appimage(const fs::path& path) {
  std::error_code ec;
  uint64_t fsize = fs::file_size(path, ec);
  if (ec) return std::unexpected("failed to stat " + path.string() + ": " + ec.message());

  ElfInspection res;
  res.file_size = fsize;
  if (fsize < 64) return res;

  std::ifstream file(path, std::ios::binary);
  if (!file) return std::unexpected("failed to open " + path.string());

  std::array<uint8_t, 64> hdr_buf{};
  if (!file.read(reinterpret_cast<char*>(hdr_buf.data()), 64)) return res;
  auto hdr = parse_elf_header(hdr_buf);
  if (!hdr) return res;

  switch (hdr->e_machine) {
    case 62: res.arch = AppImageArch::X86_64; break;
    case 183: res.arch = AppImageArch::Aarch64; break;
    case 3: res.arch = AppImageArch::X86; break;
    case 40: res.arch = AppImageArch::Arm; break;
    case 243: res.arch = AppImageArch::Riscv64; break;
    default: res.arch = AppImageArch::Unknown; break;
  }

  auto probe_exact_magic = [&](uint64_t off, bool& sqfs, bool& dwfs) {
    if (off >= fsize) return;
    std::array<uint8_t, 8> magic{};
    file.seekg(static_cast<std::streamoff>(off));
    file.read(reinterpret_cast<char*>(magic.data()), 8);
    std::streamsize n = file.gcount();
    if (n >= 4 && (std::memcmp(magic.data(), "hsqs", 4) == 0 ||
                   std::memcmp(magic.data(), "sqsh", 4) == 0)) {
      sqfs = true;
    }
    if (n >= 6 && std::memcmp(magic.data(), "DWARFS", 6) == 0) {
      dwfs = true;
    }
    file.clear();
  };

  if (hdr->e_shoff > 0 && hdr->e_shentsize > 0 && hdr->e_shnum > 0) {
    uint64_t tbl = static_cast<uint64_t>(hdr->e_shentsize) * static_cast<uint64_t>(hdr->e_shnum);
    if (hdr->e_shoff <= std::numeric_limits<uint64_t>::max() - tbl) {
      uint64_t off = hdr->e_shoff + tbl;
      if (off < fsize) res.payload_offset = off;
    }
  }

  bool has_squashfs = false;
  bool has_dwarfs = false;
  if (res.payload_offset) {
    probe_exact_magic(*res.payload_offset, has_squashfs, has_dwarfs);
  }

  constexpr std::array<uint8_t, 3> kType1 = {0x41, 0x49, 0x01};
  constexpr std::array<uint8_t, 3> kType2 = {0x41, 0x49, 0x02};

  if (!has_squashfs && !has_dwarfs && hdr->ai_magic != kType1) {
    auto ph_end = max_pt_load_end(file, *hdr, fsize);
    if (ph_end && (!res.payload_offset || *ph_end != *res.payload_offset)) {
      probe_exact_magic(*ph_end, has_squashfs, has_dwarfs);
      if (has_squashfs || has_dwarfs) res.payload_offset = *ph_end;
    }
    if (!has_squashfs && !has_dwarfs && (hdr->ai_magic == kType2 || hdr->e_shoff == 0 || res.payload_offset.has_value())) {
      uint64_t scan_start = res.payload_offset.value_or(ph_end.value_or(64ULL));
      if (scan_start < 64ULL) scan_start = 64ULL;
      uint64_t scan_limit = std::min<uint64_t>(fsize, 2ULL * 1024ULL * 1024ULL);
      constexpr size_t kChunk = 64 * 1024;
      constexpr size_t kOverlap = 32;
      if (scan_start < scan_limit) {
        std::vector<uint8_t> buf(kChunk + kOverlap);
        uint64_t cur = scan_start;
        while (cur < scan_limit && !has_squashfs && !has_dwarfs) {
          size_t to_read = static_cast<size_t>(std::min<uint64_t>(buf.size(), scan_limit - cur));
          file.seekg(static_cast<std::streamoff>(cur));
          file.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read));
          size_t got = static_cast<size_t>(file.gcount());
          file.clear();
          if (got < 8) break;
          size_t stop = (got > kOverlap && cur + got < scan_limit) ? (got - kOverlap) : got;
          for (size_t i = 0; i < stop; ++i) {
            if ((buf[i] == 'h' || buf[i] == 's') && looks_like_squashfs_superblock(buf.data() + i, got - i)) {
              has_squashfs = true;
              res.payload_offset = cur + i;
              break;
            }
            if (buf[i] == 'D' && looks_like_dwarfs_header(buf.data() + i, got - i)) {
              has_dwarfs = true;
              res.payload_offset = cur + i;
              break;
            }
          }
          if (got <= kOverlap) break;
          cur += (got - kOverlap);
        }
      }
    }
  }
  if (hdr->ai_magic == kType1) {
    res.format = AppImageFormat::Type1Iso;
  } else if (hdr->ai_magic == kType2) {
    if (has_dwarfs) res.format = AppImageFormat::Type2Dwarfs;
    else if (has_squashfs) res.format = AppImageFormat::Type2Squashfs;
    else res.format = AppImageFormat::Unknown;
  } else if (has_dwarfs) {
    res.format = AppImageFormat::MagiclessDwarfs;
  } else if (has_squashfs) {
    res.format = AppImageFormat::MagiclessSquashfs;
  }

  auto secs = read_appimage_sections(file, *hdr, fsize, res.payload_offset);
  res.upd_info = std::move(secs.upd_info);
  res.has_embedded_signature = secs.has_embedded_signature;
  res.has_embedded_sig_key = secs.has_embedded_sig_key;
  res.sig_section = secs.sig_section;
  res.sig_key_section = secs.sig_key_section;
  if (res.upd_info) {
    res.parsed_upd_info = parse_upd_info(*res.upd_info);
  }
  return res;
}

std::expected<std::string, std::string> read_elf_section_trimmed(const fs::path& path,
                                                                 const ElfSectionSpan& span,
                                                                 size_t max_bytes) {
  std::error_code ec;
  uint64_t fsize = fs::file_size(path, ec);
  if (ec || span.offset >= fsize || span.size == 0 || span.size > fsize - span.offset) {
    return std::unexpected("ELF section out of bounds");
  }
  size_t to_read = static_cast<size_t>(std::min<uint64_t>(span.size, max_bytes));
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::unexpected("failed to open " + path.string());
  in.seekg(static_cast<std::streamoff>(span.offset));
  std::string out(to_read, '\0');
  if (!in.read(out.data(), static_cast<std::streamsize>(to_read))) {
    return std::unexpected("failed to read ELF section");
  }
  while (!out.empty() && out.back() == '\0') out.pop_back();
  return out;
}

std::expected<std::string, std::string> sha256_appimage_payload_for_sig(const fs::path& path,
                                                                        const ElfInspection& insp) {
  int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::unexpected("failed to open " + path.string());
  struct FdGuard {
    int fd = -1;
    ~FdGuard() {
      if (fd >= 0) ::close(fd);
    }
  } fdg{fd};
  (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);

  std::vector<ElfSectionSpan> zero_spans;
  if (insp.sig_section) zero_spans.push_back(*insp.sig_section);
  if (insp.sig_key_section) zero_spans.push_back(*insp.sig_key_section);

  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (!ctx) return std::unexpected("EVP_MD_CTX_new failed");
  struct CtxGuard {
    EVP_MD_CTX* ctx = nullptr;
    ~CtxGuard() {
      if (ctx) EVP_MD_CTX_free(ctx);
    }
  } cg{ctx};
  if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
    return std::unexpected("EVP_DigestInit_ex failed");
  }

  std::vector<uint8_t> buf(256 * 1024);
  uint64_t file_off = 0;
  while (true) {
    ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      return std::unexpected("failed to read " + path.string());
    }
    if (n == 0) break;
    uint64_t chunk_len = static_cast<uint64_t>(n);
    uint64_t chunk_end = file_off + chunk_len;
    for (const auto& sp : zero_spans) {
      if (sp.offset > std::numeric_limits<uint64_t>::max() - sp.size) continue;
      uint64_t sp_end = sp.offset + sp.size;
      uint64_t ov_start = std::max(file_off, sp.offset);
      uint64_t ov_end = std::min(chunk_end, sp_end);
      if (ov_start < ov_end) {
        std::memset(buf.data() + (ov_start - file_off), 0, static_cast<size_t>(ov_end - ov_start));
      }
    }
    if (EVP_DigestUpdate(ctx, buf.data(), static_cast<size_t>(chunk_len)) != 1) {
      return std::unexpected("EVP_DigestUpdate failed");
    }
    file_off = chunk_end;
  }
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned int dlen = 0;
  if (EVP_DigestFinal_ex(ctx, digest, &dlen) != 1) {
    return std::unexpected("failed finalizing signature digest");
  }
  return hex_encode(std::span<const uint8_t>(digest, dlen));
}

} // namespace capsule
