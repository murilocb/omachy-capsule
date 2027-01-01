#include "paths.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>

namespace capsule {

namespace {

std::optional<fs::path> env_abs_path(const char* name) {
  const char* val = std::getenv(name);
  if (!val || *val == '\0') return std::nullopt;
  fs::path p(val);
  if (p.is_absolute()) return p;
  return std::nullopt;
}

} // namespace

std::expected<Paths, std::string> Paths::from_env() {
  const char* home = std::getenv("HOME");
  if (!home || *home == '\0') {
    return std::unexpected("HOME environment variable is not set");
  }
  fs::path home_dir(home);
  fs::path xdg_data = env_abs_path("XDG_DATA_HOME").value_or(home_dir / ".local/share");
  fs::path xdg_state = env_abs_path("XDG_STATE_HOME").value_or(home_dir / ".local/state");
  fs::path xdg_config = env_abs_path("XDG_CONFIG_HOME").value_or(home_dir / ".config");

  Paths p;
  p.home_dir = home_dir;
  p.applications_dir = xdg_data / "applications";
  p.autostart_dir = xdg_config / "autostart";
  p.trash_dir = xdg_data / "Trash";
  p.data_dir = xdg_data / "capsule";
  p.state_dir = xdg_state / "capsule";
  p.config_dir = xdg_config / "capsule";
  p.bin_dir = home_dir / ".local/bin";
  p.default_appimages_dir = home_dir / "AppImages";
  p.legacy_glasschan_ini = xdg_config / "io.github.glasschan.appimage/apps.ini";
  return p;
}

Paths Paths::in_dir(const fs::path& root) {
  Paths p;
  p.home_dir = root;
  p.data_dir = root / "share/capsule";
  p.state_dir = root / "state/capsule";
  p.config_dir = root / "config/capsule";
  p.applications_dir = root / "share/applications";
  p.autostart_dir = root / "config/autostart";
  p.bin_dir = root / "bin";
  p.default_appimages_dir = root / "AppImages";
  p.trash_dir = root / "share/Trash";
  p.legacy_glasschan_ini = root / "config/io.github.glasschan.appimage/apps.ini";
  return p;
}

std::expected<void, std::string> Paths::ensure_dirs(bool tighten_modes) const {
  std::error_code ec;
  for (const auto& dir : {state_dir, icons_dir(), backups_dir(), locks_dir(), applications_dir, bin_dir}) {
    fs::create_directories(dir, ec);
    if (ec) {
      return std::unexpected("failed to create directory " + dir.string() + ": " + ec.message());
    }
  }
  if (tighten_modes) {
    (void)set_file_mode(state_dir, 0700);
    (void)set_file_mode(backups_dir(), 0700);
    (void)set_file_mode(locks_dir(), 0700);
  }
  return {};
}

std::expected<fs::path, std::string> Paths::desktop_file_for(std::string_view app_id) const {
  if (auto ok = validate_flat_id(app_id); !ok) return std::unexpected(ok.error());
  return applications_dir / ("capsule-" + std::string(app_id) + ".desktop");
}

std::expected<fs::path, std::string> Paths::autostart_file_for(std::string_view app_id) const {
  if (auto ok = validate_flat_id(app_id); !ok) return std::unexpected(ok.error());
  return autostart_dir / ("capsule-" + std::string(app_id) + ".desktop");
}

std::expected<fs::path, std::string> Paths::symlink_path_for(std::string_view slug) const {
  if (auto ok = validate_flat_id(slug); !ok) return std::unexpected(ok.error());
  return bin_dir / std::string(slug);
}

std::expected<fs::path, std::string> Paths::backup_path_for(std::string_view app_id) const {
  if (auto ok = validate_flat_id(app_id); !ok) return std::unexpected(ok.error());
  return backups_dir() / (std::string(app_id) + ".prev.AppImage");
}

std::expected<fs::path, std::string> Paths::lock_path_for(std::string_view app_id) const {
  if (auto ok = validate_flat_id(app_id); !ok) return std::unexpected(ok.error());
  return locks_dir() / (std::string(app_id) + ".lock");
}

std::string slugify(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  bool prev_dash = false;
  for (char raw_c : input) {
    unsigned char ch = static_cast<unsigned char>(raw_c);
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(std::tolower(ch)));
      prev_dash = false;
    } else if (!prev_dash && !out.empty()) {
      out.push_back('-');
      prev_dash = true;
    }
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  if (out.empty()) return "app";
  if (out.size() > 80) {
    out.resize(80);
    while (!out.empty() && out.back() == '-') out.pop_back();
  }
  return out.empty() ? "app" : out;
}

std::string friendly_name_from_filename(const fs::path& path) {
  std::string stem = path.filename().string();
  if (stem.empty()) return "AppImage";
  std::string low = to_lower_ascii(stem);
  if (low.ends_with(".appimage")) {
    stem.resize(stem.size() - 9);
  }
  std::string tmp;
  tmp.reserve(stem.size());
  bool prev_space = true;
  for (char c : stem) {
    if (c == '_' || c == '.' || std::isspace(static_cast<unsigned char>(c))) {
      if (!prev_space) {
        tmp.push_back(' ');
        prev_space = true;
      }
    } else {
      tmp.push_back(c);
      prev_space = false;
    }
  }
  while (!tmp.empty() && tmp.back() == ' ') tmp.pop_back();

  static constexpr std::string_view kSuffixes[] = {
      "-x86 64", " x86 64", "-x86-64", " x86-64", "-amd64", " amd64",
      "-aarch64", " aarch64", "-arm64", " arm64", "-linux", " linux",
  };
  for (auto suf : kSuffixes) {
    if (to_lower_ascii(tmp).ends_with(suf)) {
      tmp.resize(tmp.size() - suf.size());
    }
  }
  tmp = trim_ascii(tmp);
  return tmp.empty() ? "AppImage" : tmp;
}

std::expected<void, std::string> validate_flat_id(std::string_view id) {
  if (id.empty() || id.size() > 128) return std::unexpected("invalid app id length");
  if (id == "." || id == "..") return std::unexpected("invalid app id: " + std::string(id));
  if (id.find("..") != std::string_view::npos) {
    return std::unexpected("app id must not contain '..'");
  }
  for (char raw_b : id) {
    unsigned char b = static_cast<unsigned char>(raw_b);
    if (!(std::isalnum(b) || b == '-' || b == '_' || b == '.')) {
      return std::unexpected("app id contains unsafe characters: " + std::string(id));
    }
  }
  return {};
}

std::expected<fs::path, std::string> ensure_contained(const fs::path& candidate,
                                                      const fs::path& allowed_root) {
  std::error_code ec;
  fs::path root = fs::weakly_canonical(allowed_root, ec);
  if (ec) return std::unexpected("failed to canonicalize root: " + ec.message());
  fs::path target = fs::canonical(candidate, ec);
  if (ec) return std::unexpected("failed to canonicalize path: " + ec.message());

  auto root_it = root.begin();
  auto target_it = target.begin();
  for (; root_it != root.end(); ++root_it, ++target_it) {
    if (target_it == target.end() || *root_it != *target_it) {
      return std::unexpected("path " + target.string() + " escapes allowed root " + root.string());
    }
  }
  if (target_it == target.end()) {
    return std::unexpected("path equals allowed root");
  }
  return target;
}

fs::path expand_tilde(std::string_view raw, const fs::path& home_dir) {
  if (raw == "~") return home_dir;
  if (raw.starts_with("~/")) return home_dir / std::string(raw.substr(2));
  return fs::path(std::string(raw));
}

std::expected<void, std::string> set_file_mode(const fs::path& path, uint32_t mode) {
  if (::chmod(path.c_str(), static_cast<mode_t>(mode)) != 0) {
    return std::unexpected("chmod failed on " + path.string());
  }
  return {};
}

std::optional<fs::path> which_in_path(std::string_view bin) {
  const char* path_env = std::getenv("PATH");
  if (!path_env) return std::nullopt;
  std::string_view pv(path_env);
  size_t start = 0;
  while (start <= pv.size()) {
    size_t sep = pv.find(':', start);
    std::string_view dir = (sep == std::string_view::npos) ? pv.substr(start) : pv.substr(start, sep - start);
    if (!dir.empty()) {
      fs::path cand = fs::path(std::string(dir)) / std::string(bin);
      std::error_code ec;
      if (fs::is_regular_file(cand, ec) && ::access(cand.c_str(), X_OK) == 0) return cand;
    }
    if (sep == std::string_view::npos) break;
    start = sep + 1;
  }
  return std::nullopt;
}

std::string to_lower_ascii(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string trim_ascii(std::string_view s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

bool glob_match_ci(std::string_view pattern, std::string_view text) {
  std::string p = to_lower_ascii(pattern);
  std::string t = to_lower_ascii(text);
  size_t pi = 0, ti = 0, star = std::string::npos, match_ti = 0;
  while (ti < t.size()) {
    if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
      ++pi;
      ++ti;
    } else if (pi < p.size() && p[pi] == '*') {
      star = pi++;
      match_ti = ti;
    } else if (star != std::string::npos) {
      pi = star + 1;
      ti = ++match_ti;
    } else {
      return false;
    }
  }
  while (pi < p.size() && p[pi] == '*') ++pi;
  return pi == p.size();
}

std::string hex_encode(std::span<const uint8_t> bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0x0F]);
  }
  return out;
}

std::string sha256_bytes(std::span<const uint8_t> data) {
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  EVP_Digest(data.data(), data.size(), digest, &len, EVP_sha256(), nullptr);
  return hex_encode(std::span<const uint8_t>(digest, len));
}

std::string sha1_bytes(std::span<const uint8_t> data) {
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  EVP_Digest(data.data(), data.size(), digest, &len, EVP_sha1(), nullptr);
  return hex_encode(std::span<const uint8_t>(digest, len));
}

std::expected<std::string, std::string> sha256_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::unexpected("failed to open " + path.string());
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (!ctx) return std::unexpected("EVP_MD_CTX_new failed");
  if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
    EVP_MD_CTX_free(ctx);
    return std::unexpected("EVP_DigestInit_ex failed");
  }
  std::vector<char> buf(64 * 1024);
  while (in) {
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    std::streamsize n = in.gcount();
    if (n > 0) {
      if (EVP_DigestUpdate(ctx, buf.data(), static_cast<size_t>(n)) != 1) {
        EVP_MD_CTX_free(ctx);
        return std::unexpected("failed to hash " + path.string());
      }
    }
  }
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned int len = 0;
  if (in.bad() || EVP_DigestFinal_ex(ctx, digest, &len) != 1) {
    EVP_MD_CTX_free(ctx);
    return std::unexpected("failed to read or hash " + path.string());
  }
  EVP_MD_CTX_free(ctx);
  return hex_encode(std::span<const uint8_t>(digest, len));
}

std::string now_iso() {
  auto now = std::chrono::system_clock::now();
  std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm utc{};
  gmtime_r(&tt, &utc);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
  return buf;
}

std::string normalize_version(std::string_view v, std::optional<std::string_view> tag_prefix) {
  std::string s = trim_ascii(v);
  if (tag_prefix && !tag_prefix->empty()) {
    std::string sl = to_lower_ascii(s);
    std::string pl = to_lower_ascii(*tag_prefix);
    if (sl.starts_with(pl)) {
      s.erase(0, tag_prefix->size());
    }
  }
  if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
  return to_lower_ascii(s);
}

namespace {

bool is_numeric_version_str(const std::string& s) {
  return !s.empty() && s.front() != '.' && s.back() != '.' &&
         s.find("..") == std::string::npos &&
         s.find_first_not_of("0123456789.") == std::string::npos;
}

std::optional<std::string> extract_sha256_hex(std::optional<std::string_view> raw, bool require_prefix) {
  if (!raw) return std::nullopt;
  std::string s = to_lower_ascii(trim_ascii(*raw));
  if (require_prefix) {
    if (!s.starts_with("sha256:")) return std::nullopt;
    s.erase(0, 7);
  } else if (s.starts_with("sha256:")) {
    s.erase(0, 7);
  }
  if (s.size() != 64) return std::nullopt;
  if (!std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; })) {
    return std::nullopt;
  }
  return s;
}

}

VersionChange compare_versions(std::string_view current, std::string_view available,
                               std::optional<std::string_view> prefix) {
  auto a = normalize_version(current, prefix);
  auto b = normalize_version(available, prefix);
  if (a == b) return VersionChange::Same;
  if (!is_numeric_version_str(a) || !is_numeric_version_str(b)) return VersionChange::Different;
  auto part = [](std::string_view& s) {
    auto dot = s.find('.');
    auto val = s.substr(0, dot);
    s.remove_prefix(dot == s.npos ? s.size() : dot + 1);
    while (val.starts_with('0')) val.remove_prefix(1);
    return val;
  };
  std::string_view left = a, right = b;
  while (!left.empty() || !right.empty()) {
    auto l = part(left), r = part(right);
    if (l == r) continue;
    bool newer = l.size() == r.size() ? l < r : l.size() < r.size();
    return newer ? VersionChange::Newer : VersionChange::Older;
  }
  return VersionChange::Same;
}

UpdateStatus evaluate_update_status(std::optional<std::string_view> current_version,
                                    std::optional<std::string_view> current_sha256,
                                    std::optional<std::string_view> available_version,
                                    std::optional<std::string_view> available_digest,
                                    std::optional<std::string_view> tag_prefix) {
  if (!available_version || trim_ascii(*available_version).empty()) return {};

  auto cur_sha = extract_sha256_hex(current_sha256, false);
  auto avail_sha = extract_sha256_hex(available_digest, true);
  if (cur_sha && avail_sha && *cur_sha == *avail_sha) return {};

  auto change = compare_versions(current_version.value_or(""), *available_version, tag_prefix);
  if (change == VersionChange::Newer) return {.available = true, .version_differs = false};
  if (change == VersionChange::Different) return {.available = true, .version_differs = true};
  if (change == VersionChange::Same && cur_sha && avail_sha && *cur_sha != *avail_sha) {
    if (!is_numeric_version_str(normalize_version(*available_version, tag_prefix))) {
      return {.available = true, .version_differs = false};
    }
  }
  return {};
}

} // namespace capsule
