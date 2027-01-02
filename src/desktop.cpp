#include "desktop.hpp"
#include "paths.hpp"

#include <algorithm>
#include <cctype>

namespace capsule {

namespace {

std::string unescape_desktop_string(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      char next = s[i + 1];
      if (next == 's') { out.push_back(' '); ++i; continue; }
      if (next == 'n') { out.push_back('\n'); ++i; continue; }
      if (next == 't') { out.push_back('\t'); ++i; continue; }
      if (next == 'r') { out.push_back('\r'); ++i; continue; }
      if (next == '\\') { out.push_back('\\'); ++i; continue; }
    }
    out.push_back(s[i]);
  }
  return out;
}

std::vector<std::string> split_exec_tokens(std::string_view exec) {
  std::string decoded = unescape_desktop_string(exec);
  std::vector<std::string> tokens;
  std::string cur;
  bool in_quotes = false;
  bool escaped = false;
  for (char ch : decoded) {
    if (escaped) {
      cur.push_back(ch);
      escaped = false;
      continue;
    }
    if (ch == '\\') {
      escaped = true;
    } else if (ch == '"') {
      in_quotes = !in_quotes;
    } else if (std::isspace(static_cast<unsigned char>(ch)) && !in_quotes) {
      if (!cur.empty()) {
        tokens.push_back(std::move(cur));
        cur.clear();
      }
    } else {
      cur.push_back(ch);
    }
  }
  if (!cur.empty()) tokens.push_back(std::move(cur));
  return tokens;
}

std::optional<std::string> extract_field_code(std::string_view exec) {
  for (const auto& tok : split_exec_tokens(exec)) {
    if (tok == "%U" || tok == "%u" || tok == "%F" || tok == "%f") return tok;
  }
  return std::nullopt;
}

bool is_safe_theme_icon_name(std::string_view icon) {
  std::string t = trim_ascii(icon);
  if (t.empty() || t.size() > 128) return false;
  if (t == "." || t == ".." || t.find("..") != std::string::npos) return false;
  for (char raw : t) {
    unsigned char c = static_cast<unsigned char>(raw);
    if (c == '/' || c == '\\' || c <= 0x20 || c >= 0x7F) return false;
  }
  return true;
}

bool is_desktop_field_code(std::string_view tok) {
  return tok.size() == 2 && tok[0] == '%' &&
         (tok[1] == 'u' || tok[1] == 'U' || tok[1] == 'f' || tok[1] == 'F' ||
          tok[1] == 'i' || tok[1] == 'c' || tok[1] == 'k' || tok[1] == 'd' ||
          tok[1] == 'D' || tok[1] == 'n' || tok[1] == 'N' || tok[1] == 'v' ||
          tok[1] == 'm');
}

std::string unescape_desktop_percent(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 1 < s.size() && s[i + 1] == '%') {
      out.push_back('%');
      ++i;
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

std::string quote_shell_word(std::string_view arg) {
  bool needs_quote = arg.empty();
  if (!needs_quote) {
    for (char c : arg) {
      if (std::isspace(static_cast<unsigned char>(c)) || c == '"' || c == '\'' || c == '\\') {
        needs_quote = true;
        break;
      }
    }
  }
  if (!needs_quote) return std::string(arg);
  std::string out;
  out.reserve(arg.size() + 4);
  out.push_back('"');
  for (char c : arg) {
    if (c == '"' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string extract_action_shell_args(std::string_view args_str, size_t start_idx) {
  auto parts = split_exec_tokens(args_str);
  std::string out;
  for (size_t i = start_idx; i < parts.size(); ++i) {
    if (is_desktop_field_code(parts[i])) continue;
    if (!out.empty()) out.push_back(' ');
    out += quote_shell_word(unescape_desktop_percent(parts[i]));
  }
  return out;
}

std::string extract_action_args(std::string_view exec) {
  auto parts = split_exec_tokens(exec);
  if (parts.size() <= 1) return {};
  size_t start_idx = 1;
  if (parts.size() >= 4 && parts[1] == "launch" && parts[2] == "--new-instance") {
    auto dd = std::find(parts.begin() + 3, parts.end(), "--");
    if (dd == parts.end()) return {};
    start_idx = static_cast<size_t>((dd - parts.begin()) + 1);
  }
  std::string out;
  for (size_t i = start_idx; i < parts.size(); ++i) {
    if (is_desktop_field_code(parts[i])) continue;
    if (!out.empty()) out.push_back(' ');
    out += quote_exec_arg(unescape_desktop_percent(parts[i]));
  }
  return out;
}

} // namespace

std::string sanitize_desktop_key(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char raw_c : s) {
    unsigned char c = static_cast<unsigned char>(raw_c);
    if (std::isalnum(c) || c == '-' || c == '_' || c == '[' || c == ']' || c == '@' || c == '.') {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string sanitize_desktop_value(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c != '\r' && c != '\n' && c != '\0') out.push_back(c);
  }
  return out;
}

std::string quote_exec_arg(std::string_view arg) {
  bool needs_quote = arg.empty();
  if (!needs_quote) {
    for (char c : arg) {
      switch (c) {
        case ' ': case '\t': case '\n': case '\r': case '"': case '\'': case '\\':
        case '>': case '<': case '~': case '|': case '&': case ';':
        case '$': case '*': case '?': case '#': case '(': case ')': case '`': case '%':
          needs_quote = true;
          break;
        default: break;
      }
      if (needs_quote) break;
    }
  }
  if (!needs_quote) return std::string(arg);

  std::string out;
  out.reserve(arg.size() + 6);
  out.push_back('"');
  for (char c : arg) {
    if (c == '\\') {
      out += "\\\\\\\\";
    } else if (c == '"' || c == '`' || c == '$') {
      out += "\\\\";
      out.push_back(c);
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '%') {
      out += "%%";
    } else if (c != '\0') {
      out.push_back(c);
    }
  }
  out.push_back('"');
  return out;
}

std::expected<DesktopFile, std::string> DesktopFile::parse(std::string_view content) {
  DesktopFile df;
  std::optional<DesktopGroup> current;

  size_t pos = 0;
  while (pos <= content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view raw = (nl == std::string_view::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);

    std::string trimmed = trim_ascii(raw);
    if (trimmed.empty()) {
      if (current) current->entries.push_back({DesktopLine::Kind::Blank, {}, {}});
    } else if (trimmed.front() == '#') {
      if (current) current->entries.push_back({DesktopLine::Kind::Comment, {}, sanitize_desktop_value(raw)});
    } else if (trimmed.front() == '[' && trimmed.back() == ']' && trimmed.size() > 2) {
      if (current) df.groups.push_back(std::move(*current));
      std::string gname;
      for (char c : std::string_view(trimmed).substr(1, trimmed.size() - 2)) {
        if (c != '[' && c != ']' && c != '\r' && c != '\n' && c != '\0') gname.push_back(c);
      }
      if (!trim_ascii(gname).empty()) current = DesktopGroup{std::move(gname), {}};
      else current.reset();
    } else if (size_t eq = raw.find('='); eq != std::string_view::npos && current) {
      std::string k = sanitize_desktop_key(trim_ascii(raw.substr(0, eq)));
      std::string v = sanitize_desktop_value(trim_ascii(raw.substr(eq + 1)));
      if (!k.empty()) {
        current->entries.push_back({DesktopLine::Kind::KeyValue, std::move(k), std::move(v)});
      }
    }

    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
  if (current) df.groups.push_back(std::move(*current));

  bool has_entry = std::any_of(df.groups.begin(), df.groups.end(),
                               [](const DesktopGroup& g) { return g.name == "Desktop Entry"; });
  if (!has_entry) return std::unexpected("missing [Desktop Entry] group");
  return df;
}

DesktopFile DesktopFile::synthetic(std::string_view name, std::string_view app_id,
                                   std::optional<std::string_view> wm_class) {
  DesktopFile df;
  DesktopGroup g{"Desktop Entry", {}};
  g.entries.push_back({DesktopLine::Kind::KeyValue, "Type", "Application"});
  g.entries.push_back({DesktopLine::Kind::KeyValue, "Name", sanitize_desktop_value(name)});
  g.entries.push_back({DesktopLine::Kind::KeyValue, "Terminal", "false"});
  g.entries.push_back({DesktopLine::Kind::KeyValue, "Categories", "Utility;"});
  if (wm_class && !trim_ascii(*wm_class).empty()) {
    g.entries.push_back({DesktopLine::Kind::KeyValue, "StartupWMClass", sanitize_desktop_value(*wm_class)});
  }
  g.entries.push_back({DesktopLine::Kind::KeyValue, "X-Capsule-AppId", sanitize_desktop_value(app_id)});
  df.groups.push_back(std::move(g));
  return df;
}

std::optional<std::string_view> DesktopFile::get(std::string_view key) const {
  for (const auto& g : groups) {
    if (g.name != "Desktop Entry") continue;
    for (const auto& line : g.entries) {
      if (line.kind == DesktopLine::Kind::KeyValue && line.key == key) return line.value;
    }
  }
  return std::nullopt;
}

void DesktopFile::set(std::string_view key, std::string_view value) {
  std::string kc = sanitize_desktop_key(key);
  std::string vc = sanitize_desktop_value(value);
  bool seen_entry_group = false;
  std::erase_if(groups, [&](const DesktopGroup& g) {
    if (g.name != "Desktop Entry") return false;
    if (!seen_entry_group) {
      seen_entry_group = true;
      return false;
    }
    return true;
  });
  DesktopGroup* target = nullptr;
  for (auto& g : groups) {
    if (g.name == "Desktop Entry") {
      target = &g;
      break;
    }
  }
  if (!target) {
    groups.push_back(DesktopGroup{"Desktop Entry", {}});
    target = &groups.back();
  }
  bool replaced = false;
  std::erase_if(target->entries, [&](DesktopLine& line) {
    if (line.kind == DesktopLine::Kind::KeyValue && line.key == kc) {
      if (!replaced) {
        line.value = vc;
        replaced = true;
        return false;
      }
      return true;
    }
    return false;
  });
  if (!replaced) {
    target->entries.push_back({DesktopLine::Kind::KeyValue, std::move(kc), std::move(vc)});
  }
}

void DesktopFile::remove_key(std::string_view key) {
  for (auto& g : groups) {
    if (g.name != "Desktop Entry") continue;
    std::erase_if(g.entries, [key](const DesktopLine& l) {
      return l.kind == DesktopLine::Kind::KeyValue && l.key == key;
    });
  }
}

std::vector<DesktopAction> DesktopFile::list_actions() const {
  std::vector<DesktopAction> out;
  constexpr std::string_view kPrefix = "Desktop Action ";
  for (const auto& g : groups) {
    if (!g.name.starts_with(kPrefix)) continue;
    std::string id = trim_ascii(std::string_view(g.name).substr(kPrefix.size()));
    if (id.empty()) continue;
    std::string name = id;
    std::string exec_val;
    for (const auto& line : g.entries) {
      if (line.kind != DesktopLine::Kind::KeyValue) continue;
      if (line.key == "Name" && !line.value.empty()) name = line.value;
      else if (line.key == "Exec") exec_val = line.value;
    }
    std::string extra;
    auto parts = split_exec_tokens(exec_val);
    if (parts.size() >= 4 && parts[1] == "launch" && parts[2] == "--new-instance") {
      auto dd = std::find(parts.begin() + 3, parts.end(), "--");
      if (dd != parts.end()) {
        size_t start_idx = static_cast<size_t>((dd - parts.begin()) + 1);
        for (size_t i = start_idx; i < parts.size(); ++i) {
          if (is_desktop_field_code(parts[i])) continue;
          if (!extra.empty()) extra.push_back(' ');
          extra += quote_shell_word(unescape_desktop_percent(parts[i]));
        }
      }
    } else if (parts.size() > 1) {
      extra = extract_action_shell_args(exec_val, 1);
    }
    out.push_back(DesktopAction{.id = std::move(id), .name = std::move(name), .extra_args = std::move(extra)});
  }
  return out;
}

void DesktopFile::rewrite_for_capsule(const fs::path& capsule_bin,
                                      std::string_view app_id,
                                      const fs::path& appimage_path,
                                      const std::optional<fs::path>& icon_path,
                                      std::optional<std::string_view> display_name) {
  bool seen_entry_group = false;
  std::erase_if(groups, [&](const DesktopGroup& g) {
    if (g.name != "Desktop Entry") return false;
    if (!seen_entry_group) {
      seen_entry_group = true;
      return false;
    }
    return true;
  });
  std::string orig_exec(get("Exec").value_or(""));
  auto field_code = extract_field_code(orig_exec);

  std::string bin_q = quote_exec_arg(capsule_bin.string());
  std::string id_q = quote_exec_arg(app_id);

  std::string main_exec = field_code
                              ? (bin_q + " launch " + id_q + " -- " + std::string(*field_code))
                              : (bin_q + " launch " + id_q);

  set("Type", "Application");
  if (display_name && !display_name->empty()) set("Name", *display_name);
  set("Exec", main_exec);
  set("TryExec", appimage_path.string());

  if (icon_path) set("Icon", icon_path->string());
  else if (auto existing_icon = get("Icon"); !existing_icon || !is_safe_theme_icon_name(*existing_icon)) {
    set("Icon", "application-x-executable");
  }

  remove_key("Path");
  remove_key("DBusActivatable");
  remove_key("Hidden");
  remove_key("X-Capsule-Managed");
  remove_key("X-Capsule-AppId");
  remove_key("X-Capsule-File");
  remove_key("X-Capsule-Autostart");
  set("X-Capsule-Managed", "true");
  set("X-Capsule-AppId", app_id);
  set("X-Capsule-File", appimage_path.string());

  for (auto& g : groups) {
    if (!g.name.starts_with("Desktop Action ")) continue;
    std::erase_if(g.entries, [](const DesktopLine& l) {
      return l.kind == DesktopLine::Kind::KeyValue &&
             (l.key == "Path" || l.key == "TryExec" || l.key == "DBusActivatable");
    });
    for (auto& line : g.entries) {
      if (line.kind == DesktopLine::Kind::KeyValue && line.key == "Exec") {
        auto act_fc = extract_field_code(line.value);
        std::string extra = extract_action_args(line.value);
        std::string tail = extra;
        if (act_fc) {
          if (!tail.empty()) tail.push_back(' ');
          tail += std::string(*act_fc);
        }
        line.value = tail.empty()
                         ? (bin_q + " launch --new-instance " + id_q)
                         : (bin_q + " launch --new-instance " + id_q + " -- " + tail);
      }
    }
  }
}

std::string DesktopFile::render() const {
  std::string out;
  for (size_t i = 0; i < groups.size(); ++i) {
    if (i > 0) out.push_back('\n');
    out.push_back('[');
    out += sanitize_desktop_value(groups[i].name);
    out += "]\n";
    for (const auto& line : groups[i].entries) {
      switch (line.kind) {
        case DesktopLine::Kind::Blank: out.push_back('\n'); break;
        case DesktopLine::Kind::Comment:
          out += sanitize_desktop_value(line.value);
          out.push_back('\n');
          break;
        case DesktopLine::Kind::KeyValue:
          out += line.key;
          out.push_back('=');
          out += line.value;
          out.push_back('\n');
          break;
      }
    }
  }
  return out;
}

} // namespace capsule
