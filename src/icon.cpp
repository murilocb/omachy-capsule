#include "icon.hpp"
#include "paths.hpp"

#include <array>
#include <cctype>
#include <cstring>
#include <zlib.h>

namespace capsule {

namespace {

constexpr std::array<uint8_t, 8> kPngSig = {137, 80, 78, 71, 13, 10, 26, 10};

uint32_t read_be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

bool valid_png_depth_color(uint8_t depth, uint8_t color) {
  switch (color) {
    case 0: return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
    case 2: return depth == 8 || depth == 16;
    case 3: return depth == 1 || depth == 2 || depth == 4 || depth == 8;
    case 4: return depth == 8 || depth == 16;
    case 6: return depth == 8 || depth == 16;
    default: return false;
  }
}

uint32_t png_crc32(const uint8_t* chunk_type_and_data, size_t len) {
  uLong crc = ::crc32(0L, Z_NULL, 0);
  crc = ::crc32(crc, chunk_type_and_data, static_cast<uInt>(len));
  return static_cast<uint32_t>(crc);
}

std::string strip_xml_comments(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  size_t cursor = 0;
  while (cursor < input.size()) {
    size_t st = input.find("<!--", cursor);
    if (st == std::string_view::npos) {
      out.append(input.substr(cursor));
      break;
    }
    out.append(input.substr(cursor, st - cursor));
    size_t en = input.find("-->", st + 4);
    if (en == std::string_view::npos) break;
    cursor = en + 3;
  }
  return out;
}

bool is_xml_tag_boundary(char c) {
  return c == ' ' || c == '>' || c == '/' || c == '\t' || c == '\n' || c == '\r';
}

bool match_tag_name_at(std::string_view low, size_t start_after_lt, std::string_view tag, size_t& after_tag) {
  size_t p = start_after_lt;
  while (p < low.size() && (std::isalnum(static_cast<unsigned char>(low[p])) ||
                            low[p] == '_' || low[p] == '-' || low[p] == '.')) {
    ++p;
  }
  size_t name_start = start_after_lt;
  if (p < low.size() && low[p] == ':' && p > start_after_lt) {
    name_start = p + 1;
  }
  if (name_start + tag.size() > low.size()) return false;
  if (low.substr(name_start, tag.size()) != tag) return false;
  size_t end = name_start + tag.size();
  if (end < low.size() && !is_xml_tag_boundary(low[end])) return false;
  after_tag = end;
  return true;
}

bool contains_xml_tag(std::string_view low, std::string_view tag) {
  size_t pos = 0;
  while ((pos = low.find('<', pos)) != std::string_view::npos) {
    size_t after = 0;
    if (match_tag_name_at(low, pos + 1, tag, after)) return true;
    ++pos;
  }
  return false;
}

std::string strip_element_block(std::string_view input, std::string_view tag) {
  std::string low = to_lower_ascii(input);
  std::string out;
  out.reserve(input.size());
  size_t cursor = 0;

  while (cursor < input.size()) {
    size_t lt = low.find('<', cursor);
    if (lt == std::string::npos) {
      out.append(input.substr(cursor));
      break;
    }
    size_t after_tag = 0;
    if (!match_tag_name_at(low, lt + 1, tag, after_tag)) {
      out.append(input.substr(cursor, lt + 1 - cursor));
      cursor = lt + 1;
      continue;
    }

    out.append(input.substr(cursor, lt - cursor));
    size_t gt_rel = input.substr(after_tag).find('>');
    if (gt_rel == std::string_view::npos) break;
    size_t open_end = after_tag + gt_rel + 1;
    std::string open_inner = trim_ascii(input.substr(after_tag, gt_rel));
    if (!open_inner.empty() && open_inner.back() == '/') {
      cursor = open_end;
      continue;
    }

    size_t scan = open_end;
    size_t close_end = std::string::npos;
    while ((scan = low.find("</", scan)) != std::string::npos) {
      size_t close_after = 0;
      if (match_tag_name_at(low, scan + 2, tag, close_after)) {
        size_t close_gt = input.substr(close_after).find('>');
        if (close_gt != std::string_view::npos) {
          close_end = close_after + close_gt + 1;
        }
        break;
      }
      scan += 2;
    }
    if (close_end == std::string::npos) break;
    cursor = close_end;
  }
  return out;
}

std::string strip_event_handlers(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  size_t i = 0;
  bool in_tag = false;
  char in_quote = 0;

  while (i < input.size()) {
    unsigned char b = static_cast<unsigned char>(input[i]);
    if (!in_tag) {
      if (b == '<') in_tag = true;
      out.push_back(static_cast<char>(b));
      ++i;
      continue;
    }
    if (in_quote != 0) {
      if (input[i] == in_quote) {
        in_quote = 0;
        out.push_back(static_cast<char>(b));
        ++i;
        if (i + 3 < input.size() && (input[i] == 'o' || input[i] == 'O') &&
            (input[i + 1] == 'n' || input[i + 1] == 'N') &&
            std::isalpha(static_cast<unsigned char>(input[i + 2]))) {
          size_t probe = i;
          while (probe < input.size() && (std::isalnum(static_cast<unsigned char>(input[probe])) ||
                                          input[probe] == '-' || input[probe] == '_')) {
            ++probe;
          }
          size_t eq_pos = probe;
          while (eq_pos < input.size() && std::isspace(static_cast<unsigned char>(input[eq_pos]))) ++eq_pos;
          if (eq_pos < input.size() && input[eq_pos] == '=') {
            size_t v = eq_pos + 1;
            while (v < input.size() && std::isspace(static_cast<unsigned char>(input[v]))) ++v;
            if (v < input.size() && (input[v] == '"' || input[v] == '\'')) {
              char q = input[v++];
              while (v < input.size() && input[v] != q) ++v;
              if (v < input.size()) ++v;
            } else {
              while (v < input.size() && !std::isspace(static_cast<unsigned char>(input[v])) &&
                     input[v] != '>' && input[v] != '/') {
                ++v;
              }
            }
            i = v;
          }
        }
        continue;
      }
      out.push_back(static_cast<char>(b));
      ++i;
      continue;
    }
    if (b == '"' || b == '\'') {
      in_quote = static_cast<char>(b);
      out.push_back(static_cast<char>(b));
      ++i;
      continue;
    }
    if (b == '>') {
      in_tag = false;
      out.push_back('>');
      ++i;
      continue;
    }
    if (std::isspace(b) || b == '/') {
      size_t sep_start = i;
      if (b == '/') {
        if (i + 1 < input.size() && input[i + 1] == '>') {
          out.push_back('/');
          ++i;
          continue;
        }
        ++i;
      }
      while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i]))) ++i;
      if (i + 3 < input.size() && (input[i] == 'o' || input[i] == 'O') &&
          (input[i + 1] == 'n' || input[i + 1] == 'N') &&
          std::isalpha(static_cast<unsigned char>(input[i + 2]))) {
        size_t attr_start = i;
        while (i < input.size() && (std::isalnum(static_cast<unsigned char>(input[i])) ||
                                    input[i] == '-' || input[i] == '_')) {
          ++i;
        }
        size_t eq_pos = i;
        while (eq_pos < input.size() && std::isspace(static_cast<unsigned char>(input[eq_pos]))) {
          ++eq_pos;
        }
        if (eq_pos < input.size() && input[eq_pos] == '=') {
          size_t v = eq_pos + 1;
          while (v < input.size() && std::isspace(static_cast<unsigned char>(input[v]))) ++v;
          if (v < input.size() && (input[v] == '"' || input[v] == '\'')) {
            char q = input[v++];
            while (v < input.size() && input[v] != q) ++v;
            if (v < input.size()) ++v;
          } else {
            while (v < input.size() && !std::isspace(static_cast<unsigned char>(input[v])) &&
                   input[v] != '>' && input[v] != '/') {
              ++v;
            }
          }
          out.push_back(' ');
          i = v;
          continue;
        }
        out.append(input.substr(sep_start, attr_start - sep_start));
        i = attr_start;
        continue;
      }
      out.append(input.substr(sep_start, i - sep_start));
      continue;
    }
    out.push_back(static_cast<char>(b));
    ++i;
  }
  return out;
}

std::string strip_external_refs(std::string_view input) {
  std::string low = to_lower_ascii(input);
  std::string out;
  out.reserve(input.size());
  size_t cursor = 0;

  while (cursor < input.size()) {
    size_t next_href = low.find("href", cursor);
    while (next_href != std::string::npos) {
      size_t eq = next_href + 4;
      while (eq < input.size() && std::isspace(static_cast<unsigned char>(input[eq]))) ++eq;
      if (eq < input.size() && input[eq] == '=') break;
      next_href = low.find("href", next_href + 4);
    }
    size_t next_url = low.find("url(", cursor);

    bool is_href = false;
    size_t abs = std::string::npos;
    if (next_href != std::string::npos && (next_url == std::string::npos || next_href < next_url)) {
      abs = next_href;
      is_href = true;
    } else if (next_url != std::string::npos) {
      abs = next_url;
      is_href = false;
    } else {
      out.append(input.substr(cursor));
      break;
    }

    if (is_href) {
      size_t val_start = abs + 4;
      while (val_start < input.size() && std::isspace(static_cast<unsigned char>(input[val_start]))) ++val_start;
      if (val_start < input.size() && input[val_start] == '=') ++val_start;
      while (val_start < input.size() && std::isspace(static_cast<unsigned char>(input[val_start]))) ++val_start;
      if (val_start < input.size() && (input[val_start] == '"' || input[val_start] == '\'')) {
        char q = input[val_start];
        size_t inner_start = val_start + 1;
        size_t end_rel = input.substr(inner_start).find(q);
        if (end_rel != std::string_view::npos) {
          std::string inner = trim_ascii(input.substr(inner_start, end_rel));
          std::string inner_low = to_lower_ascii(inner);
          bool safe = inner.starts_with("#") ||
                      inner_low.starts_with("data:image/png;base64,") ||
                      inner_low.starts_with("data:image/jpeg;base64,");
          if (safe) {
            out.append(input.substr(cursor, (inner_start + end_rel + 1) - cursor));
          } else {
            out.append(input.substr(cursor, val_start - cursor));
            out.push_back(q);
            out.push_back(q);
          }
          cursor = inner_start + end_rel + 1;
          continue;
        }
      } else if (val_start < input.size()) {
        size_t end_v = val_start;
        while (end_v < input.size() && !std::isspace(static_cast<unsigned char>(input[end_v])) &&
               input[end_v] != '>' &&
               !(input[end_v] == '/' && end_v + 1 < input.size() && input[end_v + 1] == '>')) {
          ++end_v;
        }
        std::string inner = trim_ascii(input.substr(val_start, end_v - val_start));
        if (inner.starts_with("#")) {
          out.append(input.substr(cursor, end_v - cursor));
        } else {
          out.append(input.substr(cursor, val_start - cursor));
          out += "\"\"";
        }
        cursor = end_v;
        continue;
      }
      out.append(input.substr(cursor, val_start - cursor));
      cursor = val_start;
    } else {
      size_t inner_start = abs + 4;
      size_t end_rel = input.substr(inner_start).find(')');
      if (end_rel != std::string_view::npos) {
        std::string inner = trim_ascii(input.substr(inner_start, end_rel));
        while (!inner.empty() && (inner.front() == '"' || inner.front() == '\'')) inner.erase(inner.begin());
        while (!inner.empty() && (inner.back() == '"' || inner.back() == '\'')) inner.pop_back();
        if (inner.starts_with("#")) {
          out.append(input.substr(cursor, (inner_start + end_rel + 1) - cursor));
        } else {
          out.append(input.substr(cursor, abs - cursor));
          out += "none";
        }
        cursor = inner_start + end_rel + 1;
        continue;
      }
      out.append(input.substr(cursor, inner_start - cursor));
      cursor = inner_start;
    }
  }
  return out;
}

} // namespace

std::string_view icon_kind_ext(IconKind k) {
  return k == IconKind::Png ? "png" : "svg";
}

std::expected<std::vector<uint8_t>, std::string> sanitize_png(std::span<const uint8_t> raw) {
  if (raw.size() > kMaxPngBytes) return std::unexpected("PNG exceeds size limit");
  if (raw.size() < 33 || std::memcmp(raw.data(), kPngSig.data(), 8) != 0) {
    return std::unexpected("invalid PNG signature");
  }

  std::vector<uint8_t> out;
  out.reserve(raw.size());
  out.insert(out.end(), kPngSig.begin(), kPngSig.end());

  size_t pos = 8;
  bool saw_ihdr = false, saw_idat = false, saw_iend = false, saw_plte = false;
  uint8_t color_type = 0;

  while (pos < raw.size()) {
    if (raw.size() - pos < 12) return std::unexpected("truncated PNG chunk header");
    uint32_t length = read_be32(raw.data() + pos);
    const uint8_t* ctype = raw.data() + pos + 4;
    size_t data_start = pos + 8;
    if (length > raw.size() - data_start) return std::unexpected("truncated PNG chunk body");
    size_t data_end = data_start + length;
    if (raw.size() - data_end < 4) return std::unexpected("truncated PNG chunk CRC");
    size_t crc_end = data_end + 4;

    uint32_t expected_crc = read_be32(raw.data() + data_end);
    uint32_t actual_crc = png_crc32(ctype, 4 + length);
    if (actual_crc != expected_crc) return std::unexpected("PNG chunk CRC mismatch");

    std::string_view type_sv(reinterpret_cast<const char*>(ctype), 4);
    if (!saw_ihdr) {
      if (type_sv != "IHDR" || length != 13) {
        return std::unexpected("first PNG chunk must be 13-byte IHDR");
      }
      const uint8_t* d = raw.data() + data_start;
      uint32_t w = read_be32(d);
      uint32_t h = read_be32(d + 4);
      uint8_t depth = d[8];
      color_type = d[9];
      uint8_t comp = d[10];
      uint8_t filt = d[11];
      uint8_t inter = d[12];

      if (w == 0 || h == 0 || w > kMaxPngDimension || h > kMaxPngDimension) {
        return std::unexpected("PNG dimensions out of bounds");
      }
      if (!valid_png_depth_color(depth, color_type)) {
        return std::unexpected("invalid PNG bit depth / color type");
      }
      if (comp != 0 || filt != 0 || (inter != 0 && inter != 1)) {
        return std::unexpected("invalid PNG compression/filter/interlace");
      }
      saw_ihdr = true;
      out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                 raw.begin() + static_cast<ptrdiff_t>(crc_end));
    } else if (type_sv == "PLTE") {
      if (length == 0 || (length % 3) != 0 || length > 768) {
        return std::unexpected("invalid PLTE chunk");
      }
      saw_plte = true;
      out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                 raw.begin() + static_cast<ptrdiff_t>(crc_end));
    } else if (type_sv == "IDAT") {
      saw_idat = true;
      out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                 raw.begin() + static_cast<ptrdiff_t>(crc_end));
    } else if (type_sv == "tRNS" || type_sv == "sRGB" || type_sv == "gAMA" ||
               type_sv == "cHRM" || type_sv == "pHYs") {
      out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                 raw.begin() + static_cast<ptrdiff_t>(crc_end));
    } else if (type_sv == "IEND") {
      if (length != 0) return std::unexpected("non-empty IEND chunk");
      saw_iend = true;
      out.insert(out.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                 raw.begin() + static_cast<ptrdiff_t>(crc_end));
      break;
    }
    pos = crc_end;
  }

  if (!saw_ihdr || !saw_idat || !saw_iend) {
    return std::unexpected("PNG missing required IHDR/IDAT/IEND");
  }
  if (color_type == 3 && !saw_plte) {
    return std::unexpected("indexed PNG missing PLTE");
  }
  return out;
}

std::expected<std::vector<uint8_t>, std::string> sanitize_svg(std::string_view raw) {
  if (raw.size() > kMaxSvgBytes) return std::unexpected("SVG exceeds size limit");
  std::string low = to_lower_ascii(raw);
  if (low.find("<!doctype") != std::string::npos || low.find("<!entity") != std::string::npos) {
    return std::unexpected("SVG contains forbidden DOCTYPE or ENTITY declaration");
  }
  if (low.find("<svg") == std::string::npos || low.find("</svg") == std::string::npos) {
    return std::unexpected("SVG missing root <svg>...</svg>");
  }

  std::string clean = strip_xml_comments(raw);
  for (int pass = 0; pass < 8; ++pass) {
    std::string prev = clean;
    for (std::string_view tag : {"script", "foreignobject", "iframe", "object", "embed",
                                 "audio", "video", "animate", "animatemotion", "animatetransform",
                                 "set", "handler", "listener", "feimage", "a", "metadata"}) {
      clean = strip_element_block(clean, tag);
    }
    clean = strip_event_handlers(clean);
    clean = strip_external_refs(clean);
    if (clean == prev) break;
  }

  std::string clean_low = to_lower_ascii(clean);
  if (clean_low.find("javascript:") != std::string::npos ||
      clean_low.find("vbscript:") != std::string::npos ||
      clean_low.find("data:text/html") != std::string::npos ||
      clean_low.find("data:image/svg") != std::string::npos ||
      contains_xml_tag(clean_low, "script") ||
      contains_xml_tag(clean_low, "foreignobject") ||
      contains_xml_tag(clean_low, "iframe") ||
      contains_xml_tag(clean_low, "object") ||
      contains_xml_tag(clean_low, "embed") ||
      contains_xml_tag(clean_low, "handler") ||
      contains_xml_tag(clean_low, "feimage") ||
      contains_xml_tag(clean_low, "animate") ||
      contains_xml_tag(clean_low, "set") ||
      clean_low.find("@import") != std::string::npos ||
      clean_low.find("expression(") != std::string::npos ||
      clean_low.find("&#") != std::string::npos) {
    return std::unexpected("SVG still contains active script or external import content");
  }
  if (contains_xml_tag(clean_low, "style") && clean_low.find('\\') != std::string::npos) {
    return std::unexpected("SVG style block contains forbidden CSS escapes");
  }
  return std::vector<uint8_t>(clean.begin(), clean.end());
}

std::pair<uint32_t, uint32_t> png_dimensions(std::span<const uint8_t> png_bytes) {
  if (png_bytes.size() < 24 || std::memcmp(png_bytes.data(), kPngSig.data(), 8) != 0) {
    return {0, 0};
  }
  return {read_be32(png_bytes.data() + 16), read_be32(png_bytes.data() + 20)};
}

uint64_t icon_quality_score(const SanitizedIcon& icon) {
  if (icon.kind == IconKind::Svg) return 100000000ULL;
  auto [w, h] = png_dimensions(icon.bytes);
  return static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
}

std::expected<SanitizedIcon, std::string> sanitize_icon(std::span<const uint8_t> raw) {
  if (raw.size() >= 8 && std::memcmp(raw.data(), kPngSig.data(), 8) == 0) {
    auto png = sanitize_png(raw);
    if (!png) return std::unexpected(png.error());
    return SanitizedIcon{IconKind::Png, std::move(*png)};
  }

  std::string_view sv(reinterpret_cast<const char*>(raw.data()), raw.size());
  if (sv.starts_with("\xEF\xBB\xBF")) sv.remove_prefix(3);
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
  if (sv.starts_with("<svg") || sv.starts_with("<?xml") || sv.starts_with("<!--")) {
    if (to_lower_ascii(sv).find("<svg") != std::string::npos) {
      auto svg = sanitize_svg(sv);
      if (!svg) return std::unexpected(svg.error());
      return SanitizedIcon{IconKind::Svg, std::move(*svg)};
    }
  }
  return std::unexpected("unsupported or invalid icon format (only sanitized PNG and SVG accepted)");
}

} // namespace capsule
