#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

inline constexpr size_t kMaxPngBytes = 8 * 1024 * 1024;
inline constexpr size_t kMaxSvgBytes = 2 * 1024 * 1024;
inline constexpr uint32_t kMaxPngDimension = 2048;

enum class IconKind { Png, Svg };

std::string_view icon_kind_ext(IconKind k);

struct SanitizedIcon {
  IconKind kind = IconKind::Png;
  std::vector<uint8_t> bytes;
};

std::expected<SanitizedIcon, std::string> sanitize_icon(std::span<const uint8_t> raw);
std::expected<std::vector<uint8_t>, std::string> sanitize_png(std::span<const uint8_t> raw);
std::expected<std::vector<uint8_t>, std::string> sanitize_svg(std::string_view raw);
std::pair<uint32_t, uint32_t> png_dimensions(std::span<const uint8_t> png_bytes);
uint64_t icon_quality_score(const SanitizedIcon& icon);

} // namespace capsule
