#pragma once

#include <cmath>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace capsule {

class Json {
public:
  using Array = std::vector<Json>;
  using Object = std::map<std::string, Json>;
  using Value = std::variant<std::nullptr_t, bool, int64_t, double, std::string, Array, Object>;

  Json() : value_(nullptr) {}
  Json(std::nullptr_t) : value_(nullptr) {}
  Json(bool b) : value_(b) {}
  Json(int v) : value_(static_cast<int64_t>(v)) {}
  Json(int64_t v) : value_(v) {}
  Json(uint64_t v) : value_(static_cast<int64_t>(v)) {}
  Json(double v) : value_(v) {}
  Json(const char* s) : value_(std::string(s ? s : "")) {}
  Json(std::string s) : value_(std::move(s)) {}
  Json(std::string_view s) : value_(std::string(s)) {}
  Json(Array a) : value_(std::move(a)) {}
  Json(Object o) : value_(std::move(o)) {}

  template <typename T>
  static Json from_optional(const std::optional<T>& opt) {
    if (!opt.has_value()) return Json(nullptr);
    return Json(*opt);
  }

  static Json object() { return Json(Object{}); }
  static Json array() { return Json(Array{}); }

  bool is_null() const { return std::holds_alternative<std::nullptr_t>(value_); }
  bool is_bool() const { return std::holds_alternative<bool>(value_); }
  bool is_int() const { return std::holds_alternative<int64_t>(value_); }
  bool is_double() const { return std::holds_alternative<double>(value_); }
  bool is_number() const { return is_int() || is_double(); }
  bool is_string() const { return std::holds_alternative<std::string>(value_); }
  bool is_array() const { return std::holds_alternative<Array>(value_); }
  bool is_object() const { return std::holds_alternative<Object>(value_); }

  bool as_bool(bool fallback = false) const {
    return is_bool() ? std::get<bool>(value_) : fallback;
  }

  int64_t as_int(int64_t fallback = 0) const {
    if (is_int()) return std::get<int64_t>(value_);
    if (is_double()) {
      double d = std::get<double>(value_);
      if (!std::isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0) {
        return fallback;
      }
      return static_cast<int64_t>(d);
    }
    return fallback;
  }

  double as_double(double fallback = 0.0) const {
    if (is_double()) return std::get<double>(value_);
    if (is_int()) return static_cast<double>(std::get<int64_t>(value_));
    return fallback;
  }

  const std::string& as_string() const {
    static const std::string kEmpty;
    return is_string() ? std::get<std::string>(value_) : kEmpty;
  }

  const Array& as_array() const {
    static const Array kEmpty;
    return is_array() ? std::get<Array>(value_) : kEmpty;
  }

  Array& as_array_mut() { return std::get<Array>(value_); }

  const Object& as_object() const {
    static const Object kEmpty;
    return is_object() ? std::get<Object>(value_) : kEmpty;
  }

  Object& as_object_mut() { return std::get<Object>(value_); }

  Json& operator[](const std::string& key) {
    if (!is_object()) value_ = Object{};
    return std::get<Object>(value_)[key];
  }

  const Json* find(std::string_view key) const {
    if (!is_object()) return nullptr;
    const auto& obj = std::get<Object>(value_);
    auto it = obj.find(std::string(key));
    return it == obj.end() ? nullptr : &it->second;
  }

  std::optional<std::string> get_string(std::string_view key) const {
    const Json* v = find(key);
    if (v && v->is_string()) return v->as_string();
    return std::nullopt;
  }

  std::optional<int64_t> get_int(std::string_view key) const {
    const Json* v = find(key);
    if (v && v->is_number()) return v->as_int();
    return std::nullopt;
  }

  std::optional<double> get_double(std::string_view key) const {
    const Json* v = find(key);
    if (v && v->is_number()) return v->as_double();
    return std::nullopt;
  }

  std::optional<bool> get_bool(std::string_view key) const {
    const Json* v = find(key);
    if (v && v->is_bool()) return v->as_bool();
    return std::nullopt;
  }

  void push_back(Json item) {
    if (!is_array()) value_ = Array{};
    std::get<Array>(value_).push_back(std::move(item));
  }

  std::string dump() const;
  static std::expected<Json, std::string> parse(std::string_view input);

private:
  void dump_to(std::string& out) const;
  Value value_;
};

} // namespace capsule
