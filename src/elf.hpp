#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace capsule {

namespace fs = std::filesystem;

enum class AppImageFormat {
  Type1Iso,
  Type2Squashfs,
  Type2Dwarfs,
  MagiclessSquashfs,
  MagiclessDwarfs,
  Unknown,
};

enum class AppImageArch {
  X86_64,
  Aarch64,
  X86,
  Arm,
  Riscv64,
  Unknown,
};

std::string_view format_to_str(AppImageFormat f);
bool format_is_squashfs(AppImageFormat f);
bool format_is_dwarfs(AppImageFormat f);
bool format_is_valid(AppImageFormat f);

std::string_view arch_to_str(AppImageArch a);
AppImageArch host_arch();
AppImageArch parse_arch_str(std::string_view s);

struct ParsedUpdInfo {
  std::string raw;
  std::string transport;
  std::optional<std::string> owner;
  std::optional<std::string> repo;
  std::optional<std::string> release_tag;
  std::optional<std::string> filename_glob;
  std::optional<std::string> zsync_url;
};

struct ElfSectionSpan {
  uint64_t offset = 0;
  uint64_t size = 0;
};

struct ElfInspection {
  AppImageFormat format = AppImageFormat::Unknown;
  AppImageArch arch = AppImageArch::Unknown;
  std::optional<uint64_t> payload_offset;
  uint64_t file_size = 0;
  std::optional<std::string> upd_info;
  std::optional<ParsedUpdInfo> parsed_upd_info;
  bool has_embedded_signature = false;
  bool has_embedded_sig_key = false;
  std::optional<ElfSectionSpan> sig_section;
  std::optional<ElfSectionSpan> sig_key_section;
};

std::expected<ElfInspection, std::string> inspect_appimage(const fs::path& path);
std::expected<std::string, std::string> sha256_appimage_payload_for_sig(const fs::path& path,
                                                                        const ElfInspection& insp);
std::expected<std::string, std::string> read_elf_section_trimmed(const fs::path& path,
                                                                 const ElfSectionSpan& span,
                                                                 size_t max_bytes);
std::optional<ParsedUpdInfo> parse_upd_info(std::string_view raw);

} // namespace capsule
