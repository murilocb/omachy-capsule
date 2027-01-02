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

std::optional<std::string> strip_xml_comments_strict(std::string_view input) {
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
    if (en == std::string_view::npos) return std::nullopt;
    cursor = en + 3;
  }
  return out;
}

std::string local_xml_name(std::string_view name) {
  size_t colon = name.rfind(':');
  std::string_view local = (colon == std::string_view::npos) ? name : name.substr(colon + 1);
  return to_lower_ascii(local);
}

bool is_disallowed_svg_tag(std::string_view local) {
  static constexpr std::string_view kBlocked[] = {
      "script", "foreignobject", "iframe", "object", "embed",
      "audio", "video", "animate", "animatemotion", "animatetransform",
      "set", "handler", "listener", "feimage", "a", "metadata",
  };
  for (auto t : kBlocked) {
    if (local == t) return true;
  }
  return false;
}

bool is_event_handler_attr(std::string_view local) {
  return local.size() >= 3 && local[0] == 'o' && local[1] == 'n' &&
         std::isalpha(static_cast<unsigned char>(local[2])) != 0;
}

bool is_xml_name_char(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
}

bool is_safe_css_fragment_ref(std::string_view val) {
  if (val.size() < 2 || val.front() != '#') return false;
  for (size_t i = 1; i < val.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(val[i]);
    if (!(is_xml_name_char(c) || c >= 0x80)) return false;
  }
  return true;
}

bool is_css_style_or_uri_attr(std::string_view local) {
  static constexpr std::string_view kAttrs[] = {
      "style", "fill", "stroke", "filter", "clip-path", "mask", "mask-image",
      "cursor", "marker", "marker-start", "marker-mid", "marker-end",
      "background", "background-image", "border-image", "border-image-source",
      "list-style", "list-style-image", "content", "src", "shape-outside", "offset-path",
  };
  for (auto a : kAttrs) {
    if (local == a) return true;
  }
  return false;
}

std::string sanitize_css_urls(std::string_view val) {
  std::string low = to_lower_ascii(val);
  std::string out;
  out.reserve(val.size());
  size_t cursor = 0;
  while (cursor < val.size()) {
    size_t pos = low.find("url(", cursor);
    if (pos == std::string::npos) {
      out.append(val.substr(cursor));
      break;
    }
    size_t close = val.find(')', pos + 4);
    if (close == std::string_view::npos) {
      out.append(val.substr(cursor, pos - cursor));
      out += "none";
      break;
    }
    std::string inner = trim_ascii(val.substr(pos + 4, close - (pos + 4)));
    if (inner.size() >= 2 &&
        ((inner.front() == '"' && inner.back() == '"') ||
         (inner.front() == '\'' && inner.back() == '\''))) {
      inner = trim_ascii(std::string_view(inner).substr(1, inner.size() - 2));
    }
    if (is_safe_css_fragment_ref(inner)) {
      out.append(val.substr(cursor, (close + 1) - cursor));
    } else {
      out.append(val.substr(cursor, pos - cursor));
      out += "none";
    }
    cursor = close + 1;
  }
  return out;
}

bool has_forbidden_active_uri(std::string_view low) {
  return low.find("javascript:") != std::string_view::npos ||
         low.find("vbscript:") != std::string_view::npos ||
         low.find("data:text/html") != std::string_view::npos ||
         low.find("data:image/svg") != std::string_view::npos ||
         low.find("@import") != std::string_view::npos ||
         low.find("expression(") != std::string_view::npos ||
         low.find("&#") != std::string_view::npos;
}

bool is_safe_href_value(std::string_view val) {
  std::string t = trim_ascii(val);
  if (t.empty()) return true;
  if (t.starts_with("#")) return is_safe_css_fragment_ref(t);
  std::string low = to_lower_ascii(t);
  return low.starts_with("data:image/png;base64,") || low.starts_with("data:image/jpeg;base64,");
}

std::expected<std::string, std::string> sanitize_svg_xml_stream(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  size_t i = 0;
  int skip_depth = 0;
  int style_depth = 0;
  bool saw_svg_open = false;
  bool saw_svg_close = false;

  while (i < input.size()) {
    size_t lt = input.find('<', i);
    if (lt == std::string_view::npos) {
      if (skip_depth == 0) {
        std::string_view txt = input.substr(i);
        if (style_depth > 0) {
          if (txt.find('\\') != std::string_view::npos) {
            return std::unexpected("SVG style block contains forbidden CSS escapes");
          }
          out += sanitize_css_urls(txt);
        } else {
          out.append(txt);
        }
      }
      break;
    }
    if (lt > i && skip_depth == 0) {
      std::string_view txt = input.substr(i, lt - i);
      if (style_depth > 0) {
        if (txt.find('\\') != std::string_view::npos) {
          return std::unexpected("SVG style block contains forbidden CSS escapes");
        }
        out += sanitize_css_urls(txt);
      } else {
        out.append(txt);
      }
    }
    i = lt + 1;
    if (i >= input.size()) return std::unexpected("unterminated XML tag in SVG");

    if (input[i] == '?') {
      if (style_depth > 0) return std::unexpected("SVG style block cannot contain processing instructions");
      size_t end_pi = input.find("?>", i + 1);
      if (end_pi == std::string_view::npos) return std::unexpected("unterminated processing instruction in SVG");
      std::string_view pi_body = input.substr(i + 1, end_pi - (i + 1));
      size_t tlen = 0;
      while (tlen < pi_body.size() && is_xml_name_char(static_cast<unsigned char>(pi_body[tlen]))) ++tlen;
      std::string target = to_lower_ascii(pi_body.substr(0, tlen));
      if (target != "xml") return std::unexpected("SVG contains forbidden processing instruction");
      if (skip_depth == 0) out.append(input.substr(lt, (end_pi + 2) - lt));
      i = end_pi + 2;
      continue;
    }

    if (input[i] == '!') {
      return std::unexpected("SVG contains forbidden XML declaration or CDATA");
    }

    if (input[i] == '/') {
      ++i;
      while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i]))) ++i;
      size_t name_start = i;
      while (i < input.size() && is_xml_name_char(static_cast<unsigned char>(input[i]))) ++i;
      if (i == name_start) return std::unexpected("malformed closing tag in SVG");
      std::string_view raw_name = input.substr(name_start, i - name_start);
      while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i]))) ++i;
      if (i >= input.size() || input[i] != '>') return std::unexpected("unterminated closing tag in SVG");
      ++i;
      std::string local = local_xml_name(raw_name);
      if (skip_depth > 0) {
        --skip_depth;
      } else {
        if (style_depth > 0 && local != "style") {
          return std::unexpected("unexpected closing tag inside SVG style block");
        }
        if (is_disallowed_svg_tag(local)) {
          return std::unexpected("unexpected closing tag for disallowed SVG element");
        }
        if (local == "style" && style_depth > 0) --style_depth;
        if (local == "svg") saw_svg_close = true;
        out += "</";
        out.append(raw_name);
        out.push_back('>');
      }
      continue;
    }

    if (style_depth > 0) {
      return std::unexpected("SVG style block cannot contain child elements");
    }

    size_t name_start = i;
    while (i < input.size() && is_xml_name_char(static_cast<unsigned char>(input[i]))) ++i;
    if (i == name_start) return std::unexpected("malformed opening tag in SVG");
    std::string_view raw_name = input.substr(name_start, i - name_start);
    std::string local_tag = local_xml_name(raw_name);
    bool drop_tag = (skip_depth > 0) || is_disallowed_svg_tag(local_tag);

    std::string tag_out;
    if (!drop_tag) {
      tag_out.push_back('<');
      tag_out.append(raw_name);
    }
    bool self_closing = false;

    while (true) {
      while (i < input.size() && (std::isspace(static_cast<unsigned char>(input[i])) ||
                                  (input[i] == '/' && (i + 1 >= input.size() || input[i + 1] != '>')))) {
        ++i;
      }
      if (i >= input.size()) return std::unexpected("unterminated opening tag in SVG");
      if (input[i] == '>') {
        ++i;
        break;
      }
      if (input[i] == '/' && i + 1 < input.size() && input[i + 1] == '>') {
        self_closing = true;
        i += 2;
        break;
      }
      size_t attr_start = i;
      while (i < input.size() && is_xml_name_char(static_cast<unsigned char>(input[i]))) ++i;
      if (i == attr_start) return std::unexpected("malformed attribute in SVG");
      std::string_view attr_name = input.substr(attr_start, i - attr_start);
      while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i]))) ++i;
      if (i >= input.size() || input[i] != '=') return std::unexpected("missing '=' in SVG attribute");
      ++i;
      while (i < input.size() && std::isspace(static_cast<unsigned char>(input[i]))) ++i;
      if (i >= input.size()) return std::unexpected("unterminated attribute value in SVG");
      char q = '"';
      std::string_view attr_val;
      if (input[i] == '"' || input[i] == '\'') {
        q = input[i++];
        size_t val_start = i;
        while (i < input.size() && input[i] != q) ++i;
        if (i >= input.size()) return std::unexpected("unterminated attribute value in SVG");
        attr_val = input.substr(val_start, i - val_start);
        if (attr_val.find('<') != std::string_view::npos) {
          return std::unexpected("malformed quoted attribute in SVG");
        }
        ++i;
      } else {
        size_t val_start = i;
        while (i < input.size() && !std::isspace(static_cast<unsigned char>(input[i])) &&
               input[i] != '>' &&
               !(input[i] == '/' && i + 1 < input.size() && input[i + 1] == '>')) {
          ++i;
        }
        attr_val = input.substr(val_start, i - val_start);
        if (attr_val.empty() || attr_val.find_first_of("\"'<=`") != std::string_view::npos) {
          return std::unexpected("malformed unquoted attribute in SVG");
        }
      }

      if (drop_tag) continue;
      std::string local_attr = local_xml_name(attr_name);
      if (is_event_handler_attr(local_attr)) continue;
      if (is_css_style_or_uri_attr(local_attr) && attr_val.find('\\') != std::string_view::npos) {
        return std::unexpected("SVG attribute contains forbidden CSS escape");
      }

      std::string clean_val;
      if (local_attr == "href") {
        clean_val = is_safe_href_value(attr_val) ? std::string(attr_val) : std::string();
      } else {
        clean_val = sanitize_css_urls(attr_val);
      }
      if (has_forbidden_active_uri(to_lower_ascii(clean_val))) {
        return std::unexpected("SVG attribute contains forbidden active URI or CSS");
      }
      tag_out.push_back(' ');
      tag_out.append(attr_name);
      tag_out.push_back('=');
      tag_out.push_back(q);
      tag_out += clean_val;
      tag_out.push_back(q);
    }

    if (drop_tag) {
      if (!self_closing) ++skip_depth;
    } else {
      if (local_tag == "svg") {
        saw_svg_open = true;
        if (self_closing) saw_svg_close = true;
      } else if (local_tag == "style" && !self_closing) {
        ++style_depth;
      }
      tag_out += self_closing ? "/>" : ">";
      out += tag_out;
    }
  }

  if (skip_depth != 0 || style_depth != 0 || !saw_svg_open || !saw_svg_close) {
    return std::unexpected("SVG structure invalid or incomplete");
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
  if (raw.find('\0') != std::string_view::npos) return std::unexpected("SVG contains NUL byte");
  std::string low = to_lower_ascii(raw);
  if (low.find("<!doctype") != std::string::npos ||
      low.find("<!entity") != std::string::npos ||
      low.find("<![cdata[") != std::string::npos ||
      low.find("<?xml-stylesheet") != std::string::npos) {
    return std::unexpected("SVG contains forbidden XML declaration");
  }
  auto no_comments = strip_xml_comments_strict(raw);
  if (!no_comments) return std::unexpected("SVG contains unterminated comment");
  auto sanitized = sanitize_svg_xml_stream(*no_comments);
  if (!sanitized) return std::unexpected(sanitized.error());

  std::string clean_low = to_lower_ascii(*sanitized);
  if (has_forbidden_active_uri(clean_low)) {
    return std::unexpected("SVG still contains active script or external import content");
  }
  return std::vector<uint8_t>(sanitized->begin(), sanitized->end());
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
