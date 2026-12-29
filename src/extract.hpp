#pragma once

#include "desktop.hpp"
#include "elf.hpp"
#include "icon.hpp"
#include "json.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

struct SuggestedSource {
  std::string kind;
  std::optional<std::string> repo;
  std::optional<std::string> url;
  std::optional<std::string> filename_glob;
  std::optional<std::string> tag_prefix;
  bool allow_prereleases = false;
  std::string origin;
};

struct AppImagePreview {
  std::string file_path;
  AppImageFormat format = AppImageFormat::Unknown;
  AppImageArch arch = AppImageArch::Unknown;
  uint64_t file_size = 0;
  std::string suggested_id;
  std::string name;
  std::optional<std::string> version;
  std::optional<std::string> comment;
  std::optional<std::string> categories;
  std::optional<std::string> wm_class;
  std::optional<std::string> icon_name;
  bool has_icon = false;
  std::optional<IconKind> icon_kind;
  bool synthetic_fallback = false;
  bool has_embedded_signature = false;
  bool has_embedded_sig_key = false;
  std::optional<std::string> upd_info;
  std::optional<ParsedUpdInfo> parsed_upd_info;
  std::optional<SuggestedSource> suggested_source;
  std::vector<std::string> warnings;

  Json to_json() const;
};

struct ExtractedAppImage {
  ElfInspection inspection;
  DesktopFile desktop;
  std::optional<std::string> desktop_filename;
  std::optional<SanitizedIcon> icon;
  bool synthetic_fallback = false;
  std::optional<SuggestedSource> suggested_source;
  std::optional<std::string> generic_electron_yml_url;
  std::vector<std::string> warnings;

  AppImagePreview to_preview(const fs::path& path) const;
};

std::optional<SuggestedSource> parse_app_update_yml(std::string_view content);
std::optional<std::string> parse_generic_electron_yml_url(std::string_view content);
std::optional<SuggestedSource> parse_appstream_source(std::string_view content);

std::optional<SuggestedSource> detect_suggested_source(
    const DesktopFile& desktop,
    std::optional<std::string_view> desktop_filename,
    const std::optional<ParsedUpdInfo>& upd_info,
    std::optional<std::string_view> app_update_yml = std::nullopt,
    const std::vector<std::string>& appstream_xmls = {});

std::expected<ExtractedAppImage, std::string> extract_metadata(const fs::path& path);

} // namespace capsule
