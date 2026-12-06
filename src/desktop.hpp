#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace capsule {

namespace fs = std::filesystem;

struct DesktopLine {
  enum class Kind { Comment, Blank, KeyValue };
  Kind kind = Kind::Blank;
  std::string key;
  std::string value;
};

struct DesktopGroup {
  std::string name;
  std::vector<DesktopLine> entries;
};

struct DesktopAction {
  std::string id;
  std::string name;
  std::string extra_args;
};

class DesktopFile {
public:
  std::vector<DesktopGroup> groups;

  static std::expected<DesktopFile, std::string> parse(std::string_view content);
  static DesktopFile synthetic(std::string_view name, std::string_view app_id,
                               std::optional<std::string_view> wm_class = std::nullopt);

  std::optional<std::string_view> get(std::string_view key) const;
  void set(std::string_view key, std::string_view value);
  void remove_key(std::string_view key);
  std::vector<DesktopAction> list_actions() const;

  void rewrite_for_capsule(const fs::path& capsule_bin,
                           std::string_view app_id,
                           const fs::path& appimage_path,
                           const std::optional<fs::path>& icon_path,
                           std::optional<std::string_view> display_name);

  std::string render() const;
};

std::string sanitize_desktop_key(std::string_view s);
std::string sanitize_desktop_value(std::string_view s);
std::string quote_exec_arg(std::string_view arg);

} // namespace capsule
