#include "json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace capsule {

namespace {

constexpr int kMaxJsonDepth = 64;
constexpr size_t kMaxJsonNodes = 1000000;

void append_escaped(std::string& out, std::string_view s) {
  out.push_back('"');
  for (char raw_c : s) {
    unsigned char c = static_cast<unsigned char>(raw_c);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
}

void append_utf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

class Parser {
public:
  explicit Parser(std::string_view s) : s_(s) {}

  std::expected<Json, std::string> parse_root() {
    skip_ws();
    auto v = parse_value(0);
    if (!v) return v;
    skip_ws();
    if (pos_ != s_.size()) {
      return std::unexpected("trailing characters after JSON value");
    }
    return v;
  }

private:
  void skip_ws() {
    while (pos_ < s_.size()) {
      char c = s_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  std::expected<Json, std::string> parse_value(int depth) {
    if (depth > kMaxJsonDepth) {
      return std::unexpected("JSON nesting depth exceeded");
    }
    if (++nodes_ > kMaxJsonNodes) {
      return std::unexpected("JSON node limit exceeded");
    }
    skip_ws();
    if (pos_ >= s_.size()) return std::unexpected("unexpected end of JSON input");
    char c = s_[pos_];
    if (c == '{') return parse_object(depth + 1);
    if (c == '[') return parse_array(depth + 1);
    if (c == '"') {
      auto str = parse_string();
      if (!str) return std::unexpected(str.error());
      return Json(std::move(*str));
    }
    if (c == 't') return parse_literal("true", Json(true));
    if (c == 'f') return parse_literal("false", Json(false));
    if (c == 'n') return parse_literal("null", Json(nullptr));
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
    return std::unexpected(std::string("unexpected JSON character '") + c + "'");
  }

  std::expected<Json, std::string> parse_literal(std::string_view lit, Json val) {
    if (s_.substr(pos_, lit.size()) == lit) {
      pos_ += lit.size();
      return val;
    }
    return std::unexpected("invalid JSON literal");
  }

  std::expected<uint16_t, std::string> parse_hex4() {
    if (pos_ + 4 > s_.size()) return std::unexpected("truncated \\u escape");
    uint16_t val = 0;
    for (int i = 0; i < 4; ++i) {
      char ch = s_[pos_++];
      val = static_cast<uint16_t>(val << 4);
      if (ch >= '0' && ch <= '9') val |= static_cast<uint16_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') val |= static_cast<uint16_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') val |= static_cast<uint16_t>(ch - 'A' + 10);
      else return std::unexpected("invalid hex digit in \\u escape");
    }
    return val;
  }

  std::expected<std::string, std::string> parse_string() {
    if (pos_ >= s_.size() || s_[pos_] != '"') return std::unexpected("expected '\"'");
    ++pos_;
    std::string out;
    while (pos_ < s_.size()) {
      size_t run_start = pos_;
      while (pos_ < s_.size()) {
        unsigned char c = static_cast<unsigned char>(s_[pos_]);
        if (c == '"' || c == '\\' || c < 0x20) break;
        ++pos_;
      }
      if (pos_ > run_start) out.append(s_.data() + run_start, pos_ - run_start);
      if (pos_ >= s_.size()) break;
      unsigned char c = static_cast<unsigned char>(s_[pos_++]);
      if (c == '"') return out;
      if (c < 0x20) return std::unexpected("unescaped control char in JSON string");
      if (pos_ >= s_.size()) return std::unexpected("truncated escape sequence");
      char esc = s_[pos_++];
      switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          auto h1 = parse_hex4();
          if (!h1) return std::unexpected(h1.error());
          uint32_t cp = *h1;
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
              size_t saved_pos = pos_;
              pos_ += 2;
              auto h2 = parse_hex4();
              if (!h2) return std::unexpected(h2.error());
              if (*h2 >= 0xDC00 && *h2 <= 0xDFFF) {
                cp = 0x10000 + (((cp - 0xD800) << 10) | (*h2 - 0xDC00));
              } else {
                pos_ = saved_pos;
                cp = 0xFFFD;
              }
            } else {
              cp = 0xFFFD;
            }
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
          }
          append_utf8(out, cp);
          break;
        }
        default:
          return std::unexpected("invalid JSON escape sequence");
      }
    }
    return std::unexpected("unterminated JSON string");
  }

  std::expected<Json, std::string> parse_number() {
    size_t start = pos_;
    if (s_[pos_] == '-') ++pos_;
    if (pos_ >= s_.size()) return std::unexpected("invalid JSON number");
    if (s_[pos_] == '0') {
      ++pos_;
    } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    } else {
      return std::unexpected("invalid JSON number");
    }

    bool is_float = false;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      is_float = true;
      ++pos_;
      if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
        return std::unexpected("invalid fractional JSON number");
      }
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      is_float = true;
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
        return std::unexpected("invalid exponent in JSON number");
      }
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
    }

    std::string_view token = s_.substr(start, pos_ - start);
    if (!is_float) {
      int64_t iv = 0;
      auto res = std::from_chars(token.data(), token.data() + token.size(), iv);
      if (res.ec == std::errc{} && res.ptr == token.data() + token.size()) {
        return Json(iv);
      }
    }
    double dv = 0.0;
    auto res = std::from_chars(token.data(), token.data() + token.size(), dv);
    if (res.ec == std::errc{} && res.ptr == token.data() + token.size() && std::isfinite(dv)) {
      return Json(dv);
    }
    return std::unexpected("out-of-range JSON number");
  }

  std::expected<Json, std::string> parse_array(int depth) {
    ++pos_; // skip '['
    Json::Array arr;
    skip_ws();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      return Json(std::move(arr));
    }
    while (true) {
      auto elem = parse_value(depth);
      if (!elem) return elem;
      arr.push_back(std::move(*elem));
      skip_ws();
      if (pos_ >= s_.size()) return std::unexpected("unterminated JSON array");
      if (s_[pos_] == ']') {
        ++pos_;
        return Json(std::move(arr));
      }
      if (s_[pos_] != ',') return std::unexpected("expected ',' or ']' in JSON array");
      ++pos_;
    }
  }

  std::expected<Json, std::string> parse_object(int depth) {
    ++pos_; // skip '{'
    Json::Object obj;
    skip_ws();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      return Json(std::move(obj));
    }
    while (true) {
      skip_ws();
      auto key = parse_string();
      if (!key) return std::unexpected(key.error());
      skip_ws();
      if (pos_ >= s_.size() || s_[pos_] != ':') return std::unexpected("expected ':' in JSON object");
      ++pos_;
      auto val = parse_value(depth);
      if (!val) return val;
      obj.insert_or_assign(std::move(*key), std::move(*val));
      skip_ws();
      if (pos_ >= s_.size()) return std::unexpected("unterminated JSON object");
      if (s_[pos_] == '}') {
        ++pos_;
        return Json(std::move(obj));
      }
      if (s_[pos_] != ',') return std::unexpected("expected ',' or '}' in JSON object");
      ++pos_;
    }
  }

  std::string_view s_;
  size_t pos_ = 0;
  size_t nodes_ = 0;
};

} // namespace

void Json::dump_to(std::string& out) const {
  if (is_null()) {
    out += "null";
  } else if (is_bool()) {
    out += std::get<bool>(value_) ? "true" : "false";
  } else if (is_int()) {
    out += std::to_string(std::get<int64_t>(value_));
  } else if (is_double()) {
    double d = std::get<double>(value_);
    if (!std::isfinite(d)) {
      out += "null";
    } else {
      char buf[64];
      std::snprintf(buf, sizeof(buf), "%.15g", d);
      out += buf;
    }
  } else if (is_string()) {
    append_escaped(out, std::get<std::string>(value_));
  } else if (is_array()) {
    out.push_back('[');
    const auto& arr = std::get<Array>(value_);
    for (size_t i = 0; i < arr.size(); ++i) {
      if (i > 0) out.push_back(',');
      arr[i].dump_to(out);
    }
    out.push_back(']');
  } else if (is_object()) {
    out.push_back('{');
    const auto& obj = std::get<Object>(value_);
    bool first = true;
    for (const auto& [k, v] : obj) {
      if (!first) out.push_back(',');
      first = false;
      append_escaped(out, k);
      out.push_back(':');
      v.dump_to(out);
    }
    out.push_back('}');
  }
}

std::string Json::dump() const {
  std::string out;
  out.reserve(128);
  dump_to(out);
  return out;
}

std::expected<Json, std::string> Json::parse(std::string_view input) {
  Parser p(input);
  return p.parse_root();
}

} // namespace capsule
